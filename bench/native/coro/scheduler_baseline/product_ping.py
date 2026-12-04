"""Measure whole-process native Xray and Go channel round trips or task creation and joins.

The single cases pin Go to one P and run Xray with one worker. The default
cases leave Go its default P count and run Xray with --workers workers."""

import argparse
import datetime
import json
import os
import platform
import statistics
import subprocess
import tempfile
import time
from pathlib import Path

from run import CASES, HERE, ROOT, digest, expected, prepare_go


SOURCES = {"ping-single": "ping_pong.xr", "spawn-single": "spawn_await.xr",
           "ping-default": "ping_pong.xr", "spawn": "spawn_await.xr"}
EXEC_SUFFIX = ".exe" if os.name == "nt" else ""


def product_run(argv, env=None):
    start = time.perf_counter_ns()
    proc = subprocess.run(argv, capture_output=True, text=True, env=env, timeout=30)
    elapsed = time.perf_counter_ns() - start
    if proc.returncode:
        raise ValueError(f"{argv} exited {proc.returncode}: {proc.stdout}{proc.stderr}")
    return elapsed, proc


def sample(program, executable, case, env=None):
    args = [executable]
    if program == "go":
        args.extend([case.work, str(case.size)])
    elapsed, proc = product_run(args, env=env)
    if proc.stderr:
        raise ValueError(f"{program} wrote to stderr: {proc.stderr}")
    if program == "go":
        data = json.loads(proc.stdout)
        checksum = data["checksum"]
        if (checksum != expected(case.work, case.size) or data["unit"] != case.unit or
                (case.procs and data["details"]["gomaxprocs"] != case.procs)):
            raise ValueError(f"unexpected Go result: {data}")
    else:
        checksum = check_xray_output(proc.stdout, program, case)
    return {"program": program, "checksum": checksum, "elapsed_ns": elapsed,
            case.unit.replace("/", "_per_"): elapsed / case.size}


def check_xray_output(output, program, case):
    if output != f"{expected(case.work, case.size)}\n":
        raise ValueError(f"unexpected {program} output: {output!r}")
    return int(output)


def measure(build, go, repeats, directory, report, case, source, workers):
    xray = (build / ("xray" + EXEC_SUFFIX)).resolve()
    native = directory / (source.stem + EXEC_SUFFIX)
    generated = directory / (source.stem + ".c")
    report["compiler_sha256"] = digest(xray)
    cache = build / "CMakeCache.txt"
    if cache.is_file():
        keys = {"CMAKE_BUILD_TYPE", "CMAKE_C_COMPILER", "CMAKE_C_FLAGS", "CMAKE_C_FLAGS_RELEASE"}
        report["cmake"] = {line.split(":", 1)[0]: line.split("=", 1)[1]
                           for line in cache.read_text(encoding="utf-8").splitlines()
                           if line.split(":", 1)[0] in keys and "=" in line}
    _, vm = product_run([xray, "run", source])
    if vm.stderr:
        raise ValueError(f"VM wrote to stderr: {vm.stderr}")
    report["vm_checksum"] = check_xray_output(vm.stdout, "VM", case)
    product_run([xray, "build", "-c", source, "-o", generated])
    _, compiled = product_run([xray, "build", "-v", source, "-o", native])
    report["native_build"] = (compiled.stdout + compiled.stderr).splitlines()
    report["generated_c_sha256"] = digest(generated)
    go_binary, settings, sources = prepare_go(go, directory)
    report["go"] = settings
    report["source_sha256"].update({p.name: digest(p) for p in sources})
    programs = {"native": native, "go": go_binary}
    report["executable_sha256"] = {name: digest(path) for name, path in programs.items()}
    go_env = {**os.environ, "GOMAXPROCS": str(case.procs)} if case.procs else None
    native_env = {**os.environ, "XRAY_WORKERS": str(workers)}
    for i in range(repeats + 1):
        order = ("native", "go") if i % 2 == 0 else ("go", "native")
        rows = [sample(p, programs[p], case, go_env if p == "go" else native_env) for p in order]
        if i:
            report["pairs"].append(rows)
    rate = case.unit.replace("/", "_per_")
    medians = {name: statistics.median(row[rate] for pair in report["pairs"]
                                       for row in pair if row["program"] == name)
               for name in programs}
    report["medians_" + rate] = medians
    report["native_over_go"] = medians["native"] / medians["go"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", choices=SOURCES, default="ping-single")
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--go", default="go")
    parser.add_argument("--samples", type=int, default=9, help="number of measured pairs")
    parser.add_argument("--workers", type=int, default=1, help="Xray workers for the default cases")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if args.samples < 1:
        parser.error("--samples must be positive")
    case = CASES[args.case]
    if args.workers < 1 or (case.procs and args.workers != case.procs):
        parser.error("--workers applies to the default cases")
    source = HERE.parent / SOURCES[args.case]
    count_name = "roundtrips" if case.work == "ping" else "tasks"
    report = {
        "case": args.case,
        "started_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "host": platform.platform(), "machine": platform.machine(), "processor": platform.processor(),
        "logical_cpus": os.cpu_count(), count_name: case.size, "expected_checksum": expected(case.work, case.size),
        "warmup_pairs": 1, "unit": case.unit, "native_workers": args.workers, "clock": "whole fresh process wall time",
        "source_sha256": {p.name: digest(p) for p in (source, Path(__file__), HERE / "run.py")},
        "pairs": [],
    }
    try:
        revision = subprocess.run(["git", "-C", ROOT, "rev-parse", "HEAD"], capture_output=True, text=True)
        report["checkout_revision"] = revision.stdout.strip() if revision.returncode == 0 else None
        with tempfile.TemporaryDirectory(prefix=f"xray-product-{case.work}-") as folder:
            measure(args.build, args.go, args.samples, Path(folder), report, case, source, args.workers)
        report["status"] = "passed"
    except (ValueError, KeyError, OSError, subprocess.SubprocessError) as error:
        report.update(status="failed", error=str(error))
        raise
    finally:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(f"{args.samples} checked pairs, native/Go {report['native_over_go']:.3f}, {args.output}")


if __name__ == "__main__":
    main()
