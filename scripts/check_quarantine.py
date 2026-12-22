#!/usr/bin/env python3
"""Compare a complete test run with tests/quarantine.txt.

Without --junit only the table is checked: its format, and that every entry for
this host names a registered test. With --ledger every anchor must exist in the
defect ledger.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests/lib"))
from xraytest import quarantine  # noqa: E402

TABLE = ROOT / "tests/quarantine.txt"


def registered_tests(build: Path) -> "set[str]":
    listing = subprocess.run(["ctest", "--test-dir", str(build), "--show-only=json-v1"],
                             capture_output=True, check=True)
    return {test["name"] for test in json.loads(listing.stdout)["tests"]}


def check(build: Path, junit: "Path | None", ledger: "Path | None" = None,
          registered: "set[str] | None" = None) -> "list[str]":
    """Listing the tests replaces CTest's log of the last run. A caller that
    still needs that log passes the names it already has."""
    text = TABLE.read_text(encoding="utf-8")
    entries = quarantine.parse(text)
    results = quarantine.read_junit(junit) if junit else {}
    problems = quarantine.compare(entries, results, registered or registered_tests(build),
                                  quarantine.host_name(), quarantine.build_name(build))
    if ledger:
        known = set(re.findall(r'<a id="([^"]+)">', ledger.read_text(encoding="utf-8")))
        used = {line.split("|")[5].strip() for line in text.splitlines()
                if line.strip() and not line.startswith("#")}
        problems += [f"no ledger entry: {anchor}" for anchor in sorted(used - known)]
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--junit", type=Path)
    parser.add_argument("--ledger", type=Path)
    args = parser.parse_args()
    try:
        problems = check(args.build, args.junit, args.ledger)
    except quarantine.QuarantineError as error:
        problems = [str(error)]
    for problem in problems:
        print(problem)
    print("quarantine: " + (f"{len(problems)} difference(s)" if problems else "matches"))
    return 1 if problems else 0


if __name__ == "__main__":
    raise SystemExit(main())
