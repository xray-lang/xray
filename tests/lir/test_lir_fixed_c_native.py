"""Exercise fixed byte and record values with the production execution boundary."""
from pathlib import Path
import hashlib
import json
import os
import platform
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from test_lir_divrem import adapter as fatal_client
from xraytest.toolchain import archive_link_arguments, native_c11_options, native_sanitizer_options


def fixed_value_type(text, count, aggregate):
    """Check the natural byte shape and its real public entry contract."""
    assert '({' not in text and 'XrtArray' not in text
    definitions = re.findall(
        r'typedef\s+struct\s+([A-Za-z_]\w*)\s*\{\s*uint8_t\s+bytes\[(\d+)\];\s*\}\s+\1\s*;', text)
    assert len(definitions) == 1 and int(definitions[0][1]) == count, definitions
    value_type = definitions[0][0]
    entry = re.search(r'^([A-Za-z_]\w*)\s+xray_lir_entry\(void\)\s*\{', text, re.M)
    assert entry and entry.group(1) == (value_type if aggregate else 'int64_t'), entry
    return value_type


def fixed_c_cases(args, root):
    root = Path(root) / 'fixed-values'
    root.mkdir()
    cases = {'fixed-1': 12, 'fixed-11': 32, 'fixed-16': 42, 'fixed-17': 44,
             'fixed-256': 10, 'fixed-state': 12, 'fixed-return': 'aggregate',
             'fixed-state-return': 'aggregate', 'fixed-negative': 'bounds',
             'fixed-bounds': 'bounds', 'fixed-unpublished': 'unpublished',
             'fixed-window-state': 5, 'fixed-window-unpublished': 'unpublished',
             'fixed-window-record': 2 + 13, 'fixed-window-record-bounds': 'bounds',
             'fixed-record-values': (2 + 13) * 100 + (3 + 17),
             'fixed-record-negative': 'bounds', 'fixed-record-bounds': 'bounds'}
    results = {}

    def execute(name, command, expected=0):
        command = [str(value) for value in command]
        result = subprocess.run(command, cwd=root, capture_output=True, timeout=30)
        (root / (name + '.stdout')).write_bytes(result.stdout)
        (root / (name + '.stderr')).write_bytes(result.stderr)
        results[name] = {'command': command, 'exit': result.returncode,
                         'stdoutHex': result.stdout.hex(), 'stderrHex': result.stderr.hex()}
        assert result.returncode == expected, results[name]
        return result

    def client_command(client, binary):
        if args.kind == 'msvc':
            crt = {'MultiThreaded': '/MT', 'MultiThreadedDebug': '/MTd',
                   'MultiThreadedDLL': '/MD', 'MultiThreadedDebugDLL': '/MDd'}[args.msvc_runtime]
            command = [args.compiler, '/nologo', *native_c11_options(args.compiler, driver=args.kind), '/utf-8', '/O2', '/W4', '/WX', crt,
                       '/I' + str(args.include), client, *archive_link_arguments(args.library, driver=args.kind), '/Fe:' + str(binary)]
        else:
            command = [args.compiler, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-pedantic',
                       '-I' + str(args.include), client, *archive_link_arguments(args.library, driver=args.kind), '-lm', '-pthread', '-o', binary]
            command += ['-Wl,-dead_strip' if platform.system() == 'Darwin' else '-Wl,--gc-sections']
        command += native_sanitizer_options(args)
        return command

    for name, answer in cases.items():
        generated, client = root / (name + '.c'), root / (name + '-client.c')
        binary = root / (name + ('.exe' if os.name == 'nt' else ''))
        execute(name + '-emit', [args.fixture_driver, name, generated])
        text = generated.read_text(encoding='ascii')
        if name.startswith(('fixed-record-', 'fixed-window-record')):
            assert '({' not in text and 'XrtArray' not in text and '.bytes[xrl_index]' not in text
            layout = ''
        else:
            count = (int(name.removeprefix('fixed-')) if name.removeprefix('fixed-').isdigit() else
                     11 if name in ('fixed-negative', 'fixed-bounds') else 17)
            value_type = fixed_value_type(text, count, answer == 'aggregate')
            layout = (f'_Static_assert(sizeof({value_type}) == {count}, "fixed value size");\n'
                      f'_Static_assert(_Alignof({value_type}) == _Alignof(uint8_t), "byte alignment");\n'
                      f'_Static_assert(offsetof({value_type}, bytes) == 0, "byte storage offset");\n'
                      f'_Static_assert(sizeof((({value_type} *)0)->bytes) == {count}, "byte storage extent");\n')
        if answer == 'aggregate':
            body = (f'    {value_type} value = xray_lir_entry();\n'
                    '    _Static_assert(sizeof(value) == 17, "aggregate return size");\n'
                    '    for (uint32_t i = 0; i < 17; ++i)\n'
                    '        if (value.bytes[i] != (uint8_t)(i + 3)) return 1;\n')
        else:
            body = '    int64_t value = xray_lir_entry();\n'
            body += ('    (void)value;\n' if isinstance(answer, str) else
                     f'    if (value != INT64_C({answer})) return 1;\n')
        client.write_text(f'#include "{generated.name}"\n' + layout + 'int main(void) {\n' + body +
                          '    return 0;\n}\n', encoding='ascii')
        command = client_command(client, binary)
        execute(name + '-compile', command)
        failed = answer in ('bounds', 'unpublished')
        result = execute(name + '-run', [binary], 1 if failed else 0)
        assert not result.stdout
        if failed:
            # The default diagnostic omits the source span.
            expected = {'fixed-unpublished': b'E0505: module value read before its initializer ran',
                        'fixed-window-unpublished': b'E0505: module value read before its initializer ran',
                        'fixed-window-record-bounds': b'E0430: array index out of range: 1 (length 1)',
                        'fixed-negative': b'E0430: array index out of range: -1 (length 11)',
                        'fixed-record-negative': b'E0430: array index out of range: -1 (length 2)',
                        'fixed-record-bounds': b'E0430: array index out of range: 2 (length 2)',
                        'fixed-bounds': b'E0430: array index out of range: 11 (length 11)'}[name]
            assert result.stderr == b'[Uncaught Panic] ' + expected + b'\n', results[name + '-run']
            state = answer == 'unpublished'
            code = 505 if state else 430
            span = (45, 6, 45, 12, 'fixed-state.xr') if state else (37, 4, 37, 12, 'fixed-get.xr')
            if name == 'fixed-record-bounds':
                span = (53, 8, 53, 15, 'fixed-set.xr')
            fault = 'xrt_fatal_typed' if state else 'xrt_fatal_index'
            if name == 'fixed-window-record-bounds':
                assert text.count('if (status == XRT_MANAGED_BOUNDS) xrt_fatal_index(') == 1
            else:
                assert len(re.findall(r'(?m)^\s*' + fault + r'\(', text)) == 1, name
            probe = root / (name + '-observer.c')
            observed = binary.with_name(name + '-observer' + binary.suffix)
            probe.write_text(fatal_client(generated, 0, code, span), encoding='ascii')
            command = client_command(probe, observed)
            command.insert(1, ('/I' if args.kind == 'msvc' else '-I') + str(args.include.parent / 'src'))
            execute(name + '-observer-compile', command)
            receipt = execute(name + '-observer-run', [observed, 'embedded'], 1)
            assert receipt.stdout == b'POINT_VERIFIED' and receipt.stderr == result.stderr, results[name + '-observer-run']
        else:
            assert not result.stderr, results[name + '-run']
        results[name + '-source'] = {'sha256': hashlib.sha256(generated.read_bytes()).hexdigest()}
    (root / 'result.json').write_text(json.dumps(results, indent=2), encoding='utf-8')
    return results
