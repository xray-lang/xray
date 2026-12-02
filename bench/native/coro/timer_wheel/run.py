"""Compare stealable timer wheel layouts with the same wait records and workloads."""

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
import sys
import tempfile

HERE = Path(__file__).resolve().parent
WIDTHS = ("64", "256", "1024")
CASES = ("beam", *WIDTHS, "go", "clock")
METRICS = ("set_cancel_ns", "all_expire_ns_per_timer", "next_cached_ns",
           "next_after_cancel_ns", "busy_owner_p99_ns")
FOOTPRINT = ("worker_bytes", "wait_record_bytes")


def run(command, **kwargs):
    return subprocess.run(command, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, errors="replace", timeout=120, **kwargs)


def tools_and_build(directory, cxx, go):
    compiler = shutil.which(cxx)
    go = shutil.which(go)
    if not compiler or not go:
        raise ValueError("the selected C++ compiler and Go toolchain must both be on PATH")
    suffix = ".exe" if os.name == "nt" else ""
    bench = directory / ("wheels" + suffix)
    reference = directory / ("timers-go" + suffix)
    if Path(compiler).stem.lower() in ("cl", "clang-cl"):
        flags = ["/nologo", "/O2", "/EHsc", "/std:c++20"]
        command = [compiler, *flags, str(HERE / "benchmark.cpp"), "/Fe:" + str(bench)]
        version = run([compiler, "/?"])
    else:
        flags = ["-std=c++20", "-O2", "-pthread"]
        command = [compiler, *flags, str(HERE / "benchmark.cpp"), "-o", str(bench)]
        version = run([compiler, "--version"])
    run(command, cwd=directory)
    go_env = dict(os.environ, GOTOOLCHAIN="local")
    run([go, "build", "-trimpath", "-o", str(reference), str(HERE / "go_timer.go")],
        cwd=directory, env=go_env)
    return bench, reference, {
        "cxx": compiler, "cxx_flags": flags,
        "cxx_version": (version.stderr.strip() or version.stdout.strip()).splitlines()[0],
        "go": go, "go_version": run([go, "version"], env=go_env).stdout.strip(),
    }


def checked_sample(executable, args, keys):
    row = json.loads(run([str(executable), *args]).stdout)
    if set(row) != set(keys) or any(not isinstance(v, (int, float)) or not math.isfinite(v)
                                     or v <= 0 for v in row.values()):
        raise ValueError(f"invalid timer sample for {args}: {row}")
    return row


def measure(directory, args):
    rounds = args.rounds if args.rounds is not None else (1 if args.quick else 5)
    if rounds < (1 if args.quick else 5):
        raise ValueError("use at least five measured rounds, or --quick for correctness")
    bench, go, toolchain = tools_and_build(directory, args.cxx, args.go)
    samples = {case: [] for case in CASES}
    order = []
    for i in range(rounds):
        rotation = i % len(CASES)
        sequence = CASES[rotation:] + CASES[:rotation]
        order.append(sequence)
        for case in sequence:
            if case == "go":
                row = checked_sample(go, ["1000" if args.quick else "1000000"], METRICS[:1])
            elif case == "clock":
                row = checked_sample(bench, [case] + (["--quick"] if args.quick else []),
                                     ("busy_owner_p99_ns",))
            else:
                row = checked_sample(bench, [case] + (["--quick"] if args.quick else []),
                                     METRICS + FOOTPRINT)
            samples[case].append(row)
    medians = {case: {key: statistics.median(row[key] for row in rows)
                      for key in rows[0]} for case, rows in samples.items()}
    ratios = {case: {key: medians[case][key] / medians["beam"][key] for key in METRICS}
              for case in WIDTHS}
    return {
        "mode": "quick-correctness" if args.quick else "measurement",
        "host": platform.platform(), "machine": platform.machine(), "toolchain": toolchain,
        "source_sha256": {name: hashlib.sha256((HERE / name).read_bytes()).hexdigest()
                          for name in ("benchmark.cpp", "wheel.hpp", "go_timer.go", "run.py")},
        "order": order, "samples": samples, "medians": medians,
        "time_ratio_to_beam": ratios,
        "within_10_percent_on_this_host": None if args.quick else
            [case for case, times in ratios.items() if max(times.values()) <= 1.10],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "cl" if os.name == "nt" else "c++"))
    parser.add_argument("--go", default="go")
    parser.add_argument("--rounds", type=int)
    parser.add_argument("--quick", action="store_true")
    parser.add_argument("--output", type=Path, help="write JSON to a new file; default: stdout")
    args = parser.parse_args()
    if args.output and args.output.exists():
        parser.error(f"output already exists: {args.output}")
    try:
        with tempfile.TemporaryDirectory(prefix="xray-timer-wheel-") as temp:
            result = measure(Path(temp), args)
        encoded = json.dumps(result, indent=2, allow_nan=False) + "\n"
        if args.output:
            with args.output.open("x", encoding="utf-8") as output:
                output.write(encoded)
        else:
            sys.stdout.write(encoded)
    except subprocess.CalledProcessError as error:
        sys.stderr.write(error.stdout + error.stderr)
        raise


if __name__ == "__main__":
    main()
