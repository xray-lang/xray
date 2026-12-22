"""Audit complete lowering refusal evidence for a configured paranoid test run."""
from __future__ import annotations

import argparse
import json
from pathlib import Path, PurePosixPath
import re
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests/lib"))
from xraytest.lir_refusal import CORE_ASSERTIONS, additional_refusals, paranoid_build, read_catalogue, valid_site
from xraytest.scheduler_cases import scheduler_inputs


_FIXTURES = PurePosixPath("tests/fixtures/lir_cli")
_TLS = "test_lir_cli_net_tls_checked"


def _fixture_rows(root, folder, named=frozenset()):
    """Read a source-relative catalogue, never the host paths in a receipt."""
    relative = PurePosixPath(folder)
    if ("\\" in folder or ":" in folder or ".." in relative.parts
            or not relative.is_relative_to(_FIXTURES)):
        raise ValueError(f"Invalid lowering fixture directory: {folder}")
    manifest = root / relative / "cases.json"
    if not manifest.is_file() or manifest.resolve() != manifest:
        raise ValueError(f"Missing or redirected fixture catalogue: {folder}")
    entries = read_catalogue(manifest)
    if not named <= entries.keys():
        raise ValueError(f"Unknown cases in {folder}: {sorted(named - entries.keys())}")
    for label, row in entries.items():
        if "lowering_error" not in row:
            continue
        if not label or any(part in label for part in ("/", "\\", ":")):
            raise ValueError(f"Invalid lowering case: {label}")
        entry = (relative / (label + ".xr")).as_posix()
        if not (root / entry).is_file() or (root / entry).resolve() != root / entry:
            raise ValueError(f"Missing or redirected lowering fixture: {entry}")
        yield label, {"entry": entry, "origin": "entry", "diagnostic": row["lowering_error"]}


def _provider(command):
    positions = [i for i, arg in enumerate(command) if Path(arg).name == _TLS + ".py"]
    if len(positions) != 1:
        raise ValueError("Missing or duplicate TLS checker")
    args = command[positions[0] + 1:]
    if len(args) not in (3, 4) or not all(args):
        raise ValueError("Unexpected TLS provider registration")
    return len(args) == 4


def _selections(command, option):
    values = []
    for i, arg in enumerate(command):
        if arg == option:
            if i + 1 == len(command) or command[i + 1].startswith("--"):
                raise ValueError(f"Missing value for {option}")
            values.append(command[i + 1])
        elif arg.startswith(option + "="):
            values.append(arg.partition("=")[2])
    return values


def _reports(registry, selected, root, extra):
    """Match individual keys to the exact case selections in CTest."""
    for test in registry["tests"]:
        name = test["name"]
        if name not in selected:
            continue
        command = test.get("command", [])
        named = set(_selections(command, "--case"))
        schedulers = sum(Path(arg).name == "run_scheduler_stress.py" for arg in command)
        if schedulers or name == "test_scheduler_stress":
            if schedulers != 1:
                raise ValueError(f"Missing or duplicate scheduler runner for {name}")
            folders = _selections(command, "--fixtures")
            for label, source, case, _, _ in scheduler_inputs(root, folders, named):
                key = "test_scheduler_stress/" + label
                if key in extra:
                    item = extra[key]
                    if ("lowering_error" in case or "native_lowering_error" in case
                            or source != root / item["entry"]):
                        raise ValueError(f"Conflicting scheduler refusal: {key}")
                    yield name, key, item
            continue
        if any(Path(arg).name == "run_lir_invoke_try_assert.py" for arg in command):
            folders = _selections(command, "--fixtures")
            if len(folders) > 1:
                raise ValueError(f"Invalid fixture selection for {name}")
            folder = folders[0] if folders else str(_FIXTURES / "invoke_try_assert")
            for label, row in _fixture_rows(root, folder, named):
                if not named or label in named:
                    yield name, "fixture/" + row["entry"], row
            continue
        if name == _TLS and _provider(command):
            continue
        for key, row in extra.items():
            owner, label = key.split("/", 1)
            if owner == name and (not named or label in named):
                yield name, key, row


def refusal_owners(registry, root):
    """Prove complete coverage independently of the tests chosen for a shard."""
    root = root.resolve()
    tests = {test["name"]: test for test in registry["tests"]}
    if len(tests) != len(registry["tests"]):
        raise ValueError("Duplicate CTest registration")
    extra = read_catalogue(root / _FIXTURES / "lowering_refusals.json")
    required = set(extra)
    if _TLS in tests and _provider(tests[_TLS].get("command", [])):
        # A linked identity provider exercises successful TLS products.
        required = {key for key in required if not key.startswith(_TLS + "/")}
    for manifest in (root / _FIXTURES).rglob("cases.json"):
        folder = manifest.parent.relative_to(root).as_posix()
        for _, row in _fixture_rows(root, folder):
            required.add("fixture/" + row["entry"])
    owners = {}
    for name, key, _ in _reports(registry, tests, root, extra):
        if key in owners:
            raise ValueError(f"Duplicate lowering refusal: {key} in {owners[key]} and {name}")
        owners[key] = name
    if required != owners.keys():
        raise ValueError(f"Uncovered or unexpected lowering refusals: {sorted(required ^ owners.keys())}")
    return owners


def expected_reports(registry, selected):
    """Derive only the cases selected by these CTest commands."""
    tests = {test["name"]: test for test in registry["tests"]}
    unknown = set(selected) - tests.keys()
    if unknown:
        raise ValueError(f"Unregistered tests in current gate output: {sorted(unknown)}")
    expected = {}
    for name, key, row in _reports(registry, selected, ROOT, additional_refusals()):
        if key in expected:
            raise ValueError(f"Duplicate lowering fixture in the current gates: {key}")
        command = tests[name].get("command", [])
        item = {**row, "root": ROOT}
        for option in ("--root", "--source-root", "--output", "--work"):
            if option in command:
                field = "root" if option in ("--root", "--source-root") else "output"
                item[field] = Path(command[command.index(option) + 1]).resolve()
        expected[key] = item
    return expected


def read_reports(cases):
    """Read the output that this run recorded for each test. LastTest.log is
    shared: a test that lists the tests of its own build tree replaces it."""
    for case in cases:
        for line in (case.findtext("system-out") or "").splitlines():
            if line.startswith("LIR refusal "):
                yield json.loads(line.removeprefix("LIR refusal "))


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
        elif key.startswith("smoke/"):
            # The smoke programs use the library of the checkout itself.
            correct = origin == item["root"] / "stdlib" / item["origin"]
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
    cases = list(ET.parse(evidence / "current.xml").iter("testcase"))
    names = [case.attrib["name"] for case in cases]
    if not names or len(names) != len(set(names)):
        raise ValueError("Expected a nonempty current shard with unique test names")
    expected = expected_reports(registry, set(names))
    records = sorted(read_reports(cases), key=lambda item: item["key"])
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
