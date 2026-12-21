"""Compare governed scalar text methods through both execution paths."""
from __future__ import annotations
import argparse
import hashlib
import json
import os
from pathlib import Path
from xir_no_child_process import NoChildProcess
import subprocess
import tempfile


def main() -> int:
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary',type=Path,required=True)
    parser.add_argument('--root',type=Path,required=True)
    parser.add_argument('--output',type=Path)
    args=parser.parse_args()
    root,binary=args.root.resolve(),args.binary.resolve()
    binary.relative_to(root)
    temporary=None
    if args.output:
        output=args.output.resolve();output.relative_to(root);output.mkdir(parents=True,exist_ok=False)
    else:
        temporary=tempfile.TemporaryDirectory(prefix='scalar-methods-',dir=binary.parent)
        output=Path(temporary.name)
    records=[]
    try:
        process_policy=NoChildProcess(root,output)
        stdlib=output/'stdlib';(stdlib/'types').mkdir(parents=True)
        for name in ('f64','bool','rune'):
            (stdlib/'types'/(name+'.xr')).write_text('invalid native declaration source\n',encoding='utf-8')
        env=dict(os.environ,XRAY_STDLIB_PATH=str(stdlib),NO_COLOR='1')
        hidden=dict(env,PATH=str(output/'no-C-provider'))
        text='print(true.toString(),false.toString())\n'
        text_expected=bytearray(b'true false\n')
        for scalar in (0,65,0x1f600,0x10ffff):
            text+=f'var r_{scalar}:rune=rune({scalar})\nprint(r_{scalar}.toUInt32(),r_{scalar}.toString())\n'
            text_expected.extend(str(scalar).encode()+b' '+chr(scalar).encode('utf-8')+b'\n')
        text+='assert(true.toString()=="true")\nassert(rune(65).toUInt32()==65 as u32)\n'
        cases=[('text-and-rune',text,bytes(text_expected))]

        def invoke(name,executable,arguments,environment):
            argv=[str(executable),*arguments]
            result=(process_policy.run(name,argv,environment) if environment is hidden else
                    subprocess.run(argv,cwd=root,env=environment,capture_output=True,timeout=60))
            (output/(name+'.stdout')).write_bytes(result.stdout)
            (output/(name+'.stderr')).write_bytes(result.stderr)
            records.append(dict(name=name,argv=[str(executable),*arguments],exit_code=result.returncode,
                CLI_child_processes_denied=process_policy.supported and environment is hidden,
                stdout_sha256=hashlib.sha256(result.stdout).hexdigest(),stderr_sha256=hashlib.sha256(result.stderr).hexdigest()))
            (output/'commands.json').write_text(json.dumps(records,indent=2)+'\n',encoding='utf-8')
            return result

        for name,body,wanted in cases:
            entry=output/(name+'.xr');entry.write_text(body,encoding='utf-8')
            result=invoke(name+'-vm',binary,['run',str(entry)],hidden)
            assert (result.returncode,result.stdout,result.stderr)==(0,wanted,b''),(name,result)
            generated=output/(name+'.c')
            result=invoke(name+'-c',binary,['build','--c-only',str(entry),'-o',str(generated)],env)
            assert result.returncode==0 and not result.stderr,result
            assert b'({' not in generated.read_bytes()
            native=output/(name+'.exe')
            result=invoke(name+'-build',binary,['build',str(entry),'-o',str(native)],env)
            assert result.returncode==0 and not result.stderr,result
            result=invoke(name+'-native',native,[],hidden)
            assert (result.returncode,result.stdout,result.stderr)==(0,wanted,b''),(name,result)
        for name,body in [('float-arity','print(1.0.toString(2))\n'),
                          ('float-typeargs','print(1.0.toString<i64>())\n'),
                          ('boolean-ref','print(true.toString(ref 1))\n'),
                          ('float-unadmitted','print(1.0.sqrt())\n')]:
            entry=output/(name+'.xr');entry.write_text(body,encoding='utf-8')
            result=invoke(name,binary,['run',str(entry)],hidden)
            assert result.returncode==1 and not result.stdout and result.stderr,result
        for path in (stdlib/'types').iterdir():path.unlink()
        for name,_,wanted in cases:
            result=invoke(name+'-absent',binary,['run',str(output/(name+'.xr'))],hidden)
            assert (result.returncode,result.stdout,result.stderr)==(0,wanted,b''),result
        (output/'summary.json').write_text(json.dumps(dict(status='SCALAR_DEFINITION_ORACLE_PASS',
            commands=len(records),rune_cases=4,recipes=4,
            source_absent_and_poisoned=True,VM_C_provider_PATH_hidden=True,
            Windows_absolute_child_denial=process_policy.control,complete_standard_library=False),indent=2)+'\n',encoding='utf-8')
        print('Governed float/bool/rune: scalar/text ownership, no-source VM/native PASS')
        return 0
    finally:
        if temporary:temporary.cleanup()


if __name__=='__main__':
    raise SystemExit(main())
