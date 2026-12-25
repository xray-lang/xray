#!/usr/bin/env python3
"""Exercise hosted pipe blocking, and POSIX FIFO capacity and exhaustion."""

from contextlib import ExitStack
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import host_blocking as host


# The guest compiles its program before it can publish a marker; under a
# sanitizer on a loaded host that alone can take several seconds. The limits
# only bound a hang: what the cases check is the order of the events.
WAIT_SECONDS = 60


def wait_marker(child, marker, timeout=WAIT_SECONDS):
    deadline = time.monotonic() + timeout
    while not marker.exists():
        if child.poll() is not None:
            raise AssertionError((marker.name, child.returncode, child.communicate()))
        if time.monotonic() >= deadline:
            raise TimeoutError(f"guest did not publish {marker.name}")
        time.sleep(0.002)


def run_case(command, directory, plan):
    directory.mkdir()
    with host.prepare(plan, directory, os.environ) as fixture:
        with subprocess.Popen(command, cwd=directory, env=fixture.env, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True, encoding="utf-8", errors="strict") as child:
            try:
                fixture.transfer(lambda name: wait_marker(child, directory / name))
                stdout, stderr = child.communicate(timeout=WAIT_SECONDS)
                assert (child.returncode, stdout, stderr) == (0, plan.stdout.decode("ascii"), ""), (
                    command, stdout, stderr)
                fixture.finish()
                return fixture.proof
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=5)


# A read from an empty FIFO hands its only processor over at once: the task
# it spawned just before runs within the limit, not after the monitor's
# period. Starting the thread that takes the processor over is part of that
# time, and a loaded host only ever adds to it, so the best of a few runs is
# what the limit bounds.
LATENCY_ATTEMPTS = 3


def best_peer_latency(command, directory, limit_ns):
    directory.mkdir()
    samples = []
    for attempt in range(LATENCY_ATTEMPTS):
        samples.append(run_case(command, directory / str(attempt), host.case("peer_latency"))["waited_ns"])
        if samples[-1] < limit_ns:
            return samples[-1]
    raise AssertionError((command, samples, limit_ns))


def open_position():
    """Where the io module asks the host for a file."""
    source = Path(__file__).resolve().parents[2] / "stdlib/io/io.xr"
    (line, text), = ((n, text) for n, text in enumerate(source.read_text(encoding="utf-8").splitlines(), 1)
                     if "__fileOpen(path.toString())" in text)
    return f"{line}:{text.index('__fileOpen(') + 1}"


def run_capacity(command, directory, grow=False, full_stderr=False):
    directory.mkdir()
    plan = host.case("capacity") if grow else host.EXHAUST
    with host.prepare(plan, directory, os.environ) as fixture, ExitStack() as descriptors:
        stderr_target = subprocess.PIPE
        if full_stderr:
            read_end, stderr_target = os.pipe()
            descriptors.callback(os.close, read_end)
            descriptors.callback(os.close, stderr_target)
            os.set_blocking(stderr_target, False)
            assert host.fill_pipe(stderr_target) > 0
            os.set_blocking(stderr_target, True)
        deadline = time.monotonic() + 30
        with subprocess.Popen(command, cwd=directory, env=fixture.env, stdout=subprocess.PIPE,
                              stderr=stderr_target, text=True, encoding="utf-8", errors="strict") as child:
            def wait(name):
                # Source preparation is outside the runtime stall window.
                remaining = deadline - time.monotonic()
                wait_marker(child, directory / name, remaining if name == "started" else min(5, remaining))

            try:
                fixture.transfer(wait)
                stdout, stderr = child.communicate(timeout=min(5, deadline - time.monotonic()))
                if grow:
                    assert (child.returncode, stdout, stderr) == (0, plan.stdout.decode("ascii"), ""), (
                        command, stdout, stderr)
                else:
                    assert (child.returncode, stdout) == (1, "") and not (directory / "progress").exists(), (
                        command, stdout, stderr)
                    if not full_stderr:
                        diagnostic = (
                            r"\[Fatal\] E0704: blocking call thread limit exhausted \(2 blocked, "
                            r"1 tasks waiting, limit 1\)\n  2 stopped in __fileOpen at [^\n]*io\.xr:" + open_position() + r"\n"
                        )
                        assert re.fullmatch(diagnostic, stderr), (command, stderr)
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=5)


def run_main_backpressure(command, directory):
    directory.mkdir()
    plan = host.case("main_backpressure")
    with host.prepare(plan, directory, os.environ) as fixture:
        try:
            result = subprocess.run(command, cwd=directory, env=fixture.env, capture_output=True,
                                    text=True, timeout=WAIT_SECONDS, encoding="utf-8", errors="strict")
        except subprocess.TimeoutExpired as failure:
            raise AssertionError((command, "main task did not release blocked workers",
                                  failure.stdout, failure.stderr)) from failure
        assert (result.returncode, result.stdout, result.stderr) == (0, plan.stdout.decode("ascii"), ""), (
            command, result.returncode, result.stdout, result.stderr)


def main():
    binary, fixtures = (Path(value).resolve() for value in sys.argv[1:])
    # Sanitizer builds are Debug builds and start threads too slowly for the
    # 1 ms bound of a Release build.
    version = subprocess.run([binary, "--version", "--json"], capture_output=True, text=True, timeout=30, encoding="utf-8", errors="strict")
    assert version.returncode == 0, (version.stdout, version.stderr)
    release = json.loads(version.stdout).get("buildProfile") == "Release"
    latency_limit_ns = 1000000 if release else 50000000
    with tempfile.TemporaryDirectory(prefix="xray-host-blocking-") as directory:
        work = Path(directory)
        if os.name == "nt":
            source = fixtures / "windows_read.xr"
            product = work / "read.exe"
            built = subprocess.run([binary, "build", source, "-o", product],
                                   capture_output=True, text=True, timeout=30, encoding="utf-8", errors="strict")
            assert built.returncode == 0, (built.stdout, built.stderr)
            for workers in (1, 2):
                run_case([binary, "run", source], work / f"read-vm-{workers}", host.case("windows_read", workers))
                run_case([product], work / f"read-native-{workers}", host.case("windows_read", workers))
            print("PASS File.read allowed VM and native peer progress before Windows pipe release")
            return

        for operation in ("read", "write"):
            source = fixtures / f"{operation}.xr"
            product = work / operation
            built = subprocess.run([binary, "build", source, "-o", product], capture_output=True, text=True, timeout=30, encoding="utf-8", errors="strict")
            assert built.returncode == 0, (built.stdout, built.stderr)
            for workers in (1, 2):
                run_case([binary, "run", source], work / f"{operation}-vm-{workers}", host.case(operation, workers))
                run_case([product], work / f"{operation}-native-{workers}", host.case(operation, workers))
            print(f"PASS File.{operation} allowed VM and native peer progress before FIFO release")

        source = fixtures / "peer_latency.xr"
        product = work / "peer-latency"
        built = subprocess.run([binary, "build", source, "-o", product], capture_output=True, text=True, timeout=30, encoding="utf-8", errors="strict")
        assert built.returncode == 0, (built.stdout, built.stderr)
        for mode, command in (("vm", [binary, "run", source]), ("native", [product])):
            waited = best_peer_latency(command, work / f"peer-latency-{mode}", latency_limit_ns)
            print(f"PASS {mode} ran a peer {waited} ns after an empty FIFO read on one worker")

        source = fixtures / "capacity.xr"
        product = work / "capacity"
        built = subprocess.run([binary, "build", source, "-o", product], capture_output=True, text=True, timeout=30, encoding="utf-8", errors="strict")
        assert built.returncode == 0, (built.stdout, built.stderr)
        for mode, command in (("vm", [binary, "run", source]), ("native", [product])):
            run_capacity(command, work / f"grow-{mode}", grow=True)
            run_capacity(command, work / f"exhaust-{mode}")
            run_capacity(command, work / f"full-stderr-{mode}", full_stderr=True)
            print(f"PASS {mode} grew after a stall and bounded exit at the ceiling with readable or full stderr")

        source = fixtures / "main_backpressure.xr"
        product = work / "main-backpressure"
        built = subprocess.run([binary, "build", source, "-o", product], capture_output=True, text=True, timeout=30, encoding="utf-8", errors="strict")
        assert built.returncode == 0, (built.stdout, built.stderr)
        run_main_backpressure([binary, "run", source], work / "main-backpressure-vm")
        run_main_backpressure([product], work / "main-backpressure-native")
        print("PASS main tasks released saturated workers in VM and native")


if __name__ == "__main__":
    main()
