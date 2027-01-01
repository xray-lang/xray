#!/usr/bin/env python3
"""Every error code that a user can meet is documented and pinned by a test.

An error code is a promise printed in front of a user. Three places have to agree
about it: xerror_codes.h defines it, the error code chapter of the specification
explains it, and a test states where it appears: an expected file of this folder,
the stated result of a program in a catalogue, or `@test(panics: "Exxxx")`. So no
code is defined that nothing reports.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from expected_format import parse_expected  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / "src/shared/xerror_codes.h"
CHAPTER = ROOT / "spec/source/sections/019-18-error-codes.md"

# A test cannot reach these without a fault of the host or of the compiler.
UNREACHABLE = {
    "E0704": "needs a host whose blocking threads are used up; native_sched_task_exit reaches it",
    "E0708": "needs a system that refuses threads; host_faults reaches it",
}


def definitions() -> dict[str, str]:
    text = HEADER.read_text(encoding="utf-8")
    return {f"E{int(value):04d}": name for name, value in re.findall(r"^#define (XR_ERR_\w+) (\d+)$", text, re.M)}


def pinned() -> set[str]:
    codes = {assertion.code for path in Path(__file__).parent.glob("*/*.expected") for assertion in parse_expected(path)}
    for path in Path(__file__).parent.glob("*/*.expected"):  # a removed form names its code in the text
        codes.update(re.findall(r"\[(E08\d\d)\]", path.read_text(encoding="utf-8")))
    for folder in ("tests/fixtures", "tests/diff/cases", "demos"):
        for path in (ROOT / folder).rglob("cases.json"):
            codes.update(re.findall(r"\bE\d{4}\b", path.read_text(encoding="utf-8")))
    for path in (ROOT / "tests/regression").rglob("*.xr"):
        codes.update(re.findall(r'panics: "(E\d{4})"', path.read_text(encoding="utf-8")))
    return codes - {None}


def reported(codes: dict[str, str]) -> set[str]:
    """Codes that a C source names by the macro, by the text or by the number of a panic."""
    sources = [path.read_text(encoding="utf-8") for pattern in ("*.c", "*.h", "*.def")
               for path in (ROOT / "src").rglob(pattern) if path != HEADER and "generated" not in path.name]
    text = re.sub(r"/\*.*?\*/|//[^\n]*", "", "\n".join(sources), flags=re.S)
    words = set(re.findall(r"\bXR_ERR_\w+|\bE\d{4}\b", text))
    panics = {f"E{int(number):04d}" for number in re.findall(r"^#define XR_XIR_PANIC_\w+ (\d+)u$", text, re.M)}
    return {code for code, name in codes.items() if code in words or name in words or code in panics}


def main() -> int:
    codes, tests = definitions(), pinned()
    documented = set(re.findall(r"^\|\s*`(E\d{4})`\s*\|", CHAPTER.read_text(encoding="utf-8"), re.M))
    findings = {
        "no test pins it": set(codes) - tests - set(UNREACHABLE),
        "a test pins it, but it has no definition": tests - set(codes),
        "listed as unreachable, but nothing reports it": set(UNREACHABLE) - reported(codes),
        "listed as unreachable, but a test pins it": set(UNREACHABLE) & tests,
        "the specification explains it, but it has no definition": documented - set(codes),
        "the specification does not explain it": set(codes) - documented,
    }
    failed = [f"{code} {codes.get(code, '')}: {reason}" for reason, found in findings.items() for code in sorted(found)]
    print("\n".join(failed) or f"{len(codes)} codes: {len(tests & set(codes))} pinned")
    return bool(failed)


if __name__ == "__main__":
    raise SystemExit(main())
