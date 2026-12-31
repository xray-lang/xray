#!/usr/bin/env python3
"""Every error code that a user can meet is documented and pinned by a test.

An error code is a promise printed in front of a user. Three places have to agree
about it: xerror_codes.h defines it, the error code chapter of the specification
explains it, and a test states where it appears: an expected file of this folder,
the stated result of a program in a catalogue, or `@test(panics: "Exxxx")`.

UNUSED names the definitions that nothing reports. An entry is checked against the
sources too: a code that is reported somewhere has to leave the list.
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

UNUSED = frozenset("""
    E0101 E0102 E0103 E0104 E0201 E0202 E0203 E0204 E0205 E0206 E0301 E0303 E0307 E0308 E0309 E0310 E0311 E0321 E0385 E0386 E0391
    E0400 E0401 E0402 E0403 E0404 E0405 E0406 E0410 E0411 E0412 E0440 E0441 E0443 E0450 E0451 E0452 E0460 E0461 E0462
    E0470 E0471 E0475 E0476 E0480 E0601 E0602 E0603 E0604 E0703 E0803 E0805 E0806 E0807 E0808 E0809 E0900 E0901 E0999
""".split())

# A test cannot reach these without a fault of the host or of the compiler.
UNREACHABLE = {
    "E0444": "the checker refuses the program first",
    "E0704": "needs a host whose blocking threads are used up; native_sched_task_exit reaches it",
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
    used = reported(codes)
    findings = {
        "no test pins it": set(codes) - tests - UNUSED - set(UNREACHABLE),
        "a test pins it, but it has no definition": tests - set(codes),
        "listed as unused, but a source reports it or a test pins it": UNUSED & (used | tests),
        "listed as unused or unreachable, but it has no definition": (UNUSED | set(UNREACHABLE)) - set(codes),
        "listed as unreachable, but a test pins it": set(UNREACHABLE) & tests,
        "the specification does not explain it": set(codes) - documented - UNUSED,
    }
    failed = [f"{code} {codes.get(code, '')}: {reason}" for reason, found in findings.items() for code in sorted(found)]
    print("\n".join(failed) or f"{len(codes)} codes: {len(tests & set(codes))} pinned, {len(UNUSED)} unused")
    return bool(failed)


if __name__ == "__main__":
    raise SystemExit(main())
