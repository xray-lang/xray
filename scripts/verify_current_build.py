#!/usr/bin/env python3
"""Verify the CLI identity and compare every registered test with the table of
known failures.

A failure outside tests/quarantine.txt fails the run, and so does a listed test
that passes. Tests that configure and build a second tree belong to other jobs."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

import check_quarantine
from report_lir_refusals import paranoid_build, refusal_owners

ROOT = Path(__file__).resolve().parents[1]
FAILURE_LINES = 120
# Each of these builds its own tree.
NESTED_BUILDS = {"asan_focused", "lsan_strict", "tsan_focused"}


def shard_tests(names, index: int, count: int) -> "list[str]":
    """Shard `index` (1-based) of `count`: every count-th test in name order."""
    return sorted(set(names) - NESTED_BUILDS)[index - 1::count]


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def require_test_commands(tests, required) -> None:
    """CTest can list a test by name while omitting its missing executable."""
    selected = set(required)
    missing = []
    for test in tests:
        command = test.get("command")
        if test["name"] not in selected or (command and command[0]):
            continue
        if any(p["name"] == "DISABLED" and p["value"] is True for p in test.get("properties", [])):
            continue
        missing.append(test["name"])
    require(not missing, "Build all test targets. Missing CTest commands: " + ", ".join(sorted(missing)))


def host_skips(cases) -> "list[str]":
    """A driver can disappear between listing and execution."""
    skipped = {case.attrib["name"]: skip.get("message", "") for case in cases
               if (skip := case.find("skipped")) is not None}
    missing = [name for name, reason in skipped.items() if reason == "Unable to find executable"]
    require(not missing, "CTest could not find test executables: " + ", ".join(sorted(missing)))
    return list(skipped)


def report_failures(junit: Path, problems: "list[str]") -> None:
    """Print each unexpected failure with the end of its output into the job log."""
    unexpected = {problem.partition(": ")[2].partition("::")[0] for problem in problems}
    for case in ET.parse(junit).getroot().iter("testcase"):
        if case.attrib["name"] not in unexpected or (case.find("failure") is None and case.find("error") is None):
            continue
        lines = (case.findtext("system-out") or "").splitlines()
        print(f"Failed test: {case.attrib['name']}"
              f" ({float(case.attrib.get('time', 0)):.2f} s)", flush=True)
        for line in lines[-FAILURE_LINES:]:
            print("  " + line.encode("ascii", "backslashreplace").decode("ascii"), flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--evidence", type=Path, required=True)
    parser.add_argument("--shard", default="1/1", metavar="K/N",
                        help="Run only shard K of N of the tests; identity and registration are always checked whole")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    args = parser.parse_args()
    shard = re.fullmatch(r"([1-9][0-9]*)/([1-9][0-9]*)", args.shard)
    if not shard or int(shard[1]) > int(shard[2]):
        parser.error("--shard must be K/N with 1 <= K <= N")
    args.build = args.build.resolve()
    args.evidence = args.evidence.resolve()
    args.evidence.mkdir(parents=True, exist_ok=True)
    facts = []

    def run(name: str, command: list, accepted=(0,)) -> dict:
        argv = [str(item) for item in command]
        output = args.evidence / (name + ".stdout")
        errors = args.evidence / (name + ".stderr")
        started = time.perf_counter()
        with output.open("wb") as out, errors.open("wb") as err:
            child = subprocess.run(argv, stdout=out, stderr=err, check=False)
        fact = {
            "name": name, "command": argv, "exit": child.returncode,
            "seconds": time.perf_counter() - started,
            "stdoutSha256": hashlib.sha256(output.read_bytes()).hexdigest(),
            "stderrSha256": hashlib.sha256(errors.read_bytes()).hexdigest(),
        }
        facts.append(fact)
        (args.evidence / "commands.json").write_text(
            json.dumps(facts, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(fact), flush=True)
        require(child.returncode in accepted, name + " failed; original logs retained")
        return fact

    head = subprocess.check_output(
        ["git", "-C", str(ROOT), "rev-parse", "HEAD"], text=True, encoding="utf-8", errors="strict").strip()
    executable = args.build / ("xray.exe" if os.name == "nt" else "xray")
    run("identity", [executable, "--version", "--json"])
    identity = json.loads((args.evidence / "identity.stdout").read_text(encoding="utf-8"))
    require(identity["commit"] == head and identity["dirty"] is False,
            "CLI is not the exact clean source")

    listing = run("ctest-list", ["ctest", "--test-dir", args.build, "--show-only=json-v1"])
    require(listing["seconds"] <= 5, "Complete CTest listing exceeded 5 seconds")
    registry = json.loads((args.evidence / "ctest-list.stdout").read_text(encoding="utf-8"))
    names = [test["name"] for test in registry["tests"]]
    require(len(names) == len(set(names)), "Duplicate CTest registration")
    if paranoid_build(executable):
        # Every lowering refusal must have exactly one registered owner.
        refusal_owners(registry, ROOT)
    required = shard_tests(names, int(shard[1]), int(shard[2]))
    require_test_commands(registry["tests"], required)

    # Name the tests left out: a Windows command line cannot hold them all.
    omitted = "^(" + "|".join(map(re.escape, sorted(set(names) - set(required)))) + ")$"
    junit = args.evidence / "current.xml"
    # CTest exits 8 while any known failure remains; the table decides. The
    # failing cases of a suite and the refusals of the passing ones are read
    # from their whole output.
    run("current-tests", ["ctest", "--test-dir", args.build, "--output-on-failure",
                          "--no-tests=error", "-j", args.jobs, "-E", omitted,
                          "--test-output-size-failed", 1 << 24,
                          "--test-output-size-passed", 1 << 24,
                          "--output-junit", junit], accepted=(0, 8))
    cases = list(ET.parse(junit).getroot().iter("testcase"))
    require(sorted(case.attrib["name"] for case in cases) == required,
            "Requested and executed tests differ")
    skipped = host_skips(cases)
    if skipped:
        print("Skipped on this host: " + ", ".join(skipped), flush=True)
    problems = check_quarantine.check(args.build, junit, registered=set(names))
    for problem in problems:
        print("DIFFERENCE " + problem, flush=True)
    report_failures(junit, problems)
    slowest = sorted(cases, key=lambda case: -float(case.attrib.get("time", 0)))[:20]
    print("Slowest tests (seconds):", flush=True)
    for case in slowest:
        print(f"  {float(case.attrib.get('time', 0)):9.2f}  {case.attrib['name']}", flush=True)
    require(not problems, f"{len(problems)} difference(s) from tests/quarantine.txt")
    print(f"Current verification passed: exact CLI, {len(required)} tests match the table"
          f" (shard {args.shard}).", flush=True)


if __name__ == "__main__":
    main()
