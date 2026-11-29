#!/usr/bin/env python3
"""Verify the clean exact-scalar source surface and deleted legacy owners."""

from __future__ import annotations

import argparse
import re
import sys
import tempfile
from pathlib import Path


EXACT_NAMES = (
    "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64",
    "f32", "f64", "isize", "usize",
)
REMOVED_NAMES = ("int", "byte", "float")
REGISTRY = Path("src/shared/xr_exact_scalar_registry.def")
REGISTRY_HEADER = Path("src/shared/xr_exact_scalar_registry.h")
POSITIVE_FIXTURE = Path("tests/regression/05_functions/0583_retired_scalar_names_reusable.xr")
TYPE_NEGATIVE = Path("tests/compile_errors/type/retired_scalar_type_spellings_removed.xr")
TYPE_EXPECTED = Path(str(TYPE_NEGATIVE) + ".expected")
CALL_NEGATIVE = Path("tests/compile_errors/type/retired_scalar_builtins_removed.xr")
CALL_EXPECTED = Path(str(CALL_NEGATIVE) + ".expected")
MODULE_NEGATIVE = Path("tests/fixtures/removed_compiler_surface/strconv_module_removed.xr")
MODULE_EXPECTED = Path(str(MODULE_NEGATIVE) + ".expected")
NUMBER_PARSE_REGISTRY = Path("src/base/xnumber_parse_error.h")
NUMBER_PARSE_PRELUDE = Path("stdlib/prelude/builtin_symbols.def")
BUILTIN_ENUM_REGISTRY = Path("src/base/xbuiltin_enum.h")
NUMBER_PARSE_SOURCE = Path("stdlib/types/i64.xr")
# The compiler admits prelude enums through this generated source projection;
# the VM and generated C carry members by ordinal and keep no per-enum member
# table of their own.
NUMBER_PARSE_GENERATED = Path("src/shared/xprelude_source.inc.c")

REMOVED_PATHS = (
    Path("src/shared/xr_scalar_type.h"),
    Path("src/shared/xr_scalar_type.def"),
    Path("src/runtime/value/xint_methods.c"),
    Path("src/runtime/value/xint_methods.h"),
    Path("src/runtime/value/xfloat_methods.c"),
    Path("src/runtime/value/xfloat_methods.h"),
    Path("stdlib/strconv/strconv.xr"),
    Path("stdlib/strconv/strconv.c"),
    Path("spec/source/cards/stdlib/strconv.json"),
    Path("tests/stdlib/contracts/strconv"),
)
REMOVED_SEMANTIC_TOKENS = (
    "TK_INT", "TK_BYTE", "TK_FLOAT",
    "XR_TREF_INT", "XR_TREF_FLOAT", "XR_TREF_BYTE",
    "XR_TREF_INT_WIDTH", "XR_TREF_FLOAT_WIDTH",
    "XR_TID_INT", "XR_TID_FLOAT", "XR_TID_BYTE",
    "XR_SOURCE_TYPE_INT", "XR_SOURCE_TYPE_FLOAT", "XR_SOURCE_TYPE_BYTE",
    "builtin_spelling", "xr_tref_int", "xr_tref_float", "xr_tref_byte",
    "xr_tref_int_width", "xr_tref_float_width",
)
REMOVED_PRIVATE_SCALAR_RE = re.compile(
    r"\b(?:xint_methods|xfloat_methods|"
    r"xr_(?:int|float)_(?:register_native_type|[a-z0-9_]+_method))\b"
    r'|\.name\s*=\s*"(?:Int|Float)"'
)
REMOVED_COMPAT_TYPE_RE = re.compile(
    r'"(?:Int|Integer|integer|Float|Double|double)"'
)
SEMANTIC_ROOTS = ("src", "scripts", "tools", "xisa")
SEMANTIC_SUFFIXES = (".c", ".h", ".inc.c", ".py", ".def")

PUBLIC_BINDING_FILES = (
    Path("src/app/cli/xcmd_repl.c"),
    Path("scripts/gen_api_inventory.py"),
)
PUBLIC_BINDING_RE = re.compile(
    r"(?:register_builtin_func|source_text_same|strcmp)\s*\([^\n;]*[\"'](?:int|byte|float)[\"']"
    r"|[\"'](?:int|byte|float)[\"']\s*:"
)
# The core intrinsic registry is the only table that binds a source name to a
# compiler-owned call, so any quoted retired spelling in it is a revived builtin.
CORE_INTRINSIC_REGISTRY = Path("src/shared/xr_core_intrinsic.def")
CORE_INTRINSIC_NAME_RE = re.compile(r"[\"'](?:int|byte|float)[\"']")
# Source lowering resolves unbound call names by spelling in many files of its
# owner, so every C file below these roots is scanned. The anchor must exist:
# if the owner moves, the gate fails instead of scanning an empty tree.
SOURCE_DISPATCH_ANCHOR = Path("src/xir/xxir_source.c")
SOURCE_DISPATCH_ROOTS = ("src/hir", "src/xir")
# A retired spelling in type position. `<<`, `??`, `?.` and a call such as
# `byte(7)` are expressions, so a user function or variable named byte stays legal.
SOURCE_SIGNATURE_RE = re.compile(
    r"(?:->|:|(?<!<)<(?!<)|\bas\b|\bis\b)\s*(?:int|byte|float)\b(?!\s*\()"
    r"|\b(?:int|byte|float)\s*(?:\?(?![?.])|>(?![>=])(?=\s*(?:$|[>,;)\]}?])))"
)
SOURCE_EXACT_BARE_IDENTIFIER_RE = re.compile(
    r"^\s*(?P<name>" + "|".join(EXACT_NAMES) + r")\s*,?\s*$"
)
PUBLIC_SIGNATURE_RE = re.compile(
    r"(?:->|:|<)\s*(?:int|byte|float)\b"
    r"|\b(?:int|byte|float)\s*(?:\?|>(?![>=]))"
)
PUBLIC_TEXT_FILES = (
    Path("LANGUAGE_SPEC.md"), Path("LANGUAGE_SPEC_CN.md"),
    Path("src/app/mcp/xmcp_knowledge_generated.c"),
    Path("src/app/lsp/xlsp_stdlib_generated.inc"),
    Path("src/shared/xnative_declarations.inc.c"),
    Path("stdlib/defs/core.def"),
)
SCRIPT_SOURCE_OWNERS = (
    Path("scripts/add_type_annotations.py"),
    Path("scripts/check_binary_stdlib_kat_baseline.py"),
    Path("scripts/check_source_unknown_aot_baseline.py"),
)

HOST_SOURCE_ROOTS = ("src", "stdlib", "tests")
HOST_SOURCE_SUFFIXES = (".c", ".h", ".cc", ".cpp", ".cxx", ".hpp")
# Exact scalar spellings are source-language names, not host C/C++ typedefs.  Match
# declaration-shaped uses only so fields, variables, and macro suffixes named i64,
# u8, or f64 remain ordinary implementation identifiers.
HOST_EXACT_TYPE_RE = re.compile(
    r"(?:^|[;{}(,])\s*(?:(?:static|extern|inline|const|volatile|register|_Atomic)\s+)*"
    r"(?P<name>i64|u8|f64)\b\s*(?:\*\s*)?[A-Za-z_]"
)
HOST_C_FIXTURE_EXACT_TYPE_RE = re.compile(
    r'write_fixture_file\(\s*"[^"]+\.c"\s*,\s*"[^"]*\b'
    r'(?P<name>i64|u8|f64)\s+[A-Za-z_][A-Za-z0-9_]*\s*\('
)
# The emitted C entry point is pinned by the CLI test that reads generated C.
# The emitter no longer names host warnings; a scalar rename that reaches one is
# still rejected here.
HOST_ENTRY_ABI_EXPECTATION = Path("tests/cli/run_lir_commands.py")
HOST_ENTRY_ABI_REQUIRED = 'int main(int argc, char **argv)'
HOST_ENTRY_ABI_FORBIDDEN = re.compile(r"\b(?:i64|u8|f64)\s+main\s*\(")
HOST_WARNING_FORBIDDEN = "-Wimplicit-i64-conversion"
LSP_CANONICAL_DOC_EXPECTATION = Path("tests/unit/lsp/test_lsp_document.c")
LSP_CANONICAL_DOC_REQUIRED = (
    'strstr(doc_text, "Array<u8> byte bulk methods") != NULL',
    'strstr(doc_text, "Array<byte>") == NULL',
    'strstr(doc_text, "Slice<byte>") == NULL',
)
LSP_CANONICAL_DOC_FORBIDDEN = (
    'strstr(doc_text, "Array<u8>") == NULL',
    'strstr(doc_text, "Slice<u8>") == NULL',
)

CHECKER = Path("scripts/check_exact_scalar_surface.py")
SKIP_DIR_NAMES = frozenset({"build", ".git", "__pycache__"})

# Scanned files that are deliberately not valid UTF-8, by path inside the
# scanned tree. They are still scanned in full: each undecodable byte becomes a
# lone surrogate, so every ASCII byte keeps its place and no surrogate can
# match an ASCII residue pattern.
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


def _iter_files(root: Path, rel_roots: tuple[str, ...], suffixes: tuple[str, ...]):
    for rel_root in rel_roots:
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


def _strip_non_code(source: str) -> str:
    """Replace comments and literals with spaces while preserving line structure."""
    out = list(source)
    i = 0
    depth = 0
    quote = ""
    while i < len(source):
        if depth:
            if source.startswith("/*", i):
                out[i:i + 2] = "  "
                depth += 1
                i += 2
            elif source.startswith("*/", i):
                out[i:i + 2] = "  "
                depth -= 1
                i += 2
            else:
                if source[i] not in "\r\n":
                    out[i] = " "
                i += 1
            continue
        if quote:
            if source[i] == "\\":
                out[i] = " "
                if i + 1 < len(source) and source[i + 1] not in "\r\n":
                    out[i + 1] = " "
                i += 2
            elif source[i] == quote:
                out[i] = " "
                quote = ""
                i += 1
            else:
                if source[i] not in "\r\n":
                    out[i] = " "
                i += 1
            continue
        if source.startswith("//", i):
            while i < len(source) and source[i] not in "\r\n":
                out[i] = " "
                i += 1
            continue
        if source.startswith("/*", i):
            out[i:i + 2] = "  "
            depth = 1
            i += 2
            continue
        if source[i] in {'"', "'", "`"}:
            quote = source[i]
            out[i] = " "
        i += 1
    return "".join(out)


def _check_registry(root: Path, errors: list[str]) -> None:
    path = root / REGISTRY
    if not path.is_file():
        errors.append("missing exact scalar registry")
        return
    rows = re.findall(
        r'^XR_EXACT_SCALAR\([^,]+,\s*(\d+),\s*"([^"]+)",\s*([^,]+),',
        _read(path), re.MULTILINE,
    )
    names = tuple(row[1] for row in rows)
    ids = tuple(int(row[0]) for row in rows)
    native_types = tuple(row[2].strip() for row in rows)
    if names != EXACT_NAMES:
        errors.append(f"exact scalar registry rows drifted: {names!r}")
    if ids != tuple(range(1, 13)) or len(set(native_types)) != 12:
        errors.append("exact scalar registry stable ids/native representations are not exhaustive and unique")
    if set(names) & set(REMOVED_NAMES):
        errors.append("exact scalar registry revived a removed spelling")
    header = root / REGISTRY_HEADER
    if not header.is_file() or "xr_exact_scalar_registry_validate" not in _read(header):
        errors.append("exact scalar registry validator is missing")


def _check_number_parse_error_projections(root: Path, errors: list[str]) -> None:
    paths = (
        NUMBER_PARSE_REGISTRY,
        NUMBER_PARSE_PRELUDE,
        BUILTIN_ENUM_REGISTRY,
        NUMBER_PARSE_SOURCE,
        NUMBER_PARSE_GENERATED,
    )
    texts: dict[Path, str] = {}
    for rel in paths:
        path = root / rel
        if not path.is_file():
            errors.append(f"missing NumberParseError projection {rel.as_posix()}")
        else:
            texts[rel] = _read(path)
    if len(texts) != len(paths):
        return

    registry = texts[NUMBER_PARSE_REGISTRY]
    required_registry_rows = (
        '#define XR_NUMBER_PARSE_ERROR_LAYOUT_ID UINT32_C(3802613823)',
        '#define XR_NUMBER_PARSE_ERROR_NAME "NumberParseError"',
        '#define XR_NUMBER_PARSE_ERROR_NOMINAL_OWNER "prelude"',
        '#define XR_NUMBER_PARSE_ERROR_INVALID_SYNTAX_NAME "InvalidSyntax"',
        '#define XR_NUMBER_PARSE_ERROR_OUT_OF_RANGE_NAME "OutOfRange"',
    )
    for row in required_registry_rows:
        if registry.count(row) != 1:
            errors.append(f"{NUMBER_PARSE_REGISTRY.as_posix()}: frozen registry row drifted: {row}")

    source_enum = re.compile(
        r"enum\s+NumberParseError\s*\{\s*InvalidSyntax\s*,\s*OutOfRange\s*\}", re.DOTALL
    )
    prelude_enum = re.compile(
        r'XR_BUILTIN_ENUM\("NumberParseError",\s*0,\s*NUMBER_PARSE_ERROR,\s*'
        r'XR_BUILTIN_ENUM_VARIANT\("InvalidSyntax",\s*NONE\)\s*'
        r'XR_BUILTIN_ENUM_VARIANT\("OutOfRange",\s*NONE\)\)',
        re.DOTALL,
    )
    if len(prelude_enum.findall(texts[NUMBER_PARSE_PRELUDE])) != 1:
        errors.append(f"{NUMBER_PARSE_PRELUDE.as_posix()}: NumberParseError projection drifted")
    for rel in (NUMBER_PARSE_SOURCE, NUMBER_PARSE_GENERATED):
        projection = texts[rel].replace(r"\n", "\n")
        if not re.search(r"\benum\s+NumberParseError\b", projection):
            errors.append(f"{rel.as_posix()}: NumberParseError source projection is missing")
        elif len(source_enum.findall(projection)) != 1:
            errors.append(f"{rel.as_posix()}: NumberParseError source projection drifted")

    registry = texts[BUILTIN_ENUM_REGISTRY]
    for token in ('#include "../../stdlib/prelude/builtin_symbols.def"',
                  "XR_GLOBAL_VAR_##slot", "XR_ENUM_PAYLOAD_##payload"):
        if token not in registry:
            errors.append(f"{BUILTIN_ENUM_REGISTRY.as_posix()}: missing shared enum projection {token}")
    # A second layout id or member table anywhere in the tree is rejected by
    # the token scan, so the registry header stays the single declaration owner.

def _check_fixtures(root: Path, errors: list[str]) -> None:
    expected = {
        POSITIVE_FIXTURE: (
            "fn int(value: i64) -> i64", "fn byte(value: u8) -> u8",
            "fn float(value: f64) -> f64", "print(int(41))", "print(byte(7))",
            "print(float(3.5))",
        ),
        TYPE_NEGATIVE: ("value: int", "value: byte", "value: float"),
        TYPE_EXPECTED: ("undefined type 'int'", "undefined type 'byte'", "undefined type 'float'"),
        CALL_NEGATIVE: ('int("42")', "byte(7)", 'float("3.5")'),
        CALL_EXPECTED: ("Undeclared variable 'int'", "Undeclared variable 'byte'", "Undeclared variable 'float'"),
        MODULE_NEGATIVE: ("import strconv", "strconv.parseInt"),
        MODULE_EXPECTED: ("module 'strconv' not found in stdlib",),
    }
    for rel, needles in expected.items():
        path = root / rel
        if not path.is_file():
            errors.append(f"missing exact-scalar surface fixture {rel.as_posix()}")
            continue
        text = _read(path)
        for needle in needles:
            if needle not in text:
                errors.append(f"{rel.as_posix()}: fixture lost required evidence {needle!r}")


def _check_removed_paths_and_tokens(root: Path, errors: list[str]) -> None:
    for rel in REMOVED_PATHS:
        path = root / rel
        if path.is_dir():
            exists = any(child.is_file() for child in path.rglob("*"))
        else:
            exists = path.exists()
        if exists:
            errors.append(f"{rel.as_posix()}: removed owner still exists")
    # Exempt the scanned tree's own copy of this checker, not the running one.
    checker = (root / CHECKER).resolve()
    token_re = re.compile(r"\b(?:" + "|".join(map(re.escape, REMOVED_SEMANTIC_TOKENS)) + r")\b")
    for path in _iter_files(root, SEMANTIC_ROOTS, SEMANTIC_SUFFIXES):
        if path.resolve() in {checker, (root / REGISTRY_HEADER).resolve()}:
            continue
        text = _read_scanned(path, root, errors)
        if text is None:
            continue
        for line_no, line in enumerate(text.splitlines(), 1):
            if ("3802613823" in line and
                    path.resolve() != (root / NUMBER_PARSE_REGISTRY).resolve()):
                errors.append(
                    f"{_relative(path, root)}:{line_no}: "
                    "duplicate NumberParseError layout authority"
                )
            if "number_parse_error_members[]" in line:
                errors.append(
                    f"{_relative(path, root)}:{line_no}: "
                    "duplicate NumberParseError member table"
                )
            match = token_re.search(line)
            if match:
                errors.append(f"{_relative(path, root)}:{line_no}: removed semantic token {match.group(0)}")
            private_match = REMOVED_PRIVATE_SCALAR_RE.search(line)
            if private_match:
                errors.append(
                    f"{_relative(path, root)}:{line_no}: legacy private scalar owner "
                    f"{private_match.group(0)}"
                )
    parser_owner = root / "src/frontend/parser/xparse_type.c"
    if not parser_owner.is_file():
        errors.append("missing exact scalar parser owner")
    else:
        for line_no, line in enumerate(_read(parser_owner).splitlines(), 1):
            if REMOVED_COMPAT_TYPE_RE.search(line):
                errors.append(
                    f"src/frontend/parser/xparse_type.c:{line_no}: "
                    "retired scalar compatibility diagnostic remains"
                )


def _check_public_owners(root: Path, errors: list[str]) -> None:
    for rel in PUBLIC_BINDING_FILES:
        path = root / rel
        if not path.is_file():
            errors.append(f"missing public scalar owner {rel.as_posix()}")
            continue
        for line_no, line in enumerate(_read(path).splitlines(), 1):
            if PUBLIC_BINDING_RE.search(line):
                errors.append(f"{rel.as_posix()}:{line_no}: legacy scalar public binding revived")
    registry = root / CORE_INTRINSIC_REGISTRY
    if not registry.is_file():
        errors.append(f"missing public scalar owner {CORE_INTRINSIC_REGISTRY.as_posix()}")
    else:
        for line_no, line in enumerate(_read(registry).splitlines(), 1):
            if CORE_INTRINSIC_NAME_RE.search(line):
                errors.append(
                    f"{CORE_INTRINSIC_REGISTRY.as_posix()}:{line_no}: legacy scalar public binding revived"
                )
    if not (root / SOURCE_DISPATCH_ANCHOR).is_file():
        errors.append(f"missing public scalar owner {SOURCE_DISPATCH_ANCHOR.as_posix()}")
    for path in _iter_files(root, SOURCE_DISPATCH_ROOTS, (".c", ".h")):
        text = _read_scanned(path, root, errors)
        if text is None:
            continue
        for line_no, line in enumerate(text.splitlines(), 1):
            if PUBLIC_BINDING_RE.search(line):
                errors.append(f"{_relative(path, root)}:{line_no}: legacy scalar public binding revived")
    # The C emitter keeps no generated ABI table, so the ABI identity is owned
    # by its definition source alone.
    abi_source = root / "xisa/aot/abi.def"
    if not abi_source.is_file() or re.search(r"\(define-aot-abi\s+(?:int|float)\b", _read(abi_source)):
        errors.append("xisa/aot/abi.def: legacy scalar ABI identity remains")
    for rel in PUBLIC_TEXT_FILES:
        path = root / rel
        if not path.is_file():
            errors.append(f"missing generated/public scalar surface {rel.as_posix()}")
            continue
        for line_no, line in enumerate(_read(path).splitlines(), 1):
            if PUBLIC_SIGNATURE_RE.search(line):
                errors.append(f"{rel.as_posix()}:{line_no}: legacy scalar signature residue")
    for rel in SCRIPT_SOURCE_OWNERS:
        path = root / rel
        if not path.is_file():
            errors.append(f"missing source-emitting scalar owner {rel.as_posix()}")
            continue
        for line_no, line in enumerate(_read(path).splitlines(), 1):
            for literal in re.findall(r"(?P<quote>['\"])(.*?)(?P=quote)", line):
                if PUBLIC_SIGNATURE_RE.search(literal[1]):
                    errors.append(f"{rel.as_posix()}:{line_no}: legacy scalar signature in emitted source")


def _check_source_corpus(root: Path, errors: list[str]) -> int:
    count = 0
    excluded = {TYPE_NEGATIVE, CALL_NEGATIVE, MODULE_NEGATIVE}
    for rel_root in ("stdlib", "tests", "demos", "bench"):
        base = root / rel_root
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix not in {".xr", ".xrd"}:
                continue
            rel = path.relative_to(root)
            if rel in excluded:
                continue
            count += 1
            source = _read_scanned(path, root, errors)
            if source is None:
                continue
            code = _strip_non_code(source)
            for line_no, line in enumerate(code.splitlines(), 1):
                match = SOURCE_SIGNATURE_RE.search(line)
                if match:
                    errors.append(f"{rel.as_posix()}:{line_no}: unmigrated bound scalar spelling")
                identifier_match = SOURCE_EXACT_BARE_IDENTIFIER_RE.search(line)
                if identifier_match:
                    name = identifier_match.group("name")
                    errors.append(
                        f"{rel.as_posix()}:{line_no}: exact scalar keyword {name} used as an identifier"
                    )
            for interpolation in re.findall(r"\$\{([^}\r\n]*)\}", source):
                if SOURCE_SIGNATURE_RE.search(interpolation):
                    errors.append(f"{rel.as_posix()}: unmigrated scalar spelling in interpolation")
    return count


def _check_host_source_types(root: Path, errors: list[str]) -> None:
    for path in _iter_files(root, HOST_SOURCE_ROOTS, HOST_SOURCE_SUFFIXES):
        source = _read_scanned(path, root, errors)
        if source is None:
            continue
        code = _strip_non_code(source)
        for line_no, line in enumerate(code.splitlines(), 1):
            match = HOST_EXACT_TYPE_RE.search(line)
            if match:
                errors.append(
                    f"{_relative(path, root)}:{line_no}: source scalar "
                    f"{match.group('name')} used as a host C/C++ type"
                )
        for line_no, line in enumerate(source.splitlines(), 1):
            match = HOST_C_FIXTURE_EXACT_TYPE_RE.search(line)
            if match:
                errors.append(
                    f"{_relative(path, root)}:{line_no}: source scalar "
                    f"{match.group('name')} leaked into a generated C fixture"
                )
    entry_expectation = root / HOST_ENTRY_ABI_EXPECTATION
    if not entry_expectation.is_file():
        errors.append(f"missing generated-C entry ABI expectation {HOST_ENTRY_ABI_EXPECTATION.as_posix()}")
        return
    entry_text = _read(entry_expectation)
    for line_no, line in enumerate(entry_text.splitlines(), 1):
        if HOST_ENTRY_ABI_FORBIDDEN.search(line):
            errors.append(
                f"{HOST_ENTRY_ABI_EXPECTATION.as_posix()}:{line_no}: "
                "source scalar leaked into the generated-C entry ABI expectation"
            )
        if HOST_WARNING_FORBIDDEN in line:
            errors.append(
                f"{HOST_ENTRY_ABI_EXPECTATION.as_posix()}:{line_no}: "
                "source scalar leaked into a host compiler warning name"
            )
    if HOST_ENTRY_ABI_REQUIRED not in entry_text:
        errors.append(
            f"{HOST_ENTRY_ABI_EXPECTATION.as_posix()}: "
            "generated-C entry ABI expectation is missing"
        )
    lsp_expectation = root / LSP_CANONICAL_DOC_EXPECTATION
    if not lsp_expectation.is_file():
        errors.append(
            f"missing canonical scalar LSP expectation {LSP_CANONICAL_DOC_EXPECTATION.as_posix()}"
        )
        return
    lsp_text = _read(lsp_expectation)
    for evidence in LSP_CANONICAL_DOC_REQUIRED:
        if evidence not in lsp_text:
            errors.append(
                f"{LSP_CANONICAL_DOC_EXPECTATION.as_posix()}: "
                f"canonical scalar LSP expectation is missing {evidence!r}"
            )
    for residue in LSP_CANONICAL_DOC_FORBIDDEN:
        if residue in lsp_text:
            errors.append(
                f"{LSP_CANONICAL_DOC_EXPECTATION.as_posix()}: "
                "canonical scalar LSP documentation is rejected as legacy"
            )


def _check_strconv(root: Path, errors: list[str]) -> None:
    checker = (root / CHECKER).resolve()
    allowed = {
        (root / MODULE_NEGATIVE).resolve(),
        (root / MODULE_EXPECTED).resolve(),
    }
    for path in _iter_files(
        root, ("src", "stdlib", "scripts", "spec", "docs"),
        (".c", ".h", ".inc.c", ".py", ".def", ".toml", ".md", ".json"),
    ):
        if path.resolve() == checker or path.resolve() in allowed:
            continue
        text = _read_scanned(path, root, errors)
        if text is not None and re.search(r"\bstrconv\b", text):
            errors.append(f"{_relative(path, root)}: removed strconv owner/reference remains")


def verify(root: Path) -> tuple[list[str], int]:
    errors: list[str] = []
    _check_registry(root, errors)
    _check_number_parse_error_projections(root, errors)
    _check_fixtures(root, errors)
    _check_removed_paths_and_tokens(root, errors)
    _check_public_owners(root, errors)
    source_count = _check_source_corpus(root, errors)
    _check_host_source_types(root, errors)
    _check_strconv(root, errors)
    # Several scans can reach the same undecodable file; report it once.
    return list(dict.fromkeys(errors)), source_count


def _write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")


def self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="xray-exact-scalar-surface-") as raw:
        root = Path(raw)
        rows = "\n".join(
            f'XR_EXACT_SCALAR({name.upper()}, {index}, "{name}", XR_NATIVE_{name.upper()}, INTEGER, SIGNED, NONE)'
            for index, name in enumerate(EXACT_NAMES, 1)
        ) + "\n"
        _write(root / REGISTRY, rows)
        _write(root / REGISTRY_HEADER, "xr_exact_scalar_registry_validate\n")
        number_parse_registry = (
            '#define XR_NUMBER_PARSE_ERROR_LAYOUT_ID UINT32_C(3802613823)\n'
            '#define XR_NUMBER_PARSE_ERROR_NAME "NumberParseError"\n'
            '#define XR_NUMBER_PARSE_ERROR_NOMINAL_OWNER "prelude"\n'
            '#define XR_NUMBER_PARSE_ERROR_INVALID_SYNTAX_NAME "InvalidSyntax"\n'
            '#define XR_NUMBER_PARSE_ERROR_OUT_OF_RANGE_NAME "OutOfRange"\n'
        )
        number_parse_enum = "enum NumberParseError { InvalidSyntax, OutOfRange }\n"
        number_parse_prelude = (
            'XR_BUILTIN_ENUM("NumberParseError", 0, NUMBER_PARSE_ERROR,\n'
            '  XR_BUILTIN_ENUM_VARIANT("InvalidSyntax", NONE)\n'
            '  XR_BUILTIN_ENUM_VARIANT("OutOfRange", NONE))\n'
        )
        _write(root / NUMBER_PARSE_REGISTRY, number_parse_registry)
        _write(root / NUMBER_PARSE_PRELUDE, number_parse_prelude)
        builtin_enum_registry = ('#include "../../stdlib/prelude/builtin_symbols.def"\n'
                                 'XR_GLOBAL_VAR_##slot XR_ENUM_PAYLOAD_##payload\n')
        _write(root / BUILTIN_ENUM_REGISTRY, builtin_enum_registry)
        _write(root / NUMBER_PARSE_SOURCE, number_parse_enum)
        # The generated projection stores the prelude source as one C string.
        prelude_projection = (
            '    "export enum Utf8Error { InvalidUtf8 }\\n'
            'export enum NumberParseError { InvalidSyntax, OutOfRange }\\n",\n'
        )
        _write(root / NUMBER_PARSE_GENERATED, prelude_projection)
        _write(root / POSITIVE_FIXTURE,
               "fn int(value: i64) -> i64 { return value }\n"
               "fn byte(value: u8) -> u8 { return value }\n"
               "fn float(value: f64) -> f64 { return value }\n"
               "print(int(41))\nprint(byte(7))\nprint(float(3.5))\n"
               "fn compare(byte: i64) -> bool { return byte > 57 }\n")
        _write(root / TYPE_NEGATIVE,
               "fn a(value: int) -> int { return value }\n"
               "fn b(value: byte) -> byte { return value }\n"
               "fn c(value: float) -> float { return value }\n")
        _write(root / TYPE_EXPECTED, "undefined type 'int'\nundefined type 'byte'\nundefined type 'float'\n")
        _write(root / CALL_NEGATIVE, 'int("42")\nbyte(7)\nfloat("3.5")\n')
        _write(root / CALL_EXPECTED,
               "Undeclared variable 'int'\nUndeclared variable 'byte'\nUndeclared variable 'float'\n")
        _write(root / MODULE_NEGATIVE, 'import strconv\nstrconv.parseInt("42")\n')
        _write(root / MODULE_EXPECTED, "module 'strconv' not found in stdlib\n")
        for rel in PUBLIC_BINDING_FILES + PUBLIC_TEXT_FILES + SCRIPT_SOURCE_OWNERS:
            _write(root / rel, "exact surface\n")
        _write(root / "src/frontend/parser/xparse_type.c", "exact scalar parser\n")
        entry_expectation = 'assert "int main(int argc, char **argv)" in generated_text\n'
        _write(root / HOST_ENTRY_ABI_EXPECTATION, entry_expectation)
        _write(root / "tests/unit/module/host_fixture.c",
               'write_fixture_file("oracle.c", "int x(void) { return 1; }\\n");\n')
        _write(root / LSP_CANONICAL_DOC_EXPECTATION,
               'ASSERT(strstr(doc_text, "Array<u8> byte bulk methods") != NULL);\n'
               'ASSERT(strstr(doc_text, "Array<byte>") == NULL);\n'
               'ASSERT(strstr(doc_text, "Slice<byte>") == NULL);\n')
        _write(root / "xisa/aot/abi.def", "(define-aot-abi i64)\n(define-aot-abi f64)\n")
        # The tree's copy of this checker names every removed token; it is
        # exempt by its place in the tree even when another copy is running.
        _write(root / CHECKER, Path(__file__).read_text(encoding="utf-8"))
        intrinsic_rows = 'XR_CORE_INTRINSIC(PRINT, 5, "print", OUTPUT, DIRECT_ONLY)\n'
        _write(root / CORE_INTRINSIC_REGISTRY, intrinsic_rows)
        dispatch = root / SOURCE_DISPATCH_ANCHOR
        dispatch_text = 'if (source_text_same(ctx, NULL, name, "i64")) return rune_call(ctx);\n'
        _write(dispatch, dispatch_text)
        # Operators and calls on a user name spelled like a retired scalar are
        # expressions, not type spellings.
        _write(root / "tests/ordinary_operators.xr",
               "fn byte(value: u8) -> u8 { return value }\n"
               "fn mix(byte: u8?) -> u8 { return byte ?? (9 as u8) }\n"
               "fn text(byte: u8?) -> string? { return byte?.toString() }\n"
               "fn shift(byte: i64) -> i64 { return 1 << byte }\n"
               "print(byte(3) << byte(7))\n"
               "print(byte(200) < byte(50))\n"
               "var record = { size: byte(4) }\n")
        bad_utf8 = root / next(iter(INVALID_UTF8_FIXTURES))
        bad_utf8_bytes = b"fn main() { print('\xc0\xaf') }\n"
        bad_utf8.parent.mkdir(parents=True, exist_ok=True)
        bad_utf8.write_bytes(bad_utf8_bytes)

        errors, _ = verify(root)
        if errors:
            print("exact scalar surface self-test clean fixture failed:", file=sys.stderr)
            for error in errors:
                print(f"  {error}", file=sys.stderr)
            return 1

        def rejects(label: str, needle: str) -> bool:
            found, _ = verify(root)
            if any(needle in error for error in found):
                return True
            print(f"exact scalar {label} mutation did not fail closed", file=sys.stderr)
            return False

        _write(root / CORE_INTRINSIC_REGISTRY,
               intrinsic_rows + 'XR_CORE_INTRINSIC(INT, 7, "int", CONVERSION, DIRECT_ONLY)\n')
        if not rejects("intrinsic registry",
                       "xr_core_intrinsic.def:2: legacy scalar public binding revived"):
            return 1
        _write(root / CORE_INTRINSIC_REGISTRY, intrinsic_rows)
        _write(root / "src/xir/xxir_source_scalar.inc.c",
               'if (source_text_same(ctx, NULL, name, "float")) return convert(ctx);\n')
        if not rejects("source dispatch",
                       "xxir_source_scalar.inc.c:1: legacy scalar public binding revived"):
            return 1
        _write(root / "src/xir/xxir_source_scalar.inc.c", "")
        _write(root / "src/hir/xhir_scalar.c", 'if (strcmp(name, "byte") == 0) {}\n')
        if not rejects("HIR dispatch", "xhir_scalar.c:1: legacy scalar public binding revived"):
            return 1
        _write(root / "src/hir/xhir_scalar.c", "")
        dispatch.unlink()
        if not rejects("moved dispatch owner",
                       f"missing public scalar owner {SOURCE_DISPATCH_ANCHOR.as_posix()}"):
            return 1
        _write(dispatch, dispatch_text)
        _write(root / NUMBER_PARSE_GENERATED, '    "export enum Utf8Error { InvalidUtf8 }\\n",\n')
        if not rejects("absent NumberParseError projection",
                       f"{NUMBER_PARSE_GENERATED.as_posix()}: NumberParseError source projection is missing"):
            return 1
        _write(root / NUMBER_PARSE_GENERATED,
               prelude_projection.replace("InvalidSyntax, OutOfRange", "OutOfRange, InvalidSyntax"))
        if not rejects("reordered NumberParseError projection",
                       f"{NUMBER_PARSE_GENERATED.as_posix()}: NumberParseError source projection drifted"):
            return 1
        _write(root / NUMBER_PARSE_GENERATED, prelude_projection)
        _write(root / "src/runtime/enum_tables.c",
               'static const char *number_parse_error_members[] = {"InvalidSyntax", "OutOfRange"};\n')
        if not rejects("NumberParseError member table",
                       "enum_tables.c:1: duplicate NumberParseError member table"):
            return 1
        (root / "src/runtime/enum_tables.c").unlink()
        _write(root / "src/shared/xnative_declarations.inc.c",
               '    {1, "parse", "(text: string) -> int", "int"},\n')
        if not rejects("generated declaration",
                       "xnative_declarations.inc.c:1: legacy scalar signature residue"):
            return 1
        _write(root / "src/shared/xnative_declarations.inc.c", "exact surface\n")
        # A listed invalid fixture is scanned byte-preservingly, not skipped.
        bad_utf8.write_bytes(bad_utf8_bytes + b"var value: int // \xff\n")
        if not rejects("invalid UTF-8 fixture",
                       "rune_contract_bad_utf8.xr:2: unmigrated bound scalar spelling"):
            return 1
        bad_utf8.write_bytes(bad_utf8_bytes)
        # Any other undecodable scanned file is a reported failure, not a crash.
        stray = root / "src/stray_latin1.c"
        stray.write_bytes(b"// caf\xe9\n")
        if not rejects("undecodable source", "src/stray_latin1.c: not valid UTF-8 at byte 6"):
            return 1
        stray.unlink()
        for spelling in ("var value: int", "var items: Array<byte>",
                         "var pairs: Map<i64, float>", "value as byte", "value is int",
                         "var cached: Map<i64, byte?>", "fn widen() -> float? { return null }",
                         "var index: Map<byte, i64>"):
            probe = root / "tests/scalar_surface_probe.xr"
            _write(probe, spelling + "\n")
            errors, _ = verify(root)
            if not any("unmigrated bound scalar spelling" in error for error in errors):
                print(f"retired scalar type mutation was admitted: {spelling}", file=sys.stderr)
                return 1
            probe.unlink()
        _write(root / NUMBER_PARSE_PRELUDE,
               number_parse_prelude.replace("OutOfRange", "Overflow"))
        errors, _ = verify(root)
        if not any("NumberParseError projection drifted" in error for error in errors):
            print("NumberParseError member mutation did not fail closed", file=sys.stderr)
            return 1
        _write(root / NUMBER_PARSE_PRELUDE, number_parse_prelude)
        _write(root / NUMBER_PARSE_SOURCE,
               "enum NumberParseError { OutOfRange, InvalidSyntax }\n")
        errors, _ = verify(root)
        if not any("NumberParseError source projection drifted" in error for error in errors):
            print("NumberParseError order mutation did not fail closed", file=sys.stderr)
            return 1
        _write(root / NUMBER_PARSE_SOURCE, number_parse_enum)
        _write(root / BUILTIN_ENUM_REGISTRY, builtin_enum_registry.replace(
            'XR_GLOBAL_VAR_##slot', '0'))
        errors, _ = verify(root)
        if not any("missing shared enum projection" in error for error in errors):
            print("builtin enum slot projection mutation did not fail closed", file=sys.stderr)
            return 1
        _write(root / BUILTIN_ENUM_REGISTRY, builtin_enum_registry)
        _write(root / NUMBER_PARSE_REGISTRY,
               number_parse_registry.replace("3802613823", "3802613822"))
        errors, _ = verify(root)
        if not any("frozen registry row drifted" in error for error in errors):
            print("NumberParseError layout mutation did not fail closed", file=sys.stderr)
            return 1
        _write(root / NUMBER_PARSE_REGISTRY, number_parse_registry)
        _write(root / "src/frontend/parser/residue.c", "int token = TK_INT;\n")
        errors, _ = verify(root)
        if not any("TK_INT" in error for error in errors):
            print("exact scalar surface self-test did not fail closed", file=sys.stderr)
            return 1
        _write(root / "src/frontend/parser/residue.c", "int token = 0;\n")
        _write(root / "src/runtime/value/xint_methods.h", "legacy private owner\n")
        errors, _ = verify(root)
        if not any("xint_methods.h: removed owner still exists" in error for error in errors):
            print("exact scalar private-owner mutation did not fail closed", file=sys.stderr)
            return 1
        (root / "src/runtime/value/xint_methods.h").unlink()
        _write(root / "src/frontend/parser/xparse_type.c", 'if (name == "Integer") {}\n')
        errors, _ = verify(root)
        if not any("compatibility diagnostic remains" in error for error in errors):
            print("exact scalar compatibility-diagnostic mutation did not fail closed",
                  file=sys.stderr)
            return 1
        _write(root / "src/frontend/parser/xparse_type.c", "exact scalar parser\n")
        _write(root / "src/frontend/parser/host_type_residue.c", "static i64 parse_count(void);\n")
        errors, _ = verify(root)
        if not any("i64 used as a host C/C++ type" in error for error in errors):
            print("exact scalar host-type mutation did not fail closed", file=sys.stderr)
            return 1
        _write(root / "src/frontend/parser/host_type_residue.c", "static int parse_count(void);\n")
        _write(root / HOST_ENTRY_ABI_EXPECTATION,
               'assert "i64 main(i64 argc, char **argv)" in generated_text\n')
        _write(root / "tests/unit/module/host_fixture.c",
               'write_fixture_file("oracle.c", "i64 x(void) { return 1; }\\n");\n')
        errors, _ = verify(root)
        if not any("i64 leaked into a generated C fixture" in error for error in errors):
            print("exact scalar generated C fixture mutation did not fail closed", file=sys.stderr)
            return 1
        _write(root / "tests/unit/module/host_fixture.c",
               'write_fixture_file("oracle.c", "int x(void) { return 1; }\\n");\n')
        errors, _ = verify(root)
        if not any("source scalar leaked into the generated-C entry ABI expectation" in error
                   for error in errors):
            print("exact scalar generated-C entry ABI mutation did not fail closed", file=sys.stderr)
            return 1
        _write(root / HOST_ENTRY_ABI_EXPECTATION, "assert generated_text\n")
        if not rejects("entry ABI expectation removal", "generated-C entry ABI expectation is missing"):
            return 1
        _write(root / HOST_ENTRY_ABI_EXPECTATION,
               entry_expectation + 'assert "-Wimplicit-i64-conversion" in flags\n')
        errors, _ = verify(root)
        if not any("source scalar leaked into a host compiler warning name" in error
                   for error in errors):
            print("exact scalar host warning mutation did not fail closed", file=sys.stderr)
            return 1
        _write(root / HOST_ENTRY_ABI_EXPECTATION, entry_expectation)
        _write(root / LSP_CANONICAL_DOC_EXPECTATION,
               'ASSERT(strstr(doc_text, "Array<u8> byte bulk methods") != NULL);\n'
               'ASSERT(strstr(doc_text, "Array<u8>") == NULL);\n'
               'ASSERT(strstr(doc_text, "Slice<u8>") == NULL);\n')
        errors, _ = verify(root)
        if not any("canonical scalar LSP documentation is rejected as legacy" in error
                   for error in errors):
            print("exact scalar LSP documentation mutation did not fail closed", file=sys.stderr)
            return 1
        _write(root / LSP_CANONICAL_DOC_EXPECTATION,
               'ASSERT(strstr(doc_text, "Array<u8> byte bulk methods") != NULL);\n'
               'ASSERT(strstr(doc_text, "Array<byte>") == NULL);\n'
               'ASSERT(strstr(doc_text, "Slice<byte>") == NULL);\n')
        _write(root / "tests/exact_keyword_identifier.xr", "enum Signal {\n    TERM,\n    i64\n}\n")
        errors, _ = verify(root)
        if not any("exact scalar keyword i64 used as an identifier" in error for error in errors):
            print("exact scalar source-identifier mutation did not fail closed", file=sys.stderr)
            return 1
        _write(root / "tests/exact_keyword_identifier.xr", "enum Signal { TERM, INTERRUPT }\n")
        _write(root / "tests/ordinary.xr", "fn int(x: i64) -> i64 { return x }\nprint(int(1))\n")
        errors, _ = verify(root)
        if errors:
            print("ordinary retired identifier spelling was incorrectly reserved", file=sys.stderr)
            return 1
    print("exact scalar surface residue self-test: PASS")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    root = Path(args.root).resolve()
    errors, source_count = verify(root)
    if errors:
        print("exact scalar surface residue gate failed:", file=sys.stderr)
        for error in errors:
            print(f"  {error}", file=sys.stderr)
        return 1
    print(
        "exact scalar surface residue: PASS "
        f"(12 exact rows, {source_count} source/fixture files, 0 legacy owners)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
