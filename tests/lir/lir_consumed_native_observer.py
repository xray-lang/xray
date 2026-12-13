"""Check the generated receiver of two independently owned arguments under faults."""
import re


def consumed_observer_source(emitted):
    # Instrument only the acquisition and the fault sites. Keep the actual
    # owner transfers, pending exit and retirement operations intact.
    functions = re.finditer(r"^static int64_t xrl_f\d+(?:_s)?\([^\n]*\bp0,[^\n]*\bp1\) \{\n(.*?)^\}",
                            emitted, re.MULTILINE | re.DOTALL)
    target, = (m for m in functions if 'xrt_native_array_held_update_owner(' in m[1])
    body = target[1]
    source, = re.findall(r'xrl_enter_payload\([^;]*UINT32_C\((\d+)\)\);', body)
    index, = re.findall(r'if \(\(uint64_t\)(v\d+) >= xrl_hn\d+\)', body)
    assert body.count('xrt_managed_home_take(&p0);') == 1
    assert body.count('xrt_managed_home_take(&p1);') == 1
    assert body.count('xrl_pending: ;') == 1
    body = r'''
    XrtManagedHeader *watch0 = p0, *watch1 = p1;
    if (!p0 || !p1 || p0 == p1 || atomic_load(&p0->references) != 1 ||
        atomic_load(&p1->references) != 1 || !xrt_managed_retain(p0) || !xrt_managed_retain(p1)) abort();
    ++xrt_exec_current()->recovery;
''' + body
    body = body.replace('xrt_managed_home_take(&p0);', f'''xrt_managed_home_take(&p0);
    if (adopt_mode == 1) {{
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_OOM, UINT32_C({source}));
        goto xrl_pending;
    }}''')
    body = body.replace(f'if ((uint64_t){index} >=', f'if (adopt_mode == 2) {index} = INT64_MAX;\n    if ((uint64_t){index} >=')
    body = body.replace('xrl_pending: ;', r'''xrl_pending: ;
    if ((p0 != NULL) != (adopt_mode == 0) || (p1 != NULL) != (adopt_mode < 2)) abort();''')
    before, zero = body.rsplit('    { int64_t xrl_zero;', 1)
    body = before + r'''    --xrt_exec_current()->recovery;
    if (p0 || p1 || atomic_load(&watch0->references) != 1 || atomic_load(&watch1->references) != 1) abort();
    xrt_managed_drop(watch0);
    xrt_managed_drop(watch1);
    ++adopt_verified;
    { int64_t xrl_zero;''' + zero
    emitted = emitted[:target.start(1)] + body + emitted[target.end(1):]
    enter = 'xrt_managed_frame_enter_payload(root, spec, frame, payload);'
    assert emitted.count(enter) == 1
    emitted = emitted.replace(enter, f'adopt_mode == 0 && source == UINT32_C({source}) ? XRT_MANAGED_OOM : ' + enter)
    return 'static unsigned adopt_mode, adopt_verified;\n' + emitted + r'''
#include "runtime/native/xnative_execution.h"

int main(void) {
    XrtLocationOwner *locations = NULL;
    if (xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count,
            &locations) != XRT_LOCATION_OK) abort();
    for (adopt_mode = 0; adopt_mode < 3; ++adopt_mode) {
        int64_t result = 0;
        XrtExecutionFailure failure = {0};
        if (xrt_run_embedded(locations, &failure, xrl_invoke, &result) != XRT_EXECUTION_FAILURE ||
            failure.kind != XRT_FAILURE_VALUE || adopt_verified != adopt_mode + 1 ||
            failure.detail.value.status != (adopt_mode == 2 ? XR_XIR_VALUE_BOUNDS : XR_XIR_VALUE_OOM)) abort();
        xrt_execution_failure_drop(&failure);
    }
    xrt_locations_release(locations);
    return 0;
}
'''
