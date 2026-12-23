#!/usr/bin/env python3
"""Task 254: reject linear RSS growth from first-class mutable capture cells."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def windows_peak_rss(proc: subprocess.Popen[bytes]) -> int:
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


def wait_for_peak_rss(proc: subprocess.Popen[bytes]) -> int:
    """Reap the process and return the peak resident size the OS recorded, in bytes.

    The peak is read once, after the process has ended. Sampling a running
    process misses the peak of one that ends between two samples, and reads
    nothing at all from one that ends before the first.

    Linux counts the image a process had before exec, which is a copy of this
    script, so a program smaller than this script reports the size of this
    script. That can only shorten the growth, by less than the script's size.
    """
    if os.name == "nt":
        # Popen keeps the process handle open, and the counters stay readable
        # through it after the process has ended.
        proc.wait()
        return windows_peak_rss(proc)
    _, status, usage = os.wait4(proc.pid, 0)
    proc.returncode = os.waitstatus_to_exitcode(status)
    # macOS reports bytes, Linux and the BSDs report KiB.
    return usage.ru_maxrss if sys.platform == "darwin" else usage.ru_maxrss * 1024


def measured(command: list[str], cwd: Path) -> tuple[bytes, int]:
    with subprocess.Popen(
        command,
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    ) as proc:
        assert proc.stdout is not None
        output = proc.stdout.read()
        peak = wait_for_peak_rss(proc)
    if proc.returncode != 0:
        raise RuntimeError(f"workload failed ({' '.join(command)}): bytes={output.rstrip()!r}")
    if b"cell_churn_ok" not in output:
        raise RuntimeError(f"workload did not publish its completion marker: bytes={output!r}")
    if peak <= 0:
        raise RuntimeError("peak RSS could not be measured")
    return output, peak


def assert_bounded(name: str, prefix: list[str], cwd: Path, small: int, large: int,
                   max_growth: int) -> None:
    _, small_peak = measured([*prefix, str(small)], cwd)
    _, large_peak = measured([*prefix, str(large)], cwd)
    growth = large_peak - small_peak
    print(
        f"{name}: small={small_peak / 1048576:.1f} MiB "
        f"large={large_peak / 1048576:.1f} MiB growth={growth / 1048576:.1f} MiB"
    )
    if growth > max_growth:
        raise RuntimeError(
            f"{name} mutable-capture residue grows with iteration count: "
            f"{growth / 1048576:.1f} MiB > {max_growth / 1048576:.1f} MiB"
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--xray", type=Path, required=True)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--small", type=int, default=20000)
    parser.add_argument("--large", type=int, default=2000000)
    parser.add_argument("--max-growth-mib", type=int, default=64)
    parser.add_argument("--require-aot", action="store_true")
    args = parser.parse_args()

    xray = args.xray.resolve()
    source = args.source.resolve()
    cwd = source.parents[3]
    max_growth = args.max_growth_mib * 1024 * 1024
    assert_bounded("VM", [str(xray), "run", str(source)], cwd, args.small, args.large,
                   max_growth)

    with tempfile.TemporaryDirectory(prefix="xray-task254-") as temp:
        native = Path(temp) / ("cell-rss.exe" if os.name == "nt" else "cell-rss")
        built = subprocess.run(
            [str(xray), "build", "--native", "-o", str(native), str(source)],
            cwd=cwd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            check=False,
        )
        if built.returncode != 0:
            if args.require_aot:
                raise RuntimeError(f"hosted AOT provider is required: bytes={built.stdout!r}")
            print("AOT: SKIP (hosted provider unavailable on this machine)")
            return 0
        assert_bounded("AOT", [str(native)], cwd, args.small, args.large, max_growth)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except RuntimeError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
