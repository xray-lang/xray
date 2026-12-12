#!/usr/bin/env python3
"""Verify the checked-in Unicode inputs and generated tables."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def main() -> int:
    command = [
        sys.executable,
        str(ROOT / "scripts" / "gen_unicode_grapheme_tables.py"),
        "--unicode-dir",
        str(ROOT / "third_party" / "unicode" / "17.0.0"),
        "--output-dir",
        str(ROOT / "src" / "shared"),
        "--check",
    ]
    grapheme = subprocess.run(command, cwd=ROOT, check=False)
    if grapheme.returncode:
        return grapheme.returncode
    letter = [sys.executable, str(ROOT / "scripts" / "gen_unicode_letter_table.py"), "--check"]
    checked = subprocess.run(letter, cwd=ROOT, check=False)
    if checked.returncode:
        return checked.returncode
    text = [sys.executable, str(ROOT / "scripts" / "gen_unicode_text_source.py"), "--check"]
    return subprocess.run(text, cwd=ROOT, check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())
