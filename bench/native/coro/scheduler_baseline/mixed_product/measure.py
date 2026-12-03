"""Measure native mixed-load scheduling without calling the clock in scalar tasks."""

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

HERE = Path(__file__).resolve().parent
INVOCATION = "run(100, 10000, 20000, 8000, 65)"
RESULT_BASE = 1 << 24
REGISTER_MASK = (1 << 64) - 1
MANIFEST = """[project]
name = "mixed-product"
main = "main.xr"
[native]
name = "paired-posix-wait"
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
purpose = "paired mixed scheduler workload"
"""


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def invoke(command, directory, env=None):
    run = subprocess.run(command, cwd=directory, text=True, capture_output=True, timeout=30,
                         env={**os.environ, **(env or {})})
    if run.returncode:
        raise RuntimeError(f"{command} failed ({run.returncode})\n{run.stdout}\n{run.stderr}")
    return run


def quantile(values, fraction):
    return sorted(values)[math.ceil(len(values) * fraction) - 1]


def affine(count):
    scale, offset = 1, 0
    a, b = 6364136223846793005, 1442695040888963407
    while count:
        if count & 1:
            scale = (a * scale) & REGISTER_MASK
            offset = (a * offset + b) & REGISTER_MASK
        a, b = (a * a) & REGISTER_MASK, (a * b + b) & REGISTER_MASK
        count >>= 1
    return scale, offset


def read_native(run, workers):
    start, elapsed, cpu, *results = map(int, run.stdout.splitlines())
    if not run.stderr:
        raise ValueError("build Xray with XR_SCHEDULER_TRACE=ON to collect scheduler timestamps")
    header, *trace = run.stderr.splitlines()
    kind, subject, version, last, capacity = header.split()
    if (kind, subject, version) != ("scheduler", "trace", "1") or int(last) > int(capacity):
        raise ValueError(f"incomplete scheduler trace: {header}")
    samples = []
    for row in trace:
        prefix, subject, task, source, scalar, submitted, started, thread, pool = row.split()
        if (prefix, subject) != ("scheduler", "task"):
            raise ValueError(f"unexpected output in scheduler trace: {row}")
        samples.append({"ID": int(task), "Source": int(source), "Scalar": bool(int(scalar)),
                        "Submitted": int(submitted) - start, "Started": int(started) - start,
                        "Thread": int(thread), "Pool": bool(int(pool))})
    if len(samples) != len(results) + 1 or samples[0]["ID"] != 1:
        raise ValueError("expected warmup plus one trace row per benchmark task")
    rows = samples[1:]
    for sample, value in zip(rows, results):
        sample["Value"] = value
    return {"Elapsed": elapsed, "CPU": cpu, "Workers": workers, "Samples": rows}


def metrics(report, parameters, native):
    count, rate, light_rounds, block_rounds, _ = parameters
    work = (affine(light_rounds), affine(2 * block_rounds))
    wait, queue, producer_lag, blocked = [], [], [], []
    pool_threads = set()
    pools = 0
    rows = report["Samples"]
    if len(rows) != count or report["Elapsed"] <= 0 or report["CPU"] < 0:
        raise ValueError("invalid mixed-load completion report")
    for i, row in enumerate(rows):
        blocking = i % 5 == 0
        scale, offset = work[blocking]
        expected = (scale * (i + 1) + offset) % RESULT_BASE
        duration, value = divmod(row["Value"], RESULT_BASE)
        submitted, started = row["Submitted"], row["Started"]
        if value != expected or not 0 <= submitted <= started <= report["Elapsed"]:
            raise ValueError(f"task {i} has incorrect result or timestamps")
        if native:
            if row["Scalar"] == blocking or not row["Thread"]:
                raise ValueError(f"task {i} did not execute on its expected route")
            if row["Pool"]:
                pools += 1
                pool_threads.add(row["Thread"])
        if blocking:
            blocked.append(duration)
        elif i >= count // 10:
            arrival = i * 1_000_000_000 // rate
            wait.append(started - arrival)
            queue.append(started - submitted)
            producer_lag.append(submitted - arrival)
    elapsed = report["Elapsed"]
    result = {"requested_tasks_per_second": rate, "task_count": count, "block_count": len(blocked),
              "completed_tasks_per_second": count * 1e9 / elapsed,
              "cpu_fraction": report["CPU"] * 1e6 / elapsed / report["Workers"],
              "light_p99_arrival_ns": quantile(wait, .99), "light_p99_queue_ns": quantile(queue, .99),
              "producer_p99_lag_ns": quantile(producer_lag, .99),
              "block_p50_us": statistics.median(blocked), "block_p99_us": quantile(blocked, .99)}
    if native:
        result.update(pool_jobs=pools, pool_threads=len(pool_threads))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xray", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--count", type=int, default=9000)
    parser.add_argument("--rate", type=int, default=120_000)
    parser.add_argument("--light-rounds", type=int, default=40_000)
    parser.add_argument("--block-rounds", type=int, default=16_000)
    parser.add_argument("--delay-us", type=int, default=65)
    parser.add_argument("--workers", type=int, choices=(1, 8), default=8)
    parser.add_argument("--pairs", type=int, default=5)
    args = parser.parse_args()
    parameters = args.count, args.rate, args.light_rounds, args.block_rounds, args.delay_us
    if (platform.system() not in ("Darwin", "Linux") or min(*parameters, args.pairs) <= 0 or
            not 10 <= args.count <= 100_000 or args.count % 5 or args.rate > 1_000_000):
        parser.error("use POSIX, positive parameters, a job count divisible by five, and at most one million jobs/s")
    xray, work = args.xray.resolve(strict=True), args.work.resolve()
    work.mkdir(parents=True)
    for name in ("pause.c", "reference.go"):
        shutil.copyfile(HERE / name, work / name)
    (work / "xray.toml").write_text(MANIFEST.format(digest=digest(work / "pause.c")), encoding="utf-8")
    source = (HERE / "workload.xr").read_text(encoding="utf-8")
    if source.count(INVOCATION) != 1:
        raise ValueError("expected one workload invocation")
    values = ", ".join(map(str, parameters))
    (work / "main.xr").write_text(source.replace(INVOCATION, f"run({values})"), encoding="utf-8")
    invoke(["go", "build", "-o", "go-mixed", "."], work, {"CGO_ENABLED": "1", "GO111MODULE": "off"})
    c = invoke([xray, "build", "-c", "main.xr", "-o", "main.c"], work)
    built = invoke([xray, "build", "main.xr", "-o", "xray-mixed"], work)
    samples = {"xray": [], "go": []}
    for pair in range(args.pairs + 1):
        for runtime in (("xray", "go") if pair % 2 == 0 else ("go", "xray")):
            if runtime == "xray":
                run = invoke([work / "xray-mixed"], work, {"XRAY_WORKERS": str(args.workers),
                             "XRAY_SCHEDULER_TRACE": "1"})
                data = read_native(run, args.workers)
            else:
                run = invoke([work / "go-mixed", *map(str, parameters)], work,
                             {"GOMAXPROCS": str(args.workers)})
                if run.stderr:
                    raise ValueError(run.stderr)
                data = json.loads(run.stdout)
            (work / f"{pair:02d}-{runtime}.json").write_text(json.dumps(data) + "\n", encoding="utf-8")
            sample = metrics(data, parameters, runtime == "xray")
            if pair:
                samples[runtime].append(sample)
    files = "main.xr xray.toml pause.c reference.go main.c xray-mixed go-mixed".split()
    report = {"status": "mixed-load diagnostic", "parameters": parameters, "workers": args.workers,
              "platform": platform.platform(), "xray": json.loads(invoke([xray, "--version", "--json"], work).stdout),
              "go": invoke(["go", "version"], work).stdout.strip(),
              "build": (c.stdout + c.stderr + built.stdout + built.stderr).splitlines(),
              "sha256": {"compiler": digest(xray), **{name: digest(work / name) for name in files}},
              "samples": samples, "median": {name: {key: statistics.median(row[key] for row in rows)
                                                for key in rows[0]} for name, rows in samples.items()}}
    (work / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report["median"], indent=2))


if __name__ == "__main__":
    main()
