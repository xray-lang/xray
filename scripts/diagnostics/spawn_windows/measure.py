"""Fresh Windows processes for the original spawn gate and independent phase controls."""
import json
import os
import platform
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path.cwd()
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "bench/native/coro/scheduler_baseline")]
from array_access_benchmark import windows_process_accounting
from run import digest, prepare_go

BASE = "8f69b207d70adc0bd14ea56237c2cf091ca40fdb"
OUT = ROOT / "measurements"
WORK = OUT / "spawn"
SOURCE = ROOT / "bench/native/coro/spawn_await.xr"
HERE = ROOT / "bench/native/coro/scheduler_baseline"
ENV = dict(os.environ, GOMAXPROCS="1")


def change(text, before, after):
    if text.count(before) != 1:
        raise ValueError(f"ambiguous or missing source boundary: {before!r}")
    return text.replace(before, after)


def xr_observer():
    text = "import time\n" + SOURCE.read_text()
    for boundary, name in [("    var tasks:", "start"), ("    var total:", "spawned"), ("    return total", "collected")]:
        text = change(text, boundary, f"    const {name} = time.nanos()\n    const {name}CPU = time.clock()\n" + boundary)
    text = change(text, "    return total", "    print(spawned - start)\n    print(collected - spawned)\n"
                  "    print(spawnedCPU - startCPU)\n    print(collectedCPU - spawnedCPU)\n"
                  "    print(collected)\n    print(collectedCPU)\n    return total")
    return text + "\nprint(time.nanos())\nprint(time.clock())\n"


def go_observer():
    text = (HERE / "reference.go").read_text()
    text = change(text, "func spawn(n int) measurement {\n\tstart := time.Now()",
                  "func spawn(n int) measurement {\n\tstart := time.Now()\n\tstartCPU := processCPUms()")
    text = change(text, "\tvar sum uint64\n\tfor _, ch := range results {",
                  "\tspawned := time.Now()\n\tspawnedCPU := processCPUms()\n\tvar sum uint64\n\tfor _, ch := range results {")
    text = change(text, 'return result(float64(time.Since(start).Nanoseconds())/float64(n), "ns/task", sum)',
                  '''collected := time.Now()
    collectedCPU := processCPUms()
    m := result(float64(collected.Sub(start).Nanoseconds())/float64(n), "ns/task", sum)
    m.Details = map[string]float64{"submit_wall_ns":float64(spawned.Sub(start).Nanoseconds()),
      "collect_wall_ns":float64(collected.Sub(spawned).Nanoseconds()), "submit_cpu_ms":float64(spawnedCPU-startCPU),
      "collect_cpu_ms":float64(collectedCPU-spawnedCPU)}
    return m''')
    return text


def run(argv):
    result = subprocess.run(argv, capture_output=True, text=True, timeout=240)
    if result.returncode:
        raise RuntimeError(f"{argv}: {result.stdout}{result.stderr}")
    return result


def build():
    WORK.mkdir(parents=True)
    native = ROOT / "build/xray.exe"
    observed = WORK / "phases.xr"
    observed.write_text(xr_observer())
    one = WORK / "one.xr"
    one.write_text(change(SOURCE.read_text(), "spawnAndAwait(1000000)", "spawnAndAwait(1)"))
    binaries = {}
    for name, source in [("native", SOURCE), ("native_phases", observed), ("native_one", one)]:
        exe = WORK / (name + ".exe")
        run([native, "build", source, "-o", exe])
        run([native, "build", source, "-c", "-o", WORK / (name + ".c")])
        binaries[name] = exe
    binaries["go"], _, _ = prepare_go("go", WORK)
    binaries["go_one"] = binaries["go"]
    go_source = WORK / "reference.go"
    go_source.write_text(go_observer())
    go_clock = WORK / "clock_windows.go"
    go_clock.write_bytes((HERE / go_clock.name).read_bytes())
    go_cpu = WORK / "cpu_windows.go"
    go_cpu.write_text((Path(__file__).parent / go_cpu.name).read_text())
    binaries["go_phases"] = WORK / "go_phases.exe"
    run(["go", "build", "-o", binaries["go_phases"], go_source, go_clock, go_cpu])
    return binaries


def sample(name, exe):
    n = 1 if name.endswith("_one") else 1_000_000
    argv = [exe, "spawn", str(n)] if name.startswith("go") else [exe]
    start = time.perf_counter_ns()
    with subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=ENV, text=True) as proc:
        try:
            output, err = proc.communicate(timeout=30)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.communicate()
            raise
        wall = time.perf_counter_ns() - start
        if proc.returncode or err:
            raise RuntimeError((argv, proc.returncode, err))
        account = windows_process_accounting(int(proc._handle))
    t = account["times100ns"]
    row = {"program": name, "parent_wall_ns": wall, "process_lifetime_ns": (t["exited"]-t["created"])*100,
           "user_cpu_ns": t["user"]*100, "kernel_cpu_ns": t["kernel"]*100, "cycles": account["cycles"]}
    if name.startswith("go"):
        m = json.loads(output)
        assert m["unit"] == "ns/task" and m["details"]["gomaxprocs"] == 1
        checksum = m["checksum"]
        row["work_wall_ns"] = round(m["value"]*n)
        if name == "go_phases":
            row.update({k:v for k,v in m["details"].items() if k.startswith(("submit_","collect_"))})
    elif name == "native_phases":
        a,b,c,d,collected,collected_cpu,checksum,returned,returned_cpu = map(int,output.splitlines())
        row.update(submit_wall_ns=a, collect_wall_ns=b, submit_cpu_ms=c, collect_cpu_ms=d,
                   work_wall_ns=a+b, post_collect_to_caller_ns=returned-collected,
                   post_collect_to_caller_cpu_ms=returned_cpu-collected_cpu)
    else:
        checksum = int(output)
    assert checksum == n*(n+1)//2
    row["checksum"] = checksum
    return row


def main():
    # Prove that this branch's product inputs and runtime are the measured revision.
    subprocess.run(["git","diff","--exit-code",BASE,"HEAD","--","src","stdlib","include","CMakeLists.txt",
                    "cmake","bench/native/coro"],check=True)
    binaries = build()
    report = {"base":BASE, "head":run(["git","rev-parse","HEAD"]).stdout.strip(), "host":platform.platform(),
              "processor":platform.processor(), "logical_cpus":os.cpu_count(),
              "binary_sha256":{k:digest(p) for k,p in binaries.items()}, "rounds":[]}
    order = ["native","go","native_phases","go_phases","native_one","go_one"]
    for i in range(10):
        rows = [sample(k,binaries[k]) for k in (order if i%2==0 else reversed(order))]
        if i: report["rounds"].append(rows)
        else: report["warmup"] = rows
        (OUT / "phases.json").write_text(json.dumps(report,indent=2)+"\n")


if __name__ == "__main__":
    main()
