"""Measure whole-process native Xray and single-P Go channel round trips."""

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


CASE = CASES["ping-single"]
SOURCE = HERE.parent / "ping_pong.xr"
CHECKSUM = expected(CASE.work, CASE.size)
EXEC_SUFFIX = ".exe" if os.name == "nt" else ""


def product_run(argv, env=None):
    start = time.perf_counter_ns()
    proc = subprocess.run(argv, capture_output=True, text=True, env=env, timeout=30)
    elapsed = time.perf_counter_ns() - start
    if proc.returncode:
        raise ValueError(f"{argv} exited {proc.returncode}: {proc.stdout}{proc.stderr}")
    return elapsed, proc


def sample(program, executable, env=None):
    args = [executable]
    if program == "go":
        args.extend([CASE.work, str(CASE.size)])
    elapsed, proc = product_run(args, env=env)
    if proc.stderr:
        raise ValueError(f"{program} wrote to stderr: {proc.stderr}")
    if program == "go":
        data = json.loads(proc.stdout)
        checksum = data["checksum"]
        if (checksum != CHECKSUM or data["unit"] != CASE.unit or
                data["details"]["gomaxprocs"] != CASE.procs):
            raise ValueError(f"unexpected Go result: {data}")
    else:
        checksum = check_xray_output(proc.stdout, program)
    return {"program": program, "checksum": checksum, "elapsed_ns": elapsed,
            "ns_per_roundtrip": elapsed / CASE.size}


def check_xray_output(output, program):
    if output != f"{CHECKSUM}\n":
        raise ValueError(f"unexpected {program} output: {output!r}")
    return int(output)


def measure(build, go, repeats, directory, report):
    xray = (build / ("xray" + EXEC_SUFFIX)).resolve()
    native = directory / ("ping-pong" + EXEC_SUFFIX)
    generated = directory / "ping-pong.c"
    report["compiler_sha256"] = digest(xray)
    cache = build / "CMakeCache.txt"
    if cache.is_file():
        keys = {"CMAKE_BUILD_TYPE", "CMAKE_C_COMPILER", "CMAKE_C_FLAGS", "CMAKE_C_FLAGS_RELEASE"}
        report["cmake"] = {line.split(":", 1)[0]: line.split("=", 1)[1]
                           for line in cache.read_text(encoding="utf-8").splitlines()
                           if line.split(":", 1)[0] in keys and "=" in line}
    _, vm = product_run([xray, "run", SOURCE])
    if vm.stderr:
        raise ValueError(f"VM wrote to stderr: {vm.stderr}")
    report["vm_checksum"] = check_xray_output(vm.stdout, "VM")
    product_run([xray, "build", "-c", SOURCE, "-o", generated])
    _, compiled = product_run([xray, "build", "-v", SOURCE, "-o", native])
    report["native_build"] = (compiled.stdout + compiled.stderr).splitlines()
    report["generated_c_sha256"] = digest(generated)
    go_binary, settings, sources = prepare_go(go, directory)
    report["go"] = settings
    report["source_sha256"].update({p.name: digest(p) for p in sources})
    programs = {"native": native, "go": go_binary}
    report["executable_sha256"] = {name: digest(path) for name, path in programs.items()}
    single_go = {**os.environ, "GOMAXPROCS": str(CASE.procs)}
    for i in range(repeats + 1):
        order = ("native", "go") if i % 2 == 0 else ("go", "native")
        rows = [sample(p, programs[p], single_go if p == "go" else None) for p in order]
        if i:
            report["pairs"].append(rows)
    medians = {name: statistics.median(row["ns_per_roundtrip"] for pair in report["pairs"]
                                       for row in pair if row["program"] == name)
               for name in programs}
    report["medians_ns_per_roundtrip"] = medians
    report["native_over_go"] = medians["native"] / medians["go"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--go", default="go")
    parser.add_argument("--samples", type=int, default=9, help="number of measured pairs")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if args.samples < 1:
        parser.error("--samples must be positive")
    report = {
        "started_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "host": platform.platform(), "machine": platform.machine(), "processor": platform.processor(),
        "logical_cpus": os.cpu_count(), "roundtrips": CASE.size, "expected_checksum": CHECKSUM,
        "warmup_pairs": 1, "unit": CASE.unit, "clock": "whole fresh process wall time",
        "source_sha256": {p.name: digest(p) for p in (SOURCE, Path(__file__), HERE / "run.py")},
        "pairs": [],
    }
    try:
        revision = subprocess.run(["git", "-C", ROOT, "rev-parse", "HEAD"], capture_output=True, text=True)
        report["checkout_revision"] = revision.stdout.strip() if revision.returncode == 0 else None
        with tempfile.TemporaryDirectory(prefix="xray-product-ping-") as folder:
            measure(args.build, args.go, args.samples, Path(folder), report)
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
