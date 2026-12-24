#!/usr/bin/env python3
"""Every diagnostic names a line and a column.

`xray run` renders diagnostics through xdiag_fmt.h, which clamps an unset
column to 1 (`if (column <= 0) column = 1;`). That clamp is good for readers
and terrible for measurement: a diagnostic that never computed a column becomes
indistinguishable from one deliberately pointing at the start of a statement.
`xray check` prints the raw span, so this gate reads THAT and sees the zeros.

What it measures is therefore not "does the caret look plausible" -- the expected
files and their `misplaced` lines carry that human judgement -- but the strictly
mechanical question of whether the compiler computed a position at all.

Usage: check_diagnostic_positions.py [--list]
Environment:
    XRAY / XRAY_BIN   the xray binary
    XRAY_TEST_JOBS    parallelism (default: number of CPUs)
"""

from __future__ import annotations

import os
import re
import sys
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path


def _bootstrap() -> None:
    lib = Path(__file__).resolve().parents[1] / "lib"
    if str(lib) not in sys.path:
        sys.path.insert(0, str(lib))


_bootstrap()
from xraytest import platform, proc  # noqa: E402

platform.configure_utf8_stdio()

SCRIPT_DIR = Path(__file__).resolve().parent
PROJECT_DIR = SCRIPT_DIR.parent.parent

# `xray check` writes one line per diagnostic: `<file>:<line>:<col>: error: ...`
CHECK_LINE_RE = re.compile(
    r"^(?P<file>\S.*?):(?P<line>[0-9]+):(?P<col>[0-9]+): (?:error|warning|note): ",
    re.MULTILINE)


@dataclass(frozen=True)
class CasePositions:
    case: Path
    rows: list[tuple[str, int, int]]
    timed_out: bool
    output: str


def collect_cases() -> list[Path]:
    cases: list[Path] = []
    for directory in sorted(p for p in SCRIPT_DIR.iterdir() if p.is_dir()):
        cases.extend(sorted(directory.glob("*.xr")))
    return cases


def check_one(xray: Path, case: Path,
              timeout: float | None) -> CasePositions:
    env = dict(os.environ)
    inherited = os.environ.get("XRAY_TYPEPATH", "")
    env["XRAY_TYPEPATH"] = (f"{case.parent}{os.pathsep}{inherited}"
                            if inherited else str(case.parent))
    env["NO_COLOR"] = "1"
    result = proc.run([xray, "check", case], env=env, timeout=timeout)
    output = result.combined_text()
    return CasePositions(
        case=case,
        rows=[(case.name, int(m.group("line")), int(m.group("col")))
              for m in CHECK_LINE_RE.finditer(output)],
        timed_out=result.timed_out,
        output=output)


def main(argv: list[str]) -> int:
    listing = "--list" in argv
    xray = Path(os.environ.get("XRAY")
                or os.environ.get("XRAY_BIN")
                or str(PROJECT_DIR / "build" / platform.exe_name("xray")))
    if not (xray.is_file() and os.access(xray, os.X_OK)):
        print(f"Error: xray not found at {xray}")
        return 1

    cases = collect_cases()
    jobs = platform.env_int("XRAY_TEST_JOBS", platform.cpu_count())
    timeout = platform.env_timeout("XRAY_TEST_CASE_TIMEOUT", 30)
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        outcomes = list(pool.map(
            lambda c: check_one(xray, c, timeout), cases))
    emitted = [row for outcome in outcomes for row in outcome.rows]
    timed_out = [outcome for outcome in outcomes if outcome.timed_out]

    no_line = [row for row in emitted if row[1] < 1]
    no_column = [row for row in emitted if row[1] >= 1 and row[2] < 1]
    degenerate = {row[0] for row in no_line + no_column}

    print("Diagnostic position census (raw spans, via `xray check`)")
    print("========================================")
    print(f"cases:              {len(cases)}")
    print(f"diagnostics:        {len(emitted)}")
    print(f"complete positions: {len(emitted) - len(no_line) - len(no_column)}")
    print(f"line but no column: {len(no_column)}")
    print(f"no line at all:     {len(no_line)}")
    print(f"cases affected:     {len(degenerate)}")
    print(f"cases timed out:    {len(timed_out)}")

    if timed_out:
        print("")
        for outcome in timed_out:
            relative = outcome.case.relative_to(SCRIPT_DIR)
            seconds = "unbounded" if timeout is None else f"{timeout:g} seconds"
            print(f"FAIL: {relative} timed out after {seconds}; "
                  "process tree was terminated")
            partial = outcome.output.strip()
            if partial:
                print("Partial output:")
                print(partial[-2000:])
        return 1

    if listing:
        print("")
        for name, count in sorted(Counter(
                row[0] for row in no_line + no_column).items()):
            print(f"  {name}: {count}")

    if degenerate:
        print("")
        print(f"FAIL: {len(no_column)} diagnostics have no column and {len(no_line)} have no line")
        print("An emission point drops its place in the source. Pass the place through.")
        print("Run with --list to see which cases are affected.")
        return 1

    print("")
    print("PASS: every diagnostic names its line and column")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
