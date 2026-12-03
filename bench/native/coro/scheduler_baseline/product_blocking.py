"""Check whether a queued task proceeds during a real blocking file open."""

import argparse
import errno
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
import time

from run import HERE, ROOT, digest


def run_checked(args, cwd):
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True, check=True, timeout=30)


def check_running(child, deadline, reason):
    if child.poll() is not None:
        stdout, stderr = child.communicate()
        raise RuntimeError(f"{reason}: child exited {child.returncode}: {stdout!r} {stderr!r}")
    if time.monotonic_ns() >= deadline:
        raise TimeoutError(reason)


def observe(command, directory, workers, hold_ns):
    fifo = directory / "data.fifo"
    started = directory / "entered"
    progress = directory / "progress"
    os.mkfifo(fifo)
    environment = dict(os.environ, XRAY_WORKERS=str(workers), GOMAXPROCS=str(workers), NO_COLOR="1")
    with subprocess.Popen(command, cwd=directory, env=environment, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True) as child:
        try:
            deadline = time.monotonic_ns() + 5_000_000_000
            while not started.exists():
                check_running(child, deadline, "the blocking task did not enter")
                time.sleep(0.001)
            if progress.exists():
                raise RuntimeError("the unrelated task reported progress before the observation window")
            (directory / "observe").touch(exist_ok=False)
            entry_observed = time.monotonic_ns()
            release_at = entry_observed + hold_ns
            while time.monotonic_ns() < release_at:
                check_running(child, deadline, "the child did not remain blocked")
                time.sleep(0.001)
            progressed = progress.exists()
            while True:
                check_running(child, deadline, "no reader reached the FIFO")
                try:
                    writer = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
                except OSError as exc:
                    if exc.errno != errno.ENXIO:
                        raise
                    time.sleep(0.001)
                else:
                    os.close(writer)
                    break
            held = time.monotonic_ns() - entry_observed
            stdout, stderr = child.communicate(timeout=5)
            if child.returncode or stdout != "42\n" or stderr or not progress.exists():
                raise RuntimeError(f"unexpected completion: {child.returncode} {stdout!r} {stderr!r}")
            return {"held_ns": held, "progress_before_release": progressed, "stdout": stdout}
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--go", default="go")
    parser.add_argument("--hold-ms", type=int, default=120)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--require-progress", action="store_true")
    args = parser.parse_args()
    if not hasattr(os, "mkfifo"):
        parser.error("this product comparison requires POSIX FIFOs")
    if not 50 <= args.hold_ms <= 1_000 or args.rounds < 1:
        parser.error("use a hold of 50 to 1000 ms and at least one round")

    source = HERE / "product_blocking.xr"
    go_source = HERE / "blocking_control/main.go"
    xray = args.build.resolve() / "xray"
    go = shutil.which(args.go)
    if not go:
        parser.error(f"Go toolchain not found: {args.go}")
    with tempfile.TemporaryDirectory(prefix="xray-blocking-") as temporary:
        directory = Path(temporary)
        native = directory / "xray-product"
        native_receipt = run_checked([xray, "build", "-v", source, "-o", native], directory).stderr
        control = directory / "go-control"
        run_checked([go, "build", "-o", control, go_source], directory)
        report = {
            "platform": platform.platform(),
            "xray": json.loads(run_checked([xray, "--version", "--json"], directory).stdout),
            "go": run_checked([go, "version"], directory).stdout.strip(),
            "requested_hold_ms": args.hold_ms,
            "native_build": native_receipt.splitlines(),
            "sha256": {name: digest(file) for name, file in (("xray_source", source), ("go_source", go_source),
                       ("xray_compiler", xray), ("native_program", native), ("go_control", control))},
            "runs": [],
        }
        commands = {"vm": [xray, "run", source], "native": [native], "go": [control]}
        for turn in range(args.rounds):
            for workers in (1, 8):
                order = list(commands)
                first = (turn + workers) % len(order)
                for engine in order[first:] + order[:first]:
                    with tempfile.TemporaryDirectory(dir=directory) as working:
                        result = observe(commands[engine], Path(working), workers, args.hold_ms * 1_000_000)
                    report["runs"].append({"engine": engine, "workers": workers, "round": turn + 1, **result})
        report["go_control_passed"] = all(r["progress_before_release"] for r in report["runs"] if r["engine"] == "go")
        report["xray_progress_passed"] = all(r["progress_before_release"] for r in report["runs"] if r["engine"] != "go")
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        if not report["go_control_passed"]:
            raise SystemExit("The Go control did not make progress before the writer released the FIFO")
        if args.require_progress and not report["xray_progress_passed"]:
            raise SystemExit("An Xray task did not make progress before the writer released the FIFO")


if __name__ == "__main__":
    main()
