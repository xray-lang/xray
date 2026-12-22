#!/usr/bin/env python3
"""Measure a paired, burst-paced AOT Xray and Go blocking control."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess

FIXTURE = Path(__file__).resolve().parent
DEFAULT_INVOCATION = "run(2, 10, 100, 1, 100)"
MODULUS = 2147483647
MANIFEST = """[project]
name = "mixed-blocking-p99"
main = "main.xr"
[native]
name = "paired-syscall"
version = "1.0.0"
license = "MIT"
source = "local"
audit_mode = "exploratory"
vm = "unsupported"
[[native.unit]]
name = "pause"
kind = "c"
sources = ["pause.c"]
source_hashes = ["{digest}"]
c_standard = "c11"
optimization = "release"
visibility = "default"
warnings = "strict"
output = "pause.obj"
purpose = "paired scheduler workload"
"""


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def invoke(command, work, extra_env=None):
    run = subprocess.run(command, cwd=work, capture_output=True, text=True, timeout=30,
                         env={**os.environ, **(extra_env or {})}, encoding="utf-8", errors="strict")
    if run.returncode or run.stderr:
        raise RuntimeError(f"{command}\nexit {run.returncode}\n{run.stdout}\n{run.stderr}")
    return run.stdout


def expected_checksum(count, rounds):
    def affine(n):
        factor = pow(48271, n, MODULUS)
        return factor, (factor - 1) * pow(48270, -1, MODULUS) % MODULUS

    light, blocked = affine(rounds), affine(2 * (rounds // 2))
    total = 0
    for seed in range(1, count + 1):
        factor, offset = blocked if seed % 5 == 1 else light
        total += ((seed * factor + offset) % MODULUS) % 1000000
    return total


def percentile(sorted_data, probability):
    return sorted_data[math.ceil(probability * len(sorted_data)) - 1]


def parse(output, count, workers, expected):
    wall, cpu_ms, *samples = (int(line) for line in output.splitlines())
    light = sorted(value // 1000000 for value in samples if value >= 0)
    blocked = sorted((-value - 1) // 1000000 for value in samples if value < 0)
    checksum = sum((value if value >= 0 else -value - 1) % 1000000 for value in samples)
    if len(light) != count * 4 // 5 or len(blocked) != count // 5 or checksum != expected or wall <= 0:
        raise RuntimeError(f"invalid samples: {len(light)} light, {len(blocked)} blocked, checksum {checksum}")
    return {
        "wall_ns": wall, "process_cpu_ms": cpu_ms, "observed_cpu_cores": cpu_ms * 1e6 / wall,
        "observed_cpu_fraction": cpu_ms * 1e6 / wall / workers,
        "jobs_per_second": count * 1e9 / wall, "checksum": checksum,
        "light_count": len(light), "blocked_count": len(blocked),
        "light_p50_us": percentile(light, 0.5), "light_p99_us": percentile(light, 0.99),
        "blocked_p50_us": percentile(blocked, 0.5), "blocked_p99_us": percentile(blocked, 0.99),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--workers", type=int, default=8)
    parser.add_argument("--batches", type=int, default=200)
    parser.add_argument("--jobs", type=int, default=40)
    parser.add_argument("--rounds", type=int, default=20000)
    parser.add_argument("--gap", type=int, default=1)
    parser.add_argument("--delay", type=int, default=65)
    parser.add_argument("--pairs", type=int, default=5)
    args = parser.parse_args()
    if platform.system() not in ("Darwin", "Linux"):
        parser.error("this control uses POSIX nanosleep and Go process CPU time on macOS or Linux")
    counts = (args.batches, args.jobs, args.rounds, args.delay, args.workers, args.pairs)
    if min(counts) < 1 or args.jobs % 5 or args.gap < 0:
        parser.error("positive counts, a job count divisible by five, and a nonnegative gap are required")
    xray, work = args.xray.resolve(strict=True), args.work.resolve()
    work.mkdir()
    parameters = [args.batches, args.jobs, args.rounds, args.gap, args.delay]
    for name in ("pause.c", "bench.go"):
        shutil.copyfile(FIXTURE / name, work / name)
    (work / "xray.toml").write_text(MANIFEST.format(digest=sha256(work / "pause.c")), encoding="utf-8")
    source = (FIXTURE / "bench.xr").read_text(encoding="utf-8")
    if source.count(DEFAULT_INVOCATION) != 1:
        raise RuntimeError("benchmark parameter site must be unique")
    (work / "main.xr").write_text(source.replace(DEFAULT_INVOCATION, f"run({', '.join(map(str, parameters))})"),
                                  encoding="utf-8")
    invoke([str(xray), "build", "-o", "xray-bench", "main.xr"], work)
    invoke(["go", "build", "-o", "go-bench", "."], work, {"CGO_ENABLED": "1", "GO111MODULE": "off"})
    count = args.batches * args.jobs
    expected = expected_checksum(count, args.rounds)
    commands = {
        "xray": ([str(work / "xray-bench")], {"XRAY_WORKERS": str(args.workers)}),
        "go": ([str(work / "go-bench"), *map(str, parameters)], {"GOMAXPROCS": str(args.workers)}),
    }
    samples = {"xray": [], "go": []}
    for pair in range(args.pairs + 1):
        for name in (("xray", "go") if pair % 2 == 0 else ("go", "xray")):
            command, env = commands[name]
            output = invoke(command, work, env)
            (work / f"{pair:02d}-{name}.txt").write_text(output, encoding="utf-8")
            record = parse(output, count, args.workers, expected)
            if pair:
                samples[name].append(record)
    report = {
        "parameters": dict(zip(("batches", "jobs", "rounds", "gap_ms", "block_request_us"), parameters)),
        "workers": args.workers, "platform": platform.platform(), "go_version": invoke(["go", "version"], work).strip(),
        "sha256": {"compiler": sha256(xray), **{name: sha256(work / name)
                   for name in ("main.xr", "xray.toml", "pause.c", "bench.go", "xray-bench", "go-bench")}},
        "measurement": "closed-loop batches; queue wait from release to first clock read; warmup pair discarded",
        "samples": samples,
        "median": {name: {key: statistics.median(sample[key] for sample in records)
                          for key in records[0]} for name, records in samples.items()},
    }
    (work / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report["median"], indent=2))


if __name__ == "__main__":
    main()
