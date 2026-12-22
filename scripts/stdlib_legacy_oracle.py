#!/usr/bin/env python3
"""Verify the recorded legacy observations for stdlib contracts."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path
from typing import Any

from stdlib_manifest import load_toml


CONTRACT_ROOT = Path("tests/stdlib/contracts")
OBSERVATION_FIELDS = ("case", "outcome", "value", "error", "effects")


def canonical_observation(row: dict[str, Any]) -> dict[str, Any]:
    missing = [field for field in OBSERVATION_FIELDS if field not in row]
    if missing:
        raise ValueError(f"observation is missing fields: {', '.join(missing)}")
    case = row["case"]
    outcome = row["outcome"]
    effects = row["effects"]
    error = row["error"]
    if not isinstance(case, str) or not case:
        raise ValueError("observation case must be a non-empty string")
    if outcome not in {"value", "error"}:
        raise ValueError(f"observation {case!r} has invalid outcome {outcome!r}")
    if error is not None and not isinstance(error, dict):
        raise ValueError(f"observation {case!r} error must be null or an object")
    if not isinstance(effects, dict):
        raise ValueError(f"observation {case!r} effects must be an object")
    return {field: row[field] for field in OBSERVATION_FIELDS}


def parse_observations(raw: bytes, source: str) -> list[dict[str, Any]]:
    rows: list[dict[str, Any]] = []
    seen: set[str] = set()
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ValueError(f"{source}: output is not UTF-8 JSONL: {exc}") from exc
    for lineno, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        try:
            value = json.loads(line)
        except json.JSONDecodeError as exc:
            raise ValueError(f"{source}:{lineno}: invalid observation JSON: {exc}") from exc
        if not isinstance(value, dict):
            raise ValueError(f"{source}:{lineno}: observation must be an object")
        row = canonical_observation(value)
        case = str(row["case"])
        if case in seen:
            raise ValueError(f"{source}:{lineno}: duplicate observation case {case!r}")
        seen.add(case)
        rows.append(row)
    if not rows:
        raise ValueError(f"{source}: probe emitted no observations")
    return rows


def run_probe(xray: Path, root: Path, probe: Path) -> list[dict[str, Any]]:
    result = subprocess.run(
        [str(xray), "run", str(probe)],
        cwd=root,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if result.returncode != 0:
        stdout = result.stdout.decode("utf-8", errors="replace")
        stderr = result.stderr.decode("utf-8", errors="replace")
        raise RuntimeError(
            f"probe failed ({probe}, exit {result.returncode}):\n"
            f"stdout:\n{stdout}\n"
            f"stderr:\n{stderr}"
        )
    return parse_observations(result.stdout, str(probe))


CHECKED_IN_GENERATED = (
    Path("src/ir/xi_ops_gen.h"),
    Path("src/aot/xi_to_c_dispatch_gen.h"),
    Path("src/aot/xaot_rep_gen.h"),
)


def load_contract(root: Path, module: str) -> tuple[Path, dict[str, Any]]:
    directory = root / CONTRACT_ROOT / module
    path = directory / "contract.toml"
    if not path.is_file():
        raise RuntimeError(f"missing stdlib contract: {path}")
    return directory, load_toml(path)


def contract_modules(root: Path) -> list[str]:
    return sorted(path.parent.name for path in (root / CONTRACT_ROOT).glob("*/contract.toml"))


def executable_contract_modules(root: Path) -> list[str]:
    modules: list[str] = []
    for module in contract_modules(root):
        _, contract = load_contract(root, module)
        if contract.get("legacy_oracle") == "executable":
            modules.append(module)
    return modules


def behavior_classifications(contract: dict[str, Any]) -> dict[str, str]:
    return {
        str(row.get("id", "")): str(row.get("classification", ""))
        for row in contract.get("legacy_behavior", [])
    }


def verify_module(root: Path, module: str, xray: Path) -> None:
    directory, contract = load_contract(root, module)
    if contract.get("legacy_oracle") != "executable":
        raise RuntimeError(f"{module}: legacy_oracle is not executable")
    expected_path = root / str(contract["legacy_cases_manifest"])
    expected_raw = expected_path.read_bytes()
    expected = parse_observations(expected_raw, str(expected_path))
    expected_payload = {
        str(row["case"]): canonical_observation(row)
        for row in (
            json.loads(line)
            for line in expected_raw.decode("utf-8").splitlines()
            if line.strip()
        )
        if row.get("classification") == "required"
    }
    probe = directory / "probes/current.xr"
    actual = {str(row["case"]): row for row in run_probe(xray, root, probe)}
    missing = sorted(set(expected_payload) - set(actual))
    if missing:
        raise RuntimeError(f"{module}: current probe missed required cases: {', '.join(missing)}")
    for case, expected_row in expected_payload.items():
        if actual[case] != expected_row:
            raise RuntimeError(
                f"{module}: legacy mismatch for {case}:\n"
                f"  expected {json.dumps(expected_row, sort_keys=True)}\n"
                f"  actual   {json.dumps(actual[case], sort_keys=True)}"
            )
    if not expected:
        raise RuntimeError(f"{module}: executable oracle has no captured observations")
    print(f"PASS legacy {module} ({len(expected_payload)} required observation(s))")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("verify",))
    parser.add_argument("module", nargs="?")
    parser.add_argument("--root", default=".")
    parser.add_argument("--xray", required=True)
    args = parser.parse_args()
    root = Path(args.root).resolve()
    modules = [args.module] if args.module else executable_contract_modules(root)
    try:
        xray = Path(args.xray).resolve()
        for module in modules:
            verify_module(root, module, xray)
        return 0
    except (OSError, RuntimeError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"stdlib legacy oracle failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
