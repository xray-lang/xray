"""Audit complete lowering refusal evidence for a configured paranoid test run."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests/lib"))
from xraytest.lir_refusal import CORE_ASSERTIONS, additional_refusals, paranoid_build, valid_site


def expected_reports(registry, selected):
    """Derive only the cases selected by these CTest commands."""
    unknown = set(selected) - {test["name"] for test in registry["tests"]}
    if unknown:
        raise ValueError(f"Unregistered tests in current gate output: {sorted(unknown)}")
    expected = {}
    for test in registry["tests"]:
        name = test["name"]
        if name not in selected:
            continue
        command = test.get("command", [])
        named = {command[i + 1] for i, arg in enumerate(command) if arg == "--case"}
        root = ROOT
        for option in ("--root", "--source-root"):
            if option in command:
                root = Path(command[command.index(option) + 1]).resolve()
        if any(Path(arg).name == "run_lir_invoke_try_assert.py" for arg in command):
            folder = root / (command[command.index("--fixtures") + 1] if "--fixtures" in command
                             else "tests/fixtures/lir_cli/invoke_try_assert")
            cases = json.loads((folder / "cases.json").read_text(encoding="utf-8"))
            for label, row in cases.items():
                if "lowering_error" in row and (not named or label in named):
                    source = folder / (label + ".xr")
                    key = "fixture/" + source.relative_to(root).as_posix()
                    if key in expected:
                        raise ValueError(f"Duplicate lowering fixture in the current gates: {key}")
                    expected[key] = {"entry": source.relative_to(root).as_posix(), "origin": "entry",
                                     "diagnostic": row["lowering_error"], "root": root}
            continue
        if name == "test_lir_cli_net_tls_checked":
            position, = [i for i, arg in enumerate(command) if Path(arg).name == "test_lir_cli_net_tls_checked.py"]
            args = command[position + 1:]
            if len(args) not in (3, 4):
                raise ValueError("Unexpected TLS provider registration")
            if len(args) == 4:
                # With a linked identity provider this command tests successful TLS products.
                continue
        for key, row in additional_refusals().items():
            test_name, label = key.split("/", 1)
            if test_name != name or (named and label not in named):
                continue
            item = {**row, "root": root}
            for option in ("--output", "--work"):
                if option in command:
                    item["output"] = Path(command[command.index(option) + 1]).resolve()
            expected[key] = item
    return expected


def read_reports(log):
    # LastTest.log retains the complete output of successful cases even if
    # CTest truncates a long JUnit system-out field.
    for line in log.read_bytes().splitlines():
        if line.startswith(b"LIR refusal "):
            yield json.loads(line.removeprefix(b"LIR refusal "))


def validate(rows, expected):
    observed = set()
    for row in rows:
        key = row["key"]
        if key in observed or key not in expected:
            raise ValueError(f"Duplicate or unexpected lowering report: {key}")
        observed.add(key)
        item = expected[key]
        source, origin = Path(row["program"]), Path(row["origin"])
        builtin = item["origin"] == CORE_ASSERTIONS
        if (not source.is_absolute() or ".." in source.parts or
                (not builtin and (not origin.is_absolute() or ".." in origin.parts))):
            raise ValueError(f"Noncanonical lowering paths for {key}")
        if item["entry"].startswith("{work}/"):
            local = Path(item["entry"].removeprefix("{work}/")).parts
            if source.parts[-len(local):] != local:
                raise ValueError(f"Incorrect temporary entry for {key}")
            if "output" in item and not source.is_relative_to(item["output"]):
                raise ValueError(f"Entry outside the test output directory for {key}")
        elif source != item["root"] / item["entry"]:
            raise ValueError(f"Incorrect input program for {key}")
        if builtin:
            correct = row["origin"] == CORE_ASSERTIONS
        elif item["origin"] == "entry":
            correct = origin == source
        elif item["entry"].startswith("{work}/"):
            correct = origin == source.parent / "stdlib" / item["origin"]
        else:
            # The directory and pipe harnesses each create a private standard
            # library under a new child of their registered output directory.
            relative = origin.relative_to(item["output"])
            correct = len(relative.parts) > 1 and Path(*relative.parts[1:]) == Path("stdlib") / item["origin"]
        if not correct or row["diagnostic"] != item["diagnostic"]:
            raise ValueError(f"Incorrect diagnostic origin or text for {key}")
        if (not valid_site(row["site"], row["diagnostic"])
                or not re.fullmatch(r"function: .+ \([1-9][0-9]*\), block: [1-9][0-9]*, instruction: [0-9]+",
                                    row["context"])):
            raise ValueError(f"Missing lowering context for {key}")
    if observed != set(expected):
        raise ValueError(f"Missing lowering reports: {sorted(set(expected) - observed)}")


def report(build, evidence):
    if not paranoid_build(build / "xray"):
        raise ValueError("Refusal reporting requires a paranoid build")
    registry = json.loads((evidence / "ctest-list.stdout").read_text(encoding="utf-8"))
    names = [item.attrib["name"] for item in ET.parse(evidence / "current.xml").iter("testcase")]
    if not names or len(names) != len(set(names)):
        raise ValueError("Expected a nonempty current shard with unique test names")
    expected = expected_reports(registry, set(names))
    records = sorted(read_reports(build / "Testing/Temporary/LastTest.log"), key=lambda item: item["key"])
    (evidence / "lowering-refusals.json").write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
    for record in records:
        print(json.dumps(record))
    validate(records, expected)
    print(f"Verified {len(records)} Checked program refusals")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--evidence", type=Path, required=True)
    options = parser.parse_args()
    report(options.build, options.evidence)
