#!/usr/bin/env python3
"""Programs that the checker must refuse, at the RIGHT PLACE and with the right words.

`xray check` reads each program. Its expected file, <case>.xr.expected, pins a
position and words for each diagnostic, and the runner matches them against single
diagnostics rather than against the whole output. See `expected_format.py` for the
grammar. A diagnostic without a line or a column always fails.

Writing a good case: make the missing diagnostic the ONLY defect, so the program
would otherwise compile and run to completion.

A diagnostic that lands somewhere other than where it should is a compiler
defect this suite cannot fix -- `src/` is out of its reach. Such a case pins
the position the compiler currently reports and adds a `misplaced` line naming
the position it should report; the run counts it as a position gap instead of a
pass. Fixing the compiler makes the gate demand the corrected position.

No diagnostic may use a word of the compiler's own design. A program under
`several/` holds more than one mistake: its expected file pins all of them, and
one diagnostic too many fails the case as well.

known_failures.txt lists the cases that do not meet their expectation yet, each
with what happens instead. The list may only shrink. A failure outside it, a
listed case that passes and a listed case that fails in another way all fail the
run; `--update` drops passing cases and refuses to add any.

Cases are independent, so they run concurrently. Results are collected and
reported in sorted (category, filename) order, so the report and the tallies
are byte-for-byte deterministic regardless of completion order.

Environment:
    XRAY / XRAY_BIN   the xray binary
    XRAY_TEST_JOBS    parallelism (default: number of CPUs)
    XRAY_TEST_CASE_TIMEOUT  per-case seconds (default: 30)

Usage: run_compile_error_tests.py
"""

from __future__ import annotations

import argparse
import os
import re
import sys
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path


def _bootstrap() -> None:
    lib = Path(__file__).resolve().parents[1] / "lib"
    if str(lib) not in sys.path:
        sys.path.insert(0, str(lib))
    here = str(Path(__file__).resolve().parent)
    if here not in sys.path:
        sys.path.insert(0, here)


_bootstrap()
from expected_format import (  # noqa: E402
    ExpectedFormatError, expected_path_for, match_assertions, parse_diagnostics,
    parse_expected)
from xraytest import platform, proc  # noqa: E402

platform.configure_utf8_stdio()

SCRIPT_DIR = Path(__file__).resolve().parent
PROJECT_DIR = SCRIPT_DIR.parent.parent

RED = "\033[0;31m"
GREEN = "\033[0;32m"
YELLOW = "\033[0;33m"
BLUE = "\033[0;34m"
NC = "\033[0m"

PASS, FAIL, MISPLACED = "PASS", "FAIL", "MISPLACED"

# Words of the compiler's own design. A user has no way to know what they mean.
INTERNAL_WORDS_RE = re.compile(
    r"\b(admitted|governed|canonical|nominal|recipe|authority|lower(?:ed|ing)|X?[HL]?IR|witness|carrier"
    r"|obligation|provenance|materializ(?:ed|ation)|transaction|executable|ordinal|inventory"
    r"|normalization|denominator|contextual|monomorphi[sz]\w*|binder)\b|\$\w+")

# In this category every mistake of the program is pinned, so a further
# diagnostic is one that another mistake caused.
COMPLETE_CATEGORY = "several"

KNOWN_FAILURES = SCRIPT_DIR / "known_failures.txt"
# How a case fails, from the most to the least serious.
ACCEPTED, WRONG_DIAGNOSTIC = "accepted", "wrong-diagnostic"
OTHER = "invalid"


class SelectionError(ValueError):
    """Raised when an exact compile-error selection is not trustworthy."""


@dataclass
class Result:
    category: str
    filename: str
    verdict: str
    report: str
    reason: str = ""


def run_one_case(xray: Path, case: Path, timeout: float | None) -> Result:
    category, name = case.parent.name, case.name

    env = dict(os.environ)
    inherited = os.environ.get("XRAY_TYPEPATH", "")
    env["XRAY_TYPEPATH"] = (f"{case.parent}{os.pathsep}{inherited}"
                            if inherited else str(case.parent))
    env["NO_COLOR"] = "1"
    result = proc.run([xray, "check", case], env=env, timeout=timeout)
    # xray emits plain, un-coloured diagnostics whenever stderr is not a
    # terminal, which is always the case here, so there is nothing to strip.
    # Trailing newlines go, matching the shell's `$(...)` capture: the report
    # adds its own, and keeping them doubled every blank line in the output.
    output = result.combined_text().rstrip("\n")

    try:
        assertions = parse_expected(expected_path_for(case))
    except ExpectedFormatError as bad:
        return Result(category, name, FAIL, f"  {RED}✗{NC} {name} - {bad}\n")

    if result.timed_out:
        budget = "configured budget" if timeout is None else f"{timeout:g} seconds"
        detail = f"\n    Partial output: {output}" if output else ""
        return Result(category, name, FAIL, (
            f"  {RED}✗{NC} {name} - compiler timed out after {budget}; "
            "the child process tree was terminated"
            f"{detail}\n"))

    if result.returncode == 0:
        return Result(category, name, FAIL,
                      f"  {RED}✗{NC} {name} - should have failed but succeeded\n", ACCEPTED)
    diagnostics = parse_diagnostics(output)
    failures = match_assertions(assertions, diagnostics, name)
    for item in diagnostics:
        if item.file and (not item.line or not item.col):
            failures.append(f"no line or no column: {item.text.splitlines()[0]}")
        words = sorted({found.group(0) for found in INTERNAL_WORDS_RE.finditer(item.text)})
        if words and item.level != "note":
            failures.append(f"internal words {', '.join(words)} at {item.position_text(name)}")
    if category == COMPLETE_CATEGORY and len(diagnostics) != len(assertions):
        failures.append(f"{len(diagnostics)} diagnostics for {len(assertions)} mistakes")
    if failures:
        listed = "".join(f"\n      - {line}" for line in failures)
        return Result(category, name, FAIL, (
            f"  {RED}✗{NC} {name} - diagnostics do not match the expected "
            f"assertions:{listed}\n"
            f"    Output: {output}\n"), WRONG_DIAGNOSTIC)

    gaps = [f"points at {a.position_text()}, should point at {a.misplaced_text()}"
            for a in assertions if a.misplaced]
    gaps += [a.where.gap_reason() for a in assertions if a.where.degenerate]
    if gaps:
        listed = "".join(f"\n      - {gap}" for gap in gaps)
        return Result(category, name, MISPLACED, (
            f"  {BLUE}?{NC} {name} - rejected, but the diagnostic is "
            f"misplaced:{listed}\n"))

    return Result(category, name, PASS,
                  f"  {GREEN}✓{NC} {name} - correctly rejected\n")


def read_known_failures() -> dict[str, str]:
    known = {}
    for line in KNOWN_FAILURES.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        reason, _, case = line.partition(" ")
        if reason not in (ACCEPTED, WRONG_DIAGNOSTIC) or not case or case in known:
            raise SelectionError(f"invalid line in {KNOWN_FAILURES.name}: {line}")
        known[case] = reason
    return known


def compare_known_failures(results: list[Result], known: dict[str, str]) -> list[str]:
    """Return every difference between the listed and the observed failures."""
    differences = []
    observed = {f"{item.category}/{item.filename}": item for item in results}
    for case, item in observed.items():
        reason = (item.reason or OTHER) if item.verdict == FAIL else ""
        listed = known.get(case, "")
        if reason and not listed:
            differences.append(f"new failure ({reason}): {case}")
        elif listed and not reason:
            differences.append(f"now passes: {case}")
        elif reason != listed:
            differences.append(f"{listed} became {reason}: {case}")
    return differences


def drop_passing(results: list[Result]) -> None:
    passing = {f"{item.category}/{item.filename}" for item in results if item.verdict != FAIL}
    lines = KNOWN_FAILURES.read_text(encoding="utf-8").splitlines(keepends=True)
    KNOWN_FAILURES.write_text("".join(
        line for line in lines if line.startswith("#") or line.rstrip("\n").partition(" ")[2] not in passing),
        encoding="utf-8", newline="\n")


def collect_cases(selected: list[str]) -> list[Path]:
    """Every case, one directory level of categories, or the ones named."""
    cases = [case for case in sorted(SCRIPT_DIR.glob("*/*.xr"))
             if not selected or case.relative_to(SCRIPT_DIR).as_posix() in selected]
    if len(cases) < len(set(selected)):
        found = {case.relative_to(SCRIPT_DIR).as_posix() for case in cases}
        raise SelectionError(f"no such case: {', '.join(sorted(set(selected) - found))}")
    return cases


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--case", action="append", default=[], metavar="CATEGORY/NAME.XR",
        help="run one exact case; repeat to select more than one")
    parser.add_argument("--update", action="store_true",
                        help="drop the known failures that pass now")
    args = parser.parse_args(argv[1:])
    if args.update and args.case:
        parser.error("--update needs the complete run")

    xray = Path(os.environ.get("XRAY")
                or os.environ.get("XRAY_BIN")
                or str(PROJECT_DIR / "build" / platform.exe_name("xray")))
    if not (xray.is_file() and os.access(xray, os.X_OK)):
        print(f"Error: xray not found at {xray}")
        print("Build xray first or set XRAY environment variable")
        return 1

    jobs = platform.env_int("XRAY_TEST_JOBS", platform.cpu_count())
    timeout = platform.env_timeout("XRAY_TEST_CASE_TIMEOUT", 30)

    try:
        cases = collect_cases(args.case)
    except SelectionError as error:
        print(f"Error: {error}")
        return 1
    if not cases:
        print(f"No compile-error cases found in {SCRIPT_DIR}")
        return 1

    print(f"Running compile error tests... ({len(cases)} cases, {jobs} parallel)")
    print("========================================")

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        results = list(pool.map(lambda c: run_one_case(xray, c, timeout), cases))
    # Sorted by (category, filename), matching the shell's sorted result walk,
    # so the report is identical however the cases actually finished.
    results.sort(key=lambda r: (r.category, r.filename))

    passed = failed = misplaced_only = 0
    misplaced_list: list[str] = []
    previous_category: str | None = None

    for item in results:
        if item.category != previous_category:
            print("")
            print(f"Category: {item.category}")
            print("----------------------------------------")
            previous_category = item.category
        sys.stdout.write(item.report)

        if item.verdict == PASS:
            passed += 1
        elif item.verdict == FAIL:
            failed += 1
        elif item.verdict == MISPLACED:
            misplaced_only += 1
            misplaced_list.append(f"  - {item.category}/{item.filename}")

    print("")
    print("========================================")
    print("Compile Error Tests Summary")
    print("========================================")
    print(f"Passed: {GREEN}{passed}{NC}")
    print(f"Failed: {RED}{failed}{NC}")
    if misplaced_only:
        print(f"Misplaced diagnostic (position gap): {BLUE}{misplaced_only}{NC}")
    print(f"Total:  {len(results)}")
    print("========================================")
    if misplaced_only:
        print("")
        print("These cases are rejected at compile time, but the diagnostic points")
        print("somewhere other than the defect. Each expected file carries a")
        print("`misplaced` line naming where it should point. Fix the compiler,")
        print("then delete that line so the gate demands the right position:")
        print("")
        for line in misplaced_list:
            print(line)

    if args.case:
        return 1 if failed else 0
    try:
        known = read_known_failures()
    except SelectionError as error:
        print(f"Error: {error}")
        return 1
    differences = compare_known_failures(results, known)
    if args.update:
        drop_passing(results)
        differences = [line for line in differences if not line.startswith("now passes")]
    present = {f"{item.category}/{item.filename}" for item in results}
    differences += [f"no such case: {case}" for case in sorted(set(known) - present)]
    print("")
    print(f"Known failures: {len(known)}; differences: {len(differences)}")
    for line in differences:
        print(f"  - {line}")
    return 1 if differences else 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
