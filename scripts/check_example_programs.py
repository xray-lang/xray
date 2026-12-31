#!/usr/bin/env python3
"""Check that the example programs a reader sees are the programs the tests run.

  - Every Xray block of both README files is one program of FENCES, and each
    program of it is shown in both.
  - Every folder of demos/ states the results of its programs, except SERVERS,
    which run until they are stopped and have a test of their own.
  - ALL_MODULES imports every public module of the standard library.
"""

from __future__ import annotations

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent.parent
FENCES = Path("tests/fixtures/lir_cli/readme")
ALL_MODULES = Path("tests/fixtures/lir_cli/basics/all_stdlib_imports.xr")
INTERNAL = {"_probe"}  # Modules that no program may import.
SERVERS = {"06-networking"}


def problems(root: Path) -> list[str]:
    found = []
    programs = {path.name: path.read_text(encoding="utf-8") for path in (root / FENCES).glob("*.xr")}
    for name in ("README.md", "README_CN.md"):
        blocks = re.findall(r"(?ms)^```xray\n(.*?)^```", (root / name).read_text(encoding="utf-8"))
        found += [f"{name}: no test runs the block that starts with {block.splitlines()[0]!r}"
                  for block in blocks if block not in programs.values()]
        found += [f"{name}: does not show {program}" for program, text in programs.items() if text not in blocks]
    for folder in sorted(path for path in (root / "demos").iterdir() if path.is_dir()):
        if (folder / "cases.json").is_file() == (folder.name in SERVERS):
            found.append(f"demos/{folder.name}: needs either a cases.json or a test of its own")
    imported = set(re.findall(r"(?m)^import (\w+)$", (root / ALL_MODULES).read_text(encoding="utf-8")))
    public = {path.name for path in (root / "stdlib").iterdir() if (path / f"{path.name}.xr").is_file()} - INTERNAL
    found += [f"{ALL_MODULES.as_posix()}: does not import {name}" for name in sorted(public - imported)]
    found += [f"{ALL_MODULES.as_posix()}: imports {name}, which is no module" for name in sorted(imported - public)]
    return found


def main() -> int:
    found = problems(ROOT)
    print(*found, sep="\n")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
