#!/usr/bin/env python3
"""Gate the tests/regression corpus against its only-grow pass baseline.

The acceptance runner captures the public `xray test` report for every
file. The full gate consumes these observations in memory. A standalone
invocation collects the test stage afresh with the same runner. Files that
cannot compile report their first failure instead of any test. The baseline
records what passes and may only grow:

  - a recorded test that no longer passes fails the run;
  - a test that starts passing and is not recorded also fails, so the change
    that fixed it records it in the same commit (`--update` adds newly passing
    tests and refuses to write when any recorded test no longer passes).

A test that passed once and is now blocked by a recorded compiler defect moves
to the list of lost tests, which may only shrink. It must still exist and still
fail; `--update` moves it back once it passes.

Failing files stay in the denominator: they appear as failures in the report and
are never filtered out. A file that fails as a whole is identified by
`<path>::<file>`.

Exit 0 when the corpus matches its baseline, 1 otherwise.

Usage:
  check_regression_corpus.py --xray build/xray.exe
  check_regression_corpus.py --xray build/xray.exe --update
"""

from __future__ import annotations

import argparse
from collections import Counter
import json
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
CORPUS = REPO_ROOT / "tests" / "regression"
BASELINE = CORPUS / "xir_passing.txt"
LOST = "xir_lost.txt"
# Directories hold importable fixtures rather than standalone cases.
FIXTURE_PARTS = ("fixtures", "modules", "reexport_test")
CASE_STATUSES = {"passed", "failed", "error", "timeout", "skipped", "not_run"}
HEADER = """\
# Passing tests of the tests/regression corpus under the single Source pipeline.
#
# Only-grow ratchet maintained by scripts/check_regression_corpus.py. Every line is
# `<corpus-relative path>::<test name>`. A listed test that stops passing fails the
# gate; a newly passing test must be added (`--update`) by the change that fixes it.
# Files that fail to compile are not listed here and remain failures in the report.
"""


def run_corpus(xray: Path, jobs: int, timeout: int) -> tuple[dict, list[dict]]:
    from acceptance_inputs import regression_inputs
    from acceptance_runner import run_regression_tests
    programs = regression_inputs(REPO_ROOT)
    rows = run_regression_tests(REPO_ROOT, programs, xray, jobs=jobs, timeout=timeout)
    return {"programs": programs}, rows


def validate_cases(file: dict, key: str, status: str | None = None) -> Counter[str]:
    """Check the same public test plan during execution and evidence replay."""
    cases = file["cases"]
    if not isinstance(cases, list):
        raise ValueError(f"{key} invalid test cases")
    names = [case["name"] for case in cases]
    statuses = [case["status"] for case in cases]
    counts = Counter(statuses)
    error = file.get("error")
    if ("error" in file and (not isinstance(error, str) or not error.strip())
            or not all(isinstance(name, str) and name for name in names)
            or len(set(names)) != len(names) or not counts.keys() <= CASE_STATUSES):
        raise ValueError(f"{key} invalid test cases")
    # Initialization can fail after discovery, before the session starts.
    # Only the skipped cases are then in the report. An interrupted session
    # must instead list each unstarted case explicitly.
    planned = file["tests"]
    setup_failed = (error and file.get("errors") == 1 and counts["skipped"] == len(cases))
    if type(planned) is not int or (planned != len(cases) and not (planned > len(cases) and setup_failed)):
        raise ValueError(f"{key} invalid test cases")
    expected = {"passed": counts["passed"], "failed": counts["failed"],
                "errors": counts["error"] + bool(error),
                "timeouts": counts["timeout"], "skipped": counts["skipped"],
                "notRun": counts["not_run"]}
    interrupted = counts["not_run"] or "notRun" in file
    for field, value in expected.items():
        # A failed before_all charges every selected case. Teardown and
        # process shutdown can each add at most one file error.
        if field == "errors" and error and not interrupted and type(file.get(field)) is int:
            before_all = counts["error"] and counts["error"] + counts["skipped"] == len(cases)
            if (0 if before_all else 1) <= file[field] - counts["error"] <= 2:
                continue
        if (interrupted or field in file) and (type(file.get(field)) is not int or file[field] != value):
            raise ValueError(f"{key} inconsistent test counts: {field}")
    failed = bool(error or counts["failed"] or counts["error"] or counts["timeout"])
    if counts["not_run"]:
        if not failed:
            raise ValueError(f"{key} unexplained unstarted tests")
        # Skips are known before execution. No test can start after the
        # process exited and left the rest of the plan unstarted.
        if set(statuses[statuses.index("not_run"):]) - {"not_run", "skipped"}:
            raise ValueError(f"{key} executed test after an unstarted test")
    # The CLI can also exit unsuccessfully when no test executed.
    if (status == "pass" and failed) or (status == "failure" and counts["passed"] and not failed):
        raise ValueError(f"{key} exit contradicts test report")
    return counts


def collect(report: Path | dict, expected: set[Path] | None = None, *,
            corpus: Path | None = None, outcomes: dict[Path, str] | None = None
            ) -> tuple[set[str], dict[str, str], set[str], int]:
    """Read the public test format, including zero-test and source-error rows."""
    payload = json.loads(report.read_bytes()) if isinstance(report, Path) else report
    if payload.get("schema") != 1 or not isinstance(payload.get("files"), list):
        raise ValueError("unsupported report schema")
    passing: set[str] = set()
    failing: dict[str, str] = {}
    not_run: set[str] = set()
    seen = set()
    files = 0
    for entry in payload["files"]:
        path = Path(entry["path"]).resolve()
        if path in seen or (expected is not None and path not in expected):
            raise ValueError(f"duplicate or unexpected regression file: {path}")
        seen.add(path)
        relative_path = path.relative_to(corpus if corpus is not None else CORPUS)
        fixture = any(part in FIXTURE_PARTS for part in relative_path.parts[:-1])
        relative = relative_path.as_posix()
        counts = validate_cases(entry, relative, outcomes[path] if outcomes is not None else None)
        if fixture:
            continue
        for case in entry["cases"]:
            identity = f"{relative}::{case['name']}"
            if case["status"] == "passed":
                passing.add(identity)
            elif case["status"] == "not_run":
                not_run.add(identity)
            elif case["status"] != "skipped":
                failing[identity] = case.get("message") or entry.get("error") or case["status"]
        files += 1
        if "error" in entry and entry.get("errors") != counts["error"]:
            failing[f"{relative}::<file>"] = entry["error"]
    if not seen or (expected is not None and expected != seen):
        raise ValueError("missing regression files")
    return passing, failing, not_run, files


def read_baseline(path: Path) -> list[str]:
    if not path.is_file():
        return []
    return [line.strip() for line in path.read_text(encoding="utf-8").splitlines()
            if line.strip() and not line.startswith("#")]


def read_lost(path: Path) -> dict[str, str]:
    """Map each lost test to the diagnostic that blocks it."""
    lost = {}
    if not path.is_file():
        return lost
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, _, reason = line.partition(" | ")
        if not reason.strip() or name in lost:
            raise ValueError(f"lost test without a reason or listed twice: {name}")
        lost[name] = reason.strip()
    return lost


def lost_problems(payload: dict, corpus: Path, lost: dict[str, str], recorded: set[str],
                  passing: set[str], failing: dict[str, str], not_run: set[str]) -> tuple[list[str], list[str]]:
    """Only a failure before the test plan was published can account for a missing name."""
    incomplete = {}
    for entry in payload["files"]:
        if entry.get("error") and (not entry["cases"] or entry["tests"] > len(entry["cases"])):
            path = Path(entry["path"]).resolve().relative_to(corpus).as_posix()
            incomplete[path] = {case["name"] for case in entry["cases"]}
    stale = []
    for name in sorted(lost):
        path, _, test = name.partition("::")
        if name in recorded or (name not in passing and name not in failing and name not in not_run
                                and (path not in incomplete or test in incomplete[path])):
            stale.append(name)
    return stale, sorted((lost.keys() & not_run) - recorded)


def _results(core: dict, rows: list[dict], root: Path) -> tuple[dict, dict[Path, str]]:
    from acceptance_runner import REGRESSION, regression_report
    programs = [p for p in core["programs"] if p["group"] in REGRESSION]
    expected = {p["id"]: p for p in programs}
    selected = [row for row in rows if row["group"] in REGRESSION]
    if (not expected or len(programs) != len(expected) or len(selected) != len(expected)
            or {p["id"] for p in selected} != set(expected)):
        raise ValueError("regression observations differ from the input inventory")
    outcomes, unusable = {}, []
    for row in selected:
        source = expected[row["id"]]
        if any(row[field] != source[field] for field in ("group", "path", "sha256", "args", "stdin_sha256")):
            raise ValueError(f"changed regression input: {row['id']}")
        path = root / source["path"]
        observed = row["test"]
        if (observed["status"] not in {"pass", "failure"} or not isinstance(observed.get("file"), dict)
                or Path(observed["file"]["path"]).resolve() != path):
            cause = observed.get("sanitizer") or observed.get("first_diagnostic") or "no diagnostic"
            unusable.append(f"{row['id']}: invalid test observation ({observed['status']}): {cause}")
            continue
        outcomes[path] = observed["status"]
    if unusable:
        raise ValueError("\n  ".join([f"{len(unusable)} of {len(selected)} files have no usable result", *unusable]))
    return regression_report(selected), outcomes


def check_results(core: dict, rows: list[dict], *, root: Path | None = None, baseline: Path = BASELINE,
                  report: Path | None = None, update: bool = False) -> int:
    """Apply the per-test ratchet to the current invocation's acceptance rows."""
    try:
        payload, outcomes = _results(core, rows, REPO_ROOT if root is None else root)
        corpus = CORPUS if root is None else root / "tests/regression"
        passing, failing, not_run, files = collect(payload, set(outcomes), corpus=corpus, outcomes=outcomes)
        lost_path = baseline.with_name(LOST)
        if report is not None:
            inputs = set(outcomes) | {baseline.resolve(), lost_path.resolve()}
            if report.resolve() in inputs or (report.exists() and any(p.exists() and report.samefile(p) for p in inputs)):
                raise ValueError("report would overwrite a corpus input")
            report.parent.mkdir(parents=True, exist_ok=True)
            report.write_text(json.dumps(payload, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"FAIL: invalid report: {error}")
        return 1

    print(f"corpus: {files} files, {len(passing)} tests pass, {len(failing)} fail or error, {len(not_run)} not run")
    recorded = read_baseline(baseline)
    recorded_set = set(recorded)
    if not recorded or len(recorded_set) != len(recorded):
        print("FAIL: missing, empty or duplicate regression baseline")
        return 1
    try:
        lost = read_lost(lost_path)
    except ValueError as error:
        print(f"FAIL: {error}")
        return 1
    stale, unverified = lost_problems(payload, corpus, lost, recorded_set, passing, failing, not_run)
    regressions = sorted(recorded_set - passing, key=lambda name: (name not in failing, name in not_run, name))
    fixed = sorted(passing - recorded_set)

    # A hook or an unrecorded test may stop a whole file. Show its cause once,
    # ahead of the unstarted cases, even when it is absent from the pass list.
    interrupted = {name.partition("::")[0] for name in not_run}
    for name in sorted(failing.keys() - recorded_set):
        if name.partition("::")[0] in interrupted:
            print(f"  {name}: {failing[name]}")

    if regressions:
        print(f"FAIL: {len(regressions)} recorded test(s) no longer pass:")
        for name in regressions[:60]:
            path = name.partition("::")[0]
            reason = "not_run" if name in not_run else failing.get(name)
            if not reason and path not in interrupted:
                reason = failing.get(path + "::<file>")
            print(f"  {name}: {reason or 'not executed'}")
        if len(regressions) > 60:
            print(f"  ... {len(regressions) - 60} more")
    if unverified:
        print(f"FAIL: {len(unverified)} lost test(s) could not be verified:")
        for name in unverified:
            print(f"  {name}: not_run")
    if stale:
        print(f"FAIL: {len(stale)} lost test(s) are recorded as passing or no longer exist:")
        for name in stale:
            print(f"  {name}")
    if stale or unverified or (update and regressions):
        if update:
            print("FAIL: refusing --update; baseline and lost list unchanged")
        return 1

    if update:
        baseline.write_text(HEADER + "".join(f"{name}\n" for name in sorted(passing)),
                            encoding="utf-8", newline="\n")
        if lost.keys() & passing:
            lines = lost_path.read_text(encoding="utf-8").splitlines(keepends=True)
            lost_path.write_text("".join(line for line in lines if line.partition(" | ")[0] not in passing),
                                 encoding="utf-8", newline="\n")
        print(f"baseline updated: {len(passing)} entries ({len(fixed)} added, none removed)")
        return 0

    if fixed:
        print(f"FAIL: {len(fixed)} test(s) pass but are not recorded; rerun with --update in the fixing change:")
        for name in fixed[:60]:
            print(f"  {name}")
        if len(fixed) > 60:
            print(f"  ... {len(fixed) - 60} more")
    if regressions or fixed:
        return 1
    print(f"regression corpus matches its baseline; {len(lost)} lost test(s) still fail")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--xray", required=True, type=Path)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--timeout", type=int, default=30, help="seconds per test file (1 to 30)")
    parser.add_argument("--baseline", type=Path, default=BASELINE)
    parser.add_argument("--json", type=Path, default=None, help="retain the full report at this path")
    parser.add_argument("--update", action="store_true", help="add passing tests only when all recorded tests still pass")
    args = parser.parse_args(argv[1:])
    try:
        core, rows = run_corpus(args.xray.resolve(), args.jobs, args.timeout)
        return check_results(core, rows, baseline=args.baseline, report=args.json, update=args.update)
    except (OSError, ValueError, RuntimeError) as error:
        print(f"FAIL: regression corpus: {error}")
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
