"""The one subprocess entry point for every suite.

Suites do not call `subprocess` directly. Routing every child through here means
one definition of the things each shell script re-decided: bytes vs text,
timeout and what happens after it, and where a failing command's full context
goes so the report can quote it.

Bytes by default follows task 257: an external tool's stdout/stderr is a byte
stream. We do not guess an encoding. A caller that knows a stream is UTF-8
(a protocol it defined) decodes it itself, at the boundary, on purpose.
"""

from __future__ import annotations

import importlib.util
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path
from typing import Mapping, Sequence

from .platform import project_root


def _load_owned_process_runner():
    # Use this checkout's helper even if a caller imported another checkout's scripts.
    path = project_root() / "scripts" / "xray_process.py"
    spec = importlib.util.spec_from_file_location("_xraytest_owned_process", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


_owned_process = _load_owned_process_runner()
# For a caller that has to watch its child itself.
scaled_timeout = _owned_process.scaled_timeout


@dataclass(frozen=True)
class ProcResult:
    """Outcome of one child process. Streams are bytes; the caller decodes."""

    argv: tuple
    returncode: int
    stdout: bytes
    stderr: bytes
    timed_out: bool

    @property
    def ok(self) -> bool:
        return self.returncode == 0 and not self.timed_out

    def stdout_text(self, errors: str = "strict") -> str:
        """Decode stdout as UTF-8. Only call when the stream is known text."""
        return self.stdout.decode("utf-8", errors)

    def stderr_text(self, errors: str = "strict") -> str:
        return self.stderr.decode("utf-8", errors)

    def combined_text(self, errors: str = "replace") -> str:
        """stdout then stderr, for human-facing failure excerpts."""
        return self.stdout.decode("utf-8", errors) + self.stderr.decode("utf-8", errors)


def _terminate_windows_tree(proc: "subprocess.Popen") -> None:
    """Walk the Windows timeout tree rooted at the exact child PID."""
    if proc.poll() is not None:
        return
    system_root = Path(os.environ.get("SystemRoot") or r"C:\Windows")
    taskkill = system_root / "System32" / "taskkill.exe"
    try:
        killed = subprocess.run(
            [str(taskkill), "/PID", str(proc.pid), "/T", "/F"],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            timeout=5,
            check=False,
        )
    except (OSError, subprocess.TimeoutExpired):
        proc.kill()
        return
    if killed.returncode != 0 and proc.poll() is None:
        proc.kill()


# A limit only stops a command that hangs, so it is far above what a busy machine
# needs. A sanitizer build makes both longer.
RUN_SECONDS = 60
BUILD_SECONDS = 120

# How long a timed-out command may take to show its stacks, how many of its
# processes are looked at and how much of each is printed.
STACK_SECONDS = 15.0
STACK_PROCESSES = 4
STACK_BYTES = 256 * 1024


def _tool_output(argv: Sequence, timeout: float) -> bytes:
    """Run a diagnostic tool and return its output, or why there is none."""
    try:
        done = subprocess.run(
            argv,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout,
            check=False,
            start_new_session=True,
        )
    except subprocess.TimeoutExpired:
        return f"{argv[0]} did not finish in {timeout:.0f} s\n".encode()
    except OSError as error:
        return f"{argv[0]}: {error.strerror}\n".encode()
    return done.stdout


def _live_processes(root: int) -> list:
    """The command and its live descendants as (pid, name), the command first."""
    children, names = {}, {}
    for line in _tool_output(["ps", "-A", "-o", "pid=,ppid=,stat=,comm="], 5).decode("utf-8", "replace").splitlines():
        fields = line.split(None, 3)
        # A zombie has no threads left to look at.
        if len(fields) < 4 or not fields[0].isdecimal() or fields[2].startswith("Z"):
            continue
        pid, parent = int(fields[0]), int(fields[1])
        children.setdefault(parent, []).append(pid)
        names[pid] = fields[3]
    if not names:
        return [(root, "")]  # No process list here: look at the command alone.
    found, pending = [], [root] if root in names else []
    while pending:
        pid = pending.pop(0)
        found.append((pid, names[pid]))
        pending.extend(children.get(pid, ()))
    return found


def _linux_thread_states(pid: int) -> bytes:
    """What the kernel says about each thread, which needs no debugger."""
    try:
        tasks = sorted(Path(f"/proc/{pid}/task").iterdir(), key=lambda entry: int(entry.name))
    except OSError:
        return b"the process has exited\n"
    rows = []
    for task in tasks:
        facts = []
        for name in ("comm", "wchan", "syscall"):
            try:
                value = (task / name).read_text(encoding="utf-8").strip()
                facts.append(f"{name}={value}")
            except OSError:
                facts.append(f"{name}=?")
        rows.append(f"thread {task.name}: {' '.join(facts)}\n")
    return "".join(rows).encode()


def _linux_debugger(pid: int, timeout: float) -> list | None:
    """The command that prints every thread's stack, or None without a debugger."""
    # Distributions may install LLDB under its version number only.
    names = ["lldb", *(f"lldb-{version}" for version in range(30, 13, -1))]
    if gdb := shutil.which("gdb"):
        command = [gdb, "-nx", "-batch", "-p", str(pid), "-ex", "thread apply all backtrace"]
    elif lldb := next(filter(None, map(shutil.which, names)), None):
        command = [lldb, "--no-lldbinit", "--batch", "-p", str(pid), "-o", "thread list", "-o", "thread backtrace all"]
    else:
        return None
    # Yama lets a process trace only its own descendants, and the debugger is
    # a sibling of the command. CI runners may raise it without a password.
    # We cannot kill what runs as root, so it brings its own time limit.
    try:
        restricted = Path("/proc/sys/kernel/yama/ptrace_scope").read_text(encoding="utf-8").strip() != "0"
    except OSError:
        restricted = False
    if restricted and os.geteuid() and os.environ.get("CI") and (sudo := shutil.which("sudo")):
        command = [sudo, "-n", "timeout", "-s", "KILL", f"{timeout:.0f}", *command]
    return command


def _thread_stacks(pid: int, timeout: float) -> bytes:
    if sys.platform == "darwin":
        text = _tool_output(["/usr/bin/sample", str(pid), "1", "-mayDie", "-file", "/dev/stdout"], timeout)
        # Statistics and the list of loaded libraries follow the stacks.
        return text.partition(b"\nTotal number in stack")[0]
    command = _linux_debugger(pid, timeout)
    stacks = _tool_output(command, timeout + 1) if command else b"neither gdb nor lldb is installed\n"
    return _linux_thread_states(pid) + stacks


def _report_hang(proc: "subprocess.Popen", argv: Sequence, timeout: float) -> None:
    """Print where the threads of a timed-out command are, before it is killed.

    A hang often leaves no output, and the stacks are gone with the process.
    They go straight to stderr: every suite gets them without changing how it
    reports a timeout. This is best effort and never changes the verdict.
    """
    if sys.platform not in ("darwin", "linux"):
        return
    parts = [f"---- still running after {timeout:g} s: {' '.join(argv)}\n".encode()]
    try:
        processes = _live_processes(proc.pid)
        if not processes:
            parts.append(b"the command has exited; a process it left behind holds its output open\n")
        # A debugger spends seconds on symbols, so look at all of them at once.
        with ThreadPoolExecutor(STACK_PROCESSES) as looking:
            chosen = processes[:STACK_PROCESSES]
            found = list(looking.map(lambda process: _thread_stacks(process[0], STACK_SECONDS), chosen))
        for (pid, name), text in zip(chosen, found):
            parts.append(f"---- threads of {pid} {name}\n".encode())
            parts.append(text[:STACK_BYTES] + (b"\n(cut)" if len(text) > STACK_BYTES else b"") + b"\n")
        if len(processes) > STACK_PROCESSES:
            parts.append(f"{len(processes) - STACK_PROCESSES} more processes\n".encode())
    except OSError as error:
        parts.append(f"cannot read the threads: {error}\n".encode())
    parts.append(b"---- end of threads\n")
    print(b"".join(parts).decode("utf-8", "replace"), end="", file=sys.stderr, flush=True)


@contextmanager
def terminate_tree(proc: "subprocess.Popen"):
    """Terminate an owned Popen tree and let the caller drain/reap it within the cleanup budget."""
    if os.name == "nt":
        _terminate_windows_tree(proc)
        yield None
        return
    # Keep the leader's PID reserved until the real group has been signalled.
    with _owned_process.terminate_posix_group(proc.pid, leader_unreaped=True) as deadline:
        try:
            yield max(0.0, deadline - time.monotonic())
        except subprocess.TimeoutExpired as error:
            for pipe in (proc.stdin, proc.stdout, proc.stderr):
                if pipe is not None:
                    pipe.close()
            proc.poll()
            raise _owned_process.RecoveryRequired("Timed-out command did not drain") from error


def run(
    argv: Sequence,
    *,
    cwd: Path | None = None,
    env: Mapping | None = None,
    stdin: bytes | None = None,
    timeout: float | None = None,
    check: bool = False,
) -> ProcResult:
    """Run one command to completion and capture its byte streams.

    timeout is the limit in an ordinary build; an instrumented build stretches
    it. It prints the stacks of the command's threads to our stderr, then
    terminates the whole child tree and returns timed_out=True with whatever
    was captured, rather than raising, so a runner records a timeout as an
    ordinary red verdict instead of aborting the whole suite.

    check=True raises CommandError on a non-zero exit, for setup steps whose
    failure should stop the run (probe compiles, fixture builds). Gate cases
    that are allowed to fail must leave check=False and inspect .ok.
    """
    argv = [str(a) for a in argv]
    timeout = scaled_timeout(timeout)
    popen_kwargs = dict(
        cwd=str(cwd) if cwd is not None else None,
        env=dict(env) if env is not None else None,
        stdin=subprocess.PIPE if stdin is not None else subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if os.name != "nt":
        # Own process group so a timeout kill reaches the tool's own children.
        popen_kwargs["start_new_session"] = True

    try:
        proc = subprocess.Popen(argv, **popen_kwargs)
    except OSError as exc:
        # A missing or non-executable tool is an ordinary red verdict, reported
        # the way a shell reports it: exit 127 with the reason on stderr. A
        # traceback here would bury the one useful line -- which binary is
        # absent -- under a stack from inside subprocess, and would abort a
        # runner partway instead of letting it report the step it was on.
        result = ProcResult(
            argv=tuple(argv),
            returncode=127,
            stdout=b"",
            stderr=f"{argv[0]}: {exc.strerror}\n".encode("utf-8"),
            timed_out=False,
        )
        if check:
            raise CommandError(result)
        return result

    timed_out = False
    try:
        out, err = proc.communicate(input=stdin, timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out = True
        _report_hang(proc, argv, timeout)
        with terminate_tree(proc) as cleanup_timeout:
            out, err = proc.communicate(timeout=cleanup_timeout)

    result = ProcResult(
        argv=tuple(argv),
        returncode=proc.returncode if proc.returncode is not None else -1,
        stdout=out or b"",
        stderr=err or b"",
        timed_out=timed_out,
    )
    if check and not result.ok:
        raise CommandError(result)
    return result


def run_passthrough(
    argv: Sequence,
    *,
    cwd: Path | None = None,
    env: Mapping | None = None,
    timeout: float | None = None,
) -> int:
    """Run one command with the parent's own stdout/stderr, returning its exit code.

    For runners that only relay a step's output and judge it by the exit code.
    Capturing the two streams separately and echoing them back reorders the
    output: a tool that interleaves progress on stdout with logging on stderr
    comes out with all of one stream and then all of the other. Handing the
    child the real descriptors keeps the interleaving the user would see, which
    is what the shell runners did.

    Use run() instead whenever the output has to be inspected.
    """
    argv = [str(a) for a in argv]
    timeout = scaled_timeout(timeout)
    popen_kwargs = dict(
        cwd=str(cwd) if cwd is not None else None,
        env=dict(env) if env is not None else None,
        stdin=subprocess.DEVNULL,
    )
    if os.name != "nt":
        popen_kwargs["start_new_session"] = True

    # Our own buffered writes must land before the child's, or a label printed
    # here would surface after the output it introduces.
    sys.stdout.flush()
    sys.stderr.flush()

    try:
        proc = subprocess.Popen(argv, **popen_kwargs)
    except OSError as exc:
        sys.stderr.write(f"{argv[0]}: {exc.strerror}\n")
        return 127
    try:
        return proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        _report_hang(proc, argv, timeout)
        with terminate_tree(proc) as cleanup_timeout:
            proc.wait(timeout=cleanup_timeout)
        return 124


class CommandError(RuntimeError):
    """A check=True command failed. Carries the full result for the report."""

    def __init__(self, result: ProcResult) -> None:
        self.result = result
        shown = " ".join(result.argv)
        state = "timed out" if result.timed_out else f"exit {result.returncode}"
        super().__init__(f"command {state}: {shown}")
