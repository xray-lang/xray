#!/usr/bin/env python3
"""Build a tree and run its tests.

    scripts/t.py                    every test
    scripts/t.py affected [BASE]    the tests that the change since BASE can affect (default: origin/main)
    scripts/t.py -R NAME            a selection; every option of CTest works

A complete run builds everything, any other run what its tests name. tests/quarantine.txt judges
the result: a failure that the table does not list fails the run, and so does a listed test that
passes. sanitize.py does the same in an instrumented tree.

Environment:
    XR_BUILD_DIR            the configured Ninja tree (default: build)
    XR_JOBS                 tests at once (default: the cores but two, on Windows at most 10)
    XR_NO_BUILD=1           run what is built
    XR_BUILD_LOCK_TIMEOUT   seconds to wait for a tree that another run uses (default: 600)
"""

from __future__ import annotations

import json
import os
import re
import sys
import time
from pathlib import Path
from typing import Callable

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests/lib"))
import affected_tests  # noqa: E402
import check_quarantine  # noqa: E402
from affected_tests import Failure, Tree, build, run_tool  # noqa: E402
from xraytest import buildlock, msvc, platform, proc, quarantine  # noqa: E402


def default_jobs() -> int:
    jobs = max(1, platform.cpu_count() - 2)
    return min(jobs, 10) if platform.IS_WINDOWS else jobs


def listed(tree: Tree, options: "list[str]") -> "list[str]":
    listing = run_tool([tree.ctest, "--test-dir", str(tree.build), "--show-only=json-v1", *options])
    return [test["name"] for test in json.loads(listing).get("tests") or []]


def affected(tree: Tree, base: str) -> "list[str]":
    """Print the selection with its reasons; the options that make CTest run it."""
    names = affected_tests.report(tree, base)
    return ["-R", "^(" + "|".join(map(re.escape, names)) + ")$"] if names else []


def run(folder: Path, arguments: "list[str]") -> int:
    tree = Tree.open(folder).refresh()
    if arguments[:1] == ["affected"]:
        arguments = affected(tree.resolve_all(), *arguments[1:2] or ["origin/main"])
        if not arguments:
            print("The change reaches no test")
            return 0
    names = listed(tree, arguments)
    if not names:
        raise Failure("no test matches")

    started = time.perf_counter()
    if not platform.env_flag("XR_NO_BUILD"):
        if len(names) == len(tree.inventory):
            build(tree, ["all"])
        else:
            tree = tree.resolve_all()
            build(tree, tree.build_targets(names))
    built = time.perf_counter()

    report = tree.build / "t-results.xml"
    report.unlink(missing_ok=True)
    # The failing cases of a suite are read from its output, of which CTest drops the end.
    proc.run_passthrough([tree.ctest, "--test-dir", str(tree.build), "--output-on-failure", "--no-tests=error",
                          "-j", str(platform.env_int("XR_JOBS", default_jobs())), "--output-junit", str(report),
                          "--test-output-size-failed", str(1 << 24), *arguments])
    if not report.is_file():
        raise Failure("CTest wrote no report")
    problems = [f"did not run: {name}" for name in sorted(set(names) - set(quarantine.read_junit(report)))]
    problems += check_quarantine.check(tree.build, report, registered=set(tree.inventory))
    print("\n".join(problems) or "Every known failure and no other")
    print(f"{len(names)} of {len(tree.inventory)} tests {f'ran, {len(problems)} problems' if problems else 'passed'}: "
          f"{built - started:.0f} s to build, {time.perf_counter() - built:.0f} s to run")
    return 1 if problems else 0


def guarded(folder: Path, action: "Callable[[], int]") -> int:
    """Run the action as the only user of the build tree."""
    try:
        with buildlock.BuildTreeLock(folder):
            return action()
    except (Failure, TimeoutError, msvc.MsvcError, quarantine.QuarantineError) as error:
        print(f"{Path(sys.argv[0]).name}: {error}", file=sys.stderr)
        return 2


def main(arguments: "list[str]") -> int:
    if arguments[:1] in (["-h"], ["--help"], ["help"]):
        print(__doc__.strip())
        return 0
    folder = Path(os.environ.get("XR_BUILD_DIR", ROOT / "build"))
    return guarded(folder, lambda: (msvc.activate(), run(folder, arguments))[-1])


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
