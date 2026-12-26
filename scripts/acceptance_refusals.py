"""Replay exact source and lowering refusals on the old and new compilers."""
from __future__ import annotations

import hashlib
import json
import math
from pathlib import Path
import re

import acceptance_semantics as semantics

EMPTY = hashlib.sha256(b"").hexdigest()
STAGES = ("check", "vm", "build")


def _require(ok, key, reason):
    if not ok:
        raise ValueError(f"{key}: {reason}")


def _catalog():
    records = json.loads(Path(__file__).with_suffix(".json").read_bytes())
    counts = {"source": 0, "lowering": 0}
    for key, spec in records.items():
        _require(re.fullmatch(r"tests/fixtures/lir_cli/[a-z_]+/[a-z_]+\.xr", key)
                 and set(spec) == {"sha256", "prior", "current"}
                 and re.fullmatch("[a-f0-9]{64}", spec["sha256"]), key, "invalid refusal identity")
        for field in ("prior", "current"):
            line = spec[field]
            _require(re.fullmatch(r":[1-9]\d*:\d+: [^\0\r\n]+", line)
                     and (": error:" in line) != line.endswith(" is not supported by LIR lowering yet"),
                     key, "invalid refusal diagnostic")
        _require((": error:" in spec["prior"]) == (": error:" in spec["current"]),
                 key, "changed refusal category")
        counts["source" if ": error:" in spec["current"] else "lowering"] += 1
    _require(counts == {"source": 15, "lowering": 1}, "catalog", "incomplete refusal coverage")
    return records


RULES = _catalog()


def kind(key):
    return "source" if ": error:" in RULES[key]["current"] else "lowering"


def require_inventory(programs):
    entries = {r["id"]: r for r in programs if r["id"] in RULES}
    _require(entries.keys() == RULES.keys(), "inventory", "missing reviewed refusal")
    for program in entries.values():
        _identity(program)


def _identity(row):
    key = row.get("id")
    _require(key in RULES and row.get("sha256") == RULES[key]["sha256"]
             and row.get("path") == key and row.get("group") == "source"
             and row.get("args") == [] and row.get("stdin") is None and row.get("stdin_sha256") == EMPTY
             and row.get("text") is None and type(row.get("workers", 2)) is int and row.get("workers", 2) == 2
             and not row.get("test") and not row.get("has_tests")
             and row.get("smoke_ids") == [] and row.get("fixed_ids") == []
             and "oracle" not in row and "host_fixture" not in row, key, "unexpected refusal input")
    if "probe_root" in row:
        root = row["probe_root"]
        _require(isinstance(root, str) and Path(root).is_absolute() and ".." not in Path(root).parts,
                 key, "invalid probe root")
    return key


def _launch(record):
    return record["start_ns"], record["pid"]


def _verify(source, stage, record, checkout, binary, earlier):
    key = _identity(source)
    base = Path(source["probe_root"]) if "probe_root" in source else checkout
    path = str(base / key)
    old = "probe_root" in source or (earlier and record.get("first_diagnostic") == key + RULES[key]["prior"])
    suffix = RULES[key]["prior" if old else "current"]
    accepted_check = stage == "check" and kind(key) == "lowering"
    status = "pass" if accepted_check else "rejected" if kind(key) == "source" else "failure"
    command = {"check": ["check"], "vm": ["run"], "build": ["build"], "emit": ["build", "-c"]}
    expected = [str(binary), *command[stage], path]
    argv = record.get("argv")
    _require(isinstance(argv, list) and bool(argv) and all(isinstance(x, str) for x in argv)
             and binary.is_absolute() and base.is_absolute(), key, "missing refusal command")
    if stage in {"build", "emit"}:
        output = Path(argv[-1])
        if stage == "emit":
            shape = (record.get("id") == key and output.name == "program.c"
                     and output.parent.name.startswith("xc-"))
        else:
            shape = (output.name in {"program", "program.exe"} and output.parent.name.startswith("link-")
                     and output.parent.parent.name.startswith("xa-"))
        _require(shape and output.is_absolute() and ".." not in output.parts
                 and record.get("output_absent") is True, key, "invalid failed product")
        expected.extend(["-o", str(output)])
    _require(argv == expected and "sanitizer" not in record
             and type(record.get("exit_code")) is int and record["exit_code"] == int(not accepted_check)
             and record.get("status") == status
             and record.get("first_diagnostic") == ("" if accepted_check else key + suffix)
             and all(type(record.get(f)) is int and record[f] > 0 for f in ("pid", "start_ns"))
             and type(record.get("seconds")) in (int, float)
             and math.isfinite(record["seconds"]) and record["seconds"] >= 0,
             key, f"inconsistent {stage} refusal")
    try:
        raw = semantics.raw_streams(record)
    except (KeyError, TypeError, ValueError) as error:
        raise ValueError(f"{key}: incomplete {stage} streams") from error
    stderr = b"" if accepted_check else (path + suffix + "\n").encode()
    _require(raw == {"stdout": b"", "stderr": stderr}, key, f"wrong {stage} diagnostic")


def verify_program(row, checkout: Path, binary: Path, *, earlier=False):
    """With `earlier` the compiler may be the one of before the last change of the text."""
    key = _identity(row)
    _require(isinstance(checkout, Path) and isinstance(binary, Path)
             and all(isinstance(row.get(s), dict) for s in STAGES)
             and row.get("native") == {"status": "not_run", "reason": "build failed"},
             key, "missing refusal or unexpected execution")
    for stage in STAGES:
        _verify(row, stage, row[stage], checkout, binary, earlier)
    _require(len({_launch(row[s]) for s in STAGES}) == len(STAGES), key, "reused refusal execution")


def require_current(rows):
    """The compiler under review has to print the text that its own tree records."""
    for row in rows:
        key = row["id"]
        if key in RULES and row["group"] != "ports" and "probe_root" not in row:
            texts = {row[stage]["first_diagnostic"] for stage in STAGES} - {""}
            _require(texts == {key + RULES[key]["current"]}, key, "unrecorded refusal text")


def verify_emission(program, record, checkout: Path, binary: Path, *, earlier=False):
    _verify(program, "emit", record, checkout, binary, earlier)


def verify_transition(previous, prior, source, current, *, emission=False):
    """Only a measured probe of the very same input can justify introducing a negative."""
    key = _identity(previous)
    _require(key == _identity(source) and "probe_root" in previous and "probe_root" not in source,
             key, "expected a prior probe and a checked-in fixture")
    launches = set()
    for spec, row in ((previous, prior), (source, current)):
        evidence = row if emission else row.get("check")
        args = evidence.get("argv") if isinstance(evidence, dict) else None
        index = 3 if emission else 2
        _require(isinstance(args, list) and len(args) > index and isinstance(args[0], str)
                 and isinstance(args[index], str), key, "missing refusal command")
        binary = Path(args[0])
        file = Path(args[index])
        _require(len(file.parents) >= len(Path(key).parts), key, "missing refusal source")
        root = file.parents[len(Path(key).parts) - 1]
        if emission:
            verify_emission(spec, row, root, binary)
            launches.add(_launch(row))
        else:
            _require(_identity(row) == key and row.get("probe_root") == spec.get("probe_root"),
                     key, "inconsistent probe and observation")
            verify_program(row, root, binary)
            launches.update(_launch(row[s]) for s in STAGES)
    _require(len(launches) == (2 if emission else 6), key, "reused refusal evidence")
