"""Time only the unchanged million-task product, varying its linked runtime."""
import json
import subprocess
from pathlib import Path

import measure as m
from waits import compile_product, observe_runtime

BASE = "22a447279f"
PATCH = Path(__file__).with_name("unique-rows.patch").resolve()


def main():
    assert m.run(["git","rev-parse","HEAD"]).stdout.strip().startswith(BASE)
    subprocess.run(["git","diff","--exit-code"],check=True)
    m.WORK.mkdir(parents=True)
    base, original = compile_product(m.SOURCE,"baseline")
    go, settings, _ = m.prepare_go("go",m.WORK)
    subprocess.run(["git","apply","--check",PATCH],check=True)
    subprocess.run(["git","apply",PATCH],check=True)
    subprocess.run(["cmake","--build","build","--parallel","4","--target","xray","test_native_single_tasks"],check=True)
    subprocess.run(["ctest","--test-dir","build","-R","^native_single_tasks$","--output-on-failure"],check=True)
    new, generated = compile_product(m.SOURCE,"candidate")
    assert generated.read_bytes()==original.read_bytes()
    vm = m.run([m.ROOT/"build/xray.exe","run",m.SOURCE])
    assert vm.stdout.strip()=="500000500000" and not vm.stderr
    report={"base":m.run(["git","rev-parse","HEAD"]).stdout.strip(),
            "patch_sha256":m.digest(PATCH),"generated_c_sha256":m.digest(original),"go":settings,
            "vm_checksum":int(vm.stdout),"rounds":[]}
    exes = {"baseline":base,"candidate":new,"go":go}
    report["binary_sha256"]={k:m.digest(p) for k,p in exes.items()}
    def save():
        (m.OUT/"growth.json").write_text(json.dumps(report,indent=2)+"\n")
    perms=[["baseline","candidate","go"],["candidate","go","baseline"],["go","baseline","candidate"],
           ["go","candidate","baseline"],["baseline","go","candidate"],["candidate","baseline","go"]]
    for i in range(13):
        r=[m.sample(k,exes[k]) for k in perms[i%len(perms)]]
        if i: report["rounds"].append(r)
        else: report["warmup"]=r
        save()
    observe_runtime()
    counted,c = compile_product(m.SOURCE,"candidate-counted")
    assert c.read_bytes()==original.read_bytes()
    out=m.run([counted])
    assert out.stdout.strip()=="500000500000" and out.stderr.startswith("SPAWN ")
    v=list(map(int,out.stderr.split()[1:]))
    assert v[:6]==[1000000,0,1000000,1000000,1000000,1000000], v
    report['untimed_counts']=dict(zip(['workers','before_first_probe','probes','pending','root_resumes','dropped_rows','drop_ns'],v))
    save()


if __name__=="__main__":
    main()
