#!/usr/bin/env python3
"""Exercise hosted FIFO blocking, replacement capacity and exhaustion."""

import os
from contextlib import ExitStack
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time


def wait_marker(child, marker):
    deadline = time.monotonic() + 5
    while not marker.exists():
        if child.poll() is not None:
            raise AssertionError((marker.name, child.returncode, child.communicate()))
        if time.monotonic() >= deadline:
            raise TimeoutError(f"guest did not publish {marker.name}")
        time.sleep(0.002)


def fill_pipe(descriptor):
    total = 0
    for chunk in (b"Z" * 4096, b"Z"):
        while True:
            try:
                written = os.write(descriptor, chunk)
                assert written > 0
                total += written
            except BlockingIOError:
                break
    return total


def run_case(command, directory, operation):
    directory.mkdir()
    fifo = directory / "data.fifo"
    os.mkfifo(fifo)
    # Keeping both directions open makes open independent of the transfer.
    env = dict(os.environ, XRAY_WORKERS="1", NO_COLOR="1")
    with ExitStack() as descriptors:
        reader = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
        descriptors.callback(os.close, reader)
        writer = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
        descriptors.callback(os.close, writer)
        original = fill_pipe(writer) if operation == "write" else 0
        with subprocess.Popen(command, cwd=directory, env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as child:
            try:
                wait_marker(child, directory / "entered")
                time.sleep(0.05)
                (directory / "observe").touch()
                wait_marker(child, directory / "progress")
                if operation == "read":
                    assert os.write(writer, b"A") == 1
                else:
                    while original:
                        chunk = os.read(reader, min(original, 4096))
                        assert chunk == b"Z" * len(chunk) and chunk
                        original -= len(chunk)
                expected = "65\n1\n" if operation == "read" else "1\n1\n"
                stdout, stderr = child.communicate(timeout=5)
                assert (child.returncode, stdout, stderr) == (0, expected, ""), (command, stdout, stderr)
                if operation == "write":
                    assert os.read(reader, 1) == b"A"
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=5)


def run_capacity(command, directory, grow=False, full_stderr=False):
    directory.mkdir()
    fifo = directory / "data.fifo"
    marker = directory / "progress"
    os.mkfifo(fifo)
    env = dict(os.environ, XRAY_WORKERS="1", XRAY_BLOCKING_THREADS="1",
               XRAY_BLOCKING_THREADS_MAX="2" if grow else "1", NO_COLOR="1")
    with ExitStack() as descriptors:
        stderr_target = subprocess.PIPE
        if full_stderr:
            read_end, stderr_target = os.pipe()
            descriptors.callback(os.close, read_end)
            descriptors.callback(os.close, stderr_target)
            os.set_blocking(stderr_target, False)
            assert fill_pipe(stderr_target) > 0
            os.set_blocking(stderr_target, True)
        with subprocess.Popen(command, cwd=directory, env=env, stdout=subprocess.PIPE,
                              stderr=stderr_target, text=True) as child:
            try:
                if grow:
                    wait_marker(child, marker)
                    writer = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
                    descriptors.callback(os.close, writer)
                stdout, stderr = child.communicate(timeout=5)
                if grow:
                    assert (child.returncode, stdout, stderr) == (0, "3\n", ""), (command, stdout, stderr)
                else:
                    assert (child.returncode, stdout) == (1, "") and not marker.exists(), (command, stdout, stderr)
                    if not full_stderr:
                        diagnostic = (
                            r"\[Fatal\] E0704: blocking call thread limit exhausted \(2 blocked, "
                            r"1 tasks waiting, limit 1\)\n  2 stopped in __fileOpen at [^\n]*io\.xr:52:23\n"
                        )
                        assert re.fullmatch(diagnostic, stderr), (command, stderr)
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=5)


def main():
    binary, fixtures = (Path(value).resolve() for value in sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="xray-host-blocking-") as directory:
        work = Path(directory)
        for operation in ("read", "write"):
            source = fixtures / f"{operation}.xr"
            product = work / operation
            built = subprocess.run([binary, "build", source, "-o", product], capture_output=True, text=True, timeout=30)
            assert built.returncode == 0, (built.stdout, built.stderr)
            run_case([binary, "run", source], work / f"{operation}-vm", operation)
            run_case([product], work / f"{operation}-native", operation)
            print(f"PASS File.{operation} allowed VM and native peer progress before FIFO release")

        source = fixtures / "capacity.xr"
        product = work / "capacity"
        built = subprocess.run([binary, "build", source, "-o", product], capture_output=True, text=True, timeout=30)
        assert built.returncode == 0, (built.stdout, built.stderr)
        for mode, command in (("vm", [binary, "run", source]), ("native", [product])):
            run_capacity(command, work / f"grow-{mode}", grow=True)
            run_capacity(command, work / f"exhaust-{mode}")
            run_capacity(command, work / f"full-stderr-{mode}", full_stderr=True)
            print(f"PASS {mode} grew after a stall and bounded exit at the ceiling with readable or full stderr")


if __name__ == "__main__":
    main()
