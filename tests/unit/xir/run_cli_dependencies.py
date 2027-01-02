"""Real CLI deps, with independent exact report bytes and fail-before-file errors."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
from run_source_dependencies import fixture, expected_reports

binary=Path(sys.argv[1]).resolve();stdlib=Path(sys.argv[2]).resolve()
with tempfile.TemporaryDirectory(prefix='xray-cli-deps-') as directory:
    # The expected reports hold resolved paths, and Windows may name the
    # temporary directory by its short form.
    root=Path(directory).resolve();checksum,rows=fixture(root)
    (root/'none.xr').write_text('print(1)\n',encoding='utf-8')
    (root/'xray.lock').write_text('# Format version: 1\n[package.fixture/math]\nversion="1.0.0"\nresolved=""\nchecksum="'+checksum+'"\n',encoding='utf-8')
    env=dict(os.environ,HOME=str(root),USERPROFILE=str(root),XRAY_STDLIB_PATH=str(stdlib))
    def invoke(*args):
        result=subprocess.run([str(binary),'deps',*map(str,args)],env=env,capture_output=True,timeout=30)
        sys.stderr.buffer.write(result.stderr);return result
    text=lambda data:data.decode('utf-8').replace('\r\n','\n')
    graphs = {
        'root.xr': rows,
        'left.xr': rows[:2],
        'io.xr': [(1,0,'io',[]),(0,1,str(root/'io.xr'),[1])],
        # The public path submodule uses the prelude and its own lexical helper.
        'paths.xr': [(3,0,'prelude',[]),(2,0,'path',[3]),(1,0,'path',[2,3]),(0,1,str(root/'paths.xr'),[1])],
        'none.xr': [(0,1,str(root/'none.xr'),[])],
    }
    # The modules of a project are its own, also when the project is a package. Without a
    # manifest there is no lock file, so the program that imports a package has to go.
    manifests=('[project]\nname="fixture"\nversion="1.0.0"\nmain="root.xr"\n','[package]\nname="fixture/app"\nversion="1.0.0"\n',None)
    # Report generation does not execute these functions or their output calls.
    for manifest in manifests:
        if manifest: (root/'xray.toml').write_text(manifest,encoding='utf-8')
        else: (root/'xray.toml').unlink()
        for name,expected_rows in graphs.items():
            if name=='root.xr' and not manifest: continue
            entry=root/name;formats=expected_reports(str(entry),expected_rows)
            for options,expected in [((),formats['--list']),(('--list',),formats['--list']),(('--json',),formats['--json'])]:
                result=invoke(entry,*options)
                assert (result.returncode,text(result.stdout))==(0,expected),(manifest,name,options,result.stdout,expected)
                report=root/'report'
                result=invoke(entry,*options,'-o',report)
                assert (result.returncode,text(result.stdout))==(0,f'Generated: {report}\n'),result
                assert text(report.read_bytes())==expected
    (root/'xray.toml').write_text(manifests[0],encoding='utf-8')
    for name in ['bad.xr','missing.xr','cycle.xr','absent.xr']:
        report=root/(name+'.report')
        result=invoke(root/name,'--json','-o',report)
        assert result.returncode!=0 and not report.exists() and not result.stdout,(name,result.stdout)
        # Existing caller output is also untouched because admission precedes fopen.
        report.write_bytes(b'occupied-report\x00canary')
        result=invoke(root/name,'--json','-o',report)
        assert result.returncode!=0 and report.read_bytes()==b'occupied-report\x00canary' and not result.stdout
    result=invoke(root/'root.xr','--json','-o',root/'absent-dir'/'report')
    assert result.returncode!=0 and not result.stdout and not (root/'absent-dir').exists()
print('deps real CLI formats/classification/admission/occupied output PASS')
