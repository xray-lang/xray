#!/usr/bin/env python3
"""Register VM sources read opcodes only through the base-opcode accessors.

Words in compiled loops may run on a dispatch copy of their handler, whose
opcode byte differs from the base opcode. Reading the low byte directly, or
comparing a whole word against an encoding built from a base opcode, would
then misread a copy. Only dispatch and the accessors in xrbc.h touch the raw
byte; every other reader uses xr_rbc_word_op or xr_rbc_word_base.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

MASK = re.compile(r"&\s*(?:255u?|0x[fF]{2}u?)\b")
WORD_COMPARE = re.compile(r"\bcode\[[^\]]*\]\s*[!=]=|[!=]=\s*[\w>.\-]*\bcode\[")
# Raw byte reads that are not a word's opcode, or that define the accessors.
ALLOWED = {
    ("xrbc.h", "uint32_t op = word & 255u;"),
    ("xrbc_dispatch.inc.c", "op = instruction & 255;"),
    ("xrbc_encode.c", "((uint32_t)o.immediate & 255u)"),
}


def operand(line: str, index: int) -> bool:
    """Whether the masked expression ending before index is a shifted field."""
    before = line[:index].rstrip()
    if not before.endswith(")"):
        return False
    depth = 0
    for position in range(len(before) - 1, -1, -1):
        depth += {")": 1, "(": -1}.get(before[position], 0)
        if depth == 0:
            return ">>" in before[position:]
    return False


def problems(root: Path) -> list:
    found = []
    for path in sorted((root / "src/vm/register").glob("*.[ch]")):
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            code = line.split("//", 1)[0]
            for match in MASK.finditer(code):
                if operand(code, match.start()) or any(path.name == name and snippet in code
                                                       for name, snippet in ALLOWED):
                    continue
                found.append(f"{path.name}:{number}: raw opcode byte: {line.strip()}")
            if WORD_COMPARE.search(code) and "xr_rbc_word_base" not in code and "xr_rbc_word_op" not in code:
                found.append(f"{path.name}:{number}: whole-word compare without xr_rbc_word_base: {line.strip()}")
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    found = problems(parser.parse_args().root)
    for item in found:
        print(item, file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
