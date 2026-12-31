#!/usr/bin/env python3
"""Check that every helper module of the tests is still used.

A test program whose file name begins with an underscore is a module of other
programs; no runner starts it. When its last importer goes away nothing compiles
it any more and no test says so. This check follows the relative imports from
every program and names the modules that no program reaches, directly or through
another module. An import of a missing file needs no check: the program that
holds it then gives another result than it states.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOTS = ("tests", "demos")
IMPORT = re.compile(r"""^\s*(?:import|export)\b[^"'\n]*?["'](\.{1,2}/[^"']+)["']"""
                    r"""|^\s*(?:import|export)\b[^"'\n]*?\bfrom\s+["'](\.{1,2}/[^"']+)["']""", re.M)


def target(source: Path, name: str) -> Path | None:
    for candidate in (source.parent / (name if name.endswith(".xr") else name + ".xr"),
                      source.parent / name / "index.xr"):
        if candidate.is_file():
            return candidate.resolve()
    return None


def unused(root: Path) -> list[str]:
    files = [path for top in ROOTS for path in sorted((root / top).rglob("*.xr"))]
    waiting = [path for path in files if not path.name.startswith("_")]
    reached = set(waiting)
    while waiting:
        source = waiting.pop()
        for match in IMPORT.finditer(source.read_bytes().decode("utf-8", "replace")):
            module = target(source, match.group(1) or match.group(2))
            if module and module not in reached:
                reached.add(module)
                waiting.append(module)
    return [path.relative_to(root).as_posix() for path in files if path not in reached]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    found = unused(parser.parse_args().root.resolve())
    print("\n".join(f"{path}: no program imports this module" for path in found) or "test modules: OK")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
