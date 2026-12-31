"""Registered tests that are known to fail, and the check against a real run.

Every line of tests/quarantine.txt names one test and says where it fails, why,
and which ledger entry tracks it. A complete run must match the table: a failure
outside it is a regression, and a listed test that passes must lose its line.
"""

from __future__ import annotations

from dataclasses import dataclass
from datetime import date
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET

HOSTS = {"macos", "linux", "windows"}
BUILDS = {"release", "asan", "ubsan", "tsan"}
KINDS = {"defect", "nondeterministic", "platform", "unimplemented"}
FIELDS = ("test", "where", "kind", "lane", "date", "ledger", "reason")
SANITIZER_REPORT = re.compile(r"(?:Address|Leak|Memory|Thread|UndefinedBehavior)Sanitizer:|: runtime error: ")
UNITTEST_CASE = re.compile(r"^(?:FAIL|ERROR): (\w+) \(", re.MULTILINE)


class QuarantineError(ValueError):
    """The table itself is unusable."""


@dataclass(frozen=True)
class Entry:
    test: str
    case: str
    where: frozenset
    kind: str
    line: int

    def applies(self, host: str, build: str) -> bool:
        hosts, builds = self.where & HOSTS, self.where & BUILDS
        return (not hosts or host in hosts) and (not builds or build in builds)


def host_name() -> str:
    return {"win32": "windows", "darwin": "macos"}.get(sys.platform, sys.platform)


def build_name(build: Path) -> str:
    """Name the instrumentation of a configured tree."""
    cache = (Path(build) / "CMakeCache.txt").read_text(encoding="utf-8")
    for name in ("asan", "ubsan", "tsan"):
        if f"ENABLE_{name.upper()}:BOOL=ON" in cache:
            return name
    return "release"


def parse(text: str) -> "list[Entry]":
    entries, seen = [], set()
    for number, raw in enumerate(text.splitlines(), 1):
        if not raw.strip() or raw.startswith("#"):
            continue
        values = [value.strip() for value in raw.split("|")]
        if len(values) != len(FIELDS) or not all(values):
            raise QuarantineError(f"line {number}: expected {' | '.join(FIELDS)}")
        name, where, kind, lane, added, ledger, _ = values
        test, separator, case = name.partition("::")
        places = frozenset() if where == "all" else frozenset(where.split("+"))
        try:
            valid_date = date.fromisoformat(added).isoformat() == added
        except ValueError:
            valid_date = False
        for valid, what in ((bool(test) and bool(case) == bool(separator), "test"),
                            (places <= HOSTS | BUILDS, "where"), (kind in KINDS, "kind"),
                            (lane in {"A", "B", "C"}, "lane"), (valid_date, "date"),
                            (re.fullmatch(r"[a-z0-9]+(-[a-z0-9]+)*", ledger), "ledger")):
            if not valid:
                raise QuarantineError(f"line {number}: invalid {what}")
        if name in seen:
            raise QuarantineError(f"line {number}: {name} is listed twice")
        seen.add(name)
        entries.append(Entry(test, case, places, kind, number))
    whole = {entry.test for entry in entries if not entry.case}
    for entry in entries:
        if entry.case and entry.test in whole:
            raise QuarantineError(f"line {entry.line}: {entry.test} is already listed as a whole")
    return entries


def read_junit(path: Path) -> "dict[str, tuple[str, str]]":
    """Map each test to its outcome (run, fail or skip) and its output."""
    results = {}
    for case in ET.parse(path).getroot().iter("testcase"):
        name = case.attrib["name"]
        if name in results:
            raise QuarantineError(f"duplicate result for {name}")
        bad = case.find("failure") is not None or case.find("error") is not None
        skip = case.find("skipped")
        # CTest reports a test that it could not start as skipped.
        bad = bad or skip is not None and skip.get("message") == "Unable to find executable"
        skipped = skip is not None or case.attrib.get("status") in ("notrun", "disabled")
        results[name] = ("fail" if bad else "skip" if skipped else "run",
                         case.findtext("system-out") or "")
    if not results:
        raise QuarantineError("the run holds no results")
    return results


def compare(entries, results, registered, host: str, build: str) -> "list[str]":
    """Return every difference between the table and one run of this tree."""
    problems, listed = [], {}
    for entry in entries:
        if entry.applies(host, build):
            listed.setdefault(entry.test, []).append(entry)
    for test in sorted(set(listed) - set(registered)):
        problems.append(f"not registered: {test}")
    for test, (outcome, output) in sorted(results.items()):
        rows = listed.get(test)
        if outcome == "fail" and not rows:
            problems.append(f"new failure: {test}")
        elif outcome == "fail" and SANITIZER_REPORT.search(output):
            problems.append(f"sanitizer report: {test}")
        if not rows or outcome == "skip":
            continue
        required = {row.case for row in rows if row.kind != "nondeterministic"}
        if not rows[0].case:
            if outcome == "run" and required:
                problems.append(f"now passes: {test}")
            continue
        failed = set(UNITTEST_CASE.findall(output)) if outcome == "fail" else set()
        if outcome == "fail" and not failed:
            problems.append(f"failed outside its cases: {test}")
            continue
        problems += [f"new failure: {test}::{case}" for case in sorted(failed - {row.case for row in rows})]
        problems += [f"now passes: {test}::{case}" for case in sorted(required - failed)]
    return problems
