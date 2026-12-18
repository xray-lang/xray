"""Shared pipe preparation, host handshakes and expected output for blocking I/O."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, contextmanager
from dataclasses import dataclass, replace
from hashlib import sha256
import os
from pathlib import Path
import re
import stat
import threading
import time
import uuid


@dataclass(frozen=True)
class Plan:
    name: str
    workers: int
    maximum: int | None
    stdout: bytes
    pipes: tuple[str, ...]
    events: tuple[str, ...]

    def settings(self) -> dict[str, str]:
        settings = {"XRAY_WORKERS": str(self.workers)}
        if self.maximum is not None:
            settings.update(XRAY_BLOCKING_THREADS="1", XRAY_BLOCKING_THREADS_MAX=str(self.maximum))
        return settings

    def manifest(self) -> dict:
        return dict(workers=self.workers,
                    host_fixture=dict(name=self.name, settings=self.settings(),
                                      pipes=list(self.pipes), events=list(self.events)),
                    oracle=dict(exit=0, stdout_sha256=sha256(self.stdout).hexdigest(),
                                stderr_sha256=sha256(b"").hexdigest()))


_DATA = ("data.fifo",)
_PLANS = {
    "main_backpressure": Plan("main_backpressure", 1, 1, b"1\n2\n3\n3\n", ("first.fifo", "second.fifo"), ()),
    "read": Plan("read", 2, 1, b"65\n1\n", _DATA, ("progress", "wrote A")),
    "write": Plan("write", 2, 1, b"1\n1\n", _DATA, ("filled", "progress", "drained", "read A")),
    "peer_latency": Plan("peer_latency", 1, None, b"1\n", _DATA, ("progress", "wrote A")),
    "capacity": Plan("grow", 1, 2, b"3\n", _DATA, ("started", "progress", "unblocked")),
    "windows_read": Plan("windows_read", 2, 1, b"65\n1\n", (), ("listening", "progress", "wrote A")),
}
PROGRAMS = {"tests/fixtures/lir_cli/host_blocking/" + name + ".xr": plan for name, plan in _PLANS.items()}
EXHAUST = Plan("exhaust", 1, 1, b"", _DATA, ("started",))


def plan_for(key: str, platform: str) -> Plan | None:
    plan = PROGRAMS.get(key) if isinstance(key, str) else None
    if plan is None:
        return None
    supported = ("win32",) if plan.name == "windows_read" else ("linux", "darwin")
    return plan if platform in supported else None


def case(name: str, workers: int | None = None) -> Plan:
    """The dedicated tests exercise both worker counts for each pipe transfer."""
    plan = _PLANS[name]
    if workers is None:
        return plan
    if name not in ("read", "write", "windows_read") or workers not in (1, 2):
        raise ValueError("invalid pipe transfer configuration")
    return plan if workers == 2 else replace(plan, workers=1, maximum=None)


def fill_pipe(descriptor):
    total = 0
    for chunk in (b"Z" * 4096, b"Z"):
        while True:
            try:
                written = os.write(descriptor, chunk)
                if written <= 0:
                    raise OSError("pipe fill made no progress")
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
        if count.value != 1:
            raise OSError("missing pipe release byte")

    try:
        if not connect(handle, None):
            error = ctypes.get_last_error()
            if error != error_pipe_listening:
                raise ctypes.WinError(error)
        yield name, release
    finally:
        if not close(handle):
            raise ctypes.WinError(ctypes.get_last_error())


class Fixture:
    """Keep the host endpoints open until the guest and its host action have finished."""

    def __init__(self, plan: Plan, directory: Path, parent_env: dict, stack: ExitStack):
        self.plan = plan
        self.directory = directory
        self._stack = stack
        self.env = dict(parent_env, NO_COLOR="1")
        for key in ("XRAY_BLOCKING_THREADS", "XRAY_BLOCKING_THREADS_MAX", "XRAY_TEST_READ_PIPE"):
            self.env.pop(key, None)
        self.env.update(plan.settings())
        self.proof = dict(settings={key: self.env[key] for key in plan.settings()}, pipes={}, events=[])
        for name in ("progress", "started"):
            if os.path.lexists(directory / name):
                raise ValueError(f"stale marker: {name}")
        for name in plan.pipes:
            path = directory / name
            os.mkfifo(path)
            if not stat.S_ISFIFO(path.lstat().st_mode):
                raise ValueError(f"not a FIFO: {name}")
            self.proof["pipes"][name] = "fifo"
        if plan.name in ("read", "write", "peer_latency"):
            # Hold both ends open so opening the FIFO cannot cause the measured stall.
            self._reader = self._open(os.O_RDONLY)
            self._writer = self._open(os.O_WRONLY)
            if plan.name == "write":
                self.proof["filled"] = fill_pipe(self._writer)
                if not self.proof["filled"]:
                    raise ValueError("could not fill pipe")
                self.proof["events"].append("filled")
        elif plan.name == "windows_read":
            pipe, self._release = stack.enter_context(windows_pipe())
            self.env["XRAY_TEST_READ_PIPE"] = self.proof["pipe_name"] = pipe
            self.proof["events"].append("listening")

    def _open(self, mode):
        fd = os.open(self.directory / "data.fifo", mode | os.O_NONBLOCK)
        self._stack.callback(os.close, fd)
        return fd

    def transfer(self, wait):
        name = self.plan.name
        events = self.proof["events"]
        if name == "main_backpressure":
            return
        if name in ("grow", "exhaust"):
            wait("started")
            events.append("started")
            if name == "exhaust":
                return
        wait("progress")
        events.append("progress")
        if name == "grow":
            self._open(os.O_WRONLY)
            events.append("unblocked")
        elif name == "write":
            remaining = self.proof["filled"]
            while remaining:
                chunk = os.read(self._reader, min(remaining, 4096))
                if not chunk or chunk != b"Z" * len(chunk):
                    raise ValueError("unexpected pipe contents")
                remaining -= len(chunk)
            self.proof["drained"] = self.proof["filled"] - remaining
            events.append("drained")
        else:
            if name == "windows_read":
                self._release()
            elif os.write(self._writer, b"A") != 1:
                raise ValueError("missing release byte")
            events.append("wrote A")

    def finish(self):
        if self.plan.name == "write":
            if os.read(self._reader, 1) != b"A":
                raise ValueError("guest did not write A")
            self.proof["events"].append("read A")
        if self.plan.name == "peer_latency":
            waited = int((self.directory / "progress").read_text(encoding="ascii"))
            if waited < 0:
                raise ValueError("negative peer latency")
            self.proof["waited_ns"] = waited


@contextmanager
def prepare(plan: Plan, directory: Path, env: dict):
    with ExitStack() as stack:
        yield Fixture(plan, directory, env, stack)


def run_fixture(plan: Plan, cwd: Path, env: dict, timeout: float, launch) -> tuple[int, dict]:
    """Let the command owner retain exclusive control of waiting and process cleanup."""
    stop = threading.Event()
    with prepare(plan, cwd, env) as fixture, ThreadPoolExecutor(max_workers=1) as pool:
        job = None
        deadline = time.monotonic() + timeout

        def wait(name):
            limit = deadline
            if plan.name == "grow" and name == "progress":
                limit = min(limit, time.monotonic() + 5)
            while not (cwd / name).exists():
                if stop.wait(0.002) or time.monotonic() >= limit:
                    raise ValueError(f"guest did not publish {name}")
            if stop.is_set():
                raise ValueError(f"guest exited before {name} was observed")

        def started(pid):
            nonlocal job
            fixture.proof["pid"] = pid
            # The job-owned Windows child can still be suspended in this callback.
            if plan.name != "main_backpressure":
                job = pool.submit(fixture.transfer, wait)

        try:
            rc = launch(fixture.env, started, timeout)
        finally:
            stop.set()
        try:
            if job is not None:
                job.result()
            fixture.finish()
        except (ValueError, OSError) as failure:
            fixture.proof["error"] = str(failure)
        return rc, fixture.proof


def verify(plan: Plan, record: dict, stdout: bytes, stderr: bytes) -> bool:
    """Replay the exact result and all required host actions without opening a pipe."""
    if (not isinstance(plan, Plan) or plan == EXHAUST or not isinstance(record, dict)
            or type(stdout) is not bytes or type(stderr) is not bytes):
        return False
    proof = record.get("host_observation")
    if (record.get("status") != "pass" or type(record.get("exit_code")) is not int
            or record["exit_code"] != 0 or record.get("first_diagnostic") != "" or "sanitizer" in record
            or stderr or stdout != plan.stdout or not isinstance(proof, dict) or "error" in proof
            or proof.get("settings") != plan.settings() or proof.get("events") != list(plan.events)
            or proof.get("pipes") != {name: "fifo" for name in plan.pipes}
            or type(proof.get("pid")) is not int or proof["pid"] <= 0):
        return False
    if plan.name == "write":
        return (type(proof.get("filled")) is int and type(proof.get("drained")) is int
                and 0 < proof["filled"] == proof["drained"])
    if plan.name == "peer_latency":
        return type(proof.get("waited_ns")) is int and proof["waited_ns"] >= 0
    if plan.name == "windows_read":
        return (isinstance(proof.get("pipe_name"), str)
                and re.fullmatch(r"\\\\\.\\pipe\\xray-host-blocking-[0-9a-f]{32}", proof["pipe_name"]) is not None)
    return True
