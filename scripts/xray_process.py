"""Run a command with an owned process tree, including abnormal parent exits."""

from contextlib import contextmanager, nullcontext
import ctypes
from ctypes import wintypes
import os
import signal
import subprocess
import sys
import time


class RecoveryRequired(RuntimeError):
    pass


GROUP_EXIT_SECONDS = 5.0
TIMEOUT_SCALE_VARIABLE = "XRAY_TEST_TIMEOUT_SCALE"


def scaled_timeout(seconds: float | None) -> float | None:
    """Stretch a command's limit by the factor this build gives its tests.

    An instrumented build runs the same command several times slower. The build
    multiplies each CTest limit and hands every test the same factor, so callers
    state the limit of an ordinary build and never multiply it themselves.
    """
    if seconds is None:
        return None
    return seconds * float(os.environ.get(TIMEOUT_SCALE_VARIABLE, "1"))


def _kill_group(group: int, deadline: float | None = None, *, leader_unreaped: bool = False) -> bool:
    """Kill every remaining member of a command's POSIX process group.

    Darwin answers EPERM rather than ESRCH while the group holds only exiting
    processes that have not been reaped yet. Those are retried until the group
    disappears; a group that still refuses after the deadline is reported
    instead of being treated as gone.

    Return True if the signal was accepted or an unreaped Darwin leader may
    be holding the group, or False if the group was gone.
    """
    if deadline is None:
        deadline = time.monotonic() + GROUP_EXIT_SECONDS
    while True:
        try:
            os.killpg(group, signal.SIGKILL)
            return True
        except ProcessLookupError:
            return False
        except PermissionError:
            if leader_unreaped and sys.platform == "darwin":
                # A zombie leader cannot disappear until our caller reaps it.
                # Verify disappearance afterward without signalling a reused ID.
                return True
            if time.monotonic() >= deadline:
                raise RecoveryRequired("Command process group refused termination") from None
            time.sleep(0.01)


def _group_exists(group: int) -> bool:
    try:
        os.killpg(group, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        # Darwin can report EPERM while the original group is exiting.
        pass
    return True


def _linux_members(owner: int, *, session: bool):
    """Read process states only for the requested group or session."""
    lookup = os.getsid if session else os.getpgid
    field = 3 if session else 2
    identity = str(owner).encode("ascii")
    with os.scandir("/proc") as entries:
        for entry in entries:
            if not entry.name.isdecimal():
                continue
            pid = int(entry.name)
            try:
                if lookup(pid) != owner:
                    continue
                with open(os.path.join(entry.path, "stat"), "rb") as stat:
                    fields = stat.read().rpartition(b")")[2].split()
            except (FileNotFoundError, ProcessLookupError):
                continue
            if len(fields) <= field:
                raise OSError(f"Cannot read process state for PID {pid}")
            if fields[field] == identity:
                yield pid, fields[0]


def _linux_group_has_live_member(group: int) -> bool:
    """Inspect a signalled group that still has a kernel process record."""
    found_member = False
    for _, state in _linux_members(group, session=False):
        found_member = True
        if state != b"Z":
            return True
    # A zombie has finished execution even if its new parent has not reaped it.
    # If no member was visible, require a fresh absence check.
    return not found_member and _group_exists(group)


def _drain_linux_session(session: int, deadline: float) -> None:
    """Retire nested tool groups while the unreaped leader pins the session ID."""
    while True:
        leader_seen = live = False
        try:
            for pid, state in _linux_members(session, session=True):
                if pid == session:
                    leader_seen = True
                if state == b"Z":
                    continue
                live = True
                if pid == session:
                    continue  # The original group has already been signalled.
                # A PID seen in /proc may be reused before we open it. Check
                # membership again and signal only through the pinned handle.
                try:
                    handle = os.pidfd_open(pid)
                    try:
                        if os.getsid(pid) == session:
                            signal.pidfd_send_signal(handle, signal.SIGKILL)
                    finally:
                        os.close(handle)
                except ProcessLookupError:
                    continue
        except OSError as error:
            raise RecoveryRequired("Cannot verify command session termination") from error
        if not leader_seen:
            raise RecoveryRequired("Cannot verify command session leader")
        if not live:
            return
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise RecoveryRequired("Command session did not drain")
        time.sleep(min(0.01, remaining))


def _wait_posix_group(group: int, deadline: float) -> None:
    """Wait for a signalled group to stop executing without signalling it again."""
    while True:
        try:
            if not _group_exists(group):
                return
            if sys.platform == "linux" and not _linux_group_has_live_member(group):
                return
        except OSError as error:
            raise RecoveryRequired("Cannot verify command process group termination") from error
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise RecoveryRequired("Command process group did not drain")
        time.sleep(min(0.01, remaining))


@contextmanager
def terminate_posix_group(group: int, *, leader_unreaped: bool = False):
    """Signal the group, let the caller reap its leader, then verify the drain."""
    deadline = time.monotonic() + GROUP_EXIT_SECONDS
    needs_drain = _kill_group(group, deadline, leader_unreaped=leader_unreaped)
    # On timeout Xray may be waiting for a compiler or a runtime child
    # that has created its own group within this command's session.
    try:
        if leader_unreaped and sys.platform == "linux":
            _drain_linux_session(group, deadline)
    finally:
        # Even a failed drain must let the caller reap the group leader.
        yield deadline
    if needs_drain and sys.platform in ("darwin", "linux"):
        _wait_posix_group(group, deadline)


def run_child(command: list[str], *, timeout: float | None = None, spawn_guard=nullcontext,
              on_started=None, **kwargs) -> int:
    """Wait for the leader; cleanup completes before propagating a timeout.

    The limit is that of an ordinary build; see scaled_timeout.
    The optional context factory guards process creation only. It may raise
    to deny a launch and must not suppress launch errors. The observer gets
    only the spawned PID. It cannot wait for or reclaim the command leader.
    """
    timeout = scaled_timeout(timeout)
    if os.name != "nt":
        child = None
        try:
            with spawn_guard():
                child = subprocess.Popen(command, start_new_session=True, **kwargs)
            if on_started is not None:
                on_started(child.pid)
            return child.wait(timeout=timeout)
        finally:
            if child is not None:
                unreaped = child.returncode is None
                with terminate_posix_group(child.pid, leader_unreaped=unreaped) as deadline:
                    if unreaped:
                        try:
                            child.wait(timeout=max(0.0, deadline - time.monotonic()))
                        except subprocess.TimeoutExpired as error:
                            raise RecoveryRequired("Command leader did not exit") from error
                    else:
                        child.wait()
    return _run_windows(command, timeout=timeout, spawn_guard=spawn_guard, on_started=on_started, **kwargs)


def _run_windows(command: list[str], *, timeout: float | None = None, spawn_guard=nullcontext,
                 on_started=None, **kwargs) -> int:
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    native = ctypes.WinDLL("ntdll")

    class BasicLimits(ctypes.Structure):
        _fields_ = [("process_time", ctypes.c_int64), ("job_time", ctypes.c_int64),
                    ("flags", wintypes.DWORD), ("min_working", ctypes.c_size_t),
                    ("max_working", ctypes.c_size_t), ("active", wintypes.DWORD),
                    ("affinity", ctypes.c_size_t), ("priority", wintypes.DWORD),
                    ("scheduling", wintypes.DWORD)]

    class Limits(ctypes.Structure):
        _fields_ = [("basic", BasicLimits), ("io", ctypes.c_uint64 * 6),
                    ("process_memory", ctypes.c_size_t), ("job_memory", ctypes.c_size_t),
                    ("peak_process", ctypes.c_size_t), ("peak_job", ctypes.c_size_t)]

    class Accounting(ctypes.Structure):
        _fields_ = [("times", ctypes.c_int64 * 4), ("faults", wintypes.DWORD),
                    ("total", wintypes.DWORD), ("active", wintypes.DWORD),
                    ("terminated", wintypes.DWORD)]

    kernel.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
    kernel.CreateJobObjectW.restype = wintypes.HANDLE
    kernel.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    kernel.SetInformationJobObject.restype = wintypes.BOOL
    kernel.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    kernel.AssignProcessToJobObject.restype = wintypes.BOOL
    kernel.TerminateJobObject.argtypes = [wintypes.HANDLE, wintypes.UINT]
    kernel.TerminateJobObject.restype = wintypes.BOOL
    kernel.QueryInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p,
                                                wintypes.DWORD, ctypes.c_void_p]
    kernel.QueryInformationJobObject.restype = wintypes.BOOL
    kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    kernel.WaitForSingleObject.restype = wintypes.DWORD
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel.CloseHandle.restype = wintypes.BOOL
    native.NtResumeProcess.argtypes = [wintypes.HANDLE]
    native.NtResumeProcess.restype = ctypes.c_long
    job = kernel.CreateJobObjectW(None, None)
    if not job:
        raise ctypes.WinError(ctypes.get_last_error())
    child = None
    assigned = False
    member_handles = []

    def retain_members():
        capacity = 32
        while True:
            if time.monotonic() >= deadline:
                raise RecoveryRequired("Command membership did not stabilize")
            class ProcessIds(ctypes.Structure):
                _fields_ = [("assigned", wintypes.DWORD), ("count", wintypes.DWORD),
                            ("ids", ctypes.c_size_t * capacity)]
            members = ProcessIds()
            if kernel.QueryInformationJobObject(job, 3, ctypes.byref(members),
                                               ctypes.sizeof(members), None):
                if members.count == members.assigned:
                    break
            elif ctypes.get_last_error() != 234:  # ERROR_MORE_DATA
                raise RecoveryRequired("Could not enumerate the command's process tree")
            capacity = max(capacity * 2, members.assigned)
        for pid in members.ids[:members.count]:
            handle = kernel.OpenProcess(0x100000, False, pid)  # SYNCHRONIZE
            if handle:
                member_handles.append(handle)
            elif ctypes.get_last_error() != 87:  # Already exited and released.
                raise RecoveryRequired("Could not retain a command process handle")
    try:
        limits = Limits()
        limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if not kernel.SetInformationJobObject(job, 9, ctypes.byref(limits), ctypes.sizeof(limits)):
            raise ctypes.WinError(ctypes.get_last_error())
        with spawn_guard():
            child = subprocess.Popen(command, creationflags=0x00000004, **kwargs)  # CREATE_SUSPENDED
        if not kernel.AssignProcessToJobObject(job, int(child._handle)):
            raise ctypes.WinError(ctypes.get_last_error())
        assigned = True
        if on_started is not None:
            on_started(child.pid)
        if native.NtResumeProcess(int(child._handle)) != 0:
            raise RuntimeError("Could not resume the job-owned command")
        return child.wait(timeout=timeout)
    finally:
        try:
            if child is not None:
                if assigned:
                    # A zero active count can precede a process handle becoming
                    # signaled. Retain the current members before termination
                    # so cleanup also waits for their actual exit notifications.
                    deadline = time.monotonic() + 30
                    before = Accounting()
                    if not kernel.QueryInformationJobObject(job, 1, ctypes.byref(before),
                                                            ctypes.sizeof(before), None):
                        raise RecoveryRequired("Could not inspect command membership before cleanup")
                    retain_members()
                    if not kernel.TerminateJobObject(job, 1):
                        raise RecoveryRequired("Could not terminate the command's process tree")
                    while True:
                        accounting = Accounting()
                        if not kernel.QueryInformationJobObject(job, 1, ctypes.byref(accounting),
                                                                ctypes.sizeof(accounting), None):
                            raise RecoveryRequired("Could not inspect the command's process tree")
                        if accounting.active == 0:
                            break
                        if time.monotonic() >= deadline:
                            raise RecoveryRequired("Command descendants did not exit")
                        time.sleep(0.02)
                    for handle in member_handles:
                        remaining = max(0, int((deadline - time.monotonic()) * 1000))
                        if kernel.WaitForSingleObject(handle, remaining) != 0:
                            raise RecoveryRequired("A command process did not finish termination")
                    # New associations cannot be proved exited by the retained
                    # snapshot. TotalProcesses includes even short-lived members;
                    # do not release a successful execution boundary in this race.
                    if accounting.total != before.total:
                        raise RecoveryRequired(
                            "Command membership changed during cleanup "
                            f"({before.total} -> {accounting.total}); descendant exit is unverified")
                elif child.poll() is None:
                    child.kill()
                child.wait()
        finally:
            for handle in member_handles:
                kernel.CloseHandle(handle)
            kernel.CloseHandle(job)
