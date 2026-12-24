"""Run a program and read the peak resident size the operating system kept for it."""

from __future__ import annotations

import os
from pathlib import Path
import subprocess
import sys


def _windows_peak_rss(proc: subprocess.Popen[bytes]) -> int:
    import ctypes
    from ctypes import wintypes

    class Counters(ctypes.Structure):
        _fields_ = [
            ("cb", wintypes.DWORD),
            ("PageFaultCount", wintypes.DWORD),
            ("PeakWorkingSetSize", ctypes.c_size_t),
            ("WorkingSetSize", ctypes.c_size_t),
            ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
            ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
            ("PagefileUsage", ctypes.c_size_t),
            ("PeakPagefileUsage", ctypes.c_size_t),
            ("PrivateUsage", ctypes.c_size_t),
        ]

    counters = Counters()
    counters.cb = ctypes.sizeof(counters)
    ok = ctypes.windll.psapi.GetProcessMemoryInfo(
        wintypes.HANDLE(int(proc._handle)),  # type: ignore[attr-defined]
        ctypes.byref(counters),
        counters.cb,
    )
    return int(counters.PeakWorkingSetSize) if ok else 0


def _wait_for_peak_rss(proc: subprocess.Popen[bytes]) -> int:
    if os.name == "nt":
        # Popen keeps the process handle open, and the counters stay readable
        # through it after the process has ended.
        proc.wait()
        return _windows_peak_rss(proc)
    _, status, usage = os.wait4(proc.pid, 0)
    proc.returncode = os.waitstatus_to_exitcode(status)
    # macOS reports bytes, Linux and the BSDs report KiB.
    return usage.ru_maxrss if sys.platform == "darwin" else usage.ru_maxrss * 1024


def run_measured(command: list[str], cwd: Path) -> tuple[int, bytes, int]:
    """Return the exit code, the output and the peak resident size in bytes.

    The peak is read once, after the program has ended. Sampling a running
    program misses the peak of one that ends between two samples, and reads
    nothing at all from one that ends before the first. A peak of 0 means that
    the system gave no value.

    Linux also counts the memory a process had before exec, which is that of
    the calling script, so a program smaller than the script reports the size
    of the script. The growth between two runs can come out too small by less
    than that size, never too large.
    """
    with subprocess.Popen(
        command,
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    ) as proc:
        assert proc.stdout is not None
        output = proc.stdout.read()
        peak = _wait_for_peak_rss(proc)
    return proc.returncode, output, peak
