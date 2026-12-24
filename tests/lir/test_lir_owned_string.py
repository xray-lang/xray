"""Compare complete Source String programs through owned LIR, RBC and native C."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
from threading import Lock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from test_lir_pipeline_eval import check_output_failure
from xraytest.toolchain import (add_native_sanitizers, archive_link_arguments, native_c11_options,
                                native_runtime_link_inputs, native_sanitizer_flags)


def msvc_release_entry_includes(args):
    if (os.name != 'nt' or args.kind != 'msvc' or args.asan or args.ubsan or args.no_main_reuse or
            args.compiler.name.lower() != 'cl.exe' or not args.compiler.is_absolute() or
            not args.include.is_absolute() or os.environ.get('CL') or os.environ.get('_CL_')):
        return None
    build = args.driver.resolve().parents[2]
    try:
        settings = (build / 'CMakeCache.txt').read_text(encoding='utf-8').splitlines()
    except (OSError, UnicodeError):
        return None
    profile = 'CMAKE_BUILD_TYPE:STRING=Release'
    sanitizer_off = {f'ENABLE_{name}:BOOL=OFF' for name in ('ASAN', 'UBSAN', 'TSAN', 'SANITIZERS')}
    if profile not in settings or not sanitizer_off.issubset(settings):
        return None
    includes = tuple(os.environ.get(name, '') for name in ('INCLUDE', 'EXTERNAL_INCLUDE'))
    if any(not Path(entry).is_absolute() for path in includes for entry in path.split(';') if entry):
        return None
    return includes


class EntryDriverObjects:
    """Own the two test drivers' reusable objects inside one suite invocation."""

    def __init__(self, directory, compiler, includes):
        self.directory = directory
        self.compiler = str(compiler)
        self.includes = includes
        self.objects = {}

    def compile(self, source, flags, run):
        data = source.read_bytes()
        source_hash = hashlib.sha256(data).hexdigest()
        recipe = {
            'compiler': self.compiler, 'flags': list(flags), 'cwd': str(self.directory),
            'implicitIncludes': self.includes, 'sourceSHA256': source_hash,
        }
        key = hashlib.sha256(json.dumps(recipe, sort_keys=True).encode('utf-8')).hexdigest()
        shared = self.objects.get(key)
        if shared:
            obj, receipt = shared
            if hashlib.sha256(obj.read_bytes()).hexdigest() != receipt['objectSHA256']:
                raise RuntimeError(f'Shared entry driver object changed: {obj}')
            return obj, receipt, True

        # Both entry drivers use system includes only. Their compile cwd and
        # basename are fixed, independent of each generated program directory.
        staged = self.directory / source_hash / 'main.c'
        staged.parent.mkdir(parents=True, exist_ok=True)
        staged.write_bytes(data)
        obj = self.directory / (key + '.obj')
        label = 'compile-main-' + key
        complete = False
        try:
            command = [self.compiler, *flags, '/c', staged, '/Fo:' + str(obj)]
            result = run(label, command, self.directory)
            if result.returncode != 0 or not obj.is_file() or obj.stat().st_size == 0:
                raise RuntimeError(f'Entry driver compilation failed: {self.directory / label}')
            receipt = {**recipe, 'source': str(staged), 'object': str(obj),
                       'compileJournal': str(self.directory / (label + '.command.json')),
                       'objectSHA256': hashlib.sha256(obj.read_bytes()).hexdigest()}
            self.objects[key] = (obj, receipt)
            complete = True
        finally:
            if not complete:
                obj.unlink(missing_ok=True)
        return obj, receipt, False


def check_entry_driver_objects():
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        scope = root / 'shared'
        drivers = EntryDriverObjects(scope, 'cl.exe', ())
        first, same, other = (root / name for name in ('first.c', 'same.c', 'other.c'))
        first.write_bytes(b'first entry')
        same.write_bytes(first.read_bytes())
        other.write_bytes(b'other entry')
        calls = 0
        failure = None

        def compile_entry(label, command, cwd):
            nonlocal calls
            calls += 1
            assert cwd == scope and cwd == Path(command[-2]).parents[1]
            if failure != 'missing':
                Path(command[-1].removeprefix('/Fo:')).write_bytes(b'test object')
            return subprocess.CompletedProcess(command, int(failure == 'partial'))

        obj, original, reused = drivers.compile(first, ['/O2'], compile_entry)
        assert not reused
        assert drivers.compile(same, ['/O2'], compile_entry) == (obj, original, True)
        debug, _, reused = drivers.compile(same, ['/Od'], compile_entry)
        assert debug != obj and not reused
        for failure in ('partial', 'missing'):
            try:
                drivers.compile(other, ['/O2'], compile_entry)
            except RuntimeError:
                pass
            else:
                raise AssertionError(f'Failed entry driver registered: {failure}')
            assert len(drivers.objects) == 2 and len(list(scope.glob('*.obj'))) == 2
        failure = None
        distinct, _, reused = drivers.compile(other, ['/O2'], compile_entry)
        assert distinct not in (obj, debug) and not reused and calls == 5
        obj.write_bytes(b'changed object')
        try:
            drivers.compile(first, ['/O2'], compile_entry)
        except RuntimeError:
            pass
        else:
            raise AssertionError('Changed entry driver object was reused')
        assert calls == 5
        print('PASS: MSVC entry driver source and flags isolate reuse, incomplete objects are rejected')


def frame_observer_source(generated, minimum_frames=0, expected_result=0, string_result=False, watch_f64=False):
    """Measure real physical retirement before the enclosing execution drains."""
    stateful = 'xrt_run_standalone_state(' in generated.read_text(encoding='ascii')
    text = r'''#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_values.h"
#include "xray_native_state.h"
#include <stdlib.h>
#include <string.h>
static unsigned entered, left, active_frames, peak_frames;
static void record_entry(void) {
    ++entered;
    if (++active_frames > peak_frames) peak_frames = active_frames;
}
static XrtManagedStatus observed_enter(XrtManagedRoot *root, size_t slots, XrtManagedFrame **output) {
    XrtManagedStatus status = xrt_managed_frame_enter(root, slots, output);
    if (status == XRT_MANAGED_OK) { record_entry(); }
    return status;
}
static XrtManagedStatus observed_payload(XrtManagedRoot *root, const XrtManagedFrameSpec *spec,
    XrtManagedFrame **output, void **payload) {
    XrtManagedStatus status = xrt_managed_frame_enter_payload(root, spec, output, payload);
    if (status == XRT_MANAGED_OK) {
        void *actual = NULL; size_t bytes = 0;
        if (!*output || xrt_managed_frame_payload(*output, &actual, &bytes) != XRT_MANAGED_OK ||
            actual != *payload) abort();
        record_entry();
    }
    return status;
}
static XrtManagedStatus observed_leave(XrtManagedRoot *root, XrtManagedFrame *frame) {
    XrtManagedStatus status = xrt_managed_frame_leave(root, frame);
    if (status == XRT_MANAGED_OK) { if (!active_frames) abort(); --active_frames; ++left; }
    return status;
}
static XrtManagedStatus observed_locations(XrtManagedRoot *root, const XrtManagedFrameSpec *spec,
    XrtManagedFrameLocations *output) {
    XrtManagedStatus status = xrt_managed_frame_enter_locations(root, spec, output);
    if (status == XRT_MANAGED_OK) {
        void *actual = NULL; size_t bytes = 0;
        if (!output->frame || xrt_managed_frame_payload(output->frame, &actual, &bytes) != XRT_MANAGED_OK ||
            actual != output->payload) abort();
        record_entry();
    }
    return status;
}
'''
    if watch_f64:
        # Interpolation and display() bill each f64 String they create;
        # print(-0.0) formats the scalar itself and creates none.
        text += r'''static unsigned f64_created;
static XrtManagedHeader *observed_f64(XrtExec *exec, uint64_t bits, uint32_t source) {
    XrtBillingOwner *billing = NULL;
    if (xrt_native_values_prepare(xrt_value_root_active(), &billing) != XRT_MANAGED_OK) abort();
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    XrtManagedHeader *header = xrt_native_string_f64_create(exec, bits, source);
    if (!header) abort();
    const XrtStringBacking *value = (const XrtStringBacking *)header;
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    if (bits == UINT64_C(0x8000000000000000) || !value->length ||
        after.bytes <= before.bytes || after.blocks <= before.blocks) abort();
    ++f64_created;
    return header;
}
#define xrt_native_string_f64_create(exec,bits,source) observed_f64((exec),(bits),(source))
'''
    text += ('#define xrt_managed_frame_enter(root,slots,out) observed_enter((root),(slots),(out))\n'
             '#define xrt_managed_frame_enter_payload(root,spec,out,payload) observed_payload((root),(spec),(out),(payload))\n'
             '#define xrt_managed_frame_enter_locations(root,spec,out) observed_locations((root),(spec),(out))\n'
             '#define xrt_managed_frame_leave(root,frame) observed_leave((root),(frame))\n'
             f'#include "{generated.name}"\n'
             '#undef xrt_managed_frame_enter\n#undef xrt_managed_frame_enter_payload\n'
             '#undef xrt_managed_frame_enter_locations\n'
             '#undef xrt_managed_frame_leave\n')
    if watch_f64:
        text += '#undef xrt_native_string_f64_create\n'
    text += r'''/* A guarded managed result slot must outlive the root: the runner reads it
 * after the root returns. */
typedef struct Observation { XrtValueRoot values; XrtModuleState *state; XrtManagedHeader *result; unsigned visits; } Observation;
static void observe(void *data) {
    Observation *o = data;
    const XrtBackingTypes *types = NULL;
    XrtBillingOwner *billing = NULL;
    if (xrt_value_root_active() != &o->values || active_frames || entered != left ||
        xrt_native_values_backings(&o->values, &types) != XRT_MANAGED_OK || !types ||
        xrt_native_values_prepare(&o->values, &billing) != XRT_MANAGED_OK) abort();
    (void)xrt_native_managed_root(0);
    XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    /* String literals stay in the execution's literal table until it drains. */
    XrtBillingStats literals = xrt_native_values_literal_stats(&o->values);
    unsigned before = left; (void)before;
    peak_frames = 0;
'''
    invoke = 'xrl_invoke(&result,o->state)' if stateful else 'xrl_invoke(&result)'
    if string_result:
        invoke = invoke.replace('&result', '&o->result')
        text += ('    if (o->result) abort();\n    ' + invoke + ';\n'
                 '    const XrtStringBacking *value = (const XrtStringBacking *)o->result;\n'
                 '    if (!value || value->length != 7 || memcmp(value->bytes,"cell\\0\\303\\251",7)) abort();\n'
                 '    XrtManagedHeader *owned = o->result; o->result = NULL; xrt_managed_drop(owned);\n')
    else:
        text += f'    int64_t result = 99; {invoke};\n    if (result != {expected_result}) abort();\n'
    if stateful:
        text += '    xrt_module_state_drop(&o->state);\n'
    text += ('    XrtBillingStats after = xrt_billing_owner_stats(billing);\n'
             '    XrtBillingStats kept = xrt_native_values_literal_stats(&o->values);\n'
             '    if (active_frames || entered != left || after.bytes - kept.bytes != baseline.bytes - literals.bytes ||\n'
             '        after.blocks - kept.blocks != baseline.blocks - literals.blocks) abort();\n')
    if minimum_frames:
        text += f'    if (left - before < {minimum_frames}u || peak_frames < {minimum_frames}u) abort();\n'
    if watch_f64:
        text += '    if (f64_created != 4 * (o->visits + 1)) abort();\n'
    text += r'''    ++o->visits;
}
int main(void) {
    Observation o = {0}; XrtLocationOwner *locations = NULL; XrtExecutionFailure failure = {0};
    (void)&observed_enter; (void)&observed_payload; (void)&observed_locations; (void)&observed_leave;
    if (xrt_locations_create(xrt_standalone_source_map.locations,xrt_standalone_source_map.count,&locations) != XRT_LOCATION_OK) return 1;
    for (unsigned run = 0; run < 2; ++run) {
'''
    if stateful:
        text += ('        XrtBillingOwner *billing = NULL; XrtModuleLayout *layout = NULL;\n'
                 '        if (xrt_billing_owner_new(NULL,SIZE_MAX,&billing) != XRT_MANAGED_OK) return 4;\n'
                 '        XrtBillingStats control = xrt_billing_owner_stats(billing);\n'
                 '        if (xrt_module_layout_new(billing,&xrl_state_spec,(XrtManagedLease){0},&layout) != XRT_MANAGED_OK) return 5;\n'
                 '        if (xrt_module_state_new(layout,billing,&o.state) != XRT_MANAGED_OK) return 6;\n'
                 '        xrt_module_layout_drop(&layout);\n')
    text += ('        if (xrt_run_embedded_owned(locations,&failure,observe,&o,&o.values) != XRT_EXECUTION_COMPLETED) return 2;\n'
             '        if (o.visits != run + 1 || !xrt_value_root_empty(&o.values) || o.state) return 3;\n')
    if stateful:
        text += ('        XrtBillingStats retired = xrt_billing_owner_stats(billing);\n'
                 '        if (retired.bytes != control.bytes || retired.blocks != control.blocks) return 7;\n'
                 '        xrt_billing_owner_drop(billing);\n')
    return text + '    }\n    xrt_locations_release(locations); return 0;\n}\n'


def _retire_native_products(work, current):
    """Retain the latest complete pass and reclaim only registered older products."""
    work, current = Path(work).resolve(), Path(current)
    if current.parent.resolve() != work:
        print('Native products retained: current pass is outside its work root', file=sys.stderr)
        return
    current = work / current.name
    current_order = None
    for previous in [current, *sorted(path for path in work.iterdir()
                                     if path != current and path.name.startswith('owned-string-'))]:
        try:
            manifest, result = previous / 'native-products.txt', previous / 'result.json'
            metadata = [path.lstat() for path in (previous, manifest, result)]
            if any(stat.S_ISLNK(info.st_mode) or
                   getattr(info, 'st_file_attributes', 0) & getattr(stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0)
                   for info in metadata):
                raise ValueError('reparse point in pass metadata')
            if not stat.S_ISDIR(metadata[0].st_mode) or not all(
                    stat.S_ISREG(info.st_mode) for info in metadata[1:]):
                raise ValueError('pass metadata is not regular files in a directory')
            receipt = json.loads(result.read_text(encoding='utf-8'))
            if not isinstance(receipt, dict) or receipt.get('state') != 'PASS' or not all(
                    isinstance(receipt.get(name), list) for name in ('cases', 'libraries', 'systemLibraries')):
                raise ValueError('no complete PASS receipt')
            names = manifest.read_text(encoding='utf-8').splitlines()
            if not names or len(names) != len(set(names)):
                raise ValueError('empty or duplicate product registration')
            products = []
            for name in names:
                relative = Path(name)
                if relative.is_absolute() or relative.drive or '..' in relative.parts or not name or (
                        relative.as_posix() != name):
                    raise ValueError('product registration is not a relative canonical path')
                if relative.suffix not in ('.exe', '.pdb', '.obj', '.o') and relative.name not in (
                        'native-Od', 'native-O1', 'native-O2', 'native-Ox', 'normal-frame-observer'):
                    raise ValueError('registration includes a non-binary product')
                product = previous
                for part in relative.parts:
                    product /= part
                    try:
                        info = product.lstat()
                    except FileNotFoundError:
                        continue
                    if stat.S_ISLNK(info.st_mode) or getattr(info, 'st_file_attributes', 0) & getattr(
                            stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0):
                        raise ValueError('reparse point in product path')
                if not product.resolve().is_relative_to(previous) or (
                        product.exists() and not product.is_file()):
                    raise ValueError('product is outside its pass directory or is not a file')
                products.append(product)
            order = (metadata[2].st_mtime_ns, previous.name)
            if previous == current:
                if not all(product.is_file() for product in products):
                    raise ValueError('current PASS products are incomplete')
                current_order = order
                continue
        except (OSError, ValueError, TypeError) as error:
            print(f'Native products retained in {previous}: {error}', file=sys.stderr)
            if previous == current:
                return
            continue
        if order >= current_order:
            continue
        for product in products:
            try:
                product.unlink()
            except FileNotFoundError:
                pass
            except OSError as error:
                print(f'Native product retained at {product}: {error}', file=sys.stderr)


def main():
    parser = argparse.ArgumentParser()
    for name in ('driver', 'source-driver', 'result-driver', 'compiler', 'include', 'source-root', 'work'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--library', type=Path, nargs='+', required=True)
    parser.add_argument('--kind', choices=('msvc', 'gnu'), required=True)
    parser.add_argument('--msvc-runtime', default='MultiThreaded')
    add_native_sanitizers(parser)
    parser.add_argument('--no-main-reuse', action='store_true')
    parser.add_argument('--jobs', type=int, choices=(1, 2), default=1)
    args = parser.parse_args()
    sanitizer_flags, sanitizer_libs = native_sanitizer_flags(args)
    args.runtime_archives, args.runtime_system_libraries = native_runtime_link_inputs(args.library)
    args.work.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='owned-string-', dir=args.work)).resolve()
    records = []
    products = set()
    shared_lock = Lock()
    entry_includes = msvc_release_entry_includes(args)
    shared_entries = None if entry_includes is None else EntryDriverObjects(
        root / 'entry-drivers', args.compiler, entry_includes)

    def run(label, command, directory=root, stdout=subprocess.PIPE):
        command = list(map(str, command))
        result = subprocess.run(command, cwd=directory, stdout=stdout, stderr=subprocess.PIPE, timeout=30)
        (directory / (label + '.command.json')).write_text(json.dumps(command, indent=2) + '\n', encoding="utf-8")
        (directory / (label + '.stdout')).write_bytes(result.stdout or b'')
        (directory / (label + '.stderr')).write_bytes(result.stderr)
        (directory / (label + '.exit')).write_text(str(result.returncode), encoding="utf-8")
        return result

    def compile_run(folder, generated, main, optimization, expected, reuse_main=False):
        executable = folder / ('native-' + optimization + ('.exe' if args.kind == 'msvc' else ''))
        if args.kind == 'msvc':
            crt = {'MultiThreaded': '/MT', 'MultiThreadedDebug': '/MTd',
                   'MultiThreadedDLL': '/MD', 'MultiThreadedDebugDLL': '/MDd'}[args.msvc_runtime]
            flags = ['/nologo', *native_c11_options(args.compiler, driver=args.kind), '/W4', '/WX', '/utf-8', crt,
                     '/' + optimization, '/I' + str(args.include)]
        else:
            flag = {'Od': '-O0', 'O1': '-O1', 'O2': '-O2', 'Ox': '-O3'}[optimization]
            flags = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic', flag,
                     '-I' + str(args.include)]
        flags += sanitizer_flags
        objects = []
        for source in (generated, main):
            if source == main and reuse_main and shared_entries is not None:
                # Different flags stage the same main.c filename.
                with shared_lock:
                    obj, receipt, reused = shared_entries.compile(main, flags, run)
                (folder / ('main-object-' + optimization + '.json')).write_text(
                    json.dumps({**receipt, 'reused': reused}, indent=2) + '\n', encoding='utf-8')
                objects.append(obj)
                continue
            obj = folder / (source.stem + '-' + optimization + ('.obj' if args.kind == 'msvc' else '.o'))
            command = [args.compiler, *flags, '/c', source, '/Fo:' + str(obj)] if args.kind == 'msvc' else [
                args.compiler, *flags, '-c', source, '-o', obj]
            compiled = run('compile-' + source.stem + '-' + optimization, command, folder)
            assert compiled.returncode == 0, folder
            objects.append(obj)
        command = [args.compiler, *flags, *objects, *archive_link_arguments(args.library, driver=args.kind)]
        command += ['/Fe:' + str(executable)] if args.kind == 'msvc' else [
            ('-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'),
            '-pthread', '-o', executable]
        if args.kind == 'msvc' and sanitizer_flags:
            command += ['/link', '/INCREMENTAL:NO', *sanitizer_libs]
        linked = run('link-' + optimization, command, folder)
        assert linked.returncode == 0, folder
        ran = run('native-' + optimization, [executable], folder)
        assert (ran.returncode, ran.stdout, ran.stderr) == (0, expected, b''), folder
        with shared_lock:
            products.update([*objects, executable])
            if args.kind == 'msvc' and executable.with_suffix('.pdb').is_file():
                products.add(executable.with_suffix('.pdb'))

    def frame_observer(folder, generated, expected, drops, string_result=False, expected_result=0):
        observer = folder / 'normal-frame-observer.c'
        observer.write_text(frame_observer_source(generated, drops, expected_result, string_result), encoding='ascii')
        obj = folder / ('normal-frame-observer.obj' if args.kind == 'msvc' else 'normal-frame-observer.o')
        exe = folder / ('normal-frame-observer.exe' if args.kind == 'msvc' else 'normal-frame-observer')
        if args.kind == 'msvc':
            crt = {'MultiThreaded':'/MT','MultiThreadedDebug':'/MTd',
                   'MultiThreadedDLL':'/MD','MultiThreadedDebugDLL':'/MDd'}[args.msvc_runtime]
            flags = ['/nologo',*native_c11_options(args.compiler, driver=args.kind),'/W4','/WX','/utf-8','/O2',crt,
                     '/D_CRT_SECURE_NO_WARNINGS','/D_CRT_NONSTDC_NO_WARNINGS',
                     '/I'+str(args.include),'/I'+str(args.source_root/'src')]
            flags += sanitizer_flags
            command = [args.compiler,*flags,'/c',observer,'/Fo:'+str(obj)]
            link = [args.compiler,'/nologo',crt,obj,*archive_link_arguments(args.library, driver=args.kind),'/Fe:'+str(exe)]
            if sanitizer_flags:
                link += [*sanitizer_flags, '/link', '/INCREMENTAL:NO', *sanitizer_libs]
        else:
            flags = ['-std=c11','-Wall','-Wextra','-Werror','-pedantic','-O2',
                     '-I'+str(args.include),'-I'+str(args.source_root/'src')]
            flags += sanitizer_flags
            command = [args.compiler,*flags,'-c',observer,'-o',obj]
            link = [args.compiler,*flags,obj,*archive_link_arguments(args.library, driver=args.kind),
                ('-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'),
                '-pthread','-o',exe]
        result = run('normal-frame-compile',command,folder);assert result.returncode==0,folder
        result = run('normal-frame-link',link,folder);assert result.returncode==0,folder
        result = run('normal-frame-run',[exe],folder)
        assert (result.returncode,result.stdout,result.stderr)==(0,expected*2,b''),folder
        products.update([obj, exe])
        if args.kind == 'msvc' and exe.with_suffix('.pdb').is_file():
            products.add(exe.with_suffix('.pdb'))
        records.append({'case':'normal-frame-observer','folder':str(folder),'minimumFrameRetirementsPerEntry':drops,
                        'preDrainBillingBaseline':True,'preDrainOwnerEmpty':True,'stringResultTransferred':string_result,'result':'PASS'})

    hello = args.source_root / 'demos/01-basics/hello.xr'
    oracle = (args.source_root / 'tests/smoke/expected/hello.txt').read_bytes().replace(b'\r\n', b'\n')
    assert hashlib.sha256(hello.read_bytes().replace(b'\r\n', b'\n')).hexdigest() == '9615546fa72feb2d46cd0d5131a15aee3e1c6407a954697fe999e4956bce44e4'
    assert hashlib.sha256(oracle).hexdigest() == 'dc78af31cd0213663f3af6b48b23a3a9e82ee11d593dcc4b10fac47a2cf0d3f3'
    length = root / 'length-existing.xr'
    length.write_text('fn answer()->i64{const s="a"+"b"\nreturn len(s)}\nprint(answer())\n', encoding='utf-8')
    unicode_length = root / 'length-unicode.xr'
    unicode_length.write_text('fn count(text:string)->i64{return len(text)}\n'
        'fn show(n:i64){const text="é\\0${n}"\nprint(len(text))\nprint(count(text))\nprint(text)}\n'
        'show(7)\nshow(-2)\nprint(len(""))\nprint(len("😀e\\u{301}"))\n', encoding='utf-8')
    long_source = args.source_root / 'tests/diff/cases/limits/string_parts_over_64.xr'
    original_parameter = args.source_root / 'tests/diff/cases/semantics/string_owning_parameter.xr'
    original_bytes = original_parameter.read_bytes()
    assert len(original_bytes.replace(b'\r\n', b'\n')) == 1403 and original_bytes.count(b'while (i < 50)') == 1
    original_oracle = b'literal!\nnamed!\nnamed\nbuilt!!\nbuilt!\nsecond/\nchain!!\nloop!\n'
    assert len(original_oracle) == 59
    cases = [('length-existing', length, b'2\n'),
             ('original-parameter', original_parameter, original_oracle),
             ('length-over-64', long_source, b'140\n'),
             ('length-spill-branches', args.source_root / 'tests/lir/programs/owned-string-spill-branches.xr', b'170\n0\n'),
             ('length-unicode', unicode_length, b'3\n3\n\xc3\xa9\0' b'7\n4\n4\n\xc3\xa9\0-2\n0\n3\n'),
             ('hello', hello, oracle),
             ('join', args.source_root / 'tests/lir/programs/owned-string-join.xr', b'Xray1\n'),
             ('storage', args.source_root / 'tests/lir/programs/owned-string-storage.xr', b'\xc3\xa9\0\nv12\n\n'),
             ('phi', args.source_root / 'tests/lir/programs/owned-string-phi.xr', b'\xc3\xa9\0' b'7\nright-2\n'),
             ('literal-edges', args.source_root / 'tests/lir/programs/owned-string-literal-edges.xr', b'small\nbig\nsmallbig\n'),
             ('literal-cache', args.source_root / 'tests/lir/programs/owned-string-literal-cache.xr', b'0\n6\n4\n'),
             ('append-owner-snapshot', args.source_root / 'tests/lir/programs/owned-string-cursor-boundaries.xr', b'0\n6\n4\n10\n6\n4\n802\n'),
             ('literal-chunks', args.source_root / 'tests/lir/programs/owned-string-literal-chunks.xr',
              b'seed\nseed\n0\n\0\xc3\xa9\xf0\x9f\x98\x80\0\xc3\xa9\xf0\x9f\x98\x80\n6\n'),
             ('loop-temporary', args.source_root / 'tests/lir/programs/owned-string-loop-temporary.xr', b'n=0\nn=1\nn=2\n'),
             ('loop-branches', args.source_root / 'tests/lir/programs/owned-string-loop-branches.xr', b'left0\nright1\nright2\n'),
             ('sequential', args.source_root / 'tests/lir/programs/owned-string-sequential.xr', b'L-1\nlow-1\nR3\nhigh3\n')]
    loop_programs = [
        ('managed-loop', 'fn repeat(n:i64)->string{var text="";var i=0;while(i<n){text="v${i}";i=i+1};return text}\nprint(repeat(2))\n',
         b'v1\n'),
        ('loop-alias', 'fn alias(n:i64){const text="seed${n}";var i=0;while(i<n){print(text);i=i+1}}\nalias(2)\n',
         b'seed2\nseed2\n'),
        ('loop-parameter', 'fn show(text:string){var i=0;while(i<2){print(text);i=i+1}}\nshow("kept")\n',
         b'kept\nkept\n')]
    for name, text, expected in loop_programs:
        source = root / (name + '.xr')
        source.write_text(text, encoding='utf-8')
        cases.append((name, source, expected))
    frame_programs = {
        'frame-branches': ('var left="é\\0"\nvar right=""\nvar i=0\n'
            'while(i<4){if(i<2){left=left+"!"}else{right=right+"/"}\ni=i+1}\n'
            'fn both()->string{return left+right}\n'
            'print(left)\nprint(right)\n', b'\xc3\xa9\0!!\n//\n', 0),
        'frame-returns': ('var text="seed"\nfn read(n:i64)->string{if(n<0){return text}\n'
            'if(n>0){text="changed"\nreturn text}\nreturn text}\n'
            'print(read(-1))\nprint(read(1))\nprint(read(0))\n', b'seed\nchanged\nchanged\n', 0),
        # Each recursive level keeps both a private owner (frame) and a
        # binding that must have a stable address across the call (bound).
        'frame-growth': ('var text="outer"\nfn frame(n:i64)->i64{var local="frame"\n'
            'const answer=recurse(n)\nreturn answer+len(local)}\n'
            'fn hold(value:ref string){value+="!"}\n'
            'fn bound(n:i64)->i64{var marker="ref"\nconst answer=frame(n)\nhold(ref marker)\n'
            'return answer+len(marker)-4}\n'
            'fn recurse(n:i64)->i64{if(n==0){return len(text)}\nreturn bound(n-1)}\n'
            'print(recurse(80))\nprint(text)\n', b'405\nouter\n', 80),
    }
    frame_drops = {'original-parameter':0, 'managed-loop':0, 'loop-alias':0, 'loop-parameter':0}
    for name,(text,expected,drops) in frame_programs.items():
        source=root/(name+'.xr');source.write_text(text,encoding='utf-8')
        cases.append((name,source,expected));frame_drops[name]=drops
    for name, source, expected in cases:
        before = source.read_bytes()
        for mode in ('raw', 'sccp', 'inline', 'sccp-inline-inline-sccp'):
            folder = root / (name + '-' + mode)
            folder.mkdir()
            generated = folder / 'generated.c'
            result = run('rbc', [args.driver, source, mode, generated, folder / 'rbc.json', '0', '2', 'normal'], folder)
            assert (result.returncode, result.stdout, result.stderr) == (0, expected * 2, b''), (name, mode, folder)
            if name in ('length-over-64','length-spill-branches'):
                actual=json.loads((folder/'rbc.json').read_text(encoding="utf-8"))
                # These inputs stress String homes beyond the register limit.
                # Their owners never occupy the independent scalar spill bank.
                assert actual['rbc_registers_max']<=255
                assert actual['rbc_reference_spills']==0
                assert actual['rbc_string_owned_homes']>255
                assert actual['rbc_string_owner_slots']<=actual['rbc_string_owned_homes']
                assert actual['rbc_frame_owner_slots']>=actual['rbc_string_owner_slots']
                assert actual['rbc_frame_payload_bytes']>0
                records.append({'case':name,'mode':mode,'result':'STRING_HOME_PRESSURE',
                    'registers':actual['rbc_registers_max'],'scalarSpills':actual['rbc_spills'],
                    'retiredReferenceSpills':actual['rbc_reference_spills'],
                    'stringOwnedHomes':actual['rbc_string_owned_homes'],
                    'stringOwnerSlots':actual['rbc_string_owner_slots'],
                    'frameOwnerSlots':actual['rbc_frame_owner_slots'],'framePayloadBytes':actual['rbc_frame_payload_bytes']})
            text = generated.read_text(encoding='utf-8')
            assert '({' not in text and 'XrtString *' not in text and 'xrt_string_drop(' not in text
            assert 'xrt_string_append_cursor' not in text
            if mode == 'raw' and name == 'length-over-64':
                # The initial owned literal dominates all materializations.
                body, = (one for one in re.findall(r'^static [^\n]* xrl_f\d+\([^\n]*\) \{\n(.*?)^}', text,
                                                   re.MULTILINE | re.DOTALL)
                         if 'xrt_native_string_concat_create(' in one)
                assert body.count('if (!xrl_frame) {') == 1
                assert body.count('xrt_native_string_binding_prepare(') == 1
                # A partial text, or a literal read in its place, ends with
                # the concat that reads it.
                assert len(re.findall(r'xrt_native_string_concat_create\(xrl_x, [^;]*xrl_payload \+ (\d+)\)\), [^;]*\);\s+\}\s+'
                                      r'xrt_managed_home_clear\([^;]*xrl_payload \+ \1\)\);', text)) == 138
            if mode == 'raw' and name == 'length-spill-branches':
                # The untaken arm needs no acquisition, even under pressure.
                assert 'xrl_require_payload' not in text
                assert text.index('if (p0 >') < text.index('xrt_native_literal_keep(')
                assert text.count('xrt_native_literal_keep(') == 101
                assert text.count('XrtManagedHeader *xrl_owner[269] = {0};') == 1
                # A partial text and a literal both end with the concat that
                # reads them. The template reads one named text again and
                # again, so its concats end only the partial text until the
                # last of them ends both.
                ended = [(set(concat[:2]), set(re.findall(r'xrl_owner\[(\d+)\]', concat[2]))) for concat in re.findall(
                    r'xrt_native_string_concat_create\(xrl_x, xrl_owner\[(\d+)\], xrl_owner\[(\d+)\], [^;]*\);\s+\}\s+'
                    r'((?:xrt_managed_home_clear\(&xrl_owner\[\d+\]\);\s+)*)', text)]
                assert len(ended) == 168
                assert sum(read == cleared for read, cleared in ended) == 100
                named = [(read, cleared) for read, cleared in ended if '0' in read]
                assert all(cleared == read - {'0'} for read, cleared in named[:-1]) and named[-1][0] == named[-1][1]
                for named in (199, 268):
                    assert re.search(r'\(const XrtStringBacking \*\)xrl_owner\[%d\];[^}]*\}\s+'
                                     r'xrt_managed_home_clear\(&xrl_owner\[%d\]\);' % (named, named), text)
            if name == 'frame-growth' and mode == 'raw':
                workers = re.findall(r'^static int64_t xrl_f\d+\(int64_t p0, XrtModuleState \* p1\) \{\n(.*?)^}', text,
                                     re.MULTILINE | re.DOTALL)
                private, = [body for body in workers if re.search(r'xrl_literal\d+, 5,', body)]
                assert not any(token in private for token in ('xrl_frame', 'xrl_payload', 'xrl_root'))
                store = private.index('xrt_managed_home_store(&xrl_owner0, xrl_kept);')
                call = re.search(r'= xrl_f\d+\(p0, p1\);', private)
                assert call and store < call.start() < private.index('(const XrtStringBacking *)xrl_owner0')
                assert private.count('xrt_managed_home_clear(&xrl_owner0);') == 1
                assert private.index('(const XrtStringBacking *)xrl_owner0') < private.index('xrt_managed_home_clear(&xrl_owner0);')
                assert 'xrl_pending' not in private
                bound, = [body for body in workers if 'xrt_native_literal_keep(' in body and
                          'XrtPlace v' in body and re.search(r'xrl_literal\d+, 3,', body)]
                assert bound.index('xrt_managed_frame_enter_payload(') < bound.index('xrt_native_literal_keep(')
                assert re.search(r'= \(XrtPlace\)\{\.frame=xrl_frame, \.slot=\d+,', bound)
            if name in ('length-spill-branches', 'length-unicode', 'literal-edges', 'loop-alias',
                        'loop-branches', 'loop-temporary', 'loop-parameter', 'managed-loop', 'phi', 'sequential',
                        'literal-cache', 'append-owner-snapshot', 'literal-chunks', 'original-parameter', 'hello', 'join'):
                if name == 'loop-parameter':
                    assert text.count('xrt_native_literal_keep(') == 1
                    assert re.search(r'xrl_f\d+\(xrl_owner0\);\s+xrt_managed_home_clear\(&xrl_owner0\);', text)
                else:
                    assert 'xrt_native_string_' in text
                assert 'XrtManagedHeader *xrl_owner' in text
                assert not any(token in text for token in ('xrt_managed_frame_enter', 'xrl_payload', 'xrl_frame'))
                for body in re.findall(r'^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}', text,
                                       re.MULTILINE | re.DOTALL):
                    if 'xrl_pending: ;' in body:
                        locals_ = re.findall(r'XrtManagedHeader \*(xrl_owner\d+) = NULL;', body)
                        pending = body.split('xrl_pending: ;')[1]
                        if name == 'length-spill-branches' and 'XrtManagedHeader *xrl_owner[' in body:
                            assert not locals_
                            assert 'XrtManagedHeader *xrl_owner[269] = {0};' in body
                            assert pending.count('for (size_t i = 0; i < 269; ++i) if (xrl_owner[i]) '
                                                 'xrt_managed_home_clear(&xrl_owner[i]);') == 1
                        else:
                            assert re.findall(r'if \((xrl_owner\d+)\) xrt_managed_home_clear\(&\1\);', pending) == locals_
            elif 'xrt_native_string_' in text:
                assert ('xrt_managed_frame_enter_payload(' in text or 'xrt_managed_frame_enter_locations(' in text) and 'XrtManagedHeader *' in text, name
            main = folder / 'main.c'
            if name in frame_drops:
                main.write_text('#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n'
                    'extern int64_t xray_lir_entry(void);\n'
                    'static void on_exit(void){fputs("EXIT_CALLBACK",stderr);}\n'
                    'int main(int argc,char **argv){(void)argv;\n'
                    ' if(argc>1 && atexit(on_exit)!=0)return 9;\n'
                    ' if(xray_lir_entry()!=0)return 1;\n'
                    ' if(xray_lir_entry()!=0)return 2;\n'
                    ' if(argc>1)fputs("AFTER_ENTRY",stderr);\nreturn 0;}\n',encoding='ascii')
            else:
                main.write_text('#include <stdint.h>\nextern int64_t xray_lir_entry(void);\n'
                                'int main(void){if(xray_lir_entry()!=0)return 1;return xray_lir_entry()!=0;}\n', encoding='ascii')
            # Preserve case order and finish all workers before running observers.
            # Each optimization writes distinct objects, executables and journals.
            def check_variant(optimization):
                compile_run(folder, generated, main, optimization, expected * 2, reuse_main=True)

            variants = ('Od', 'O1', 'O2', 'Ox') if mode == 'raw' else ('O2',)
            if len(variants) > 1 and args.jobs > 1:
                with ThreadPoolExecutor(max_workers=args.jobs) as pool:
                    list(pool.map(check_variant, variants))
            else:
                for optimization in variants:
                    check_variant(optimization)
            if name == 'literal-cache' and mode == 'raw':
                # The initializer owns one more reference to the execution's
                # literal; the append suffix only borrows it, through a local
                # filled the first time a call reaches the runtime append.
                assert text.count('xrt_native_literal_keep(') == 1 and text.count('xrt_native_literal_borrow(') == 1
                assert 'xrt_place_copy_replace(' not in text
                observation = folder / 'literal-cache-observation'
                observation.mkdir()
                observer = folder / 'literal-cache-observer.c'
                observer.write_text('#include "xray_native_values.h"\n#include <string.h>\n#include <stdlib.h>\n'
                    'unsigned observed_literals,observed_empty,observed_suffix,observed_appends;\n'
                    'static XrtManagedHeader *suffix_literal;\n'
                    'static XrtManagedHeader *observe_keep(const XrtLiteralSet *set,uint32_t ordinal,\n'
                    '    const char *bytes,size_t length,uint32_t source){\n'
                    ' ++observed_literals;\n if(length)abort();\n ++observed_empty;\n'
                    ' return xrt_native_literal_keep(set,ordinal,bytes,length,source);}\n'
                    'static XrtManagedHeader *observe_borrow(const XrtLiteralSet *set,uint32_t ordinal,\n'
                    '    const char *bytes,size_t length,uint32_t source){\n'
                    ' ++observed_literals;\n if(length!=3 || memcmp(bytes,"\\303\\251\\0",3))abort();\n ++observed_suffix;\n'
                    ' XrtManagedHeader *literal=xrt_native_literal_borrow(set,ordinal,bytes,length,source);\n'
                    ' suffix_literal=literal;\n return literal;}\n'
                    # A held append copies the literal inline; only an append that
                    # must copy or grow reaches the runtime, borrowing the literal.
                    'static XrtManagedHeader *observe_append(XrtExec *exec,XrtManagedHeader **owner,\n'
                    '    const XrtStringBacking *suffix,uint32_t source){\n'
                    ' if(!suffix_literal || suffix!=(const XrtStringBacking *)suffix_literal)abort();\n'
                    ' ++observed_appends;return xrt_native_string_append_owned(exec,owner,suffix,source);}\n'
                    '#define xrt_native_literal_keep(set,ordinal,bytes,length,source) \\\n'
                    '    observe_keep((set),(ordinal),(bytes),(length),(source))\n'
                    '#define xrt_native_literal_borrow(set,ordinal,bytes,length,source) \\\n'
                    '    observe_borrow((set),(ordinal),(bytes),(length),(source))\n'
                    '#define xrt_native_string_append_owned observe_append\n'
                    f'#include "{generated.name}"\n'
                    '#undef xrt_native_string_append_owned\n#undef xrt_native_literal_keep\n'
                    '#undef xrt_native_literal_borrow\n', encoding='ascii')
                observed_main = folder / 'literal-cache-main.c'
                observed_main.write_text('#include <stdint.h>\nextern int64_t xray_lir_entry(void);\n'
                    'extern unsigned observed_literals,observed_empty,observed_suffix,observed_appends;\nint main(void){\n'
                    ' if(xray_lir_entry()!=0 || observed_literals!=5u || observed_empty!=3u || observed_suffix!=2u || observed_appends<2u)return 1;\n'
                    ' observed_appends=0;\n'
                    ' if(xray_lir_entry()!=0 || observed_literals!=10u || observed_empty!=6u || observed_suffix!=4u || observed_appends<2u)return 2;\nreturn 0;}\n', encoding='ascii')
                for optimization in ('Od', 'O2'):
                    compile_run(observation, observer, observed_main, optimization, expected * 2)
                records.append({'case': name, 'result': 'FIRST_USE_PER_CALL',
                                'entryRuns': 2, 'literalFactoryCalls': 10, 'emptyFactories': 6, 'suffixFactories': 4,
                                'zeroIterationBodyCalls': 0, 'borrowedSuffixMatchesLiteral': True})
            if name in frame_drops:
                frame_observer(folder,generated,expected,frame_drops[name])
                sink=folder/'standalone-read-only-output';sink.write_bytes(b'')
                with sink.open('rb') as stream:
                    executable=folder/('native-O2.exe' if args.kind=='msvc' else 'native-O2')
                    failed=run('standalone-frame-output-failure',[executable,'failure-marker'],folder,stdout=stream)
                assert failed.returncode==74 and failed.stdout is None and sink.read_bytes()==b'',folder
                assert b'xray: output write failed at ' in failed.stderr,folder
                assert b'AFTER_ENTRY' not in failed.stderr and b'EXIT_CALLBACK' not in failed.stderr,folder
                records.append({'case':name,'mode':mode,'result':'STANDALONE_OUTPUT_74',
                                'ownedValuesLiveAtFirstOutput':name!='original-parameter'})
            records.append({'case': name, 'mode': mode, 'sourceSHA256': hashlib.sha256(before).hexdigest(),
                            'oracleHex': expected.hex(), 'result': 'PASS'})
            if name.startswith('length-') or name in frame_drops:
                for order in ('program-first', 'outcome-first'):
                    failure = folder / (order + '.json')
                    sink = folder / (order + '-read-only-output')
                    sink.write_bytes(b'')
                    with sink.open('rb') as stream:
                        result = run('length-output-failure-' + order, [args.driver, source, mode,
                            folder / (order + '.c'), failure, '0', '1', order], folder, stdout=stream)
                    assert sink.read_bytes() == b''
                    check_output_failure(result, json.loads(failure.read_text(encoding="utf-8")), source)
                    records.append({'case': name, 'mode': mode, 'order': order,
                                    'result': 'OUTPUT_FAILURE_EXIT_74'})
        assert source.read_bytes() == before
    folder = root / 'owned-result'
    folder.mkdir()
    generated = folder / 'generated.c'
    result = run('source-rbc-result',[args.result_driver,generated],folder)
    assert (result.returncode,result.stdout,result.stderr)==(0,b'',b''),folder
    main = folder / 'main.c'
    main.write_text('#include "xray_native_values.h"\n#include "xray_native_runtime.h"\n#include <stdlib.h>\n#include <string.h>\n'
        'extern XrtManagedHeader *xray_lir_entry(void);\n'
        'static void consume(void *context){\n'
        ' XrtManagedHeader *s=xray_lir_entry(),*retained=s;(void)context;\n'
        ' if(!retained || !xrt_managed_retain(retained))abort();\n'
        ' XrtManagedHeader *old=s;s=NULL;xrt_managed_drop(old);\n'
        ' const XrtStringBacking *value=(const XrtStringBacking *)retained;\n'
        ' if(value->length!=5 || memcmp(value->bytes,"\\303\\251\\000" "73",5))abort();\n'
        ' old=retained;retained=NULL;xrt_managed_drop(old);}\n'
        'int main(void){const XrtSourceMap map={NULL,0,NULL,0};\n'
        ' xrt_run_standalone(&map,consume,NULL,0, NULL);xrt_run_standalone(&map,consume,NULL,0, NULL);return 0;}\n',encoding='ascii')
    for optimization in ('Od','O1','O2','Ox'):
        compile_run(folder,generated,main,optimization,b'')
    folder = root / 'frame-cell-result'
    folder.mkdir();generated = folder / 'generated.c'
    result = run('frame-cell-result-rbc',[args.result_driver,'--frame-cell-result',generated],folder)
    assert (result.returncode,result.stdout,result.stderr)==(0,b'',b''),folder
    main = folder / 'main.c'
    main.write_text('#include "xray_native_values.h"\n#include <stdlib.h>\n#include <string.h>\n'
        'extern XrtManagedHeader *xray_lir_entry(void);\n'
        'int main(void){for(unsigned run=0;run<2;++run){XrtManagedHeader *owner=xray_lir_entry();\n'
        ' const XrtStringBacking *value=(const XrtStringBacking *)owner;\n'
        ' if(!value || value->length!=7 || memcmp(value->bytes,"cell\\0\\303\\251",7))abort();\n'
        ' XrtManagedHeader *old=owner;owner=NULL;xrt_managed_drop(old);}\nreturn 0;}\n',encoding='ascii')
    for optimization in ('Od','O1','O2','Ox'):
        compile_run(folder,generated,main,optimization,b'')
    frame_observer(folder,generated,b'',1,string_result=True)
    folder = root / 'frame-cell-alias'
    folder.mkdir();generated=folder/'generated.c'
    result=run('frame-cell-alias-rbc',[args.result_driver,'--frame-cell-alias',generated],folder)
    assert (result.returncode,result.stdout,result.stderr)==(0,b'',b''),folder
    main=folder/'main.c'
    main.write_text('#include <stdint.h>\nextern int64_t xray_lir_entry(void);\n'
        'int main(void){if(xray_lir_entry()!=5)return 1;return xray_lir_entry()!=5;}\n',encoding='ascii')
    for optimization in ('Od','O1','O2','Ox'):
        compile_run(folder,generated,main,optimization,b'')
    frame_observer(folder,generated,b'',1,expected_result=5)
    records.append({'case':'frame-cell-alias','producer':'explicit LIR, not Source ref admission','result':'PASS'})
    folder = root / 'constant-branch'
    folder.mkdir()
    result = run('constant-branch-rbc', [args.result_driver, '--constant-branch', folder], folder)
    assert (result.returncode, result.stdout, result.stderr) == (0, b'', b''), folder
    main = folder / 'main.c'
    main.write_text('#include "xray_native_values.h"\n#include "xray_native_runtime.h"\n#include <stdlib.h>\n#include <string.h>\n'
        'extern XrtManagedHeader *xray_lir_entry(void);\n'
        'static void consume(void *context){XrtManagedHeader *s=xray_lir_entry();\n'
        ' const XrtStringBacking *value=(const XrtStringBacking *)s;(void)context;\n'
        ' if(!value || value->length!=4||memcmp(value->bytes,"kept",4))abort();\n'
        ' XrtManagedHeader *old=s;s=NULL;xrt_managed_drop(old);}\n'
        'int main(void){const XrtSourceMap map={NULL,0,NULL,0};xrt_run_standalone(&map,consume,NULL,0, NULL);\n'
        ' xrt_run_standalone(&map,consume,NULL,0, NULL);return 0;}\n', encoding='ascii')
    for variant in ('raw', 'sccp'):
        child = folder / variant
        child.mkdir()
        for optimization in ('Od', 'O2'):
            compile_run(child, folder / (variant + '.c'), main, optimization, b'')
    folder = root / 'literal-only-loop'
    folder.mkdir()
    source = folder / 'literal-only-loop.xr'
    source.write_text('fn count(n:i64){var i=0;while(i<n){print("tick");i=i+1}}\ncount(2)\n', encoding='utf-8')
    generated = folder / 'generated.c'
    result = run('literal-loop-rbc', [args.driver, source, 'raw', generated, folder / 'rbc.json', 0, 1, 'normal'], folder)
    assert (result.returncode, result.stdout, result.stderr) == (0, b'tick\ntick\n', b''), folder
    main = folder / 'main.c'
    main.write_text('#include <stdint.h>\nextern int64_t xray_lir_entry(void);\nint main(void){return xray_lir_entry()!=0;}\n', encoding='ascii')
    compile_run(folder, generated, main, 'O2', b'tick\ntick\n')
    source = root / 'unpublished-global-reader.xr'
    source.write_text('var n=1\nfn read()->i64{return n}\nvar observed=read()\nprint(observed)\n', encoding='ascii')
    generated = root / 'unpublished.c'
    result = run('unpublished-global-reader', [args.source_driver, source, generated])
    assert (result.returncode, result.stdout, result.stderr) == (0, b'', b''), root
    main = root / 'published-main.c'
    main.write_text('#include <stdint.h>\nextern int64_t xray_lir_entry(void);\n'
        'int main(void){return xray_lir_entry()!=0;}\n', encoding='ascii')
    for optimization in ('Od', 'O2'):
        compile_run(root, generated, main, optimization, b'1\n')
    with (root / 'native-products.txt').open('w', encoding='utf-8') as stream:
        stream.write(''.join(path.relative_to(root).as_posix() + '\n' for path in sorted(products)))
        stream.flush()
        os.fsync(stream.fileno())
    with (root / 'result.json').open('w', encoding='utf-8') as stream:
        stream.write(json.dumps({'state': 'PASS', 'cases': records,
            'libraries': [{'path': str(p), 'sha256': hashlib.sha256(p.read_bytes()).hexdigest()} for p in args.runtime_archives],
            'systemLibraries': args.runtime_system_libraries}, indent=2) + '\n')
        stream.flush()
        os.fsync(stream.fileno())
    _retire_native_products(args.work, root)
    print('PASS: owned String complete Source/RBC/C/native', root)


if __name__ == '__main__':
    if sys.argv[1:] == ['--check-entry-driver-objects']:
        check_entry_driver_objects()
    else:
        main()
