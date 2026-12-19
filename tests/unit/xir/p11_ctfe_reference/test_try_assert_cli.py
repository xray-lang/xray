"""Exercise the complete forced-error fixture through the actual CLI and native SDK."""
from pathlib import Path
import argparse
import sys
import tempfile


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root',type=Path,required=True)
    parser.add_argument('--binary',type=Path,required=True)
    parser.add_argument('--source',type=Path,required=True)
    parser.add_argument('--expect',type=Path,required=True)
    args=parser.parse_args()
    sys.path.insert(0,str(args.root.resolve()/'scripts'))
    from xray_process import run_child
    binary=args.binary.resolve();source=args.source.resolve()
    with tempfile.TemporaryDirectory(prefix='xray-try-assert-cli-') as temporary:
        directory=Path(temporary)

        def check(name,command,wanted,code,errors):
            with tempfile.TemporaryFile() as stdout,tempfile.TemporaryFile() as stderr:
                status=run_child(command,cwd=directory,stdout=stdout,stderr=stderr,timeout=120)
                stdout.seek(0);actual=stdout.read();stderr.seek(0);diagnostics=stderr.read()
            if (status,actual,diagnostics)!=(code,wanted,errors):
                raise AssertionError((name,command,status,actual,diagnostics,code,wanted,errors))

        cases = [(source, args.expect.resolve())]
        if source.name == 'try_assert.xr':
            cases.extend((source.with_name(name+'.xr'), source.with_name(name+'.stdout'))
                         for name in ('try_assert_order','try_assert_task_safe','try_assert_task_unsafe',
                                      'try_assert_ordinary_unsafe','try_assert_never'))
        for case,expected in cases:
            output=expected.read_bytes()
            if case.name == 'try_assert_never.xr':
                errors=b''
            else:
                errors=expected.with_suffix('.stderr').read_bytes()
                assert errors.startswith(b'[Uncaught Panic] E0446: try! failed: ')
            if case.name=='try_assert.xr':
                assert output.count(b'\0')==errors.count(b'\0')==1
            code=1 if errors else 0
            executable=directory/(case.stem+'.exe')
            check(case.stem+' run',[str(binary),'run',str(case)],output,code,errors)
            check(case.stem+' build',[str(binary),'build',str(case),'-o',str(executable)],
                  ('Built: '+str(executable)+'\n').encode('utf-8'),0,b'')
            assert executable.is_file()
            check(case.stem+' native',[str(executable)],output,code,errors)
    print('CLI and native try! first-fault exits, task payloads and Unicode/NUL diagnostics PASS')


if __name__=='__main__':main()
