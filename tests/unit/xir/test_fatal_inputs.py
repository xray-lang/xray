"""Check expression ordering and terminal diagnostics in VM and native processes."""
import argparse
import json
import os
from pathlib import Path
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))
from xray_process import run_child


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    binary = parser.parse_args().binary.resolve()
    environment = dict(os.environ, NO_COLOR='1', XRAY_STDLIB_PATH=str(ROOT / 'stdlib'))
    with tempfile.TemporaryDirectory(prefix='xray-fatal-inputs-') as temp:
        work = Path(temp)

        def invoke(*args):
            with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
                code = run_child([str(a) for a in args], cwd=work, env=environment,
                                 stdout=stdout, stderr=stderr, timeout=30)
                stdout.seek(0)
                stderr.seek(0)
                return code, stdout.read(), stderr.read()

        def verify(source, stdout, stderr):
            expected = (int(bool(stderr)), stdout, stderr)
            vm = invoke(binary, 'run', source)
            assert vm == expected, (source, 'VM', vm, expected)
            exe = work / (source.stem + ('.exe' if os.name == 'nt' else '.out'))
            build = invoke(binary, 'build', '--native', source, '-o', exe)
            assert build == (0, f'Built: {exe}\n'.encode(), b'') and exe.is_file(), (source, build)
            native = invoke(exe)
            assert native == expected, (source, 'native', native, expected)
            print(source.name, 'VM and native', expected[0], flush=True)

        # The first two operands run. A later operand and the destination
        # mutation must never be observable after the assertion fails.
        for name, reason, line, trace in (
            ('array', 'array-literal-element-failure', 9, b'12\n'),
            ('tuple', 'tuple-literal-element-failure', 9, b'12\n'),
            ('call', 'call-spread-argument-failure', 9, b'12\n'),
            ('native', 'native-spread-argument-failure', 7, b'12 3\n'),
            ('rest', 'rest-partial-failure', 6, b'12\n'),
        ):
            source = (HERE / 'rest_values/partial_failure.xr' if name == 'rest'
                      else HERE / 'p10_reference/fixtures' / (name + '_spread_failure.xr'))
            verify(source, trace, f'[Uncaught Panic] E0445: {reason}\n    at {source}:{line}:5\n'.encode())

        verify(HERE / 'rest_values/partial_business.xr', b'12\n', b'')
        cases = HERE / 'p11_ctfe_reference/fixtures'
        for name in ('try_assert', 'try_assert_order', 'try_assert_task_safe', 'try_assert_task_unsafe',
                     'try_assert_ordinary_unsafe', 'try_assert_never'):
            source = cases / (name + '.xr')
            stderr = b'' if name == 'try_assert_never' else source.with_suffix('.stderr').read_bytes()
            if name != 'try_assert_never':
                assert stderr.startswith(b'[Uncaught Panic] E0446: try! failed: ')
            verify(source, source.with_suffix('.stdout').read_bytes(), stderr)

        verify(cases / 'try_optional_never.xr', b'', b'')
        cleanup = json.loads((cases / 'cleanup_replaced.expected.json').read_text(encoding='utf-8'))
        optional = cleanup['optional']
        assert optional['exit'] == 1 and optional['stdout'] == '' and optional['stderr']
        verify(cases / 'cleanup_replaced_optional.xr', b'', optional['stderr'].encode('utf-8'))

        for name in ('nullable_unit_divide', 'try_optional_divide'):
            verify(cases / (name + '.xr'), b'', b'[Uncaught Panic] E0420: division by zero\n')
        source = cases / 'nullable_unit_none.xr'
        path = str(source).replace('\\', '\\x5c')
        verify(source, b'', f'[Uncaught Panic] E0413: null value unwrapped at {path}:2:7-2:32\n'.encode())

        source = HERE / 'p11_recursive_data/fixtures/identity-panic-cleanup.xr'
        diagnostic = f'{source}:6:32: error: comptime index out of bounds\n'.encode()
        refused = work / 'refused.exe'
        for command in (('check', source), ('run', source), ('build', '--native', source, '-o', refused)):
            result = invoke(binary, *command)
            assert result == (1, b'', diagnostic) and not refused.exists(), (command, result)


if __name__ == '__main__':
    main()
