"""Run each terminal fault in a fresh VM after root array allocation and release."""
import os
from pathlib import Path
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / 'scripts'))
from xray_process import run_child


def main(binary):
    source = (HERE / 'array_growth_accounting.xr').read_text(encoding='utf-8')
    first = source.count('\n') + 1
    environment = dict(os.environ, NO_COLOR='1', XRAY_STDLIB_PATH=str(ROOT / 'stdlib'))
    with tempfile.TemporaryDirectory(prefix='xray-growth-') as directory:
        path = Path(directory).resolve() / 'growth.xr'

        def check(program, trace, expected):
            path.write_bytes((source + program).encode())
            with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
                code = run_child([str(binary), 'run', str(path)], cwd=directory, timeout=30,
                                 stdout=stdout, stderr=stderr, env=dict(environment, XRAY_BACKTRACE=trace))
                stdout.seek(0)
                stderr.seek(0)
                actual = code, stdout.read(), stderr.read()
            assert actual == (1, b'array-growth-accounting-ok\n', expected.encode()), (actual, expected)

        for depth in range(8, 16):
            check('var zero = 0\nprint(1 / zero)\n', '0', '[Uncaught Panic] E0420: division by zero\n')
            # A forced error carries a VM frame list. Each extra recursive call
            # must contribute exactly one location, including repeated sites.
            program = ('enum Failure { Bad }\n'
                       'fn fail() throws(Failure) -> i64 { throw Failure.Bad }\n'
                       'fn traced(depth: i64) -> i64 {\n'
                       '    if (depth > 0) { return 1 + traced(depth - 1) }\n'
                       '    return try! fail()\n'
                       '}\n'
                       f'print(traced({depth}))\n')
            check(program, '1', '[Uncaught Panic] E0446: try! failed: Failure.Bad\nStack trace:\n'
                  f'    at {path}:{first + 4}:12\n' + f'    at {path}:{first + 3}:33\n' * depth +
                  f'    at {path}:{first + 6}:7\n')
    print('Root array growth, eight division faults and eight complete recursive traces passed')


if __name__ == '__main__':
    main(Path(sys.argv[1]).resolve())
