#!/usr/bin/env python3
"""Check that migrated stdlib modules expose only Xray declarations."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from gen_native_declarations import path_host_fact_declarations
from stdlib_manifest import load_manifest, load_stdlibgen


def check_def_files(root: Path, migrated_modules: tuple[str, ...] | None = None) -> list[str]:
    if migrated_modules is None:
        migrated_modules = load_manifest(root).def_migrated_modules
    migrated = set(migrated_modules)
    stdlibgen = load_stdlibgen(root)
    functions, *other_declarations = stdlibgen.parse_def_metadata(root)
    migrated_declarations = [
        entry
        for group in (functions, *other_declarations)
        for entry in group
        if entry.module in migrated and getattr(entry, "semantic_authority", "stdlib_def") == "stdlib_def"
    ]
    public_errors = [
        f"migrated module {entry.module!r} has public .def declaration {entry.name!r}"
        for entry in migrated_declarations
        if not entry.is_internal
    ]
    if public_errors:
        return public_errors

    approved = []
    if "path" in migrated:
        try:
            approved = [row for row, _, _, _ in path_host_fact_declarations(functions)]
        except ValueError as error:
            return [str(error)]
    # A host storage class names the runtime storage family behind a sealed
    # class the module's own source wraps. stdlibgen admits it only as an
    # internal, fieldless declaration, so it states nothing that the module's
    # .xr could declare instead: the .def row is the storage family's sole home.
    approved.extend(entry for entry in migrated_declarations if getattr(entry, "host_storage", False))

    return [
        f"migrated module {entry.module!r} has ungoverned internal .def declaration {entry.name!r}"
        for entry in migrated_declarations
        if entry not in approved
    ]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()

    root = Path(args.root).resolve()
    migrated_modules = load_manifest(root).def_migrated_modules
    errors = check_def_files(root, migrated_modules)
    if errors:
        print("stdlib .def migration residue gate failed:", file=sys.stderr)
        for error in errors:
            print(f"  {error}", file=sys.stderr)
        modules = ", ".join(migrated_modules)
        print(
            "These modules use their stdlib/<module>/<module>.xr exports as the "
            f"declaration source: {modules}.",
            file=sys.stderr,
        )
        return 1

    print("OK: migrated stdlib modules have no public or ungoverned .def declarations")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
