#!/usr/bin/env python3
"""Task 254: reject linear RSS growth from first-class mutable capture cells."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from peak_rss import run_measured


def measured(command: list[str], cwd: Path) -> tuple[bytes, int]:
    code, output, peak = run_measured(command, cwd)
    if code != 0:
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
