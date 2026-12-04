"""Compare 100,000 actual timer expirations in native Xray and Go."""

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
from run import CASES, HERE, ROOT, digest, prepare_go


CASE = CASES["sleep"]
SOURCE = HERE / "product_sleep.xr"


def product(executable, arguments, environment):
    _, proc = product_run([executable, *arguments], environment)
    if proc.stderr:
        raise ValueError(f"{executable}: {proc.stderr}")
    completed, elapsed_ns = map(int, proc.stdout.splitlines())
    if completed != CASE.size or elapsed_ns < 100_000_000:
        raise ValueError(f"{executable} returned invalid timer observations: {proc.stdout!r}")
    return {"checksum": completed, "elapsed_ns": elapsed_ns}


def go_sample(executable, environment):
    _, proc = product_run([executable, CASE.work, str(CASE.size)], environment)
    if proc.stderr:
        raise ValueError(f"Go wrote to stderr: {proc.stderr}")
    sample = json.loads(proc.stdout)
    requested = environment.get("GOMAXPROCS")
    if requested is not None and sample["details"]["gomaxprocs"] != int(requested):
        raise ValueError(f"unexpected Go parallelism: {sample}")
    if sample["checksum"] != CASE.size or sample["unit"] != CASE.unit or sample["value"] < 100_000_000:
        raise ValueError(f"invalid Go timer observations: {sample}")
    return {"checksum": sample["checksum"], "elapsed_ns": sample["value"],
            "gomaxprocs": sample["details"]["gomaxprocs"]}


def prepare_product(build, directory, environment):
    directory.mkdir()
    compiler = (build / ("xray" + EXEC_SUFFIX)).resolve()
    program = directory / ("product-sleep" + EXEC_SUFFIX)
    generated = directory / "product-sleep.c"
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
    if args.workers:
        environment.update(XRAY_WORKERS=str(args.workers), GOMAXPROCS=str(args.workers))
    native, report["product"] = prepare_product(args.build, directory / "product", environment)
    programs = {"native": native}
    if args.baseline_build:
        baseline, report["baseline"] = prepare_product(args.baseline_build, directory / "baseline", environment)
        programs["baseline"] = baseline
    go, report["go_toolchain"], sources = prepare_go(args.go, directory)
    report["go_sha256"] = digest(go)
    report["source_sha256"].update({source.name: digest(source) for source in sources})
    labels = [*programs, "go"]
    for index in range(args.samples + 1):
        offset = index % len(labels)
        rows = {}
        for label in labels[offset:] + labels[:offset]:
            rows[label] = go_sample(go, environment) if label == "go" else product(programs[label], [], environment)
        if index:
            report["rounds"].append(rows)
    medians = {label: statistics.median(row[label]["elapsed_ns"] for row in report["rounds"]) for label in labels}
    report["median_ns"] = medians
    report["native_over_go"] = medians["native"] / medians["go"]
    report["go_gate"] = "pass" if report["native_over_go"] <= 1 else "fail"
    if args.baseline_build:
        report["paired_native_over_baseline"] = statistics.median(
            row["native"]["elapsed_ns"] / row["baseline"]["elapsed_ns"] for row in report["rounds"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--baseline-build", type=Path)
    parser.add_argument("--go", default="go")
    parser.add_argument("--workers", type=int, choices=(1, 8), help="default uses both runtimes' normal worker counts")
    parser.add_argument("--samples", type=int, default=7)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.samples < 5:
        parser.error("at least five scored rounds are required")
    report = {"started_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(), "host": platform.platform(),
              "requested_workers": args.workers, "tasks": CASE.size, "sleep_ms": 100, "warmup_rounds": 1,
              "clock": "in-process monotonic ns from first spawn through all completions",
              "source_sha256": {p.name: digest(p) for p in (SOURCE, Path(__file__), HERE / "run.py")}, "rounds": []}
    try:
        with tempfile.TemporaryDirectory(prefix="xray-product-sleep-") as folder:
            measure(args, Path(folder).resolve(), report)
        report["status"] = "measured"
    except (ValueError, KeyError, OSError, subprocess.SubprocessError) as error:
        report.update(status="failed", error=str(error))
        raise
    finally:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(json.dumps(report["median_ns"]), f"native/Go {report['native_over_go']:.3f}")


if __name__ == "__main__":
    main()
