#!/usr/bin/env python3
# xray - Lightweight typed scripting with native concurrency
# https://www.xray-lang.org
# Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
# Licensed under the MIT License
"""Compare the checked code that two builds of the compiler make of one tree.

A change that only moves work inside the compiler must not change what the
compiler produces. Both builds of the hirdump tool read the same sources, so a
difference comes from the compiler alone. The report gives the share of programs
and of functions with the same bytes, and names the first functions that differ.
A refused program has no code. Its place and message are compared instead. The
places, declarations and calls that editors and debuggers read are compared as
one digest for each accepted program; hirdump --facts prints them.

    compare_checked_code.py BEFORE AFTER [--root TREE] [--jobs N] [PATH...]

BEFORE and AFTER are hirdump programs. Without a PATH every .xr file that the
tree tracks is compared. The exit status is 1 when anything differs.
"""
import argparse
import os
import subprocess
import sys
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from itertools import zip_longest
from pathlib import Path

SHOWN = 20


@dataclass
class Program:
    result: str
    functions: list[tuple[str, str]] = field(default_factory=list)
    facts: str = ""

    @property
    def kind(self) -> str:
        return self.result.partition(" ")[0]


def parse(output: str) -> dict[str, Program]:
    """Read the lines of one run, keyed by the path of the program."""
    programs: dict[str, Program] = {}
    current = None
    for line in output.splitlines():
        kind, _, rest = line.partition(" ")
        if kind == "function" and current is not None:
            digest, size, name = rest.split(" ", 2)
            current.functions.append((name, f"{digest} {size}"))
        elif kind == "packet":
            digest, size, path = rest.split(" ", 2)
            current = programs[path] = Program(f"accepted {digest} {size}")
        elif kind == "facts" and current is not None:
            current.facts = rest.partition(" ")[0]
        elif kind == "refused":
            status, place, text = rest.split(" ", 2)
            path, _, message = text.partition(": ")
            programs[path] = Program(f"refused {status} {place} {message}")
            current = None
    return programs


def run(tool: Path, root: Path, paths: list[str], jobs: int) -> dict[str, Program]:
    environment = os.environ | {"XRAY_STDLIB_PATH": str(root / "stdlib")}

    def part(index: int) -> dict[str, Program]:
        listing = Path(scratch) / f"programs-{index}.txt"
        listing.write_text("".join(f"{path}\n" for path in paths[index::jobs]), encoding="utf-8")
        done = subprocess.run([tool, "--functions", "--quiet", "--list", listing], cwd=root, env=environment,
                              stdin=subprocess.DEVNULL, capture_output=True)
        # A diagnostic can quote source bytes that are not UTF-8.
        output, errors = (stream.decode("utf-8", "backslashreplace") for stream in (done.stdout, done.stderr))
        # Status 1 says that the program tree has a gap, which another test
        # answers. A crash would hide the programs after it.
        if done.returncode not in (0, 1) or "\nload " not in output:
            raise RuntimeError(f"{tool} stopped with {done.returncode}: {errors[-2000:]}")
        return parse(output)

    merged: dict[str, Program] = {}
    with tempfile.TemporaryDirectory() as scratch, ThreadPoolExecutor(jobs) as pool:
        for programs in pool.map(part, range(jobs)):
            merged |= programs
    return merged


def same_functions(before: Program, after: Program) -> tuple[int, int, list[str]]:
    """Count functions with the same name and bytes, and name the others.

    Two functions can share a name, so names count as often as they occur."""
    left, right = Counter(before.functions), Counter(after.functions)
    same = (left & right).total()
    lost, new = (left - right).elements(), (right - left).elements()
    changed = [a[0] if a and b and a[0] == b[0] else f"{a[0] if a else 'nothing'} -> {b[0] if b else 'nothing'}"
               for a, b in zip_longest(sorted(lost), sorted(new))]
    return same, max(left.total(), right.total()), changed


def compare(before: dict[str, Program], after: dict[str, Program]) -> tuple[Counter, list[str]]:
    counts: Counter = Counter()
    lines = []
    for path in sorted(before.keys() | after.keys()):
        left, right = before.get(path, Program("not parsed")), after.get(path, Program("not parsed"))
        kind = "accepted" if "accepted" in (left.kind, right.kind) else "refused"
        counts[f"{kind} programs"] += 1
        same, total, changed = same_functions(left, right)
        counts["functions"] += total
        counts["same functions"] += same
        if left.result == right.result and left.facts != right.facts:
            lines.append(f"{path}: the code is the same, the places or declarations beside it are not")
        elif left.result == right.result:
            counts[f"same {kind} programs"] += 1
        elif left.kind == right.kind == "accepted":
            where = ", ".join(changed[:3]) + (f" and {len(changed) - 3} more" if len(changed) > 3 else "")
            lines.append(f"{path}: {same} of {total} functions are the same: {where or 'only the module differs'}")
        else:
            lines.append(f"{path}: {left.result} -> {right.result}")
    return counts, lines


def share(counts: Counter, name: str) -> str:
    total = counts[name]
    same = counts[f"same {name}"]
    return f"{name}: {same} of {total} are the same" + (f" ({100 * same / total:.3f}%)" if total else "")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 4))
    parser.add_argument("--all", action="store_true", help="show every difference")
    parser.add_argument("paths", nargs="*", metavar="PATH")
    options = parser.parse_args()
    root = options.root.resolve()
    paths = options.paths or subprocess.run(
        ["git", "-C", root, "ls-files", "-z", "--", "*.xr"], check=True, capture_output=True, text=True,
        encoding="utf-8", errors="strict").stdout.rstrip("\0").split("\0")
    options.jobs = min(options.jobs, len(paths))
    before, after = (run(tool.resolve(), root, paths, options.jobs) for tool in (options.before, options.after))
    counts, lines = compare(before, after)
    for line in lines if options.all else lines[:SHOWN]:
        print(line)
    if len(lines) > SHOWN and not options.all:
        print(f"and {len(lines) - SHOWN} more programs; --all shows them")
    for name in ("accepted programs", "refused programs", "functions"):
        print(share(counts, name))
    print(f"files without a result: {len(paths) - len(before.keys() | after.keys())}, not parsed or without imports")
    if not counts["functions"]:
        print("no function was compared")
        return 1
    return 1 if lines else 0


if __name__ == "__main__":
    sys.exit(main())
