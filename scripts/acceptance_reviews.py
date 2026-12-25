"""Bind each reviewed change to the exact input that was reviewed.

A review may state the "exit" of a program that has to fail, or the "refusal"
that the compiler now prints for a program that did not change.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re

FILE = Path(__file__).with_suffix(".json")


def digest(identity: dict) -> str:
    """Cover the arguments, streams and expectations as well as the source."""
    raw = json.dumps(identity, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False)
    return hashlib.sha256(raw.encode("utf-8")).hexdigest()


def record(change: dict) -> dict:
    """A changed or added input names what it became, a removed one what it was."""
    if change["change"] == "removed":
        return {"removed": digest(change["before"])}
    return {"input": digest(change["after"])}


def _unique(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError("a program has two reviews")
    return result


def parse(raw: bytes) -> dict[str, dict]:
    records = json.loads(raw, object_pairs_hook=_unique)
    if not isinstance(records, dict):
        raise ValueError("expected one review for each program")
    for key, entry in records.items():
        fields = set(entry) if isinstance(entry, dict) else set()
        hashes = [entry[name] for name in ("input", "removed") if name in fields]
        if (not key or len(hashes) != 1 or not isinstance(hashes[0], str)
                or not re.fullmatch("[0-9a-f]{64}", hashes[0]) or fields - {"input", "removed", "exit", "refusal"}
                or ("refusal" in fields and (fields != {"input", "refusal"} or not isinstance(entry["refusal"], str)
                                             or entry["refusal"].splitlines() != [entry["refusal"]]))
                or ("exit" in fields and ("removed" in fields or type(entry["exit"]) is not int
                                          or not 1 <= entry["exit"] <= 255))):
            raise ValueError(f"{key}: invalid review")
    return records


def load(path: Path = FILE) -> dict[str, dict]:
    return parse(path.read_bytes())


def render(records: dict[str, dict]) -> bytes:
    """Keep one program on a line, so that separate branches rarely touch the same lines."""
    lines = [f"  {json.dumps(key)}: {json.dumps(records[key], sort_keys=True)}" for key in sorted(records)]
    return ("{\n" + ",\n".join(lines) + "\n}\n" if lines else "{}\n").encode("utf-8")


def accepted(changes: list[dict], records: dict[str, dict]) -> dict[str, dict]:
    """A review that names any other input, such as an earlier version, accepts nothing."""
    return {change["id"]: records[change["id"]] for change in changes
            if change["id"] in records
            and record(change).items() <= records[change["id"]].items()}
