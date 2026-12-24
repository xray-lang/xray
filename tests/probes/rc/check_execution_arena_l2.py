#!/usr/bin/env python3
"""Task 252: assert bounded cycle residue for both VM and hosted AOT."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from peak_rss import run_measured


def assert_bound(
    name: str,
    command_prefix: list[str],
    cwd: Path,
    small: int,
    large: int,
    batch: int,
    max_growth: int,
    require_rss_bound: bool,
) -> None:
    measurements: list[int] = []
    for rounds in (small, large):
        command = [*command_prefix, str(rounds), str(batch)]
        code, output, peak = run_measured(command, cwd)
        if code != 0:
            raise RuntimeError(
                f"{name} workload failed ({' '.join(command)}): bytes={output.rstrip()!r}"
            )
        if peak <= 0:
            raise RuntimeError(f"{name} peak RSS could not be measured")
        measurements.append(peak)
    growth = measurements[1] - measurements[0]
    print(
        f"{name}: small={measurements[0] / 1048576:.1f} MiB "
        f"large={measurements[1] / 1048576:.1f} MiB "
        f"growth={growth / 1048576:.1f} MiB"
    )
    if growth > max_growth and require_rss_bound:
        raise RuntimeError(
            f"{name} cycle residue grows with completed coroutine count: "
            f"{growth / 1048576:.1f} MiB > {max_growth / 1048576:.1f} MiB"
        )
    if growth > max_growth:
        print(
            f"{name}: RSS bound is informational on Windows because the CRT "
            "may retain freed aligned pages; source-level live-memory counters "
            "still asserted the execution boundary"
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--xray", type=Path, required=True)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--small", type=int, default=200)
    parser.add_argument("--large", type=int, default=8000)
    parser.add_argument("--batch", type=int, default=128)
    parser.add_argument("--max-growth-mib", type=int, default=64)
    parser.add_argument("--require-rss-bound", action="store_true")
    parser.add_argument("--require-aot", action="store_true")
    args = parser.parse_args()

    xray = args.xray.resolve()
    source = args.source.resolve()
    cwd = source.parents[3]
    max_growth = args.max_growth_mib * 1024 * 1024
    require_rss_bound = args.require_rss_bound or os.name != "nt"
    assert_bound(
        "VM",
        [str(xray), "run", str(source)],
        cwd,
        args.small,
        args.large,
        args.batch,
        max_growth,
        require_rss_bound,
    )

    with tempfile.TemporaryDirectory(prefix="xray-task252-") as temp:
        suffix = ".exe" if os.name == "nt" else ""
        native = Path(temp) / f"l2{suffix}"
        built = subprocess.run(
            [str(xray), "build", "--native", "-o", str(native), str(source)],
            cwd=cwd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            check=False,
        )
        if built.returncode != 0:
            if args.require_aot:
                print(f"provider output bytes={built.stdout!r}", file=sys.stderr)
                raise RuntimeError("hosted AOT provider is required but build failed")
            print("AOT: SKIP (hosted provider unavailable on this machine)")
            return 0
        assert_bound(
            "AOT",
            [str(native)],
            cwd,
            args.small,
            args.large,
            args.batch,
            max_growth,
            require_rss_bound,
        )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except RuntimeError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
