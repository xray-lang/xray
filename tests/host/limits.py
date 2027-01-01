"""Limits that the system itself sets, and changes while the program runs.

On Linux the systemd of this user starts a program in a scope of its own, which needs no
other rights: the scope limits its threads and its processors. On Windows a job object
limits its processors.
"""

from __future__ import annotations

import ctypes
import errno
import os
import statistics
import struct
import subprocess
import time
import uuid
from contextlib import contextmanager
from pathlib import Path

import needs
from guest import Checks, Child, Guest, WINDOWS, proc, same
from needs import NEEDS
from threads import limits

CHECKS = Checks()
PROCESSORS = os.cpu_count() or 1
# The runtime reads the limit once a second. The rest is for a busy machine.
FOLLOW_SECONDS = 20
LOOKS, LOOK_SECONDS = 50, 0.01


def scope_command(name: str, **properties) -> list[str]:
    return ["systemd-run", "--user", "--scope", "--quiet", "--collect", f"--unit={name}",
            *(f"--property={key}={value}" for key, value in properties.items())]


def missing() -> str:
    """Why this machine cannot set the limits, or nothing."""
    if WINDOWS:
        return ""
    show = "cd /sys/fs/cgroup$(cut -d: -f3 /proc/self/cgroup) && cat pids.max cpu.max"
    tried = proc.run([*scope_command(f"xray-{uuid.uuid4().hex}.scope", TasksMax=8, CPUQuota="200%"), "sh", "-c", show],
                     timeout=proc.RUN_SECONDS)
    if tried.ok and tried.stdout == b"8\n200000 100000\n":
        return ""
    return f"the systemd of this user limits no program: {tried.combined_text().strip() or tried.returncode}"


class Scope:
    def __init__(self, name: str, child: Child):
        self.name, self.child = name, child

    def change(self, **properties) -> None:
        done = proc.run(["systemctl", "--user", "set-property", "--runtime", self.name,
                         *(f"{key}={value}" for key, value in properties.items())], timeout=proc.RUN_SECONDS)
        # The scope is gone once its program has ended.
        assert done.ok or self.child.process.poll() is not None, done.combined_text()

    def cap(self, percent: int) -> None:
        self.change(CPUQuota=f"{percent}%")

    def refused(self) -> bool:
        """Whether the system has refused the program a thread."""
        try:
            group = Path(f"/proc/{self.child.process.pid}/cgroup").read_text(encoding="ascii").strip().split(":", 2)[2]
            events = Path(f"/sys/fs/cgroup{group}/pids.events").read_text(encoding="ascii").split()
        except OSError as error:
            # The last is a group that went away with its program between the opening and the reading.
            if error.errno not in (errno.ENOENT, errno.ESRCH, errno.ENODEV):
                raise
            return False
        # Until the program is in its scope, the group is that of this test.
        return group.endswith(self.name) and int(events[events.index("max") + 1]) > 0

    def computing(self) -> int:
        """How many threads run or would, if a processor or the limit let them."""
        count = 0
        for thread in Path(f"/proc/{self.child.process.pid}/task").glob("*/stat"):
            try:
                count += thread.read_text(encoding="utf-8").rpartition(")")[2].split()[0] == "R"
            except (FileNotFoundError, ProcessLookupError):
                pass  # It has just ended.
        return count


@contextmanager
def scope(guest: Guest, settings: dict[str, str], properties: dict[str, object], **streams):
    cwd, name = guest.directory(), f"xray-{uuid.uuid4().hex}.scope"
    os.mkfifo(cwd / "data.fifo")
    within = scope_command(name, **properties)
    with needs.unless_hung(), guest.start(cwd=cwd, settings=settings, within=within, **streams) as child:
        yield Scope(name, child)


class Job:
    """A job object with a limit of its processors."""

    SUSPENDED = 0x4
    RATE_CONTROL, ENABLED_HARD_CAP = 15, 0x1 | 0x4
    PROCESSES, TOO_SHORT = 5, 0xC0000004
    # Where SystemProcessInformation has what this needs: a process, its threads and a thread.
    PROCESS_ID, THREADS, THREAD_BYTES, STATE = 80, 256, 80, 68
    RUNNING, READY, STANDBY, WAITING, DEFERRED = 2, 1, 3, 5, 7
    OVER_ITS_RATE = 38

    def __init__(self):
        from ctypes import wintypes

        self.child: Child | None = None
        self.kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        self.native = ctypes.WinDLL("ntdll")
        self.kernel.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
        self.kernel.CreateJobObjectW.restype = wintypes.HANDLE
        self.kernel.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
        self.kernel.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
        self.kernel.CloseHandle.argtypes = [wintypes.HANDLE]
        self.native.NtResumeProcess.argtypes = [wintypes.HANDLE]
        self.native.NtQuerySystemInformation.argtypes = [ctypes.c_int, ctypes.c_void_p, wintypes.ULONG, ctypes.c_void_p]
        self.native.NtQuerySystemInformation.restype = wintypes.ULONG
        self.handle = self.kernel.CreateJobObjectW(None, None)
        self.require(self.handle)
        self.snapshot = ctypes.create_string_buffer(1 << 20)

    @staticmethod
    def require(done) -> None:
        if not done:
            raise ctypes.WinError(ctypes.get_last_error())

    def admit(self, child: Child) -> None:
        """The program starts only now, so it never runs without the limit."""
        process = int(child.process._handle)
        self.require(self.kernel.AssignProcessToJobObject(self.handle, process))
        same(self.native.NtResumeProcess(process), 0)
        self.child = child

    def cap(self, percent: int) -> None:
        """The system counts in hundredths of a percent of all processors."""
        rate = struct.pack("<II", self.ENABLED_HARD_CAP, min(10000, percent * 100 // PROCESSORS))
        self.require(self.kernel.SetInformationJobObject(self.handle, self.RATE_CONTROL, rate, len(rate)))

    def computing(self) -> int:
        """How many threads run or would, if a processor or the limit let them."""
        needed = ctypes.c_ulong()
        while (status := self.native.NtQuerySystemInformation(
                self.PROCESSES, self.snapshot, len(self.snapshot), ctypes.byref(needed))) == self.TOO_SHORT:
            self.snapshot = ctypes.create_string_buffer(needed.value + (1 << 16))
        same(status, 0)
        at = 0
        while True:
            following, threads = struct.unpack_from("<II", self.snapshot, at)
            if struct.unpack_from("<Q", self.snapshot, at + self.PROCESS_ID)[0] == self.child.process.pid:
                break
            assert following, "the program has ended"
            at += following
        states = [struct.unpack_from("<II", self.snapshot, at + self.THREADS + self.THREAD_BYTES * index + self.STATE)
                  for index in range(threads)]
        return sum(state in (self.RUNNING, self.READY, self.STANDBY, self.DEFERRED)
                   or (state, reason) == (self.WAITING, self.OVER_ITS_RATE) for state, reason in states)


@contextmanager
def capped(guest: Guest, percent: int):
    """A program that may keep only so many percent of one processor busy, and chooses its workers itself."""
    settings = {"XRAY_WORKERS": ""}
    if not WINDOWS:
        with scope(guest, settings, {"CPUQuota": f"{percent}%"}, stdin=subprocess.PIPE) as limited:
            yield limited
        return
    job = Job()
    try:
        job.cap(percent)
        with guest.start(cwd=guest.directory(), settings=settings, stdin=subprocess.PIPE,
                         creationflags=Job.SUSPENDED) as child:
            job.admit(child)
            yield job
    finally:
        job.kernel.CloseHandle(job.handle)


def waits_for(limited, percent: int) -> None:
    """Until as many threads compute as the limit allows, at least two. The monitor adds at most as
    many again while tasks run long, as all of them seem to do when the limit stops the program."""
    fewest = min(PROCESSORS, max(2, -(-percent // 100)))
    deadline, seen = time.monotonic() + proc.scaled_timeout(FOLLOW_SECONDS), []
    # One half second may fall into the change itself, so two in a row have to agree.
    while len(seen) < 2 or not all(fewest <= count <= 2 * fewest for count in seen[-2:]):
        assert time.monotonic() < deadline, f"at {percent}% not {fewest} to {2 * fewest} threads compute, but {seen}"
        looks = []
        for _ in range(LOOKS):
            assert limited.child.process.poll() is None, f"the program has ended: {limited.child.finish()}"
            looks.append(limited.computing())
            time.sleep(LOOK_SECONDS)
        seen.append(statistics.median_low(looks))


# Each limit allows more threads than twice the one before it, or fewer than half of it.
@CHECKS.of("busy", percents=((200, 600, 50), (50, 600, 200)))
def follows_the_processors(guest: Guest, percents: tuple[int, ...]) -> None:
    with capped(guest, percents[0]) as limited:
        waits_for(limited, percents[0])
        for percent in percents[1:]:
            limited.cap(percent)
            waits_for(limited, percent)
        same(limited.child.finish(b"\n"), (0, "wrong: 0\n", ""))


def works_or_says_why(guest: Guest, workers: int) -> None:
    def run(threads: int) -> tuple[int, str, str]:
        with scope(guest, limits(None, workers), {"TasksMax": threads + 1}) as limited:
            return limited.child.finish()

    needs.works_or_says_why(guest, workers, run)


def works_once_the_limit_rises(guest: Guest, workers: int) -> None:
    """Nothing but the next attempts shows a program that the system starts threads again."""
    with scope(guest, limits(None, workers), {"TasksMax": 1}) as limited:
        while limited.child.process.poll() is None and not limited.refused():
            assert time.monotonic() < limited.child.deadline, "the program asks for no thread and does not end"
            time.sleep(0.002)
        limited.change(TasksMax="infinity")
        same(limited.child.finish(), (0, NEEDS[guest.source.stem][0], ""))


if not WINDOWS:
    for program in NEEDS:
        CHECKS.of(program, workers=(1, 2, 4))(works_or_says_why)
        CHECKS.of(program, workers=(1, 2, 4))(works_once_the_limit_rises)
