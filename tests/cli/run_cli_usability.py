"""First-use regressions of the public CLI: default stdlib discovery and BOM sources.

The executable under test is the build-tree binary. With --source-tree-stdlib it
is an uninstalled build that can use the checkout stdlib. A relocated package
build uses the embedded standard library when filesystem candidates are absent."""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
from pathlib import Path

BOM = b'\xef\xbb\xbf'
HINT = b'  hint: set XRAY_STDLIB_PATH to the standard library directory\n'


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--source-tree-stdlib', type=Path)
    args = parser.parse_args()
    binary, root, output = args.binary.resolve(), args.root.resolve(), args.output.resolve()
    if output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True)
    base_env = {key: value for key, value in os.environ.items() if key != 'XRAY_STDLIB_PATH'}
    base_env['NO_COLOR'] = '1'
    stdlib_env = dict(base_env, XRAY_STDLIB_PATH=str(root / 'stdlib'))
    passed = 0

    def run(name, command, cwd, env, expected):
        nonlocal passed
        result = subprocess.run([str(part) for part in command], cwd=cwd, env=env,
                                capture_output=True, timeout=120)
        (output / f'{name}.stdout').write_bytes(result.stdout)
        (output / f'{name}.stderr').write_bytes(result.stderr)
        actual = (result.returncode, result.stdout, result.stderr)
        if expected is not None and actual != expected:
            raise AssertionError(f'{name}: {command!r}\nexpected {expected!r}\nactual   {actual!r}')
        passed += 1
        return result

    # Exercise default discovery with no standard library next to the executable or cwd.
    home = output / 'relocated'
    (home / 'bin').mkdir(parents=True)
    work = home / 'work'
    work.mkdir()
    relocated = home / 'bin' / binary.name
    shutil.copy(binary, relocated)
    hello = work / 'hello.xr'
    hello.write_bytes(b'print("hello")\n')
    candidates = [home / 'stdlib', home / 'lib' / 'xray' / 'stdlib', work / 'stdlib']
    assert not any(candidate.exists() for candidate in candidates), candidates
    if args.source_tree_stdlib:
        scenario, source, stdout = 'default-stdlib', hello, b'hello\n'
    else:
        source = work / 'embedded.xr'
        source.write_bytes(b'import math\nprint(math.sqrt(16.0))\n')
        scenario, stdout = 'default-stdlib-embedded', b'4.0\n'
    run(scenario + '-run', [relocated, 'run', source], work, base_env, (0, stdout, b''))
    published = source.with_suffix('.c')
    run(scenario + '-build-c', [relocated, 'build', '-c', source, '-o', published], work, base_env,
        (0, f'Generated: {published}\n'.encode(), b''))
    assert published.stat().st_size > 0
    # An explicit override is mandatory: it is the only location named.
    missing = home / 'missing-stdlib'
    missing_env = dict(base_env, XRAY_STDLIB_PATH=str(missing))
    expected_error = (b'source path lookup failed (stage=4 status=not-found io=2)\n'
                      b'  standard library locations tried:\n    ' + str(missing).encode() + b'\n' + HINT)
    run('override-missing-run', [relocated, 'run', hello], work, missing_env, (1, b'', expected_error))
    unused = work / 'unused.c'
    run('override-missing', [relocated, 'build', '-c', hello, '-o', unused], work, missing_env,
        (1, b'', expected_error))
    assert not unused.exists()

    # A leading UTF-8 BOM is skipped by run and by build -c; columns exclude it.
    bom = output / 'bom'
    bom.mkdir()
    program = b'print("bom")\n'
    source = bom / 'main.xr'
    source.write_bytes(BOM + program)
    run('bom-run', [binary, 'run', source], bom, stdlib_env, (0, b'bom\n', b''))
    # The same path with and without the mark must project identical C.
    for name, text in (('bom', BOM + program), ('plain', program)):
        source.write_bytes(text)
        published = bom / f'{name}.c'
        run(f'{name}-build-c', [binary, 'build', '-c', source, '-o', published], bom, stdlib_env,
            (0, f'Generated: {published}\n'.encode(), b''))
    assert (bom / 'bom.c').read_bytes() == (bom / 'plain.c').read_bytes()
    located = bom / 'located.xr'
    located.write_bytes(BOM + b'var value = missing_symbol\n')
    run('bom-column', [binary, 'run', located], bom, stdlib_env,
        (1, b'', str(located).encode() + b':1:13: error: E0351: there is no value with this name here: `missing_symbol`\n'))
    # Only the leading mark is a BOM; U+FEFF later in the file is not skipped.
    interior = bom / 'interior.xr'
    interior.write_bytes(b'print(1)\n' + BOM + b'print(2)\n')
    rejected = run('bom-interior', [binary, 'run', interior], bom, stdlib_env, None)
    assert rejected.returncode == 1 and rejected.stdout == b'' and b':2:1: error:' in rejected.stderr, rejected

    # Rest facts survive function values and explicit Array tails in each command.
    rest = work / 'variadic.xr'
    rest.write_text('fn sum(...values:i64)->i64{var total=0;for(value in values){total+=value};return total}\n'
                    'const f:fn(...i64)->i64=sum\nprint(f(20,...[22]))\n', encoding='utf-8')
    run('rest-check', [binary, 'check', rest], work, stdlib_env, (0, b'', b''))
    run('rest-run', [binary, 'run', rest], work, stdlib_env, (0, b'42\n', b''))
    rest_c = work / 'variadic.c'
    run('rest-build-c', [binary, 'build', '-c', rest, '-o', rest_c], work, stdlib_env,
        (0, f'Generated: {rest_c}\n'.encode(), b''))
    assert rest_c.is_file() and rest_c.stat().st_size > 0

    # Nonempty byte literals have exact fixed storage in every public command.
    fixed = work / 'fixed-bytes.xr'
    fixed.write_bytes(b'const value = b"AB"\nprint(len(value))\nprint(value[1])\n')
    run('fixed-bytes-check', [binary, 'check', fixed], work, stdlib_env, (0, b'', b''))
    run('fixed-bytes-run', [binary, 'run', fixed], work, stdlib_env, (0, b'2\n66\n', b''))
    fixed_c = work / 'fixed-bytes.c'
    run('fixed-bytes-build-c', [binary, 'build', '-c', fixed, '-o', fixed_c], work, stdlib_env,
        (0, f'Generated: {fixed_c}\n'.encode(), b''))
    assert fixed_c.is_file() and fixed_c.stat().st_size > 0

    words = work / 'fixed-signed.xr'
    words.write_bytes(b'var value:[i64;2]=[1,2]\n')
    run('signed-check', [binary, 'check', words], work, stdlib_env, (0, b'', b''))
    run('signed-run', [binary, 'run', words], work, stdlib_env, (0, b'', b''))
    words_c = work / 'fixed-signed.c'
    run('signed-build-c', [binary, 'build', '-c', words, '-o', words_c], work, stdlib_env,
        (0, f'Generated: {words_c}\n'.encode(), b''))
    assert words_c.is_file() and words_c.stat().st_size > 0

    # Shared Source refusals preserve the reason and actual source position.
    # None of the three public commands may publish output before admission.
    refusals = (
        ('empty-bytes', 'var value = b""\n', 13, 'this fixed byte length is not yet supported by the compiler'),
        ('scope', '    scope {}\n', 5, 'scope has no direct go member; use an ordinary block'),
        ('fixed-array', 'var value:[i32;2]=[1,2]\n', 11, 'this fixed array element is not yet supported by the compiler'),
        ('unit-parameter', 'fn consume(value:())->i64{return 41}\n', 4, 'this parameter declaration syntax is not yet supported by the compiler'),
        ('target-scalar', 'var value:usize=0\n', 5, 'usize type is not yet supported by the compiler'),
        ('target-array', 'var value=Array<usize>()\n', 11, 'usize type is not yet supported by the compiler'),
    )
    for name, text, column, message in refusals:
        source = work / (name + '.xr')
        source.write_bytes(('print(1)\n' + text).encode())
        expected_error = (f'{source}:2:{column}: error: {message}\n').encode()
        for mode in ('check', 'run', 'build'):
            published = work / (name + '-' + mode + '.c')
            command = [binary, mode, source]
            if mode == 'build':
                command += ['-c', '-o', published]
            run('refusal-' + name + '-' + mode, command, work, stdlib_env, (1, b'', expected_error))
            assert not published.exists()

    print(f'CLI usability: {passed} commands, stdlib discovery, BOM, rest values and located feature refusals PASS')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
