"""Measure independent product tasks alongside the equivalent one/eight-P Go control."""

import argparse
import datetime
from dataclasses import replace
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

from compute_capacity import host_capacity
from compute_workers import build_observer
from run import CASES, HERE, MASK, ROOT, digest, expected, prepare_go, sample


CASE = CASES["compute-single"]
SOURCE = HERE / "product_compute.xr"
SUFFIX = ".exe" if os.name == "nt" else ""


def invoke(argv, **kwargs):
    return subprocess.run([str(v) for v in argv], capture_output=True, text=True,
                          timeout=30, check=True, **kwargs)


def product(argv, workers, observer=False):
    result = invoke(argv, env={**os.environ, "XRAY_WORKERS": str(workers)})
    fields = list(map(int, result.stdout.splitlines()))
    if len(fields) != 3 or fields[0] != 64 or fields[1] & MASK != expected("compute", CASE.size) or fields[2] <= 0:
        raise ValueError(f"unexpected product result: {result.stdout!r}")
    row = {"ns": fields[2], "checksum": fields[1] & MASK}
    if observer:
        ids = []
        for line in result.stderr.splitlines():
            match = re.fullmatch(r"task-entry ([1-9][0-9]*)", line)
            if not match:
                raise ValueError(f"unexpected worker observation: {line}")
            ids.append(int(match[1]))
        if len(ids) != 64:
            raise ValueError(f"expected 64 task entry observations, got {len(ids)}")
        row.update(tasks_per_thread={n: ids.count(n) for n in sorted(set(ids))},
                   observed_task_threads=len(set(ids)))
    elif result.stderr:
        raise ValueError(result.stderr)
    return row


def product_commands(cli, native, source):
    build = invoke([cli, "build", "-v", source, "-o", native])
    return {"native": [native], "vm": [cli, "run", source]}, (build.stdout + build.stderr).splitlines()


def measure(args, tmp, report):
    revision = report["checkout_revision"]
    requests = report["requested_workers"]
    # Build the observed executable from the same checkout with only a fresh-task
    # trace in the shared VM/native scheduler. Do not time this executable.
    probe = build_observer(tmp, revision)
    probe_source = tmp / "observer" / SOURCE.relative_to(ROOT)
    if probe_source.read_text(encoding="utf-8") != SOURCE.read_text(encoding="utf-8"):
        raise ValueError("the product input differs from the recorded checkout")
    probe_native = tmp / ("compute-observed" + SUFFIX)
    witnessed, report["observed_native_build"] = product_commands(probe, probe_native, probe_source)
    report["task_entries"] = {p: {w: product(argv, w, True) for w in requests}
                              for p, argv in witnessed.items()}
    cli = args.build.resolve() / ("xray" + SUFFIX)
    native = tmp / ("compute" + SUFFIX)
    programs, report["native_build"] = product_commands(cli, native, SOURCE)
    go, report["go_toolchain"], sources = prepare_go(shutil.which(args.go) or args.go, tmp)
    report["source_sha256"].update({p.name: digest(p) for p in sources})
    report["binary_sha256"] = {name: digest(p) for name, p in {
        "xray":cli,"native":native,"go":go,"observed_xray":probe,"observed_native":probe_native}.items()}
    generated = tmp / "compute.c"
    invoke([cli, "build", "-c", SOURCE, "-o", generated])
    report["generated_c_sha256"] = digest(generated)
    labels = [(p, w) for w in requests for p in ("native", "go", "vm")]
    rounds = report["samples"]
    for turn in range(args.samples + 1):
        # Rotate implementation order and alternate requested worker counts.
        order = labels if turn % 2 == 0 else list(reversed(labels))
        shift = turn % 3
        rows = []
        for name, workers in order[shift:] + order[:shift]:
            if name == "go":
                go_case = replace(CASE, procs=workers)
                data = sample(go_case, CASE.size, name, go, args)
                row = {"ns": data["value"], "checksum": data["checksum"], "go_runtime": data["details"]}
            else:
                row = product(programs[name], workers)
            rows.append(dict(program=name, requested_workers=workers, **row))
        if turn:
            rounds.append(rows)
    for name in ("vm", "native", "go"):
        med = {w: statistics.median(row["ns"] for r in rounds for row in r
                                    if row["program"] == name and row["requested_workers"] == w) for w in requests}
        ratio = med[1] / med[args.parallel_request]
        key = "one_request_over_eight_request" if args.parallel_request == 8 else "one_request_over_two_request"
        comparison = {"median_ns":med, key:ratio}
        if name != "go":
            observed = [report["task_entries"][name][w]["observed_task_threads"] for w in requests]
            if args.parallel_request != 8 or observed != requests:
                comparison["eight_worker_gate"] = "not exercised"
            elif (report["capacity"]["visible_cpu_ceiling"] or 0) < 8:
                comparison["eight_worker_gate"] = "insufficient or unverified CPU ceiling"
            else:
                comparison.update(eight_worker_gate="pass" if ratio >= 6 else "fail", target_met=ratio >= 7)
        report["comparisons"][name] = comparison


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT/"build")
    parser.add_argument("--go", default="go")
    parser.add_argument("--parallel-request", type=int, choices=(2, 8), default=8)
    parser.add_argument("--samples", type=int, default=5)
    parser.add_argument("--affinity-cpus", type=int, help="restrict all variants to this many initially allowed Linux CPUs")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.timeout = 30
    if args.samples < 5:
        parser.error("at least five scored rounds are required")
    report = {"started_utc":datetime.datetime.now(datetime.timezone.utc).isoformat(),
              "checkout_revision":invoke(["git","-C",ROOT,"rev-parse","HEAD"]).stdout.strip(),
              "tasks":64,"iterations_per_task":CASE.size,"checksum":expected("compute",CASE.size),
              "capacity":host_capacity(args.affinity_cpus),"requested_workers":[1,args.parallel_request],
              "warmup":1,"rounds":args.samples,"clock":"in-process monotonic wall ns from spawn to collection",
              "source_sha256":{p.name:digest(p) for p in (SOURCE,Path(__file__),HERE/"run.py",
                  HERE/"compute_capacity.py",HERE/"compute_workers.py")},"samples":[],"comparisons":{}}
    try:
        # CMake embeds the absolute build executable and runtime archive paths.
        # A Windows TEMP containing an 8.3 alias can differ from that identity.
        with tempfile.TemporaryDirectory(prefix="cpu-", dir=args.build.resolve()) as tmp:
            measure(args,Path(tmp).resolve(),report)
        report["status"]="measured"
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        report["status"]="failed"
        report["error"]=str(exc)
        if isinstance(exc,subprocess.CalledProcessError):
            report["child_stdout"]=exc.stdout
            report["child_stderr"]=exc.stderr
            if exc.stdout:
                print(exc.stdout,file=sys.stderr)
            if exc.stderr:
                print(exc.stderr,file=sys.stderr)
        raise
    finally:
        args.output.parent.mkdir(parents=True,exist_ok=True)
        args.output.write_text(json.dumps(report,indent=2,allow_nan=False)+"\n",encoding="utf-8")
    print(json.dumps(report["comparisons"]))


if __name__ == "__main__":
    main()
