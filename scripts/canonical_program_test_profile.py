"""Shared evidence rules for exact CTest inventories.

An exact profile names every CTest it claims. Two separate facts must hold
before such a profile may pass: CTest lists every name (registration) and the
JUnit report CTest writes says every name actually ran (execution). The tiered
runner and the ASan runner read both facts through these helpers, so neither
lane can accept a weaker proof than the other.

The inventories themselves live with the runner that owns them.
"""

from __future__ import annotations

import re
from pathlib import Path
import xml.etree.ElementTree as ET


class InventoryError(ValueError):
    """CTest evidence that cannot prove an exact inventory."""


def ctest_regex(names: tuple[str, ...]) -> str:
    # CTest uses its C++/POSIX-style regex engine, which has no Python-style
    # non-capturing group syntax.
    return "^(" + "|".join(re.escape(name) for name in names) + ")$"


def listed_ctest_names(output: str) -> tuple[str, ...]:
    pattern = re.compile(r"^\s*Test\s+#[0-9]+:\s+(\S+)", re.MULTILINE)
    return tuple(pattern.findall(output))


def missing_names(expected: tuple[str, ...], available: set[str]) -> tuple[str, ...]:
    """Return the expected names absent from a registration or target listing.

    A test or target that stops being registered does not make an exact profile
    smaller; it makes the profile wrong. Callers report every absent name.
    """
    return tuple(sorted(set(expected) - available))


def executed_ctest_names(report: Path) -> tuple[str, ...]:
    """Read the tests CTest says it actually ran from its JUnit report.

    CTest's discovery listing proves registration, not execution.  Exact gates
    need both facts: a disabled or otherwise skipped test can appear in
    ``ctest -N`` while contributing no qualification evidence.  Treat a
    missing, malformed, unnamed, duplicated, or non-executed testcase as an
    invalid report instead of reducing it to a misleading count.
    """
    try:
        root = ET.parse(report).getroot()
    except OSError as error:
        raise InventoryError(
            f"CTest execution report is missing: {report}"
        ) from error
    except ET.ParseError as error:
        raise InventoryError(
            f"CTest execution report is malformed: {error}"
        ) from error

    names: list[str] = []
    not_run: list[str] = []
    for testcase in root.iter():
        if testcase.tag.rsplit("}", 1)[-1] != "testcase":
            continue
        name = testcase.get("name", "").strip()
        if not name:
            raise InventoryError(
                "CTest execution report contains an unnamed testcase"
            )
        skipped = testcase.get("status", "").lower() == "notrun" or any(
            child.tag.rsplit("}", 1)[-1] == "skipped" for child in testcase
        )
        if skipped:
            not_run.append(name)
        else:
            names.append(name)

    if not_run:
        raise InventoryError(
            "CTest execution report contains non-executed tests: "
            + ", ".join(sorted(not_run))
        )
    duplicates = sorted(name for name in set(names) if names.count(name) > 1)
    if duplicates:
        raise InventoryError(
            "CTest execution report contains duplicate tests: "
            + ", ".join(duplicates)
        )
    return tuple(names)
