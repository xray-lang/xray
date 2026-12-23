#!/usr/bin/env python3
# xray - Lightweight typed scripting with native concurrency
# https://www.xray-lang.org
# Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
# Licensed under the MIT License
"""Build the program tree of the library and the test programs.

The tool walks the syntax with the parser's own visitor and fails when a syntax
node has no fitting tree node. With --names it also fails when an accepted
program has a name the tree cannot resolve, a name that leads elsewhere than in
the compiler, an argument that fills another parameter, or an expression of
another type. An expression whose type depends on code the compiler runs waits
for it. Programs that do not parse are refusal fixtures and are only counted.
"""
import re
import subprocess
import sys
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

DIRECTORIES = ("stdlib", "demos", "tests/regression", "tests/diff/cases", "tests/unit", "tests/fixtures/lir_cli",
               "tests/stdlib")
PARTS = 4
# A constant total would need an edit for each new program. These only catch a
# run that silently looked at little or nothing.
LEAST = {"programs": 2000, "expressions": 1_000_000, "operators": 100_000}
LEAST_NAMES = {"accepted programs": 1000, "names compared": 200_000, "same arguments": 20_000,
               "types compared": 2_000_000}
# A type that waits is one the tree does not know yet. The other counts of
# names and arguments that wait have to be zero.
MOST_NAMES = {"types waiting": 40, "names waiting": 0, "callees waiting": 0}
# Kinds that only a refused or a very rare program contains.
RARE = {"cancelled", "assembly"}


def main() -> int:
    tool, root = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    sources = sorted(path for name in DIRECTORIES for path in (root / name).rglob("*.xr"))
    names = sys.argv[3:4] == ["--names"]
    totals: Counter[str] = Counter()
    kinds: Counter[str] = Counter()
    failed = False
    with tempfile.TemporaryDirectory() as scratch:
        def part(index: int) -> subprocess.CompletedProcess:
            listing = Path(scratch) / f"programs-{index}.txt"
            listing.write_text("".join(f"{path}\n" for path in sources[index::PARTS]), encoding="utf-8")
            return subprocess.run([tool, *sys.argv[3:4], "--quiet", "--kinds", "--list", listing], cwd=root,
                                  capture_output=True, text=True, encoding="utf-8", errors="strict")
        with ThreadPoolExecutor(PARTS) as pool:
            runs = list(pool.map(part, range(PARTS)))
    for run in runs:
        for line in run.stdout.splitlines():
            kind = re.fullmatch(r"kind (\S+) (\d+)", line)
            if kind:
                kinds[kind[1]] += int(kind[2])
                continue
            for name, value in re.findall(r"([a-z ]+) (\d+)(?![\d.])", line):
                totals[name.strip()] += int(value)
        if run.returncode:
            failed = True
            print(f"hirdump exited with {run.returncode}")
            sys.stdout.write(run.stdout[-20000:])
            sys.stderr.write(run.stderr[-20000:])
    for name, value in totals.items():
        print(f"{name}: {value}")
    least_of = LEAST | LEAST_NAMES if names else LEAST
    small = [name for name, least in least_of.items() if totals[name] < least]
    absent = [kind for kind, count in kinds.items() if not count and kind not in RARE]
    many = [name for name, most in MOST_NAMES.items() if names and totals[name] > most]
    for name in many:
        print(f"too many {name}: {totals[name]}; hirdump --waiting names them")
    for name in small:
        print(f"too few {name}: {totals[name]}")
    for kind in absent:
        print(f"no program has a {kind} node")
    return 1 if failed or small or many or absent or not kinds else 0


if __name__ == "__main__":
    sys.exit(main())
