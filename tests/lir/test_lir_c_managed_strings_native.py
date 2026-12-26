"""Execute the ordinary C emitter's real owned String workers and process-fatal boundaries."""
from pathlib import Path
import argparse
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest.toolchain import archive_link_arguments


def run(argv, work, success=True):
    print('$ ' + json.dumps([str(item) for item in argv]), flush=True)
    result = subprocess.run([str(item) for item in argv], cwd=work, capture_output=True, timeout=30)
    for data in (result.stdout, result.stderr):
        if data:
            print(data.decode('utf-8', errors='replace'), end='', flush=True)
    if success and result.returncode:
        raise RuntimeError(f'command exited {result.returncode}')
    return result


STRING_PROBE = r'''
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_values.h"
#include <stdlib.h>
#include <stdio.h>
static size_t constructions;
static void constructed(void) {
    if (++constructions == 1) {
        fputs("constructed\n", stderr);
        if (fflush(stderr)) abort();
    }
}
static XrtManagedHeader *watched_create(const char *bytes, size_t length, uint32_t source) {
    XrtManagedHeader *made = xrt_native_string_create(bytes, length, source); constructed();
    return made;
}
static XrtManagedHeader *watched_concat(XrtExec *exec, const XrtManagedHeader *left,
    const XrtManagedHeader *right, uint32_t source) {
    XrtManagedHeader *made = xrt_native_string_concat_create(exec, left, right, source); constructed();
    return made;
}
#define xrt_native_string_create watched_create
#define xrt_native_string_concat_create watched_concat
#include "GENERATED"
#undef xrt_native_string_create
#undef xrt_native_string_concat_create
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
typedef struct Run { int64_t result; unsigned returned, after; } Run;
static void execute(void *context) {
    Run *run = context;
    XrtExecutionFrameBoundary before = xrt_execution_frame_boundary(xrt_value_root_active());
    run->result = INT64_C(7919);
    xrl_invoke(&run->result);
    /* Successful callees retire their own frames before the execution drains. */
    CHECK(xrt_execution_frame_boundary(xrt_value_root_active()).frame == before.frame);
    ++run->returned;
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    ++run->after;
}
int main(int argc, char **argv) {
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(xrt_standalone_source_map.locations,
        xrt_standalone_source_map.count, &locations) == XRT_LOCATION_OK);
    XrtValueRoot owner = {0}; XrtExecutionFailure failure = {0}; Run call = {0};
    (void)&watched_create; (void)&watched_concat;
    CHECK(argc == 2);
    uint64_t limit = strtoull(argv[1], NULL, 10);
    owner.byte_limit = limit;
    CHECK(xrt_run_embedded_owned(locations, &failure, execute, &call, &owner) == XRT_EXECUTION_COMPLETED);
    CHECK(call.returned == 1 && call.after == 1 && !failure.kind);
    CHECK(xrt_value_root_empty(&owner) && owner.byte_limit == limit);
    xrt_locations_release(locations); return 0;
}
'''

# The first runtime append must copy the shared String. The second must
# grow the unique backing. Reject each allocation without changing emission.
HELD_FAILURE = r'''
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_values.h"
#include <stdlib.h>
#include <string.h>
#include "runtime/native/xnative_string_backing_ops.h"
static unsigned step, reject, cleaned;
static bool fatal_probe;
static int32_t refs;
static XrtManagedHeader *watch;
static XrtManagedHeader *observe_append(XrtExec *exec, XrtManagedHeader **owner,
    const XrtStringBacking *suffix, uint32_t source) {
    if (++step != reject) return xrt_native_string_append_owned(exec, owner, suffix, source);
    XrtBillingOwner *billing = NULL;
    if (xrt_native_values_prepare(xrt_value_root_active(), &billing) != XRT_MANAGED_OK) abort();
    watch = *owner;
    refs = atomic_load(&watch->references);
    const XrtStringBacking *before = (const XrtStringBacking *)watch;
    size_t length = before->length;
    if ((step == 1 && (refs != 2 || length != 7)) ||
        (step == 2 && (refs != 1 || length + 1 != before->capacity))) abort();
    const XrtBackingTypes *types = NULL;
    if (xrt_native_values_backings(xrt_value_root_active(), &types) != XRT_MANAGED_OK) abort();
    XrtBillingStats charged = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    XrtManagedHeader *made = NULL;
    if (xrt_string_backing_append_owned(types, owner, suffix, &made) != XRT_MANAGED_OOM) abort();
    if (made || exec->status != XRT_STATUS_OK || *owner != watch || atomic_load(&watch->references) != refs ||
        xrt_billing_owner_stats(billing).blocks != charged.blocks || xrt_billing_owner_stats(billing).bytes != charged.bytes ||
        before->length != length || before->runes != length || before->bytes[length] ||
        memcmp(before->bytes, "seed200", 7) || !xrt_managed_retain(watch)) abort();
    for (size_t i = 7; i < length; ++i) if (before->bytes[i] != '!') abort();
    /* Fatal children take the original path with its exact reference count.
     * For a separate successful retry retain a witness across frame retirement. */
    if (fatal_probe) xrt_managed_drop(watch);
    xrt_billing_owner_fail_after(billing, fatal_probe ? 0 : SIZE_MAX);
    return xrt_native_string_append_owned(exec, owner, suffix, source);
}
#define xrt_native_string_append_owned observe_append
#include "GENERATED"
#undef xrt_native_string_append_owned
static void execute(void *context) {
    int64_t *result = (int64_t *)context;
    xrl_invoke(result);
    /* Both the held owner and its saved snapshot have retired before
     * the execution drain. Only our witness remains. */
    if (fatal_probe || *result == 7919 || !watch || step < reject || atomic_load(&watch->references) != 1) abort();
    xrt_managed_drop(watch);
    watch = NULL;
    ++cleaned;
}
int main(int argc, char **argv) {
    XrtLocationOwner *locations = NULL;
    if (xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count,
            &locations) != XRT_LOCATION_OK) abort();
    if (argc != 2 && argc != 3) abort();
    fatal_probe = argc == 3;
    reject = (unsigned)strtoul(argv[1], NULL, 10);
    if (reject != 1 && reject != 2) abort();
    {
        XrtValueRoot owner = {0};
        XrtExecutionFailure failure = {0};
        int64_t result = 7919;
        step = 0;
        if (xrt_run_embedded_owned(locations, &failure, execute, &result, &owner) != XRT_EXECUTION_COMPLETED ||
            !xrt_value_root_empty(&owner) || failure.kind || cleaned != 1 || fatal_probe) abort();
        xrt_execution_failure_drop(&failure);
    }
    xrt_locations_release(locations);
    return 0;
}
'''

ESCAPED = r'''
#include "GENERATED"
#include <string.h>
int main(void) {
    const unsigned char expected[] = {'A', 0, 0xc3, 0xa9, 'A', 0, 0xc3, 0xa9};
    for (unsigned iteration = 0; iteration < 2; ++iteration) {
        XrtManagedHeader *owner = xray_lir_entry();
        const XrtStringBacking *value = (const XrtStringBacking *)owner;
        if (!owner || atomic_load(&owner->references) != 1 || value->length != sizeof(expected) ||
            value->runes != 6 || memcmp(value->bytes, expected, sizeof(expected))) return 1;
        xrt_managed_drop(owner);
    }
    return 0;
}
'''

STATE_PROBE = r'''
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
#include <stdio.h>
#include <stdlib.h>
#include "GENERATED"
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
typedef struct StateRun { XrtModuleState *state; int64_t result; unsigned returned, after; } StateRun;
static volatile unsigned scalar_mode = SCALAR_MODE;
static void execute(void *context) {
    StateRun *call = context;
    XrtExecutionFrameBoundary before = xrt_execution_frame_boundary(xrt_value_root_active());
    call->result = INT64_C(7919);
    xrl_invoke(&call->result, call->state);
    CHECK(xrt_execution_frame_boundary(xrt_value_root_active()).frame == before.frame);
    ++call->returned;
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    if (scalar_mode) CHECK(xrt_native_values_prepared(xrt_value_root_active()));
    ++call->after;
}
int main(int argc, char **argv) {
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(xrt_standalone_source_map.locations,
        xrt_standalone_source_map.count, &locations) == XRT_LOCATION_OK);
    CHECK(argc == 3);
    unsigned mode = (unsigned)strtoul(argv[1], NULL, 10), point = (unsigned)strtoul(argv[2], NULL, 10);
    CHECK(mode <= 1 && point < (mode ? 40u : 17u));
    bool setup_limit = false;
    {
        XrtValueRoot owner = {0}; XrtExecutionFailure failure = {0}; StateRun call = {0};
        XrtModuleLayout *layout = NULL; XrtBillingOwner *billing = NULL;
        owner.byte_limit = mode ? 0 : UINT64_C(1) << point;
        XrtManagedStatus status = xrt_native_values_prepare(&owner, &billing);
        bool kept_billing = status == XRT_MANAGED_OK;
        if (kept_billing) CHECK(xrt_billing_owner_retain(billing));
        if (status == XRT_MANAGED_OK)
            status = xrt_module_layout_new(billing, &xrl_state_spec, (XrtManagedLease){0}, &layout);
        if (status == XRT_MANAGED_OK) status = xrt_module_state_new(layout, billing, &call.state);
        if (status == XRT_MANAGED_OK) {
            xrt_native_values_use_state(&owner, call.state, xrl_state_spec.values);
            if (mode) xrt_billing_owner_fail_after(billing, point);
            XrtExecutionStatus result = xrt_run_embedded_owned(locations, &failure, execute, &call, &owner);
            CHECK(call.returned == 1 && xrt_value_root_empty(&owner));
            CHECK(result == XRT_EXECUTION_COMPLETED && !failure.kind && call.after == 1);
        } else {
            CHECK(!mode && status == XRT_MANAGED_LIMIT);
            setup_limit = true;
        }
        xrt_module_state_drop(&call.state); xrt_module_layout_drop(&layout);
        xrt_value_root_drain(&owner); CHECK(xrt_value_root_empty(&owner));
        if (kept_billing) {
            CHECK(xrt_billing_owner_stats(billing).blocks == 1);
            xrt_billing_owner_drop(billing);
        }
    }
    if (setup_limit) fputs("setup-limit", stderr);
    xrt_locations_release(locations); return 0;
}
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--driver', required=True, type=Path)
    parser.add_argument('--faults', required=True, type=Path)
    parser.add_argument('--compiler', required=True, type=Path)
    parser.add_argument('--kind', required=True, choices=['msvc', 'gnu'])
    parser.add_argument('--include', required=True, type=Path)
    parser.add_argument('--library', required=True, nargs='+')
    parser.add_argument('--msvc-runtime', default='MultiThreadedDLL')
    parser.add_argument('--work', required=True, type=Path)
    parser.add_argument('--asan', action='store_true')
    parser.add_argument('--ubsan', action='store_true')
    parser.add_argument('--tsan', action='store_true')
    parser.add_argument('--ubsan-runtime', type=Path)
    parser.add_argument('--lld-no-tail-merge', action='store_true')
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    root = attempt_folder('managed-strings-', args.work).resolve()
    programs = Path(__file__).resolve().parent / 'programs'
    flags, gnu_flags, link_flags = [], [], []
    if args.kind == 'msvc':
        # Only MSVC targets carry a runtime library property; GNU providers
        # receive an empty generator value.
        crt = {'MultiThreadedDLL': '/MD', 'MultiThreadedDebugDLL': '/MDd',
               'MultiThreaded': '/MT', 'MultiThreadedDebug': '/MTd'}[args.msvc_runtime]
        flags = ['/nologo', '/std:c11', '/W4', '/WX', '/utf-8', crt]
        if args.compiler.stem.lower() != 'clang-cl':
            flags.append('/experimental:c11atomics')
        if args.asan:
            flags += ['/fsanitize=address', '/Zi']
            link_flags.append('/INCREMENTAL:NO')
        if args.ubsan:
            assert args.compiler.stem.lower() == 'clang-cl'
            flags += ['/clang:-fsanitize=undefined', '/clang:-fno-sanitize=function']
        if args.lld_no_tail_merge:
            link_flags.append('/OPT:NOLLDTAILMERGE')
        if args.ubsan_runtime:
            link_flags.append(str(args.ubsan_runtime))
    else:
        enabled = [name for name, on in [('address', args.asan), ('undefined', args.ubsan),
                                         ('thread', args.tsan)] if on]
        if enabled:
            gnu_flags += ['-fsanitize=' + ','.join(enabled), '-fno-omit-frame-pointer', '-g']
        if args.ubsan:
            gnu_flags.append('-fno-sanitize=function')

    def compile_run(name, text, private=False, observer=False):
        source = root / (name + '.c'); source.write_text(text, encoding='ascii')
        product = root / (name + ('.exe' if os.name == 'nt' else ''))
        if args.kind == 'msvc':
            command = [args.compiler, *flags, '/I' + str(args.include)]
            if private:
                command += ['/I' + str(args.include.parent / 'src'), '/D_CRT_SECURE_NO_WARNINGS', '/D_CRT_NONSTDC_NO_WARNINGS']
            command += [source, '/Fe' + str(product), '/Fo' + str(root / (name + '.obj')),
                        '/link', *archive_link_arguments(args.library, driver=args.kind), *link_flags]
        else:
            command = [args.compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic',
                       *gnu_flags, '-I' + str(args.include)]
            if private:
                command += ['-I' + str(args.include.parent / 'src')]
            command += [source, *archive_link_arguments(args.library, driver=args.kind), '-pthread', '-o', product]
        run(command, root)
        return product if observer else run([product], root)

    division = b'[Uncaught Panic] E0420: division by zero\n'

    def check_fault(diagnostic, status, name):
        prefix = f'XR_RUN_6002: value operation rejected (status {status}) at '.encode()
        assert diagnostic.startswith(prefix), (status, diagnostic, name)
        position = diagnostic[len(prefix):]
        assert position == b'unknown source\n' or re.fullmatch(
            rb'[^\r\n]*' + re.escape(name.encode()) + rb'\.xr:\d+:\d+-\d+:\d+\n', position), (name, position)

    expected = 'value!\né\0big\nsmall\n\né\0big\né\0é\0\n3\n0\n16384\n'.encode()
    for name, panic in [('managed-string-values', False), ('managed-string-panic', True)]:
        generated = root / (name + '-generated.c')
        run([args.driver.resolve(), programs / (name + '.xr'), generated], root)
        emitted = generated.read_text(encoding='ascii')
        # Literals come from the execution's literal table, made once per execution.
        assert 'xrt_native_literal_keep(' in emitted and 'XrtString *' not in emitted
        assert 'xrt_string_retain(' not in emitted and 'xrt_string_root_take(' not in emitted
        if not panic:
            # Verified edges and returns move owners in plain C: no runtime
            # transaction, publication hook or busy and pending reads.
            assert 'xrl_publish_' not in emitted and 'xrt_place_edge_transfer(' not in emitted
            assert 'locations->busy' not in emitted and 'pending.value' not in emitted
            assert all(word not in emitted for word in ('xrl_edge_', 'xrl_return_', 'xrl_move_', 'XrlLanding_'))
            assert len(re.findall(r'XrtManagedHeader \*xrl_returned = xrt_managed_home_take\(&xrl_owner\d+\);\s+'
                                  r'(?:if \(!xrl_returned\) abort\(\);\s+)?return xrl_returned;', emitted)) == 7
            # Every transfer on the four loop edges snapshots its source,
            # publishes the owner, then retires the displaced reference.
            assert len(re.findall(r'XrtManagedHeader \* (v\d+) = xrt_managed_home_take\(&xrl_owner\d+\);\s+'
                                  r'(?:int64_t v\d+ = v\d+;\s+)*XrtManagedHeader \*xrl_old0 = (xrl_owner\d+);\s+'
                                  r'\2 = \1;\s+(?:v\d+ = v\d+;\s+)*if \(xrl_old0\) xrt_managed_drop\(xrl_old0\);',
                                  emitted)) == 4
            normal = compile_run('normal', '#include ' + json.dumps(generated.as_posix()) +
                                 '\nint main(void) { return xray_lir_entry() != 0; }\n')
            assert (normal.stdout, normal.stderr) == (expected, b'')
        product = compile_run(name + '-probe', STRING_PROBE.replace('GENERATED', generated.name),
                              private=True, observer=True)
        failures = late_failures = successes = 0
        for limit in [1 << n for n in range(17)] + [0]:
            run_case = run([product, limit], root, success=False)
            diagnostic = run_case.stderr.replace(b'\r\n', b'\n')
            constructed = diagnostic.startswith(b'constructed\n')
            diagnostic = diagnostic.removeprefix(b'constructed\n')
            output = b'17\n' if panic else expected
            if diagnostic.startswith(b'XR_RUN_6002:'):
                assert limit and run_case.returncode == 1 and output.startswith(run_case.stdout)
                check_fault(diagnostic, 8, name)
                failures += 1
                late_failures += constructed
            else:
                assert run_case.stdout == output
                assert (run_case.returncode, diagnostic) == ((1, division) if panic else (0, b''))
                successes += 1
        assert failures and successes and (panic or late_failures)
    held = root / 'held-append.xr'
    held.write_text('fn build(count:i64)->i64{\nvar text="seed${count}"\nconst saved=text\nvar i=0\n'
                    'while(i<count){text+="!"\ni+=1}\nreturn len(text)+len(saved)\n}\nprint(build(200))\n',
                    encoding='ascii')
    generated = root / 'held-append-generated.c'
    run([args.driver.resolve(), held, generated], root)
    emitted = generated.read_text(encoding='ascii')
    assert 'xrt_managed_frame_enter' not in emitted and 'xrt_native_string_append_place(' not in emitted
    assert emitted.count('xrt_managed_home_store(xrl_left, xrt_native_string_append_owned(') == 1
    normal = compile_run('held-normal', '#include "' + generated.name +
                         '"\nint main(void) { return xray_lir_entry() != 0; }\n')
    assert (normal.stdout, normal.stderr) == (b'214\n', b'')
    product = compile_run('held-failure', HELD_FAILURE.replace('GENERATED', generated.name), private=True, observer=True)
    for step in (1, 2):
        retry = run([product, step], root)
        assert retry.stdout == b'214\n' and not retry.stderr
        failed = run([product, step, 'fatal'], root, success=False)
        assert failed.returncode == 1 and not failed.stdout
        check_fault(failed.stderr, 3, 'held-append')
    generated = root / 'escaped-generated.c'
    run([args.faults.resolve(), '--managed-string', generated], root)
    assert not compile_run('escaped', ESCAPED.replace('GENERATED', generated.name)).stdout
    state_cases = [
        ('managed-state-scalar', True, False, b'17\n42\n47\n'),
        ('managed-state-string', False, False, 'seed\né\0next\né\0next\né\0next!!!\nseed\n'.encode()),
        ('managed-state-panic', False, True, b''),
        ('managed-state-consumed', False, False, b'a!!!\n4\n2\n5\na!!!?\n'),
    ]
    for name, scalar, panic, expected_state in state_cases:
        generated = root / (name + '-generated.c')
        run([args.driver.resolve(), programs / (name + '.xr'), generated], root)
        emitted = generated.read_text(encoding='ascii')
        assert re.search(r'static const XrtValueImage xrl_value_image\s*=', emitted)
        assert re.search(r'static const XrtModuleLayoutSpec xrl_state_spec\s*=\s*\{\s*&xrl_value_image,', emitted)
        assert 'XrtModuleTypeSpec' not in emitted
        if name == 'managed-state-consumed':
            # Neither consumed parameter is adopted before frame and
            # String setup succeed. Both setup failures are terminal.
            receiver, = re.findall(
                r'^static int64_t xrl_f\d+(?:_s)?\([^\n]*XrtManagedHeader \* p0, XrtManagedHeader \* p1, '
                r'XrtModuleState \* p2\) \{\n(.*?)^}', emitted, re.MULTILINE | re.DOTALL)
            setup = receiver[:receiver.index('xrt_managed_home_take(&p0)')]
            assert re.search(r'xrt_managed_frame_enter_payload\([^\n]+\);\s+'
                             r'if \(status != XRT_MANAGED_OK\) xrt_fatal_managed\([^\n]+\);\s+'
                             r'xrt_native_string_binding_prepare\([^\n]+\);', setup)
            assert re.findall(r'xrt_managed_home_take\(&p(\d+)\);', receiver) == ['0', '1']
            assert 'xrl_pending' not in receiver and 'xrt_managed_drop(p' not in receiver
            assert 'xrt_managed_home_clear(&p' not in receiver and 'xrt_managed_frame_leave(' in receiver
            assert 'xrt_managed_drop(owner); xrt_managed_drop(p1);' not in emitted
        if scalar:
            assert 'xrt_native_managed_root(' not in emitted and 'xrt_managed_frame_enter' not in emitted
        else:
            assert 'xrt_module_external_owner(' in emitted and 'xrt_place_copy_replace(' in emitted
            assert 'xrt_string_retain(' not in emitted
        if not panic:
            normal = compile_run(name, '#include ' + json.dumps(generated.as_posix()) +
                                 '\nint main(void) { return xray_lir_entry() != 0; }\n')
            assert (normal.stdout, normal.stderr) == (expected_state, b'')
        observer = STATE_PROBE.replace('GENERATED', generated.name).replace('SCALAR_MODE', str(int(scalar)))
        product = compile_run(name + '-probe', observer, private=True, observer=True)
        limits = ooms = successes = panics = 0
        for mode in (0, 1):
            for point in range(40 if mode else 17):
                result = run([product, mode, point], root, success=False)
                output = b'4\n' if panic else expected_state
                if result.stderr == b'setup-limit':
                    assert not mode and not result.returncode and not result.stdout
                    limits += 1
                elif result.stderr.startswith(b'XR_RUN_6002:'):
                    assert result.returncode == 1 and output.startswith(result.stdout) and not (mode and scalar)
                    check_fault(result.stderr, 3 if mode else 8, name)
                    ooms += mode
                    limits += not mode
                else:
                    assert result.stdout == output, (name, mode, point, result)
                    assert (result.returncode, result.stderr) == ((1, division) if panic else (0, b''))
                    panics += panic
                    successes += not panic
        assert limits and (scalar or ooms) and (panics if panic else successes)
    generated = root / 'mixed-state-generated.c'
    run([args.faults.resolve(), '--managed-state', generated], root)
    assert not compile_run('mixed-state', '#include ' + json.dumps(generated.as_posix()) +
                           '\nint main(void) { return xray_lir_entry() != 3311; }\n').stdout
    for name, text, expected in [
        ('format', 'print("n=${42}")\n', b'n=42\n'),
        ('array', 'var xs=Array<i64>(2,0)\nprint(len(xs))\n', b'2\n'),
        ('cell', 'fn work(){var text="local"\nprint(len(text))}\nwork()\n', b'5\n'),
        ('frame-join', 'fn choose(n:i64)->i64{\nif(n>0){var value="left"\nvalue += "!"\nprint(value)}\n'
                       'var after="right"\nprint(after)\nreturn len(after)}\nprint(choose(0))\nprint(choose(1))\n',
                       b'right\n5\nleft!\nright\n5\n'),
        ('frame-join-ref', 'fn grow(value:ref string){value+="!"}\nfn choose(n:i64)->i64{\n'
                           'if(n>0){var value="left"\ngrow(ref value)\nprint(value)}\n'
                           'var after="right"\ngrow(ref after)\nprint(after)\nreturn len(after)}\n'
                           'print(choose(0))\nprint(choose(1))\n', b'right!\n6\nleft!\nright!\n6\n'),
    ]:
        source, generated = root / (name + '.xr'), root / (name + '-generated.c')
        source.write_text(text, encoding='utf-8')
        run([args.driver.resolve(), source, generated], root)
        if name == 'frame-join':
            emitted = generated.read_text(encoding='ascii')
            assert 'xrl_frame' not in emitted and 'xrt_native_string_append_place(' not in emitted
            assert emitted.count('XrtManagedHeader *xrl_owner') == 2
            assert emitted.index('if (p0 >') < emitted.index('xrt_managed_home_store(&xrl_owner0, xrl_kept)')
            assert emitted.count('xrt_native_string_append_owned(') == 1
        if name == 'frame-join-ref':
            # Only the positive arm has a frame at the join. The second
            # guard must survive even though the first arm was emitted first.
            emitted = generated.read_text(encoding='ascii')
            worker, = re.findall(r'^static int64_t xrl_f\d+\(int64_t p0\) \{\n(.*?)^}', emitted,
                                 re.MULTILINE | re.DOTALL)
            assert worker.count('if (!xrl_frame) {') == 2
            assert worker.index('if (p0 >') < worker.index('if (!xrl_frame) {')
        normal = compile_run(name, '#include ' + json.dumps(generated.as_posix()) +
                             '\nint main(void) { (void)xray_lir_entry(); return 0; }\n')
        assert (normal.stdout, normal.stderr) == (expected, b'')
    print('ordinary C String workers: real sources, borrowed calls, reused landing, selected edges, quota and panic exits, rollback and retired producers PASS', flush=True)


if __name__ == '__main__':
    raise SystemExit(run_attempt(main))
