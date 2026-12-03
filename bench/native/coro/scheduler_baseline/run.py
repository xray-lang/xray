"""Build and sample the Go scheduler controls and the single-worker C model."""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import math
import os
import platform
import shutil
import statistics
import subprocess
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
MASK = (1 << 64) - 1


@dataclass(frozen=True)
class Case:
    work: str
    size: int
    quick: int
    procs: int | None
    unit: str
    programs: tuple[str, ...] = ("go",)


CASES = {
    "fib": Case("fib", 32, 18, None, "ns/process", ("go", "ordinary-c")),
    "spawn": Case("spawn", 1_000_000, 200, None, "ns/task"),
    "spawn-single": Case("spawn", 1_000_000, 200, 1, "ns/task", ("go", "c-model")),
    "ping-single": Case("ping", 1_000_000, 200, 1, "ns/roundtrip", ("go", "c-model")),
    "ping-default": Case("ping", 1_000_000, 200, None, "ns/roundtrip"),
    "parked": Case("parked", 100_000, 200, None, "bytes/task"),
    "sleep": Case("sleep", 100_000, 200, None, "ns/all"),
    "echo": Case("echo", 32_768, 160, None, "echoed-bytes/s"),
    "alloc": Case("alloc", 131_072, 512, None, "ns/p99"),
    "compute-single": Case("compute", 2_000_000, 2_000, 1, "ns/all"),
    "compute-eight": Case("compute", 2_000_000, 2_000, 8, "ns/all"),
    "mixed": Case("mixed", 120_000, 2_000, 8, "ns/p99"),
}


def expected(work, n):
    if work == "fib":
        a, b = 0, 1
        for _ in range(n):
            a, b = b, a + b
        return a
    if work in ("spawn", "ping", "echo", "mixed"):
        return n * (n + 1) // 2
    if work in ("parked", "sleep"):
        return n
    if work == "alloc":
        groups, tail = divmod(n, 256)
        return groups * 32640 + tail * (tail - 1) // 2
    if work == "compute":
        # Apply n steps to the sum of all 64 independent seeds in O(log n).
        total = sum(range(1, 65))
        a, b = 6364136223846793005, 1442695040888963407 * 64
        while n:
            if n & 1:
                total = (a * total + b) & MASK
            b = ((a + 1) * b) & MASK
            a = (a * a) & MASK
            n //= 2
        return total
    raise ValueError(work)


def run(args, **kwargs):
    return subprocess.run([str(x) for x in args], text=True, check=True,
                          stdout=subprocess.PIPE, **kwargs).stdout.strip()


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def prepare_go(go, directory, *, mixed=False):
    suffix = ".exe" if os.name == "nt" else ""
    executable = directory / ("go-reference" + suffix)
    settings = json.loads(run([go, "env", "-json", "GOVERSION", "GOOS", "GOARCH",
                               "CGO_ENABLED", "CC", "GOEXPERIMENT", "GOFLAGS"]))
    windows = settings["GOOS"] == "windows"
    clock = HERE / ("clock_windows.go" if windows else "clock_other.go")
    files = [HERE / "reference.go", clock]
    if mixed:
        if settings["CGO_ENABLED"] != "1":
            raise ValueError("mixed needs CGO_ENABLED=1 and a working Go host C compiler")
        files.append(HERE / "blocking.go")
    run([go, "build", "-o", executable, *files], cwd=directory)
    return executable, settings, files


def prepare(options, names, directory):
    suffix = ".exe" if os.name == "nt" else ""
    go, settings, _ = prepare_go(options.go, directory, mixed="mixed" in names)
    binaries = {"go": go}
    windows = settings["GOOS"] == "windows"
    info = {"go": settings, "go_latency_clock": "QueryPerformanceCounter" if windows else "time.Since (monotonic)"}
    if any("c-model" in CASES[name].programs for name in names):
        cc = shutil.which(options.cc)
        if not cc:
            raise ValueError(f"C compiler not found: {options.cc}")
        model = directory / ("c-model" + suffix)
        if Path(cc).stem.lower() in ("cl", "clang-cl"):
            command = [cc, "/nologo", "/std:c11", "/O2", "/DXR_OS_WINDOWS",
                       HERE / "model.c", "/Fe" + str(model)]
        else:
            command = [cc, "-std=c11", "-O2"]
            if os.name == "nt":
                command.append("-DXR_OS_WINDOWS")
            command += [HERE / "model.c", "-o", model]
        build_output = run(command, cwd=directory, stderr=subprocess.STDOUT)
        if Path(cc).stem.lower() == "cl":
            version = subprocess.run([cc], capture_output=True, text=True).stderr.strip()
        else:
            version = run([cc, "--version"], stderr=subprocess.STDOUT)
        info["c_model"] = {"compile": list(map(str, command)), "output": build_output,
                           "compiler_version": version.splitlines()}
        binaries["c-model"] = model
    if "fib" in names:
        reference = options.c_reference.resolve()
        if not reference.is_file():
            raise ValueError("build the P0 native_bench_reference target or pass --c-reference")
        binaries["ordinary-c"] = reference
        info["ordinary_c_identity"] = run([reference, "--identity"])
    info["executables_sha256"] = {name: digest(exe) for name, exe in binaries.items()}
    return binaries, info


def sample(case, count, label, exe, options):
    env = os.environ.copy()
    env.pop("GOMAXPROCS", None)
    if case.procs is not None:
        env["GOMAXPROCS"] = str(case.procs)
    if case.work == "mixed":
        env["XRAY_BENCH_MIXED_RATE"] = str(options.mixed_rate)
        env["XRAY_BENCH_MIXED_ITERATIONS_PER_US"] = str(options.mixed_iterations_per_us)
    start = time.perf_counter_ns()
    output = run([exe, case.work, count], env=env, timeout=options.timeout)
    elapsed = time.perf_counter_ns() - start
    if case.work == "fib":
        # Match the P0 native runner: both programs wall-timed through exit.
        row = {"unit": case.unit, "value": elapsed, "checksum": int(output)}
    else:
        row = json.loads(output)
    if row["checksum"] != expected(case.work, count):
        raise ValueError(f"{label} {case.work} returned the wrong checksum: {row}")
    if row["unit"] != case.unit or not math.isfinite(row["value"]):
        raise ValueError(f"unexpected measurement {row}")
    if case.work != "parked" and row["value"] <= 0:
        raise ValueError(f"invalid clock sample {row}")
    if label == "go" and case.procs is not None and row["details"]["gomaxprocs"] != case.procs:
        raise ValueError(f"unexpected GOMAXPROCS {row}")
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--go", default="go")
    parser.add_argument("--cc", default=os.environ.get("CC", "cl" if os.name == "nt" else "cc"))
    parser.add_argument("--c-reference", type=Path, default=ROOT / "build" / (
        "native_bench_reference.exe" if os.name == "nt" else "native_bench_reference"))
    parser.add_argument("--quick", action="store_true", help="functional validation only")
    parser.add_argument("--samples", type=int)
    parser.add_argument("--case", choices=CASES, action="append")
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--mixed-rate", type=int, default=120000,
                        help="fixed mixed workload arrivals per second")
    parser.add_argument("--mixed-iterations-per-us", type=int,
                        help="reuse the CPU calibration from a comparison host run")
    options = parser.parse_args()
    if options.mixed_iterations_per_us is not None and not 1 <= options.mixed_iterations_per_us <= 1_000_000:
        parser.error("mixed work count must be in [1, 1000000]")
    samples = options.samples if options.samples is not None else (1 if options.quick else 5)
    if samples < (1 if options.quick else 5):
        parser.error("use at least five samples for timings, one for --quick")
    if options.timeout <= 0 or not 1 <= options.mixed_rate <= 1_000_000:
        parser.error("invalid timeout or mixed arrival rate")
    names = list(dict.fromkeys(options.case or CASES))
    report = {"profile": "quick-correctness" if options.quick else "reference",
              "started": datetime.datetime.now(datetime.timezone.utc).isoformat(),
              "platform": platform.platform(), "machine": platform.machine(),
              "processor": platform.processor(), "logical_cpus": os.cpu_count(),
              "runtime_environment": {name: os.environ.get(name)
                                      for name in ("GOGC", "GOMEMLIMIT", "GODEBUG")},
              "source_sha256": {p.name: digest(p) for p in (HERE / filename for filename in
                                  ("run.py", "reference.go", "clock_other.go", "clock_windows.go", "blocking.go", "model.c"))},
              "commit": run(["git", "-C", ROOT, "rev-parse", "HEAD"]),
              "samples": [], "medians": {}}
    try:
        with tempfile.TemporaryDirectory(prefix="xray-scheduler-baseline-") as folder:
            bins, report["tools"] = prepare(options, names, Path(folder))
            if "mixed" in names and options.mixed_iterations_per_us is None:
                readings = [json.loads(run([bins["go"], "calibrate", 5_000_000],
                                            timeout=options.timeout))["value"] for _ in range(5)]
                report["mixed_calibration_iterations_per_us"] = readings
                options.mixed_iterations_per_us = max(1, round(statistics.median(readings)))
            for iteration in range(samples):
                for name in names:
                    case = CASES[name]
                    count = case.quick if options.quick else case.size
                    programs = case.programs if iteration % 2 == 0 else reversed(case.programs)
                    for program in programs:
                        row = sample(case, count, program, bins[program], options)
                        report["samples"].append({"repeat": iteration + 1, "case": name,
                                                  "count": count, "program": program, **row})
        for name in names:
            case = CASES[name]
            for program in case.programs:
                rows = [r["value"] for r in report["samples"]
                        if r["case"] == name and r["program"] == program]
                report["medians"][f"{name}/{program}"] = statistics.median(rows)
        medians = report["medians"]
        if "compute-single/go" in medians and "compute-eight/go" in medians:
            report["go_8p_speedup"] = medians["compute-single/go"] / medians["compute-eight/go"]
        report["status"] = "passed"
    except (ValueError, OSError, subprocess.SubprocessError, KeyError) as error:
        report["status"] = "failed"
        report["error"] = str(error)
        raise
    finally:
        options.output.parent.mkdir(parents=True, exist_ok=True)
        options.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n")
    print(f"{report['profile']}: {len(report['samples'])} checked samples in {options.output}")


if __name__ == "__main__":
    main()
