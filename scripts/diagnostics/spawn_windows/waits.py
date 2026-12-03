"""Separate physical task suspension from result lookup using one extra observation."""
import json
import subprocess
import sys

import measure as m


def compile_product(src, name):
    exe = m.WORK / (name + ".exe")
    generated = m.WORK / (name + ".c")
    xray = m.ROOT / "build/xray.exe"
    m.run([xray, "build", "-c", src, "-o", generated])
    m.run([xray, "build", src, "-o", exe])
    return exe, generated


def observe_runtime():
    core = m.ROOT / "src/runtime/native/xnative_task.c"
    array = core.with_name("xnative_task_array.inc.c")
    text = m.change(core.read_text(), "#include <string.h>", '''#include <string.h>
#include "xray_native_runtime.h"
static uint64_t spawn_diag_observed_leaves, spawn_diag_before_first_await, spawn_diag_probes, spawn_diag_pending, spawn_diag_root_resumes, spawn_diag_dropped_rows;
static int64_t spawn_diag_drop_ns;
''')
    text = m.change(text, "    return (XrtTaskStep){.result=t->start.leaf(arguments,t->argument_count)};",
                    "    ++spawn_diag_observed_leaves;\n    return (XrtTaskStep){.result=t->start.leaf(arguments,t->argument_count)};")
    text = m.change(text, "    if (ready) xrt_native_task_check_result(*out,source);",
                    "    if (!spawn_diag_probes++) spawn_diag_before_first_await = spawn_diag_observed_leaves;\n"
                    "    if (!ready) ++spawn_diag_pending;\n    if (ready) xrt_native_task_check_result(*out,source);")
    text = m.change(text, "        XrtTaskStep next=step.resume(step.frame,ready);",
                    "        ++spawn_diag_root_resumes;\n        XrtTaskStep next=step.resume(step.frame,ready);")
    text = m.change(text, "    s->disposing=true;", '''    if (spawn_diag_probes > 1000) {
        fprintf(stderr, "SPAWN %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRId64 "\\n",
            spawn_diag_observed_leaves,spawn_diag_before_first_await,spawn_diag_probes,spawn_diag_pending,spawn_diag_root_resumes,spawn_diag_dropped_rows,spawn_diag_drop_ns);
    }
    s->disposing=true;''')
    core.write_text(text)
    text = m.change(array.read_text(), "    while (array->length) {", '''    const uint64_t rows = array->length;
    int64_t start = rows ? xrt_clock_monotonic_nanos(0) : 0;
    spawn_diag_dropped_rows += rows;
    while (array->length) {''')
    text = m.change(text, '"each initialized task row owns one handle");\n    }',
                    '"each initialized task row owns one handle");\n    }\n    if (rows) spawn_diag_drop_ns += xrt_clock_monotonic_nanos(0) - start;')
    array.write_text(text)
    with (m.OUT / "observer.patch").open("wb") as f:
        subprocess.run(["git","diff","--","src/runtime/native"],stdout=f,check=True)
    subprocess.run(["cmake","--build","build","--parallel","4","--target","xray"],check=True)


def observe_go():
    text = m.change((m.HERE/"reference.go").read_text(), '"sync"', '"sync"\n    "sync/atomic"')
    text = m.change(text, "func spawn(n int) measurement {", "func spawn(n int) measurement {\n    var ran atomic.Uint64")
    text = m.change(text, "out <- i + 1", "ran.Add(1); out <- i + 1")
    text = m.change(text, "\tvar sum uint64\n\tfor _, ch := range results {",
                    "    before := ran.Load()\n\tvar sum uint64\n\tfor _, ch := range results {")
    before = 'return result(float64(time.Since(start).Nanoseconds())/float64(n), "ns/task", sum)'
    text = m.change(text, before, 'm := ' + before.removeprefix('return ') +
                    '\n    m.Details = map[string]float64{"entered_before_collection":float64(before),"entered_total":float64(ran.Load())}\n    return m')
    src = m.WORK / "counted.go"
    src.write_text(text)
    clock = m.WORK / "clock_windows.go"
    clock.write_bytes((m.HERE/clock.name).read_bytes())
    exe = m.WORK / "go_counted.exe"
    m.run(["go","build","-o",exe,src,clock])
    return exe


def main():
    subprocess.run(["git","diff","--exit-code",m.BASE,"HEAD","--","src","include","stdlib","cmake",
                    "CMakeLists.txt","bench/native/coro"],check=True)
    m.WORK.mkdir(parents=True)
    originals = {}
    c_files = {}
    originals["native"],c_files["native"] = compile_product(m.SOURCE,"original")
    originals["go"],_,_ = m.prepare_go("go",m.WORK)
    pivot = m.WORK / "pivot.xr"
    text = m.change(m.SOURCE.read_text(),"fn spawnAndAwait(count: i64)","fn spawnAndAwait(count: i64, pivot: i64)")
    text = m.change(text,"    var total: i64 = 0","    if ((await tasks[pivot]) != pivot + 1) { return -1 }\n    var total: i64 = 0")
    inputs = {}
    for name,index in [("first",0),("last",999999)]:
        inputs[name]=m.change(text,"spawnAndAwait(1000000)",f"spawnAndAwait(1000000, {index})")
        pivot.write_text(inputs[name])
        originals[name],c_files[name] = compile_product(pivot,name)
    result={"base":m.BASE,"head":m.run(["git","rev-parse","HEAD"]).stdout.strip(),
            "binary_sha256":{k:m.digest(p) for k,p in originals.items()},"rounds":[],"counts":{}}
    def save():
        (m.OUT/"waits.json").write_text(json.dumps(result,indent=2)+"\n")
    labels=["native","go","first","last"]
    for i in range(10):
        rows=[m.sample(k,originals[k]) for k in (labels if i%2==0 else reversed(labels))]
        if i: result["rounds"].append(rows)
        else: result["warmup"]=rows
        save()
    counted_go=observe_go()
    for i in range(3):
        completed=subprocess.run([counted_go,"spawn","1000000"],capture_output=True,text=True,check=True,env=m.ENV,timeout=30)
        out=json.loads(completed.stdout)
        assert not completed.stderr and out["checksum"]==500000500000 and out["details"]["gomaxprocs"]==1
        assert out["details"]["entered_total"]==1_000_000
        result.setdefault("go_untimed",[]).append(out["details"])
    save()
    observe_runtime()
    for name in ["native","first","last"]:
        if name!="native": pivot.write_text(inputs[name])
        exe,generated=compile_product(m.SOURCE if name=="native" else pivot,"counted_"+name)
        assert c_files[name].read_bytes()==generated.read_bytes()
        out=m.run([exe])
        assert out.stdout.strip()=="500000500000" and out.stderr.startswith("SPAWN ")
        keys=["workers","before_first_probe","probes","pending","root_resumes","dropped_rows","drop_wall_ns"]
        values=[int(s) for s in out.stderr.split()[1:]]
        assert len(values)==len(keys) and values[0]==1_000_000 and values[5]>=1_000_000
        result["counts"][name]=dict(zip(keys,values))
        save()


if __name__=="__main__":
    main()
