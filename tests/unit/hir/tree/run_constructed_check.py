#!/usr/bin/env python3
# xray - Lightweight typed scripting with native concurrency
# https://www.xray-lang.org
# Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
# Licensed under the MIT License
"""Check that the compiler agrees with the code it constructs.

A build with assertions checks constructed code in more ways than a release
build does. When such a check fails, the compiler is wrong and not the program,
but a user only sees a refusal. None of the programs that both backends run may
be refused that way.
"""
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

DIRECTORIES = ("stdlib", "demos", "tests/diff/cases", "tests/fixtures/xir_language")
PARTS = 4
LEAST_PROGRAMS = 700
FAILURE = "constructed XIR failed checking"


def main() -> int:
    tool, root = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    sources = sorted(path for name in DIRECTORIES for path in (root / name).rglob("*.xr"))
    with tempfile.TemporaryDirectory() as scratch:
        def part(index: int) -> subprocess.CompletedProcess:
            listing = Path(scratch) / f"programs-{index}.txt"
            listing.write_text("".join(f"{path}\n" for path in sources[index::PARTS]), encoding="utf-8")
            return subprocess.run([tool, "--functions", "--quiet", "--list", listing], cwd=root,
                                  capture_output=True, text=True, encoding="utf-8", errors="strict")
        with ThreadPoolExecutor(PARTS) as pool:
            runs = list(pool.map(part, range(PARTS)))
    lines = [line for run in runs for line in run.stdout.splitlines()]
    checked = sum(line.startswith("packet ") for line in lines)
    wrong = [line for line in lines if line.startswith("refused ") and FAILURE in line]
    broken = [run for run in runs if run.returncode]
    for run in broken:
        print(f"hirdump exited with {run.returncode}")
        sys.stderr.write(run.stderr[-20000:])
    for line in wrong:
        print(line)
    print(f"{len(sources)} programs, {checked} accepted, {len(wrong)} with wrong code")
    if checked < LEAST_PROGRAMS:
        print(f"fewer than {LEAST_PROGRAMS} programs were accepted")
    return 1 if broken or wrong or checked < LEAST_PROGRAMS else 0


if __name__ == "__main__":
    sys.exit(main())
