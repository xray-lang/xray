"""Compare the p99 of allocation-heavy concurrent work in native Xray and Go.

Both run 32 workers that together allocate 131,072 16 KiB buffers, write
each page of every buffer and keep each worker's last 32 buffers. A sample
times one allocation, its page writes and its insertion in the ring. The
score is the nearest-rank p99 of all samples, as the Go reference reports it.
"""

import argparse
import datetime
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import tempfile

from product_ping import EXEC_SUFFIX, product_run
from run import CASES, HERE, ROOT, digest, expected, prepare_go


CASE = CASES["alloc"]
SOURCE = HERE / "product_alloc.xr"
WORKERS = 32


def p99(samples):
    ordered = sorted(samples)
    return ordered[len(ordered) - 1 - len(ordered) // 100]


def product(executable, arguments, environment):
    _, proc = product_run([executable, *arguments], environment)
    if proc.stderr:
        raise ValueError(f"{executable}: {proc.stderr}")
    values = [int(line) for line in proc.stdout.split()]
    per_worker = CASE.size // WORKERS + 1
    if len(values) != WORKERS * per_worker:
        raise ValueError(f"{executable} printed {len(values)} values")
    samples, checksum = [], 0
    for worker in range(WORKERS):
        block = values[worker * per_worker:(worker + 1) * per_worker]
        samples += block[:-1]
        checksum += block[-1]
    if checksum != expected(CASE.work, CASE.size) or min(samples) < 0:
        raise ValueError(f"{executable} returned invalid allocation samples, checksum {checksum}")
    return {"checksum": checksum, "p99_ns": p99(samples), "median_sample_ns": statistics.median(samples)}


def go_sample(executable, environment):
    _, proc = product_run([executable, CASE.work, str(CASE.size)], environment)
    if proc.stderr:
        raise ValueError(f"Go wrote to stderr: {proc.stderr}")
    sample = json.loads(proc.stdout)
    if sample["checksum"] != expected(CASE.work, CASE.size) or sample["unit"] != CASE.unit:
        raise ValueError(f"invalid Go allocation result: {sample}")
    return {"checksum": sample["checksum"], "p99_ns": sample["value"], "details": sample["details"]}


def prepare_product(build, directory, environment):
    directory.mkdir()
    compiler = (build / ("xray" + EXEC_SUFFIX)).resolve()
    program = directory / ("product-alloc" + EXEC_SUFFIX)
    generated = directory / "product-alloc.c"
    _, version = product_run([compiler, "--version", "--json"])
    vm = product(compiler, ["run", SOURCE], environment)
    product_run([compiler, "build", "-c", SOURCE, "-o", generated])
    _, build_log = product_run([compiler, "build", "-v", SOURCE, "-o", program])
    return program, {"identity": json.loads(version.stdout), "compiler_sha256": digest(compiler),
                     "native_sha256": digest(program), "generated_c_sha256": digest(generated),
                     "native_build": (build_log.stdout + build_log.stderr).splitlines(), "vm_control": vm}


def measure(args, directory, report):
    environment = os.environ.copy()
    for key in ("GOMAXPROCS", "XRAY_WORKERS"):
        environment.pop(key, None)
    native, report["product"] = prepare_product(args.build, directory / "product", environment)
    go, report["go_toolchain"], sources = prepare_go(args.go, directory)
    report["go_sha256"] = digest(go)
    report["source_sha256"].update({source.name: digest(source) for source in sources})
    labels = ["native", "go"]
    for index in range(args.samples + 1):
        rows = {}
        for label in (labels if index % 2 == 0 else labels[::-1]):
            rows[label] = go_sample(go, environment) if label == "go" else product(native, [], environment)
        if index:
            report["rounds"].append(rows)
    medians = {label: statistics.median(row[label]["p99_ns"] for row in report["rounds"]) for label in labels}
    report["median_p99_ns"] = medians
    report["native_over_go"] = medians["native"] / medians["go"]
    report["go_gate"] = "pass" if report["native_over_go"] <= 1 else "fail"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--go", default="go")
    parser.add_argument("--samples", type=int, default=7)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.samples < 5:
        parser.error("at least five scored rounds are required")
    report = {"started_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(), "host": platform.platform(),
              "allocations": CASE.size, "workers": WORKERS, "buffer_bytes": 16384, "warmup_rounds": 1,
              "clock": "time.nanos in Xray, the Go reference's latency clock in Go",
              "source_sha256": {p.name: digest(p) for p in (SOURCE, Path(__file__), HERE / "run.py")}, "rounds": []}
    try:
        with tempfile.TemporaryDirectory(prefix="xray-product-alloc-") as folder:
            measure(args, Path(folder).resolve(), report)
        report["status"] = "measured"
    except (ValueError, KeyError, OSError, subprocess.SubprocessError) as error:
        report.update(status="failed", error=str(error))
        raise
    finally:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(json.dumps(report["median_p99_ns"]), f"native/Go {report['native_over_go']:.3f}")


if __name__ == "__main__":
    main()
