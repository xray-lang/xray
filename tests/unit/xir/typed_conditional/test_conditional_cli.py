"""Check conditional evaluation and the first diagnostic in actual CLI products."""
import argparse
import os
from pathlib import Path
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    binary = parser.parse_args().binary.resolve()
    here = Path(__file__).resolve().parent
    sys.path.insert(0, str(here.parents[3] / 'scripts'))
    from xray_process import run_child

    with tempfile.TemporaryDirectory(prefix='xray-conditional-') as directory:
        folder = Path(directory)
        environment = dict(os.environ, NO_COLOR='1')

        def run(command, expected=b'', refusal=None):
            with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
                code = run_child(list(map(str, command)), cwd=folder, env=environment,
                                 stdout=stdout, stderr=stderr, timeout=30)
                stdout.seek(0)
                stderr.seek(0)
                out, errors = stdout.read(), stderr.read()
            assert (code, out) == (1 if refusal else 0, expected), (command, code, out, errors)
            if refusal:
                assert errors.splitlines()[0].endswith(refusal.encode()), (command, errors)
            else:
                assert not errors, (command, errors)

        source = here / 'conditional.xr'
        expected = b'1 2\n3 1 40 11\n99 5 7 6\n9 8\n40 21\n'
        run([binary, 'check', source])
        run([binary, 'run', source], expected)
        generated = folder / 'conditional.c'
        run([binary, 'build', source, '-c', '-o', generated], f'Generated: {generated}\n'.encode())
        assert generated.stat().st_size and b'({' not in generated.read_bytes()
        native = folder / ('conditional.exe' if os.name == 'nt' else 'conditional')
        run([binary, 'build', source, '-o', native], f'Built: {native}\n'.encode())
        run([native], expected)

        common = ':1:32: error: both branches need one type'
        rejected = [
            ('signed', 'fn f(t:bool,a:u8,b:i64){var y=t?a:b}', common),
            ('early', 'fn f(t:i64,a:bool,b:string){var y=t?a:b}', ':1:35: error: E0376: the condition of `?:` must be a bool'),
            ('condition', 'fn f(t:i64){var y=t?1:2}', ':1:19: error: E0376: the condition of `?:` must be a bool'),
            ('missing', 'fn f(t:bool){var y=t?null:null}', ':1:22: error: E0352: `null` needs a place whose type can be null'),
            ('narrow', 'fn f(t:bool,a:i8,b:i64)->i8{return t?a:b}',
             ':1:40: error: E0352: this value has another type than this place needs: `i64` instead of `i8`'),
            ('late', 'fn small()->i8{return 1}\nfn large()->i64{return 2}\n'
             'fn f(t:bool)->i8{return t?small():large()}', ':3:35: error: E0352: this value has another type than this place needs: `i64` instead of `i8`'),
        ]
        for name, text, message in rejected:
            path = folder / f'{name}.xr'
            path.write_bytes((text + '\n').encode())
            run([binary, 'check', path], refusal=message)


if __name__ == '__main__':
    main()
