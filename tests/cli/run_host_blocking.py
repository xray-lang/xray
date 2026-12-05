#!/usr/bin/env python3
"""Exercise hosted pipe blocking, and POSIX FIFO capacity and exhaustion."""

from contextlib import ExitStack, contextmanager
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import uuid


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


@contextmanager
def windows_pipe():
    import ctypes
    from ctypes import wintypes

    pipe_access_outbound = 0x00000002
    first_pipe_instance = 0x00080000
    pipe_nowait = 0x00000001
    pipe_reject_remote_clients = 0x00000008
    error_pipe_connected = 535
    error_pipe_listening = 536
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)

    create = kernel.CreateNamedPipeW
    create.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD,
                       wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p]
    create.restype = wintypes.HANDLE
    connect = kernel.ConnectNamedPipe
    connect.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    connect.restype = wintypes.BOOL
    write = kernel.WriteFile
    write.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
                      ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p]
    write.restype = wintypes.BOOL
    close = kernel.CloseHandle
    close.argtypes = [wintypes.HANDLE]
    close.restype = wintypes.BOOL

    name = rf"\\.\pipe\xray-host-blocking-{uuid.uuid4().hex}"
    # The server never waits in ConnectNamedPipe or WriteFile. CreateFileW
    # opens the guest end in blocking mode independently of the server mode.
    handle = create(name, pipe_access_outbound | first_pipe_instance,
                    pipe_nowait | pipe_reject_remote_clients, 1, 4096, 0, 0, None)
    if handle == ctypes.c_void_p(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())

    def release():
        if not connect(handle, None):
            error = ctypes.get_last_error()
            if error != error_pipe_connected:
                raise ctypes.WinError(error)
        payload = ctypes.create_string_buffer(b"A")
        count = wintypes.DWORD()
        if not write(handle, payload, 1, ctypes.byref(count), None):
            raise ctypes.WinError(ctypes.get_last_error())
        assert count.value == 1, count.value

    try:
        if not connect(handle, None):
            error = ctypes.get_last_error()
            if error != error_pipe_listening:
                raise ctypes.WinError(error)
        yield name, release
    finally:
        if not close(handle):
            raise ctypes.WinError(ctypes.get_last_error())


def blocking_environment(workers):
    env = dict(os.environ, XRAY_WORKERS=str(workers), NO_COLOR="1")
    if workers == 2:
        env.update(XRAY_BLOCKING_THREADS="1", XRAY_BLOCKING_THREADS_MAX="1")
    return env


def run_windows_read(command, directory, workers):
    directory.mkdir()
    with windows_pipe() as (pipe_name, release):
        env = dict(blocking_environment(workers), XRAY_TEST_READ_PIPE=pipe_name)
        with subprocess.Popen(command, cwd=directory, env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as child:
            try:
                wait_marker(child, directory / "progress")
                release()
                stdout, stderr = child.communicate(timeout=WAIT_SECONDS)
                assert (child.returncode, stdout, stderr) == (0, "65\n1\n", ""), (command, stdout, stderr)
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=5)


def run_case(command, directory, operation, workers):
    directory.mkdir()
    fifo = directory / "data.fifo"
    os.mkfifo(fifo)
    # Keeping both directions open makes open independent of the transfer.
    env = blocking_environment(workers)
    with ExitStack() as descriptors:
        reader = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
        descriptors.callback(os.close, reader)
        writer = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
        descriptors.callback(os.close, writer)
        original = fill_pipe(writer) if operation == "write" else 0
        with subprocess.Popen(command, cwd=directory, env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as child:
            try:
                wait_marker(child, directory / "progress")
                if operation == "read":
                    assert os.write(writer, b"A") == 1
                else:
                    while original:
                        chunk = os.read(reader, min(original, 4096))
                        assert chunk == b"Z" * len(chunk) and chunk
                        original -= len(chunk)
                expected = "65\n1\n" if operation == "read" else "1\n1\n"
                stdout, stderr = child.communicate(timeout=WAIT_SECONDS)
                assert (child.returncode, stdout, stderr) == (0, expected, ""), (command, stdout, stderr)
                if operation == "write":
                    assert os.read(reader, 1) == b"A"
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=5)


def run_peer_latency(command, directory):
    """Returns how long after its spawn the peer of a task blocked in a read
    from an empty FIFO started on one worker."""
    directory.mkdir()
    fifo = directory / "data.fifo"
    os.mkfifo(fifo)
    env = dict(os.environ, XRAY_WORKERS="1", NO_COLOR="1")
    with ExitStack() as descriptors:
        reader = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
        descriptors.callback(os.close, reader)
        writer = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
        descriptors.callback(os.close, writer)
        with subprocess.Popen(command, cwd=directory, env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as child:
            try:
                wait_marker(child, directory / "progress")
                assert os.write(writer, b"A") == 1
                stdout, stderr = child.communicate(timeout=WAIT_SECONDS)
                assert (child.returncode, stdout, stderr) == (0, "1\n", ""), (command, stdout, stderr)
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=5)
    waited = int((directory / "progress").read_text())
    assert waited >= 0, (command, waited)
    return waited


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
        samples.append(run_peer_latency(command, directory / str(attempt)))
        if samples[-1] < limit_ns:
            return samples[-1]
    raise AssertionError((command, samples, limit_ns))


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
        deadline = time.monotonic() + 30
        with subprocess.Popen(command, cwd=directory, env=env, stdout=subprocess.PIPE,
                              stderr=stderr_target, text=True) as child:
            try:
                # Source preparation is outside the runtime stall window.
                wait_marker(child, directory / "started", deadline - time.monotonic())
                if grow:
                    wait_marker(child, marker, min(5, deadline - time.monotonic()))
                    writer = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
                    descriptors.callback(os.close, writer)
                stdout, stderr = child.communicate(timeout=min(5, deadline - time.monotonic()))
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


def run_main_backpressure(command, directory):
    directory.mkdir()
    os.mkfifo(directory / "first.fifo")
    os.mkfifo(directory / "second.fifo")
    env = dict(os.environ, XRAY_WORKERS="1", XRAY_BLOCKING_THREADS="1",
               XRAY_BLOCKING_THREADS_MAX="1", NO_COLOR="1")
    try:
        result = subprocess.run(command, cwd=directory, env=env, capture_output=True, text=True, timeout=WAIT_SECONDS)
    except subprocess.TimeoutExpired as failure:
        raise AssertionError((command, "main task did not release blocked workers", failure.stdout, failure.stderr)) from failure
    assert (result.returncode, result.stdout, result.stderr) == (0, "1\n2\n3\n3\n", ""), (
        command, result.returncode, result.stdout, result.stderr)


def main():
    binary, fixtures = (Path(value).resolve() for value in sys.argv[1:])
    # Sanitizer builds are Debug builds and start threads too slowly for the
    # 1 ms bound of a Release build.
    version = subprocess.run([binary, "--version", "--json"], capture_output=True, text=True, timeout=30)
    assert version.returncode == 0, (version.stdout, version.stderr)
    release = json.loads(version.stdout).get("buildProfile") == "Release"
    latency_limit_ns = 1000000 if release else 50000000
    with tempfile.TemporaryDirectory(prefix="xray-host-blocking-") as directory:
        work = Path(directory)
        if os.name == "nt":
            source = fixtures / "windows_read.xr"
            product = work / "read.exe"
            built = subprocess.run([binary, "build", source, "-o", product],
                                   capture_output=True, text=True, timeout=30)
            assert built.returncode == 0, (built.stdout, built.stderr)
            for workers in (1, 2):
                run_windows_read([binary, "run", source], work / f"read-vm-{workers}", workers)
                run_windows_read([product], work / f"read-native-{workers}", workers)
            print("PASS File.read allowed VM and native peer progress before Windows pipe release")
            return

        for operation in ("read", "write"):
            source = fixtures / f"{operation}.xr"
            product = work / operation
            built = subprocess.run([binary, "build", source, "-o", product], capture_output=True, text=True, timeout=30)
            assert built.returncode == 0, (built.stdout, built.stderr)
            for workers in (1, 2):
                run_case([binary, "run", source], work / f"{operation}-vm-{workers}", operation, workers)
                run_case([product], work / f"{operation}-native-{workers}", operation, workers)
            print(f"PASS File.{operation} allowed VM and native peer progress before FIFO release")

        source = fixtures / "peer_latency.xr"
        product = work / "peer-latency"
        built = subprocess.run([binary, "build", source, "-o", product], capture_output=True, text=True, timeout=30)
        assert built.returncode == 0, (built.stdout, built.stderr)
        for mode, command in (("vm", [binary, "run", source]), ("native", [product])):
            waited = best_peer_latency(command, work / f"peer-latency-{mode}", latency_limit_ns)
            print(f"PASS {mode} ran a peer {waited} ns after an empty FIFO read on one worker")

        source = fixtures / "capacity.xr"
        product = work / "capacity"
        built = subprocess.run([binary, "build", source, "-o", product], capture_output=True, text=True, timeout=30)
        assert built.returncode == 0, (built.stdout, built.stderr)
        for mode, command in (("vm", [binary, "run", source]), ("native", [product])):
            run_capacity(command, work / f"grow-{mode}", grow=True)
            run_capacity(command, work / f"exhaust-{mode}")
            run_capacity(command, work / f"full-stderr-{mode}", full_stderr=True)
            print(f"PASS {mode} grew after a stall and bounded exit at the ceiling with readable or full stderr")

        source = fixtures / "main_backpressure.xr"
        product = work / "main-backpressure"
        built = subprocess.run([binary, "build", source, "-o", product], capture_output=True, text=True, timeout=30)
        assert built.returncode == 0, (built.stdout, built.stderr)
        run_main_backpressure([binary, "run", source], work / "main-backpressure-vm")
        run_main_backpressure([product], work / "main-backpressure-native")
        print("PASS main tasks released saturated workers in VM and native")


if __name__ == "__main__":
    main()
