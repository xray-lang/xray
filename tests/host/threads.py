"""Calls that block a thread of the program, and a program that does not end by itself."""

from __future__ import annotations

import os
import re
import signal
import stat
import time
import uuid
from contextlib import contextmanager
from pathlib import Path

from guest import ROOT, WAIT_SECONDS, WINDOWS, Checks, Guest, proc, same

CHECKS = Checks()
# These measure a time, so nothing else of this test runs beside them.
ALONE = Checks()
ATTEMPTS = 20


@contextmanager
def fifo(directory: Path):
    """A FIFO with both ends open, so that no open of the program waits for the other end."""
    path = directory / "data.fifo"
    os.mkfifo(path)
    reader = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
    writer = os.open(path, os.O_WRONLY | os.O_NONBLOCK)
    try:
        yield path, reader, writer
    finally:
        os.close(reader)
        os.close(writer)


@contextmanager
def windows_pipe():
    """A named pipe that a program opens for reading, and the function that sends it one byte."""
    import ctypes
    from ctypes import wintypes

    outbound, first, no_wait, local = 0x2, 0x80000, 0x1, 0x8
    connected, listening = 535, 536
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateNamedPipeW.argtypes = [wintypes.LPCWSTR, *[wintypes.DWORD] * 6, ctypes.c_void_p]
    kernel.CreateNamedPipeW.restype = wintypes.HANDLE
    kernel.ConnectNamedPipe.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    kernel.WriteFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
                                 ctypes.c_void_p]
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]

    def connect(expected: int) -> None:
        if not kernel.ConnectNamedPipe(handle, None) and ctypes.get_last_error() != expected:
            raise ctypes.WinError(ctypes.get_last_error())

    def send() -> None:
        connect(connected)
        count = wintypes.DWORD()
        if not kernel.WriteFile(handle, ctypes.create_string_buffer(b"A"), 1, ctypes.byref(count), None):
            raise ctypes.WinError(ctypes.get_last_error())
        same(count.value, 1)

    name = rf"\\.\pipe\xray-host-{uuid.uuid4().hex}"
    handle = kernel.CreateNamedPipeW(name, outbound | first, no_wait | local, 1, 4096, 0, 0, None)
    if handle == ctypes.c_void_p(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        connect(listening)
        yield name, send
    finally:
        kernel.CloseHandle(handle)


def fill(descriptor: int) -> int:
    total = 0
    for chunk in (b"Z" * 4096, b"Z"):
        try:
            while True:
                total += os.write(descriptor, chunk)
        except BlockingIOError:
            pass
    return total


def limits(threads: int | None, workers: int) -> dict[str, str]:
    """THREADS is how many threads may replace those that block."""
    if threads is None:
        return {"XRAY_WORKERS": str(workers)}
    return {"XRAY_WORKERS": str(workers), "XRAY_BLOCKING_THREADS": "1", "XRAY_BLOCKING_THREADS_MAX": str(threads)}


def read_beside_a_peer(guest: Guest, settings: dict[str, str]) -> int:
    """The byte that ends the read comes after the peer has run. Gives how long that took it."""
    cwd = guest.directory()
    if WINDOWS:
        with windows_pipe() as (name, send), guest.start(name, cwd=cwd, settings=settings) as child:
            child.wait_for("progress")
            send()
            result = child.finish()
    else:
        with fifo(cwd) as (path, _, writer), guest.start(path, cwd=cwd, settings=settings) as child:
            child.wait_for("progress")
            same(os.write(writer, b"A"), 1)
            result = child.finish()
    same(result, (0, "1\n", ""))
    return int((cwd / "progress").read_text(encoding="ascii"))


@CHECKS.of("read", workers=(1, 2))
def lends_its_worker(guest: Guest, workers: int) -> None:
    read_beside_a_peer(guest, limits(None if workers == 1 else 1, workers))


def handed_over_at_once(guest: Guest) -> None:
    """The peer does not wait for the period of the monitor. Starting the thread that
    takes over is a part of that time, and a loaded host only adds to it, so the best of
    some runs is what counts. A debug build starts threads slowly."""
    release = b'"Release"' in proc.run([guest.xray, "--version", "--json"], timeout=30).stdout
    limit, samples = 1_000_000 if release else 50_000_000, []
    while len(samples) < ATTEMPTS and not (samples and samples[-1] < limit):
        samples.append(read_beside_a_peer(guest, limits(None, 1)))
    assert min(samples) < limit, f"nanoseconds until the peer ran: {samples}"


def write_lends_its_worker(guest: Guest, workers: int) -> None:
    cwd = guest.directory()
    with fifo(cwd) as (path, reader, writer):
        filled = fill(writer)
        with guest.start(cwd=cwd, settings=limits(None if workers == 1 else 1, workers)) as child:
            child.wait_for("progress")
            drained = 0
            while drained < filled:
                part = os.read(reader, min(4096, filled - drained))
                assert part == b"Z" * len(part) and part
                drained += len(part)
            same(child.finish(), (0, "1\n1\n", ""))
        same(os.read(reader, 2), b"A")


def grows_after_a_stall(guest: Guest) -> None:
    cwd = guest.directory()
    os.mkfifo(cwd / "data.fifo")
    with guest.start(cwd=cwd, settings=limits(2, 1)) as child:
        child.wait_for("progress")
        writer = os.open(cwd / "data.fifo", os.O_WRONLY)
        same(child.finish(), (0, "3\n", ""))
        os.close(writer)


def ends_at_the_limit(guest: Guest, errors: str) -> None:
    """The program ends with a report, also when nobody reads it."""
    cwd = guest.directory()
    os.mkfifo(cwd / "data.fifo")
    if errors == "read":
        with guest.start(cwd=cwd, settings=limits(1, 1)) as child:
            status, output, report = child.finish()
        source = (ROOT / "stdlib/io/io.xr").read_text(encoding="utf-8")
        (line, text), = ((number, text) for number, text in enumerate(source.splitlines(), 1)
                         if "__fileOpen(path.toString())" in text)
        assert re.fullmatch(r"\[Fatal\] E0704: blocking call thread limit exhausted \(2 blocked, 1 tasks waiting, "
                            r"limit 1\)\n  2 stopped in __fileOpen at [^\n]*io\.xr:"
                            rf"{line}:{text.index('__fileOpen(') + 1}\n", report), report
    else:
        read_end, write_end = os.pipe()
        try:
            os.set_blocking(write_end, False)
            fill(write_end)
            os.set_blocking(write_end, True)
            with guest.start(cwd=cwd, settings=limits(1, 1), stderr=write_end) as child:
                status, output, _ = child.finish()
        finally:
            os.close(read_end)
            os.close(write_end)
    same((status, output), (1, ""))
    assert (cwd / "started").exists() and not (cwd / "progress").exists()


def main_tasks_release_workers(guest: Guest) -> None:
    cwd = guest.directory()
    for name in ("first.fifo", "second.fifo"):
        os.mkfifo(cwd / name)
        assert stat.S_ISFIFO((cwd / name).stat().st_mode)
    same(guest.run(cwd=cwd, settings=limits(1, 1)), (0, "1\n2\n3\n3\n", ""))


# What still runs, after which event, and the rows of its tasks.
RUNNING = ("2 tasks keep", "the top-level code ended",
           "  task 1 (spin) started at {source}:15:1-15:1: running\n"
           "  task 2 (waiter) started at {source}:16:1-16:1: waits at {source}:11:5-11:5\n", "")
CANCELLED = ("1 cancelled background task keeps", "the end of the program cancelled it",
             "  task 1 (busy) started at {source}:10:1-10:1: running\n",
             "[Warning] task #1 (busy) still runs 100 ms after its cancellation, started at {source}:10:1; "
             "call Task.checkpoint() in its loop\n")


def interrupted(guest: Guest, interrupt: str) -> None:
    """The report shows that the tasks have reached their state, and then comes SIGINT.
    By default the program lists its tasks again and dies by the signal. A signal that it
    was started to ignore changes nothing."""
    subject, when, rows, advice = RUNNING if guest.source.stem == "running" else CANCELLED
    timed = f"[Note] {subject} the program running 200 ms after {when}\n"
    again = f"[Note] interrupted: {subject} the program running after {when}\n{rows}"
    report = b""
    with guest.start(cwd=guest.directory(), limits=f"SIGINT={interrupt}",
                     settings={"XRAY_ALIVE_REPORT_MS": "200"}) as child:
        end = (advice + timed + rows).replace("{source}", str(guest.source)).encode()

        def collect(until: bytes, seconds: float) -> None:
            nonlocal report
            deadline = time.monotonic() + seconds
            os.set_blocking(child.process.stderr.fileno(), False)
            while until not in report and time.monotonic() < deadline:
                report += child.process.stderr.read() or b""
                time.sleep(0.005)
            os.set_blocking(child.process.stderr.fileno(), True)

        collect(end[-20:], proc.scaled_timeout(WAIT_SECONDS))
        same(report.decode(), end.decode())
        child.process.send_signal(signal.SIGINT)
        if interrupt == "ignored":
            collect(b"interrupted", 0.3)
            same((child.process.poll(), report), (None, end))
            child.process.kill()
        status, output, rest = child.finish()
    same((status, output), (-signal.SIGKILL if interrupt == "ignored" else -signal.SIGINT, "root done\n"))
    same(rest, "" if interrupt == "ignored" else again.replace("{source}", str(guest.source)))


if not WINDOWS:
    ALONE.of("read")(handed_over_at_once)
    CHECKS.of("write", workers=(1, 2))(write_lends_its_worker)
    CHECKS.of("capacity")(grows_after_a_stall)
    CHECKS.of("capacity", errors=("read", "not read"))(ends_at_the_limit)
    CHECKS.of("backpressure")(main_tasks_release_workers)
    CHECKS.of("running", interrupt=("default", "ignored"))(interrupted)
    CHECKS.of("cancelled", interrupt=("default", "ignored"))(interrupted)
