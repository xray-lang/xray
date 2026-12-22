#!/usr/bin/env python3
"""Run every example of both READMEs on the VM and as a native program."""
import argparse
import os
from pathlib import Path
import re
import sys
import tempfile

EXPECTED = (b"21\n", b"1\n2\n3\nhello, alice\n", b"received 42\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--binary', type=Path, required=True)
    args = parser.parse_args()
    sys.path.insert(0, str(args.root / 'scripts'))
    from xray_process import run_child

    translations = [re.findall(r'^```xray[^\r\n]*\r?\n(.*?)^```', (args.root / name).read_text(encoding='utf-8'),
                               re.M | re.S) for name in ('README.md', 'README_CN.md')]
    examples = translations[0]
    assert examples == translations[1], 'the two READMEs show different programs'
    assert len(examples) == len(EXPECTED), len(examples)
    assert examples[1] == (args.root / 'tests/fixtures/xir_records/readme.xr').read_text(encoding='utf-8')

    with tempfile.TemporaryDirectory(prefix='xray-readme-') as temporary:
        work = Path(temporary)

        def run(name, command):
            output, errors = work / (name + '.stdout'), work / (name + '.stderr')
            with output.open('xb') as o, errors.open('xb') as e:
                code = run_child([str(item) for item in command], cwd=work, env=os.environ.copy(),
                                 stdout=o, stderr=e, timeout=60)
            return code, output.read_bytes(), errors.read_bytes()

        for index, (text, expected) in enumerate(zip(examples, EXPECTED)):
            source = work / f'example{index}.xr'
            source.write_text(text, encoding='utf-8', newline='\n')
            checked = run(f'check{index}', [args.binary, 'check', source])
            assert checked == (0, b'', b''), (index, checked)
            interpreted = run(f'vm{index}', [args.binary, 'run', source])
            assert interpreted == (0, expected, b''), (index, interpreted)
            executable = work / f'example{index}.exe'
            built = run(f'build{index}', [args.binary, 'build', source, '-o', executable])
            assert built[0] == 0 and not built[2] and executable.is_file(), (index, built)
            native = run(f'native{index}', [executable])
            assert native == (0, expected, b''), (index, native)
    print(f'{len(examples)} README examples agree on both back ends')


if __name__ == '__main__':
    main()
