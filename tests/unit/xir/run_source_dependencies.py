"""Independent dependency graph and formatter expectations; never infer an oracle from execution."""
from __future__ import annotations
import hashlib
import io
import json
import tarfile

def expected_reports(entry, rows):
    # A library module of several files is reported once.
    std=list(dict.fromkeys(p for _,k,p,_ in rows if k==0))
    packages=[p for _,k,p,_ in rows if k==2]
    local=[p for _,k,p,_ in rows if k==1 and p!=entry]
    q=lambda s:json.dumps(s,ensure_ascii=False)
    js='{\n  "entry": '+q(entry)+',\n  "stdlib": ['+', '.join(map(q,std))+'],\n'
    js+='  "packages": ['+', '.join(map(q,packages))+'],\n'
    js+='  "local_modules": ['+', '.join(map(q,local))+']\n}\n'
    listing=''
    for title,values in [('Stdlib',std),('Third-party packages',packages),('Local modules',local)]:
        if values: listing+='# '+title+'\n'+'\n'.join(values)+'\n'
    return {'--json':js,'--list':listing or '# No dependencies\n'}

def fixture(root):
    sources={
        'root.xr':'import { left } from "./left"\nimport { right } from "./right"\n'
          'import { single } from "./single"\nimport { value } from "fixture/math"\n'
          'export fn answer()->i64 { return left()+right()+single()+value() }\n',
        'left.xr':'import { shared } from "./shared"\nexport fn left()->i64 { return shared() }\n',
        'right.xr':'import { shared } from "./shared"\nexport fn right()->i64 { return shared() }\n',
        'shared.xr':'export fn shared()->i64 { return 10 }\n',
        'single.xr':'export fn single()->i64 { return 1 }\n',
        'io.xr':'import "std/io/_error" as errors\nexport fn answer(e: errors.IoError) { print("41") }\n',
        'paths.xr':'import "std/path/posix" as posix\nexport fn answer() { print(posix.sep) }\n',
        'bad.xr':'export fn broken()->i64 { return "wrong" }\n',
        'missing.xr':'import "./absent"\n',
        'cycle.xr':'import "./cyclepeer"\n',
        'cyclepeer.xr':'import "./cycle"\n',
    }
    for name,content in sources.items(): (root/name).write_text(content,encoding='utf-8')
    pkg=root/'.xray/packages/fixture/math/1.0.0';pkg.mkdir(parents=True,exist_ok=True)
    files={'main.xr':'import { part } from "./part"\nexport fn value()->i64 { return part() }\n',
        'part.xr':'export fn part()->i64 { return 20 }\n'}
    cache=root/'.xray/cache';cache.mkdir(parents=True,exist_ok=True)
    archive=cache/'fixture-math-1.0.0.tar.gz'
    with tarfile.open(archive,'w:gz') as out:
        for name,content in files.items():
            data=content.encode();(pkg/name).write_bytes(data);info=tarfile.TarInfo(name);info.size=len(data)
            out.addfile(info,io.BytesIO(data))
    # BFS source discovery: root=0,left=1,right=2,single=3,package=4,shared=5,part=6.
    # Tarjan emits dependency first, in source import order. No runtime measurement is used.
    path=lambda p:str(p.resolve())
    rows=[(5,1,path(root/'shared.xr'),[]),(1,1,path(root/'left.xr'),[5]),
        (2,1,path(root/'right.xr'),[5]),(3,1,path(root/'single.xr'),[]),
        (6,2,path(pkg/'part.xr'),[]),(4,2,path(pkg/'main.xr'),[6]),
        (0,1,path(root/'root.xr'),[1,2,3,4])]
    return 'sha256:'+hashlib.sha256(archive.read_bytes()).hexdigest(),rows
