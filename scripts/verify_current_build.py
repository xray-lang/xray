#!/usr/bin/env python3
"""Verify CLI identity, current LIR/register kernels and strict smoke after all."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import struct
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

from current_gate_inventory import gate_shard, gate_tests
from report_lir_refusals import paranoid_build, refusal_owners

ROOT = Path(__file__).resolve().parents[1]
FAILURE_LINES = 120


def host_gates():
    system = {"win32": "windows", "darwin": "macos"}.get(sys.platform, sys.platform)
    return gate_tests((ROOT / "scripts/current_gate_tests.json").read_text(encoding="utf-8"),
                      system, platform.machine().lower(), struct.calcsize("P") == 8 and sys.byteorder == "little")


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def report_failures(junit: Path) -> None:
    """Print each failing gate with the end of its output into the job log."""
    if not junit.is_file():
        return
    for case in ET.parse(junit).getroot().iter("testcase"):
        if case.find("failure") is None and case.find("error") is None:
            continue
        lines = (case.findtext("system-out") or "").splitlines()
        print(f"Failed gate: {case.attrib['name']}"
              f" ({float(case.attrib.get('time', 0)):.2f} s)", flush=True)
        for line in lines[-FAILURE_LINES:]:
            print("  " + line.encode("ascii", "backslashreplace").decode("ascii"), flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--evidence", type=Path, required=True)
    parser.add_argument("--shard", default="1/1", metavar="K/N",
                        help="Run only shard K of N of the gates; identity and registration are always checked whole")
    args = parser.parse_args()
    shard = re.fullmatch(r"([1-9][0-9]*)/([1-9][0-9]*)", args.shard)
    if not shard or int(shard[1]) > int(shard[2]):
        parser.error("--shard must be K/N with 1 <= K <= N")
    args.build = args.build.resolve()
    args.evidence = args.evidence.resolve()
    args.evidence.mkdir(parents=True, exist_ok=True)
    facts = []

    def run(name: str, command: list) -> dict:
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
        require(child.returncode == 0, name + " failed; original logs retained")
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
    required = host_gates()
    for name in required:
        require(names.count(name) == 1, "Missing or duplicate current gate: " + name)
    owners = refusal_owners(registry, ROOT) if paranoid_build(executable) else {}
    required = gate_shard(required, int(shard[1]), int(shard[2]), owners=owners.values())

    pattern = "^(" + "|".join(map(re.escape, required)) + ")$"
    junit = args.evidence / "current.xml"
    try:
        run("current-tests", ["ctest", "--test-dir", args.build, "--output-on-failure",
                              "--no-tests=error", "-j", "2", "-R", pattern,
                              "--output-junit", junit])
    except RuntimeError:
        report_failures(junit)
        raise
    result = ET.parse(junit).getroot()
    cases = list(result.iter("testcase"))
    require(sorted(case.attrib["name"] for case in cases) == sorted(required),
            "Requested and executed tests differ")
    require(not list(result.iter("skipped")) and not list(result.iter("failure"))
            and not list(result.iter("error")), "Current gates contain non-passing cases")
    slowest = sorted(cases, key=lambda case: -float(case.attrib.get("time", 0)))[:20]
    print("Slowest gates (seconds):", flush=True)
    for case in slowest:
        print(f"  {float(case.attrib.get('time', 0)):9.2f}  {case.attrib['name']}", flush=True)
    print(f"Current verification passed: exact CLI, full registration, {len(required)} tests"
          f" (shard {args.shard}).", flush=True)


if __name__ == "__main__":
    main()
