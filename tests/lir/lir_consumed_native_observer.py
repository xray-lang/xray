"""Check the generated receiver of two independently owned arguments under faults."""
import re


def consumed_observer_source(emitted):
    # Instrument only the acquisition and the fault sites. Keep the actual
    # owner transfers, fatal exits and normal retirement operations intact.
    functions = re.finditer(r"^static int64_t xrl_f\d+\([^\n]*\bp0,[^\n]*\bp1\) \{\n(.*?)^\}",
                            emitted, re.MULTILINE | re.DOTALL)
    target, = (m for m in functions if 'xrt_native_array_held_update_owner(' in m[1])
    body = target[1]
    # The frame of a binding that a call borrows is entered with the places of its slots.
    entry, source = re.search(r'xrl_enter_(payload|locations)\([^;]*UINT32_C\((\d+)\)\);', body).groups()
    assert len(re.findall(r'xrl_enter_\w+\(', body)) == 1
    index, = re.findall(r'if \(\(uint64_t\)(v\d+) >= xrl_hn\d+\)', body)
    assert body.count('xrt_managed_home_take(&p0);') == 1
    assert body.count('xrt_managed_home_take(&p1);') == 1
    assert 'xrl_pending' not in body
    body = r'''
    XrtManagedHeader *watch0 = p0, *watch1 = p1;
    if (!p0 || !p1 || p0 == p1 || atomic_load(&p0->references) != 1 ||
        atomic_load(&p1->references) != 1 || !xrt_managed_retain(p0) || !xrt_managed_retain(p1)) abort();
    Adoption state = {&p0, &p1, watch0, watch1};
    if (adopt_mode < 3) adopting = &state;
''' + body
    body = body.replace('xrt_managed_home_take(&p0);', f'''xrt_managed_home_take(&p0);
    if (adopt_mode == 1) xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_OOM, UINT32_C({source}));''')
    body = body.replace(f'if ((uint64_t){index} >=', f'if (adopt_mode == 2) {index} = INT64_MAX;\n    if ((uint64_t){index} >=')
    result, = re.findall(r'^    return v\d+;', body, re.M)
    body = body.replace(result, r'''    if (adopt_mode != 3 || p0 || p1 || atomic_load(&watch0->references) != 1 ||
        atomic_load(&watch1->references) != 1) abort();
    xrt_managed_drop(watch0);
    xrt_managed_drop(watch1);
    ++adopt_verified;
''' + result)
    emitted = emitted[:target.start(1)] + body + emitted[target.end(1):]
    enter = f'xrt_managed_frame_enter_{entry}(root, spec, ' + ('frame, payload);' if entry == 'payload' else 'locations);')
    assert emitted.count(enter) == 1
    emitted = emitted.replace(enter, f'adopt_mode == 0 && source == UINT32_C({source}) ? XRT_MANAGED_OOM : ' + enter)
    return r'''
#include <stdio.h>
#include <stdlib.h>
#include "runtime/native/xnative_execution.h"
#include "xray_native_values.h"
static unsigned adopt_mode, adopt_verified;
typedef struct Adoption {
    XrtManagedHeader **p0, **p1, *watch0, *watch1;
} Adoption;

static Adoption *adopting;
static void verify_adoption(XrtManagedStatus failure) {
    const Adoption *state = adopting;
    /* Neither the transferred owners nor the still-local parameters have
     * been unwound. At the bounds check only the local copy still owns b. */
    if (!state || adopt_mode >= 3 ||
        failure != (adopt_mode == 2 ? XRT_MANAGED_BOUNDS : XRT_MANAGED_OOM) ||
        *state->p0 != (adopt_mode == 0 ? state->watch0 : NULL) ||
        *state->p1 != (adopt_mode < 2 ? state->watch1 : NULL) ||
        atomic_load(&state->watch0->references) != 2 ||
        atomic_load(&state->watch1->references) != 2) abort();
    if (fputc('V', stderr) == EOF || fflush(stderr)) abort();
}
#define xrt_fatal_index(exec, site, index, length) do { \
    const XrtSourceLocation *at = xrt_execution_location(site); \
    if (!at || at->line != 9 || at->column != 5 || at->end_line != 9 || at->end_column != 5 || \
        (index) != INT64_MAX || (length) != 2) abort(); \
    verify_adoption(XRT_MANAGED_BOUNDS); \
    xrt_fatal_index((exec), (site), (index), (length)); \
} while (0)
#define xrt_fatal_managed(exec, status, site) do { \
    verify_adoption(status); \
    xrt_fatal_managed((exec), (status), (site)); \
} while (0)
''' + emitted + r'''
#undef xrt_fatal_index
#undef xrt_fatal_managed
int main(int argc, char **argv) {
    if (argc != 2 || argv[1][0] < '0' || argv[1][0] > '3' || argv[1][1]) abort();
    adopt_mode = (unsigned)(argv[1][0] - '0');
    XrtLocationOwner *locations = NULL;
    if (xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count,
            &locations) != XRT_LOCATION_OK) abort();
    int64_t result = 0;
    XrtExecutionFailure failure = {0};
    if (xrt_run_embedded(locations, &failure, xrl_invoke, &result) != XRT_EXECUTION_COMPLETED ||
        adopt_mode != 3 || adopt_verified != 1) abort();
    xrt_locations_release(locations);
    return 0;
}
'''
