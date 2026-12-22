"""Exercise the complete optional-error fixture through the actual CLI and native SDK."""
from pathlib import Path
import argparse
import json
import os
import sys
import tempfile


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root',type=Path,required=True)
    parser.add_argument('--binary',type=Path,required=True)
    parser.add_argument('--source',type=Path,required=True)
    parser.add_argument('--expect',type=Path,required=True)
    parser.add_argument('--empty-source',type=Path)
    parser.add_argument('--native-driver',type=Path)
    args=parser.parse_args()
    sys.path.insert(0,str(args.root.resolve()/'scripts'))
    from xray_process import run_child
    binary=args.binary.resolve();source=args.source.resolve()
    expected=json.loads(args.expect.read_text(encoding='utf-8'))['stdoutUtf8'].encode('utf-8')
    with tempfile.TemporaryDirectory(prefix='xray-try-optional-cli-') as temporary:
        directory=Path(temporary)
        def check(name,command,wanted,diagnostic=b""):
            with tempfile.TemporaryFile() as stdout,tempfile.TemporaryFile() as stderr:
                status=run_child(command,cwd=directory,stdout=stdout,stderr=stderr,timeout=120)
                stdout.seek(0);actual=stdout.read();stderr.seek(0);errors=stderr.read()
            if status!=int(bool(diagnostic)) or actual!=wanted or errors!=diagnostic:
                raise AssertionError((name,command,status,actual,errors,wanted))
            print(name, status, len(actual), len(errors))
        if args.native_driver:
            oracle=directory/'expected.stdout';oracle.write_bytes(expected)
            check('generated native',[str(args.native_driver.resolve()),'--expect',str(oracle)],b'Strict fromUtf8 generated C: owned Unicode/NUL and typed catch PASS'+os.linesep.encode())
            return
        def run_source(source,wanted,name,diagnostic=b""):
            executable=directory/(name+'.exe')
            check(name+' run',[str(binary),'run',str(source)],wanted,diagnostic)
            check(name+' build',[str(binary),'build',str(source),'-o',str(executable)],
                ('Built: '+str(executable)+'\n').encode('utf-8'))
            assert executable.is_file()
            check(name+' native',[str(executable)],wanted,diagnostic)
        for name in ('try_optional_divide', 'nullable_unit_divide', 'nullable_unit_none'):
            case=source.with_name(name+'.xr')
            escaped = str(case).replace('\\', '\\x5c')
            diagnostic=(f'[Uncaught Panic] E0413: null value unwrapped at {escaped}:2:7-2:32\n'
                        if name=='nullable_unit_none' else '[Uncaught Panic] E0420: division by zero\n')
            run_source(case,b'',name,diagnostic.encode())
        for case in (source,source.with_name('nullable_unit.xr')):
            if case==source:
                wanted=expected
            else:
                wanted=json.loads(case.with_suffix('.expected.json').read_text('utf-8', encoding="utf-8"))['stdoutUtf8'].encode()
            run_source(case,wanted,case.stem)
        if args.empty_source:
            run_source(args.empty_source.resolve(),b'','try_optional_never')
    print('Actual CLI run/build/native complete try? Unicode/NUL oracle PASS')


if __name__=='__main__':main()
