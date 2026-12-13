"""Execute the ordinary C emitter's real owned String workers and recovery."""
from pathlib import Path
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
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


RECOVERY = r'''
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_values.h"
#include <stdlib.h>
#include <stdio.h>
static size_t constructions;
static XrtManagedHeader *watched_create(const char *bytes, size_t length, uint32_t source) {
    XrtManagedHeader *made = xrt_native_string_create(bytes, length, source); ++constructions;
    return made;
}
static XrtManagedHeader *watched_concat(XrtExec *exec, const XrtManagedHeader *left,
    const XrtManagedHeader *right, uint32_t source) {
    XrtManagedHeader *made = xrt_native_string_concat_create(exec, left, right, source); ++constructions;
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
    /* Every callee has explicitly retired its own Frame, even on failure.
     * No host unwind or execution drain should be needed to reach here. */
    CHECK(xrt_execution_frame_boundary(xrt_value_root_active()).frame == before.frame);
    ++run->returned;
    if (xrt_exec_current()->status != XRT_STATUS_OK) {
        CHECK(run->result == INT64_C(7919));
        return;
    }
    ++run->after;
}
int main(void) {
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(xrt_standalone_source_map.locations,
        xrt_standalone_source_map.count, &locations) == XRT_LOCATION_OK);
    XrtValueRoot owner = {0}; XrtExecutionFailure failure = {0}; Run call = {0};
    unsigned failures = 0, late_failures = 0, successes = 0;
    (void)&watched_create; (void)&watched_concat;
    for (uint64_t limit = 1; limit <= UINT64_C(65536); limit *= 2) {
        owner.byte_limit = limit; call.returned = call.after = 0; constructions = 0;
        XrtExecutionStatus status = xrt_run_embedded_owned(locations, &failure, execute, &call, &owner);
        CHECK(call.returned == 1 && xrt_value_root_empty(&owner) && owner.byte_limit == limit);
        if (status == XRT_EXECUTION_FAILURE) {
            CHECK(!call.after);
            if (failure.kind == XRT_FAILURE_VALUE) {
                CHECK(failure.detail.value.status == XR_XIR_VALUE_MEMORY_LIMIT);
                ++failures; late_failures += constructions != 0;
            } else CHECK(PANIC && failure.kind == XRT_FAILURE_TYPED_PANIC && failure.detail.panic.code == 420);
        } else CHECK(!PANIC && status == XRT_EXECUTION_COMPLETED && call.after == 1 && ++successes);
    }
    CHECK(failures && (PANIC || (late_failures && successes)));
    owner.byte_limit = 0; call.returned = call.after = 0;
    CHECK(xrt_run_embedded_owned(locations, &failure, execute, &call, &owner) ==
        (PANIC ? XRT_EXECUTION_FAILURE : XRT_EXECUTION_COMPLETED));
    CHECK(call.returned == 1 && xrt_value_root_empty(&owner) && call.after == (PANIC ? 0u : 1u));
    if (PANIC) CHECK(failure.kind == XRT_FAILURE_TYPED_PANIC && failure.detail.panic.code == 420);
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
static unsigned step, reject, cleaned;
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
    xrt_billing_owner_fail_after(billing, 0);
    XrtManagedHeader *made = xrt_native_string_append_owned(exec, owner, suffix, source);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    if (made || exec->status != XRT_STATUS_FATAL || *owner != watch || atomic_load(&watch->references) != refs ||
        before->length != length || before->runes != length || before->bytes[length] ||
        memcmp(before->bytes, "seed200", 7) || !xrt_managed_retain(watch)) abort();
    for (size_t i = 7; i < length; ++i) if (before->bytes[i] != '!') abort();
    return NULL;
}
#define xrt_native_string_append_owned observe_append
#include "GENERATED"
#undef xrt_native_string_append_owned
static void execute(void *context) {
    int64_t *result = (int64_t *)context;
    xrl_invoke(result);
    /* Both the held owner and its saved snapshot have retired before
     * the execution drain. Only our witness remains. */
    if (*result != 7919 || !watch || step != reject || atomic_load(&watch->references) != 1) abort();
    xrt_managed_drop(watch);
    watch = NULL;
    ++cleaned;
}
int main(void) {
    XrtLocationOwner *locations = NULL;
    if (xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count,
            &locations) != XRT_LOCATION_OK) abort();
    for (reject = 1; reject <= 2; ++reject) {
        XrtValueRoot owner = {0};
        XrtExecutionFailure failure = {0};
        int64_t result = 7919;
        step = 0;
        if (xrt_run_embedded_owned(locations, &failure, execute, &result, &owner) != XRT_EXECUTION_FAILURE ||
            !xrt_value_root_empty(&owner) || failure.kind != XRT_FAILURE_VALUE ||
            failure.detail.value.status != XR_XIR_VALUE_OOM || cleaned != reject) abort();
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

STATE_RECOVERY = r'''
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
#include <stdio.h>
#include <stdlib.h>
#include "GENERATED"
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
typedef struct StateRun { XrtModuleState *state; int64_t result; unsigned returned, after; } StateRun;
static volatile unsigned scalar_mode = SCALAR_MODE, panic_mode = PANIC_MODE;
static void execute(void *context) {
    StateRun *call = context;
    XrtExecutionFrameBoundary before = xrt_execution_frame_boundary(xrt_value_root_active());
    call->result = INT64_C(7919);
    xrl_invoke(&call->result, call->state);
    CHECK(xrt_execution_frame_boundary(xrt_value_root_active()).frame == before.frame);
    ++call->returned;
    if (xrt_exec_current()->status != XRT_STATUS_OK) {
        CHECK(call->result == INT64_C(7919));
        return;
    }
    if (scalar_mode) CHECK(xrt_native_values_prepared(xrt_value_root_active()));
    ++call->after;
}
int main(void) {
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(xrt_standalone_source_map.locations,
        xrt_standalone_source_map.count, &locations) == XRT_LOCATION_OK);
    unsigned limits = 0, ooms = 0, successes = 0, panics = 0;
    for (unsigned mode = 0; mode < 2; ++mode) for (unsigned point = 0; point < (mode ? 40u : 17u); ++point) {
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
            if (result == XRT_EXECUTION_FAILURE) {
                CHECK(!call.after);
                if (failure.kind == XRT_FAILURE_VALUE) {
                    CHECK(failure.detail.value.status == (mode ? XR_XIR_VALUE_OOM : XR_XIR_VALUE_MEMORY_LIMIT));
                    if (mode) ++ooms; else ++limits;
                } else {
                    CHECK(panic_mode && failure.kind == XRT_FAILURE_TYPED_PANIC && failure.detail.panic.code == 420);
                    ++panics;
                }
            } else CHECK(!panic_mode && result == XRT_EXECUTION_COMPLETED && call.after == 1 && ++successes);
            if (scalar_mode && mode) CHECK(result == XRT_EXECUTION_COMPLETED && call.after == 1);
        } else {
            CHECK(!mode && status == XRT_MANAGED_LIMIT); ++limits;
        }
        xrt_module_state_drop(&call.state); xrt_module_layout_drop(&layout);
        xrt_value_root_drain(&owner); CHECK(xrt_value_root_empty(&owner));
        if (kept_billing) {
            CHECK(xrt_billing_owner_stats(billing).blocks == 1);
            xrt_billing_owner_drop(billing);
        }
    }
    CHECK(limits && (scalar_mode || ooms) && (panic_mode ? panics : successes));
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
    root = Path(tempfile.mkdtemp(prefix='managed-strings-', dir=args.work)).resolve()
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

    def compile_run(name, text, private=False):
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
        return run([product], root)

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
            # Every transfer on the six loop edges snapshots its source,
            # publishes the owner, then retires the displaced reference.
            assert len(re.findall(r'XrtManagedHeader \* (v\d+) = xrt_managed_home_take\(&xrl_owner\d+\);\s+'
                                  r'(?:int64_t v\d+ = v\d+;\s+)*XrtManagedHeader \*xrl_old0 = (xrl_owner\d+);\s+'
                                  r'\2 = \1;\s+(?:v\d+ = v\d+;\s+)*if \(xrl_old0\) xrt_managed_drop\(xrl_old0\);',
                                  emitted)) == 6
            normal = compile_run('normal', '#include ' + json.dumps(generated.as_posix()) +
                                 '\nint main(void) { return xray_lir_entry() != 0; }\n')
            assert (normal.stdout, normal.stderr) == (expected, b'')
        recovery = re.sub(r'\bPANIC\b', 'is_panic', RECOVERY.replace('GENERATED', generated.name))
        recovery = recovery.replace('int main(void) {',
            'int main(void) {\n    volatile unsigned is_panic = ' + str(int(panic)) + ';')
        recovered = compile_run(name + '-recovery', recovery, private=True)
        assert not recovered.stderr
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
    failed = compile_run('held-failure', HELD_FAILURE.replace('GENERATED', generated.name), private=True)
    assert not failed.stdout and not failed.stderr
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
            # Both consumed formals remain live until the receiver takes
            # them. Either failed setup must jump past both adoptions.
            receiver, = re.findall(
                r'^static int64_t xrl_f\d+(?:_s)?\([^\n]*XrtManagedHeader \* p0, XrtManagedHeader \* p1, '
                r'XrtModuleState \* p2\) \{\n(.*?)^}', emitted, re.MULTILINE | re.DOTALL)
            prefix, pending = receiver.split('xrl_pending: ;')
            setup = prefix[:prefix.index('xrt_managed_home_take(&p0)')]
            assert re.search(r'if \(!xrl_root \|\| status != XRT_MANAGED_OK\) \{\s+goto xrl_pending;\s+}', setup)
            assert re.search(r'if \(xrt_native_string_binding_prepare\([^\n]+\) \{\s+goto xrl_pending;\s+}', setup)
            assert re.findall(r'xrt_managed_home_take\(&p(\d+)\);', prefix) == ['0', '1']
            assert 'xrt_managed_drop(p' not in prefix and 'xrt_managed_home_clear(&p' not in prefix
            assert re.search(r'^\s+if \(p0\) xrt_managed_home_clear\(&p0\);\s+'
                             r'if \(p1\) xrt_managed_home_clear\(&p1\);\s+'
                             r'if \(xrl_frame && xrt_managed_frame_leave\(xrl_root, xrl_frame\)', pending)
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
        observer = STATE_RECOVERY.replace('GENERATED', generated.name).replace(
            'SCALAR_MODE', str(int(scalar))).replace('PANIC_MODE', str(int(panic)))
        assert not compile_run(name + '-recovery', observer, private=True).stderr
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
    print('ordinary C String workers: real sources, borrowed calls, reused landing, selected edges, quota/panic drain and retired producers PASS', flush=True)


if __name__ == '__main__':
    main()
