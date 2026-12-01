#!/usr/bin/env python3
"""Generate the private Unicode tables used by the text module."""

from __future__ import annotations

import argparse
from collections.abc import Iterable
from pathlib import Path

from gen_unicode_grapheme_tables import parse_code_point_range, verify_inputs


ROOT = Path(__file__).resolve().parents[1]
UNICODE_DIR = ROOT / "third_party" / "unicode" / "17.0.0"
MODULE = ROOT / "stdlib" / "text" / "text.xr"
START = "// BEGIN GENERATED UNICODE TABLES\n"
END = "// END GENERATED UNICODE TABLES\n"
FIRST_EXPANSION = 0x110000
EXPANSION_WIDTH = 3


def casing(directory: Path) -> tuple[dict[int, tuple[int, ...]], dict[int, tuple[int, ...]]]:
    lower: dict[int, tuple[int, ...]] = {}
    upper: dict[int, tuple[int, ...]] = {}
    for line in (directory / "UnicodeData.txt").read_text(encoding="utf-8").splitlines():
        cp, *fields = line.split(";")
        for index, mapping in ((12, lower), (11, upper)):
            if fields[index]:
                mapping[int(cp, 16)] = (int(fields[index], 16),)
    saw_final_sigma = False
    for raw in (directory / "SpecialCasing.txt").read_text(encoding="utf-8").splitlines():
        row = raw.partition("#")[0].strip()
        if not row:
            continue
        cp, down, _, up, condition, *_ = (field.strip() for field in row.split(";"))
        scalar = int(cp, 16)
        if not condition:
            lower[scalar] = tuple(int(part, 16) for part in down.split())
            upper[scalar] = tuple(int(part, 16) for part in up.split())
        elif condition == "Final_Sigma":
            if (scalar, down, up) != (0x03A3, "03C2", "03A3"):
                raise ValueError(f"unrecognized Final_Sigma mapping: {raw}")
            saw_final_sigma = True
        elif condition.split()[0] not in {"lt", "tr", "az"}:
            raise ValueError(f"unrecognized default casing condition: {raw}")
    if not saw_final_sigma:
        raise ValueError("missing Final_Sigma mapping")
    return lower, upper


def property_ranges(path: Path, name: str) -> list[tuple[int, int]]:
    ranges = []
    for number, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        fields = raw.partition("#")[0].split(";")
        if len(fields) == 2 and fields[1].strip() == name:
            ranges.append(parse_code_point_range(fields[0].strip(), path, number))
    if not ranges:
        raise ValueError(f"{path}: missing {name}")
    merged: list[tuple[int, int]] = []
    for first, last in sorted(ranges):
        if merged and first <= merged[-1][1] + 1:
            merged[-1] = merged[-1][0], max(merged[-1][1], last)
        else:
            merged.append((first, last))
    return merged


def packed(numbers: Iterable[int]) -> str:
    # Each value is three ASCII bytes, so Xray can borrow the packed table as UTF-8.
    escaped = [f"\\x{(number >> shift) & 127:02x}"
               for number in numbers for shift in (0, 7, 14)]
    return '"' + "".join(escaped) + '"'


def render(directory: Path) -> str:
    lower, upper = casing(directory)
    expansions: dict[tuple[int, ...], int] = {}

    def mapping_rows(mapping: dict[int, tuple[int, ...]]) -> list[int]:
        rows = []
        for source, targets in sorted(mapping.items()):
            if targets == (source,):
                continue
            if not 1 <= len(targets) <= EXPANSION_WIDTH:
                raise ValueError(f"unsupported Unicode mapping width at U+{source:04X}")
            target = targets[0]
            if len(targets) > 1:
                target = expansions.setdefault(targets, FIRST_EXPANSION + len(expansions))
            rows.extend((source, target))
        return rows

    text = [START.rstrip(), "// Generated from the pinned Unicode Character Database."]
    for name, mapping in (("_lowercaseTable", lower), ("_uppercaseTable", upper)):
        text.append(f"const {name} = {packed(mapping_rows(mapping))}")
    text.append(f"const _caseExpansionBase: i64 = {FIRST_EXPANSION}")
    expansion_values = [value for scalars in expansions
                        for value in (*scalars, *((FIRST_EXPANSION,) * (EXPANSION_WIDTH - len(scalars))))]
    text.append(f"const _caseExpansionTable = {packed(expansion_values)}")
    properties = directory / "DerivedCoreProperties.txt"
    props = (
        ("_casedTable", properties, "Cased"),
        ("_caseIgnorableTable", properties, "Case_Ignorable"),
        ("_whiteSpaceTable", directory / "PropList.txt", "White_Space"),
    )
    for table, path, name in props:
        values = [value for item in property_ranges(path, name) for value in item]
        text.append(f"const {table} = {packed(values)}")
    text.append(END)
    return "\n".join(text)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    verify_inputs(UNICODE_DIR)
    source = MODULE.read_text(encoding="utf-8")
    header, start, rest = source.partition(START)
    _, end, tail = rest.partition(END)
    if not start or not end or START in tail or END in tail:
        raise ValueError(f"{MODULE}: expected one generated Unicode table region")
    expected = header + render(UNICODE_DIR) + tail
    if args.check:
        if expected != source:
            print(f"stale generated Unicode tables: {MODULE}")
            return 1
    else:
        MODULE.write_text(expected, encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
