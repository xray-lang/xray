#!/usr/bin/env python3
"""Reject removed compiler-owned branch hints without reserving their names."""

from __future__ import annotations

import argparse
import re
import sys
import tempfile
from pathlib import Path


NEGATIVE_FIXTURE = Path("tests/compile_errors/type/branch_hint_builtins_removed.xr")
NEGATIVE_EXPECTED = Path(str(NEGATIVE_FIXTURE) + ".expected")
# The oracle is written in the compile-error suite's expected-file grammar
# (tests/compile_errors/expected_format.py): each `-->` line pins where the
# diagnostic points, so a rename that also moved the caret would be caught here
# rather than silently accepted.
BRANCH_HINT_ORACLE = (
    "--> 1:11 E0351\n"
    "Undeclared variable 'likely'\n"
    "\n"
    "--> 2:12 E0351\n"
    "Undeclared variable 'unlikely'\n"
)

SEMANTIC_RESIDUE = (
    "XI_COPY_KIND_LIKELY",
    "XI_COPY_KIND_UNLIKELY",
    "XR_COPY_SEMANTIC_BRANCH_LIKELY",
    "XR_COPY_SEMANTIC_BRANCH_UNLIKELY",
    "xi_copy_is_branch_hint",
    "carries_branch_hint",
    "emit_likely_condition_expr",
)
SEMANTIC_SCAN_ROOTS = ("src", "stdlib", "tests", "scripts")
SEMANTIC_SUFFIXES = (".c", ".h", ".inc.c", ".py", ".def", ".xr", ".expect")

PUBLIC_BINDING_PATTERNS = (
    # The core intrinsic registry is the only table that binds a source name to
    # a compiler-owned call, so any quoted hint name in it is a revived builtin.
    (Path("src/shared/xr_core_intrinsic.def"),
     re.compile(r'["\'](?:likely|unlikely)["\']')),
    (Path("src/app/lsp/xlsp_keywords.c"),
     re.compile(r'["\'](?:likely|unlikely)["\']')),
    (Path("scripts/gen_api_inventory.py"),
     re.compile(r'["\'](?:likely|unlikely)["\']\s*:')),
)
# Source lowering resolves unbound call names by spelling in many files of its
# owner, so every C file below these roots is scanned. The anchor must exist:
# if the owner moves, the gate fails instead of scanning an empty tree.
SOURCE_DISPATCH_ANCHOR = Path("src/xir/xxir_source.c")
SOURCE_DISPATCH_ROOTS = ("src/hir", "src/xir")
SOURCE_DISPATCH_RE = re.compile(
    r'\b(?:source_text_same|strcmp)\s*\([^;\n]*["\'](?:likely|unlikely)["\']'
)
RETIRED_BOUND_FIXTURES = (
    Path("tests/aot/filetests/cgen/branch_likely_hints.xr"),
    Path("tests/aot/filetests/cgen/branch_likely_hints.expect"),
)

# Generated C carries no branch hints; the compiler's own hints are the only
# internal ones left to preserve.
INTERNAL_HEADERS = (
    Path("src/base/xdefs.h"),
)
INTERNAL_MACROS = ("XR_LIKELY", "XR_UNLIKELY")

CHECKER = Path("scripts/check_branch_hint_surface_residue.py")
SKIP_DIR_NAMES = frozenset({"build", ".git", "__pycache__"})

# Scanned files that are deliberately not valid UTF-8, by path inside the
# scanned tree. They are still scanned in full: each undecodable byte becomes a
# lone surrogate, so every ASCII byte keeps its place and no surrogate can
# match an ASCII residue token.
# Any other scanned file that does not decode is reported, never skipped.
INVALID_UTF8_FIXTURES = frozenset({
    "tests/fixtures/xir_language/rune_contract_bad_utf8.xr",
})


def _read(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="strict")


def _read_scanned(path: Path, root: Path, errors: list[str]) -> str | None:
    """Decode one file reached by a directory scan under the policy above."""
    data = path.read_bytes()
    try:
        return data.decode("utf-8", errors="strict")
    except UnicodeDecodeError as exc:
        rel = _relative(path, root)
        if rel in INVALID_UTF8_FIXTURES:
            return data.decode("utf-8", errors="surrogateescape")
        errors.append(f"{rel}: not valid UTF-8 at byte {exc.start}; scanned sources must decode")
        return None


def _relative(path: Path, root: Path) -> str:
    return path.relative_to(root).as_posix()


def _iter_files(root: Path, roots: tuple[str, ...], suffixes: tuple[str, ...]):
    for rel_root in roots:
        base = root / rel_root
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or not str(path).endswith(suffixes):
                continue
            # Match skipped directory names below the root only: a checkout
            # under a CI workspace such as /x/build/xray must still be scanned.
            if any(part in SKIP_DIR_NAMES for part in path.relative_to(root).parts):
                continue
            yield path


def _check_negative_fixture(root: Path, errors: list[str]) -> None:
    fixture = root / NEGATIVE_FIXTURE
    expected = root / NEGATIVE_EXPECTED
    if not fixture.is_file() or _read(fixture) != "var hot = likely(true)\nvar cold = unlikely(false)\n":
        errors.append("removed source branch-hint fixture is missing or drifted")
    if not expected.is_file():
        errors.append("removed source branch-hint diagnostic oracle is missing")
    elif _read(expected) != BRANCH_HINT_ORACLE:
        errors.append("removed source branch-hint diagnostic oracle drifted")


def _check_semantic_residue(root: Path, errors: list[str]) -> None:
    # The scanned tree's own copy of this checker names every token; exempt it
    # by its place in that tree, not by the copy that happens to be running.
    checker = (root / CHECKER).resolve()
    for path in _iter_files(root, SEMANTIC_SCAN_ROOTS, SEMANTIC_SUFFIXES):
        if path.resolve() == checker:
            continue
        text = _read_scanned(path, root, errors)
        if text is None:
            continue
        for token in SEMANTIC_RESIDUE:
            if token in text:
                errors.append(f"{_relative(path, root)}: removed semantic residue {token}")


def _check_public_bindings(root: Path, errors: list[str]) -> None:
    for rel, pattern in PUBLIC_BINDING_PATTERNS:
        path = root / rel
        if not path.is_file():
            errors.append(f"missing public-surface owner {rel.as_posix()}")
            continue
        for line_no, line in enumerate(_read(path).splitlines(), 1):
            if pattern.search(line):
                errors.append(
                    f"{rel.as_posix()}:{line_no}: removed compiler-owned branch-hint binding"
                )

    if not (root / SOURCE_DISPATCH_ANCHOR).is_file():
        errors.append(f"missing public-surface owner {SOURCE_DISPATCH_ANCHOR.as_posix()}")
    for path in _iter_files(root, SOURCE_DISPATCH_ROOTS, (".c", ".h")):
        text = _read_scanned(path, root, errors)
        if text is None:
            continue
        for line_no, line in enumerate(text.splitlines(), 1):
            if SOURCE_DISPATCH_RE.search(line):
                errors.append(
                    f"{_relative(path, root)}:{line_no}: removed compiler-owned branch-hint binding"
                )

    for rel in RETIRED_BOUND_FIXTURES:
        if (root / rel).exists():
            errors.append(f"{rel.as_posix()}: retired builtin-bound fixture still exists")


def _check_internal_macros(root: Path, errors: list[str]) -> int:
    count = 0
    for rel in INTERNAL_HEADERS:
        path = root / rel
        if not path.is_file():
            errors.append(f"missing internal branch-hint header {rel.as_posix()}")
            continue
        text = _read(path)
        for macro in INTERNAL_MACROS:
            if re.search(rf"^#define\s+{macro}\s*\(", text, re.MULTILINE) is None:
                errors.append(f"{rel.as_posix()}: internal {macro} definition is missing")
    for path in _iter_files(root, ("src", "stdlib"), (".c", ".h", ".inc.c")):
        text = _read_scanned(path, root, errors)
        if text is not None:
            count += sum(text.count(macro) for macro in INTERNAL_MACROS)
    return count


def verify(root: Path) -> tuple[list[str], int]:
    errors: list[str] = []
    _check_negative_fixture(root, errors)
    _check_semantic_residue(root, errors)
    _check_public_bindings(root, errors)
    internal_count = _check_internal_macros(root, errors)
    # Several scans can reach the same undecodable file; report it once.
    return list(dict.fromkeys(errors)), internal_count


def _write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")


def self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="xray-branch-hint-residue-") as raw:
        root = Path(raw)
        _write(root / NEGATIVE_FIXTURE, "var hot = likely(true)\nvar cold = unlikely(false)\n")
        _write(root / NEGATIVE_EXPECTED,
               BRANCH_HINT_ORACLE)
        for rel in INTERNAL_HEADERS:
            _write(root / rel, "#define XR_LIKELY(x) (x)\n#define XR_UNLIKELY(x) (x)\n")
        for rel, _ in PUBLIC_BINDING_PATTERNS:
            _write(root / rel, "canonical public surface\n")
        registry = root / "src/shared/xr_core_intrinsic.def"
        registry_rows = 'XR_CORE_INTRINSIC(PRINT, 5, "print", OUTPUT, DIRECT_ONLY)\n'
        _write(registry, registry_rows)
        # The registry's own validator lists the removed names; that is not a binding.
        _write(root / "src/shared/xr_core_intrinsic_registry.c",
               'static const char *const removed[] = {"likely", "unlikely"};\n')
        dispatch = root / SOURCE_DISPATCH_ANCHOR
        dispatch_text = 'print = source_text_same(ctx, NULL, name, "print");\n'
        _write(dispatch, dispatch_text)
        _write(root / "src/runtime.c", "if (XR_LIKELY(ready)) return;\n")
        _write(root / "tests/user_names.xr",
               "fn likely(x: bool) -> bool { return x }\n"
               "fn unlikely(x: bool) -> bool { return x }\n"
               "print(likely(true), unlikely(false))\n")
        # The tree's copy of this checker names every residue token; it is
        # exempt by its place in the tree even when another copy is running.
        _write(root / CHECKER, Path(__file__).read_text(encoding="utf-8"))
        bad_utf8 = root / next(iter(INVALID_UTF8_FIXTURES))
        bad_utf8_bytes = b"fn main() { print('\xc0\xaf') }\n"
        bad_utf8.parent.mkdir(parents=True, exist_ok=True)
        bad_utf8.write_bytes(bad_utf8_bytes)

        errors, _ = verify(root)
        if errors:
            print("branch-hint residue self-test clean fixture failed", file=sys.stderr)
            for error in errors:
                print(f"  {error}", file=sys.stderr)
            return 1

        def rejects(label: str, needle: str) -> bool:
            found, _ = verify(root)
            if any(needle in error for error in found):
                return True
            print(f"branch-hint {label} self-test did not fail closed", file=sys.stderr)
            return False

        _write(root / "src/ir/residue.c", "int x = XI_COPY_KIND_LIKELY;\n")
        if not rejects("residue", "XI_COPY_KIND_LIKELY"):
            return 1
        _write(root / "src/ir/residue.c", "int x = 0;\n")
        _write(registry, registry_rows +
               'XR_CORE_INTRINSIC(LIKELY, 7, "likely", HINT, DIRECT_ONLY)\n')
        if not rejects("registry binding", "xr_core_intrinsic.def:2: removed compiler-owned"):
            return 1
        _write(registry, registry_rows)
        _write(root / "src/xir/xxir_source_hint.inc.c",
               'if (source_text_same(ctx, NULL, name, "likely")) return hint(ctx);\n')
        if not rejects("source dispatch", "xxir_source_hint.inc.c:1: removed compiler-owned"):
            return 1
        _write(root / "src/xir/xxir_source_hint.inc.c", "")
        _write(root / "src/hir/xhir_hint.c", 'if (strcmp(name, "unlikely") == 0) {}\n')
        if not rejects("HIR dispatch", "xhir_hint.c:1: removed compiler-owned"):
            return 1
        _write(root / "src/hir/xhir_hint.c", "")
        dispatch.unlink()
        if not rejects("moved dispatch owner",
                       f"missing public-surface owner {SOURCE_DISPATCH_ANCHOR.as_posix()}"):
            return 1
        _write(dispatch, dispatch_text)
        for rel in INTERNAL_HEADERS:
            _write(root / rel, "#define XR_LIKELY(x) (x)\n")
            if not rejects("internal macro", "internal XR_UNLIKELY definition is missing"):
                return 1
            _write(root / rel, "#define XR_LIKELY(x) (x)\n#define XR_UNLIKELY(x) (x)\n")
        # A listed invalid fixture is scanned byte-preservingly, not skipped.
        bad_utf8.write_bytes(bad_utf8_bytes + b"// XI_COPY_KIND_UNLIKELY\xff\n")
        if not rejects("invalid UTF-8 fixture", "removed semantic residue XI_COPY_KIND_UNLIKELY"):
            return 1
        bad_utf8.write_bytes(bad_utf8_bytes)
        # Any other undecodable scanned file is a reported failure, not a crash.
        stray = root / "tests/stray_latin1.xr"
        stray.write_bytes(b"// caf\xe9\n")
        if not rejects("undecodable source", "tests/stray_latin1.xr: not valid UTF-8 at byte 6"):
            return 1
        stray.unlink()
        errors, _ = verify(root)
        if errors:
            print("branch-hint residue self-test did not restore its clean fixture", file=sys.stderr)
            return 1
    print("branch-hint source residue self-test: PASS")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--self-test", action="store_true", help="prove injected residue is rejected")
    args = parser.parse_args()
    if args.self_test:
        return self_test()

    root = Path(args.root).resolve()
    errors, internal_count = verify(root)
    if errors:
        print("branch-hint source residue gate failed:", file=sys.stderr)
        for error in errors:
            print(f"  {error}", file=sys.stderr)
        return 1
    print(
        "branch-hint source residue: PASS "
        f"(0 public builtin bindings, 0 Xi variants, "
        f"{internal_count} internal XR_* occurrences excluded)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
