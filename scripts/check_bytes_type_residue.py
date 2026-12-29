#!/usr/bin/env python3
"""Inventory task-204 Bytes/ByteSpan/ByteView removal residue.

By default this is an inventory tool and exits successfully. Use
`--fail-on-public` once the public-surface categories are expected to be zero,
and `--fail-on-internal-legacy` once legacy internal helper names are expected
to stay gone. Historical `XI_BYTES_*`, `OP_BYTES_*`, runtime `xr_array_bytes_*`
/ `xrt_bytes_*`, and CGen `emit_bytes_*` / `cg_bytes_*` names should now be
absent.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from collections import defaultdict
from dataclasses import asdict, dataclass
from pathlib import Path

from xray_source_scan import scan_sources

REMOVED_TYPES = ("Bytes", "ByteSpan", "ByteView")
# "Bytes" is also an ordinary English word, and doc comments start sentences
# with it ("Bytes allocated into the MODULE_STATIC arena", "Bytes fed to both
# backends' stdin"). A bare word match reported those as surviving references
# to the removed type. A type or namespace reference is never followed by a
# space and a lowercase word -- it is followed by punctuation, a line end, or a
# capitalised identifier -- so that is the one shape excluded here.
_PROSE = r"(?!\s+[a-z])"
REMOVED_TYPE_RE = re.compile(r"\b(?:Bytes|ByteSpan|ByteView)\b" + _PROSE)
SIGNATURE_RE = re.compile(
    r"(?::|->|<|\||\()\s*(?:Bytes|ByteSpan|ByteView)\b" + _PROSE + r"|"
    r",\s*(?:Bytes|ByteSpan|ByteView)\b" + _PROSE + r"(?!\s*:)"
)
DIAGNOSTIC_RE = re.compile(
    r"(undefined type|member|diagnostic|error|warning).*\b(?:Bytes|ByteSpan|ByteView)\b",
    re.IGNORECASE,
)
METHOD_RECEIVER_RE = re.compile(r"\b(?:Bytes|ByteSpan|ByteView)\s*(?:\.|\()")
PRELUDE_RE = re.compile(r"\bXR_PRELUDE_TYPE\(\"(?:Bytes|ByteSpan|ByteView)\"")
CONSTRUCTOR_RE = re.compile(r"\b(?:OP_BYTES_NEW|XI_BYTES_NEW)\b")
INTERNAL_LEGACY_RE = re.compile(
    r"\b(?:XI_BYTES_[A-Z0-9_]+|OP_BYTES_[A-Z0-9_]+|xr_array_bytes_[A-Za-z0-9_]+|"
    r"xrt_array_bytes|xrt_bytes_[A-Za-z0-9_]+|bytes_typed_[A-Za-z0-9_]+|"
    r"lower_bytes_[A-Za-z0-9_]+|emit_builtin_bytes_[A-Za-z0-9_]+|"
    r"emit_bytes_[A-Za-z0-9_]+|cg_bytes_[A-Za-z0-9_]+|"
    r"XR_ERROR_CORE_BYTES_[A-Z0-9_]+)\b"
)
XRD_REMOVED_ALIAS_GUARD_RE = re.compile(
    r"removed_byte_aliases|removed byte alias|decodeOld|viewOld|viaOld|viaView|"
    r"NativeBox = \{ const payload: Bytes \}|"
    r"undefined type '(?:ByteSpan|ByteView)'"
)

SCAN_DIRS = ("src", "stdlib", "tests", "spec", "demos", "tools", "scripts")
TEXT_SUFFIXES = (
    ".c",
    ".h",
    ".inc",
    ".inc.c",
    ".def",
    ".xr",
    ".md",
    ".toml",
    ".json",
    ".py",
    ".sh",
    ".yml",
    ".yaml",
    ".expect",
    ".expected",
)
SKIP_DIR_NAMES = {
    ".git",
    ".mypy_cache",
    "__pycache__",
    "build",
    "cmake-build-debug",
    "cmake-build-release",
    "node_modules",
}
ALLOWED_REMOVED_TYPE_FILES = {
    Path("tests/compile_errors/type/bytes_public_types_removed.xr"),
    Path("tests/compile_errors/type/bytes_public_types_removed.xr.expected"),
}
ALLOWED_REMOVED_NAMESPACE_FILES = {
    Path("tests/compile_errors/type/bytes_public_namespace_removed.xr"),
    Path("tests/compile_errors/type/bytes_public_namespace_removed.xr.expected"),
}
ALLOWED_XRD_REMOVED_ALIAS_GUARD_FILES = {
    Path("src/frontend/analyzer/xanalyzer_xrd.c"),
}
SKIP_REMOVED_TYPE_SCAN_FILES = {
    Path("scripts/check_bytes_type_residue.py"),
    Path("scripts/README.md"),
}
PUBLIC_BLOCKING_CATEGORIES = {
    "PUBLIC_TYPE_BYTES",
    "PUBLIC_TYPE_BYTESPAN",
    "PUBLIC_TYPE_BYTEVIEW",
    "PUBLIC_SIGNATURE_BYTES",
    "PUBLIC_DIAGNOSTIC_BYTES",
    "PRELUDE_OR_RESOLVER_ALIAS",
    "CONSTRUCTOR_OPCODE_BYTES",
    "METHOD_RECEIVER_BYTES",
}


C_SUFFIXES = {".c", ".h", ".inc"}
C_STRING_RE = re.compile(r'"(?:[^"\\]|\\.)*"')


@dataclass(frozen=True)
class Hit:
    category: str
    path: str
    line: int
    text: str


def rel(root: Path, path: Path) -> Path:
    try:
        return path.relative_to(root)
    except ValueError:
        return path.resolve().relative_to(root)


def iter_text_files(root: Path):
    for dirname in SCAN_DIRS:
        base = root / dirname
        if not base.exists():
            continue
        for path in sorted(base.rglob("*")):
            # Skipped directory names are matched below the root only. The
            # directories above the checkout are not part of it, and a CI
            # workspace such as /x/build/xray would otherwise skip every file
            # and pass the gate without scanning anything.
            rel_path = path.relative_to(root)
            if any(part in SKIP_DIR_NAMES for part in rel_path.parts):
                continue
            if str(path).endswith(TEXT_SUFFIXES) and path.is_file():
                if rel_path in SKIP_REMOVED_TYPE_SCAN_FILES:
                    continue
                yield path


def removed_type_category(line: str) -> str:
    if "ByteSpan" in line:
        return "PUBLIC_TYPE_BYTESPAN"
    if "ByteView" in line:
        return "PUBLIC_TYPE_BYTEVIEW"
    return "PUBLIC_TYPE_BYTES"


def classify_removed_type(root: Path, path: Path, line: str) -> str | None:
    rel_path = rel(root, path)
    if rel_path in ALLOWED_REMOVED_TYPE_FILES:
        return "ALLOWED_REMOVED_TYPE_NEGATIVE_TEST"
    if rel_path in ALLOWED_REMOVED_NAMESPACE_FILES:
        return "ALLOWED_REMOVED_NAMESPACE_NEGATIVE_TEST"
    if (
        rel_path in ALLOWED_XRD_REMOVED_ALIAS_GUARD_FILES
        and XRD_REMOVED_ALIAS_GUARD_RE.search(line)
    ):
        return "ALLOWED_XRD_REMOVED_ALIAS_FAIL_CLOSED_GUARD"
    if PRELUDE_RE.search(line) or (
        rel_path == Path("src/frontend/analyzer/xtype_ref_resolve.c")
        and REMOVED_TYPE_RE.search(line)
    ):
        return "PRELUDE_OR_RESOLVER_ALIAS"
    if CONSTRUCTOR_RE.search(line):
        return "CONSTRUCTOR_OPCODE_BYTES"
    if METHOD_RECEIVER_RE.search(line):
        return "METHOD_RECEIVER_BYTES"
    if SIGNATURE_RE.search(line):
        return "PUBLIC_SIGNATURE_BYTES"
    if DIAGNOSTIC_RE.search(line):
        return "PUBLIC_DIAGNOSTIC_BYTES"
    return removed_type_category(line)


def scan_file(root: Path, path: Path) -> list[Hit]:
    hits: list[Hit] = []
    data = path.read_bytes()
    # All public spellings contain Byte, and all internal spellings contain
    # bytes or BYTES. Quoted C strings are joined with spaces, so their
    # contents cannot form a new token across a string boundary.
    if b"Byte" not in data and b"bytes" not in data and b"BYTES" not in data:
        return hits
    try:
        lines = data.decode("utf-8").splitlines()
    except UnicodeDecodeError:
        return hits
    rel_path = str(rel(root, path))
    for lineno, line in enumerate(lines, 1):
        internal_match = INTERNAL_LEGACY_RE.search(line)
        if internal_match:
            hits.append(
                Hit("INTERNAL_LEGACY_BYTES_NAMING", rel_path, lineno, line.strip())
            )
        # In C, only text the program prints or parses names an Xray type. A C
        # identifier with the same spelling is an ordinary local name.
        text = " ".join(C_STRING_RE.findall(line)) if path.suffix in C_SUFFIXES else line
        if REMOVED_TYPE_RE.search(text):
            category = classify_removed_type(root, path, line)
            if category:
                hits.append(Hit(category, rel_path, lineno, line.strip()))
    return hits


def build_inventory(root: Path) -> dict[str, list[Hit]]:
    by_category: dict[str, list[Hit]] = defaultdict(list)
    for hit in scan_sources(iter_text_files(root), lambda path: scan_file(root, path)):
        by_category[hit.category].append(hit)
    return dict(sorted(by_category.items()))


def print_text_inventory(inventory: dict[str, list[Hit]], max_per_category: int) -> None:
    print("Task 204 Bytes type residue inventory")
    for category, hits in inventory.items():
        print(f"{category}: {len(hits)}")
        shown = hits if max_per_category <= 0 else hits[:max_per_category]
        for hit in shown:
            print(f"  {hit.path}:{hit.line}: {hit.text}")
        if max_per_category > 0 and len(hits) > max_per_category:
            print(f"  ... {len(hits) - max_per_category} more")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--json", action="store_true", help="print machine-readable JSON")
    parser.add_argument(
        "--max-per-category",
        type=int,
        default=20,
        help="text output limit per category; 0 prints all hits",
    )
    parser.add_argument(
        "--fail-on-public",
        action="store_true",
        help="fail if public-surface residue categories are non-empty",
    )
    parser.add_argument(
        "--fail-on-internal-legacy",
        action="store_true",
        help="fail if internal legacy Bytes helper naming categories are non-empty",
    )
    args = parser.parse_args()

    root = Path(args.root).resolve()
    inventory = build_inventory(root)

    if args.json:
        print(
            json.dumps(
                {category: [asdict(hit) for hit in hits] for category, hits in inventory.items()},
                indent=2,
                sort_keys=True,
            )
        )
    else:
        print_text_inventory(inventory, args.max_per_category)

    if args.fail_on_public:
        blocking = {
            category: hits
            for category, hits in inventory.items()
            if category in PUBLIC_BLOCKING_CATEGORIES and hits
        }
        if blocking:
            print("task-204 public Bytes type residue gate failed:", file=sys.stderr)
            for category, hits in blocking.items():
                print(f"  {category}: {len(hits)}", file=sys.stderr)
            return 1

    if args.fail_on_internal_legacy and inventory.get("INTERNAL_LEGACY_BYTES_NAMING"):
        hits = inventory["INTERNAL_LEGACY_BYTES_NAMING"]
        print("task-204 internal Bytes helper naming gate failed:", file=sys.stderr)
        print(f"  INTERNAL_LEGACY_BYTES_NAMING: {len(hits)}", file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
