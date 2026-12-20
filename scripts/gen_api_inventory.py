#!/usr/bin/env python3
"""Generate a source-derived Xray API inventory.

The inventory merges source declarations, including private provider metadata,
pure-Xray stdlib exports, native type declarations, global builtins, prelude
names, builtin interfaces, keywords, and IR intrinsics. Declaration presence
does not grant access, prove Source admission, or authorize execution.  The same JSON can drive a human
HTML explorer and documentation coverage checks.
"""

from __future__ import annotations

import argparse
import ast
import html
import json
import re
import sys
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))
import builtin_symbols  # noqa: E402  (repo-local helper, needs the path above)
import gen_native_declarations  # noqa: E402
from gen_stdlib_types import PURE_ENUM_PATTERN  # noqa: E402
from inventory_enum_migration import lex, matching_pairs, split_payload_fields  # noqa: E402


ITEM_SORT_KEY = lambda item: (
    item.get("category", ""),
    item.get("namespace", ""),
    item.get("name", ""),
    item.get("kind", ""),
)
API_ID_FIELDS = ("category", "namespace", "name", "kind")


GLOBAL_SIGNATURES = {
    "string": "(value: any): string",
    "bool": "(value: any): bool",
    "char": "(value: any): char",
    "Array": "(...items: any): Array<any>",
    "Map": "(...items: any): Map<any, any>",
    "Set": "(...items: any): Set<any>",
    "WeakMap": "(...items: any): Map<any, any>",
    "WeakSet": "(...items: any): Set<any>",
    "typeOf": "(value: any): Type",
    "typeName": "(value: any): string | <T>(): string",
    "chr": "(codepoint: i64): string",
    "copy": "(value: any): any",
    "dump": "(value: any, ...): ()",
    "print": "(...values: any): ()",
}

GLOBAL_SUMMARIES = {
    "assert": "A false condition terminates execution with a panic.",
    "expect": "Require a true condition or throw TestFailure.",
    "expectEqual": "Compare two values of the same Equal type or throw TestFailure.",
    "expectThrows": "Require a declared error from the action or throw TestFailure.",
    "string": "Convert a value to string.",
    "bool": "Convert a value to bool.",
    "char": "Construct a char from a codepoint.",
    "Array": "Construct an Array.",
    "Map": "Construct a Map.",
    "Set": "Construct a Set.",
    "WeakMap": "Construct a weak map.",
    "WeakSet": "Construct a weak set.",
    "typeOf": "Return the stable TypeId for a value.",
    "typeName": "Return the debug/display type name for a value or static type.",
    "chr": "Construct a one-character string from a codepoint.",
    "copy": "Deep-copy a runtime value where supported.",
    "dump": "Print debug representation of values.",
    "print": "Print values.",
    "process": "Runtime process metadata.",
    "__file__": "Current source file path.",
    "__dir__": "Current source directory.",
}



def rel(root: Path, path: Path) -> str:
    try:
        # Inventory paths are serialized contract data, not host-native paths.
        # Keep them byte-stable across Windows and POSIX so source ownership
        # checks can match the canonical repository prefixes.
        return path.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        return path.as_posix()


def line_for_offset(text: str, offset: int) -> int:
    return text.count("\n", 0, max(offset, 0)) + 1


def item(
    *,
    category: str,
    namespace: str,
    name: str,
    kind: str,
    signature: str = "",
    summary: str = "",
    source: str,
    line: int = 1,
    doc_surface: str = "",
    doc_module: str = "",
    profile: str = "",
    effect: str = "",
    allocation: str = "",
) -> dict[str, Any]:
    qualified = f"{namespace}.{name}" if namespace and name and name != namespace else name
    entry = {
        "category": category,
        "namespace": namespace,
        "name": name,
        "qualified": qualified,
        "kind": kind,
        "signature": signature,
        "summary": summary,
        "source": source,
        "line": line,
        "doc_surface": doc_surface,
        "doc_module": doc_module,
    }
    if profile:
        entry["profile"] = profile
    if effect:
        entry["effect"] = effect
    if allocation:
        entry["allocation"] = allocation
    return entry


def stdlib_doc_surface_for_name(doc_surface: str, doc_module: str, name: str) -> tuple[str, str]:
    if doc_surface != "stdlib" or not name.startswith("_"):
        return doc_surface, doc_module
    return "", ""


def strip_line_comment(line: str) -> str:
    in_string = False
    escaped = False
    out: list[str] = []
    for ch in line:
        if escaped:
            out.append(ch)
            escaped = False
            continue
        if ch == "\\" and in_string:
            out.append(ch)
            escaped = True
            continue
        if ch == '"':
            in_string = not in_string
            out.append(ch)
            continue
        if ch == "/" and not in_string:
            # Caller passes one line; keep this simple and conservative.
            pass
        out.append(ch)
    text = "".join(out)
    return re.sub(r"\s*//.*$", "", text)


def split_top_level_commas(text: str) -> list[str]:
    parts: list[str] = []
    start = 0
    angle = paren = bracket = brace = 0
    in_string = False
    escaped = False
    for i, ch in enumerate(text):
        if escaped:
            escaped = False
            continue
        if ch == "\\" and in_string:
            escaped = True
            continue
        if ch == '"':
            in_string = not in_string
            continue
        if in_string:
            continue
        if ch == "<":
            angle += 1
        elif ch == ">" and angle:
            angle -= 1
        elif ch == "(":
            paren += 1
        elif ch == ")" and paren:
            paren -= 1
        elif ch == "[":
            bracket += 1
        elif ch == "]" and bracket:
            bracket -= 1
        elif ch == "{":
            brace += 1
        elif ch == "}" and brace:
            brace -= 1
        elif ch == "," and not (angle or paren or bracket or brace):
            part = text[start:i].strip()
            if part:
                parts.append(part)
            start = i + 1
    tail = text[start:].strip()
    if tail:
        parts.append(tail)
    return parts


def matching_brace_index(text: str, open_index: int) -> int:
    depth = 0
    in_string = False
    escaped = False
    for i in range(open_index, len(text)):
        ch = text[i]
        if escaped:
            escaped = False
            continue
        if ch == "\\" and in_string:
            escaped = True
            continue
        if ch == '"':
            in_string = not in_string
            continue
        if in_string:
            continue
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return i
    return -1


def matching_paren_index(text: str, open_index: int) -> int:
    depth = 0
    in_string = False
    escaped = False
    for i in range(open_index, len(text)):
        ch = text[i]
        if escaped:
            escaped = False
            continue
        if ch == "\\" and in_string:
            escaped = True
            continue
        if ch == '"':
            in_string = not in_string
            continue
        if in_string:
            continue
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return i
    return -1


def brace_delta(text: str) -> int:
    delta = 0
    in_string = False
    escaped = False
    for ch in text:
        if escaped:
            escaped = False
            continue
        if ch == "\\" and in_string:
            escaped = True
            continue
        if ch == '"':
            in_string = not in_string
            continue
        if in_string:
            continue
        if ch == "{":
            delta += 1
        elif ch == "}":
            delta -= 1
    return delta


def normalize_signature(params: str, ret: str | None, throws: str = "") -> str:
    params = " ".join(params.strip().split())
    ret = " ".join((ret or "()").strip().split())
    return f"({params}){' ' + throws if throws else ''}: {ret}"


def source_throws_clause(text: str, open_index: int) -> str:
    close = matching_paren_index(text, open_index)
    if close < 0:
        return ""
    tail = close + 1
    while tail < len(text) and text[tail].isspace():
        tail += 1
    if not text.startswith("throws", tail):
        return ""
    tail += len("throws")
    if tail < len(text) and not (text[tail].isspace() or text[tail] == "("):
        return ""
    while tail < len(text) and text[tail].isspace():
        tail += 1
    if tail >= len(text) or text[tail] != "(":
        return "throws"
    end = matching_paren_index(text, tail)
    return "throws(" + " ".join(text[tail + 1:end].strip().split()) + ")" if end >= 0 else ""


def infer_const_type(value: str, annotation: str | None) -> str:
    if annotation:
        return annotation.strip()
    value = value.strip()
    if value.startswith('"'):
        return "string"
    if value in {"true", "false"}:
        return "bool"
    if re.fullmatch(r"-?(?:0x[0-9A-Fa-f]+|\d+)", value):
        return "i64"
    if re.fullmatch(r"-?\d+\.\d+", value):
        return "f64"
    return "unknown"


def parse_exported_names(text: str) -> list[str]:
    """Return names whose own top-level declaration carries `export`.

    Selective re-exports intentionally do not enter the source inventory for
    the defining module, and the removed local `export { name }` form is not
    recognized.
    """
    pattern = re.compile(
        r"(?m)^export\s+(?:(?:final|packed|unsafe|nosuspend)\s+)*"
        r"(?:fn|class|struct|union|interface|enum|type|const|shared)\s+"
        r"([A-Za-z_][A-Za-z0-9_]*)"
    )
    return [match.group(1) for match in pattern.finditer(text)]


def decode_c_string(raw: str) -> str:
    try:
        return ast.literal_eval(f'"{raw}"')
    except (SyntaxError, ValueError):
        return raw


CLASS_RE = re.compile(
    r"(?m)^(?:@[A-Za-z_][^\n]*\n)*(?:export\s+)?(?:(?:final|packed)\s+)?"
    r"(?:class|struct|union|interface)\s+([A-Za-z_][A-Za-z0-9_]*)(?:<[^>]+>)?"
    r"(?:\s+align\s*\([^\n)]*\))?"
    r"(?:\s+extends\s+[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)?)?"
    r"(?:\s+implements\s+[^{}]+)?\s*\{"
)
TOP_FN_RE = re.compile(
    r"(?m)^(?:export\s+)?(?P<unsafe>unsafe\s+)?(?:nosuspend\s+)?fn\s+(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*"
    r"(?:<[^>]+>)?\("
)
TOP_CONST_RE = re.compile(
    r"(?m)^(?:export\s+)?const\s+([A-Za-z_][A-Za-z0-9_]*)\s*"
    r"(?::\s*([^=\n]+))?\s*=\s*([^\n]+)"
)
TYPE_ALIAS_RE = re.compile(
    r"(?m)^(?:export\s+)?type\s+([A-Za-z_][A-Za-z0-9_]*)(?:<[^>{]+>)?\s*=\s*"
)
MEMBER_METHOD_RE = re.compile(
    r"^\s*(?:(?P<static>static)\s+|(?P<receiver>ref)\s+)?"
    r"(?:(?:unsafe\s+)?(?:nosuspend\s+)?fn\s+)?"
    r"(?P<name>[A-Za-z_][A-Za-z0-9_]*)(?P<generics><[^>]+>)?\s*\("
)
MEMBER_SIGNATURE_START_RE = MEMBER_METHOD_RE
MEMBER_FIELD_RE = re.compile(r"^\s*(?:const\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*:\s*([^=\n]+)$")


def parse_signature_tail(line: str, open_index: int) -> tuple[str, str | None] | None:
    close_index = matching_paren_index(line, open_index)
    if close_index < 0:
        return None
    params = line[open_index + 1 : close_index]
    tail_start = close_index + 1
    while tail_start < len(line) and line[tail_start].isspace():
        tail_start += 1
    after_throws = tail_start + len("throws")
    if line.startswith("throws", tail_start) and (
        after_throws == len(line) or line[after_throws].isspace() or line[after_throws] == "("
    ):
        tail_start = after_throws
        while tail_start < len(line) and line[tail_start].isspace():
            tail_start += 1
        if tail_start < len(line) and line[tail_start] == "(":
            error_end = matching_paren_index(line, tail_start)
            if error_end < 0:
                return None
            tail_start = error_end + 1
        while tail_start < len(line) and line[tail_start].isspace():
            tail_start += 1
    ret: str | None = None
    if line.startswith("->", tail_start):
        ret_start = tail_start + 2
        ret_end = line.find("{", ret_start)
        if ret_end < 0:
            ret_end = len(line)
        ret = line[ret_start:ret_end].strip()
    return params, ret


def parse_member_method_line(line: str) -> tuple[bool, str, str, str | None] | None:
    match = MEMBER_METHOD_RE.match(line)
    if not match:
        return None
    open_index = match.end() - 1
    parsed = parse_signature_tail(line, open_index)
    if parsed is None:
        return None
    params, ret = parsed
    return bool(match.group("static")), match.group("name"), params, ret


def parse_top_functions(text: str) -> list[tuple[re.Match[str], str, str, str | None]]:
    """Return complete top-level function signatures, including multiline ones."""
    out: list[tuple[re.Match[str], str, str, str | None]] = []
    for match in TOP_FN_RE.finditer(text):
        open_index = text.find("(", match.start(), match.end())
        close_index = matching_paren_index(text, open_index)
        if close_index < 0:
            continue
        body_index = text.find("{", close_index + 1)
        if body_index < 0:
            signature_end = text.find("\n", close_index + 1)
            signature_end = len(text) if signature_end < 0 else signature_end
        else:
            signature_end = body_index + 1
        parsed = parse_signature_tail(text[:signature_end], open_index)
        if parsed is None:
            continue
        params, ret = parsed
        out.append((match, match.group("name"), params, ret))
    return out


def parse_class_body(
    root: Path,
    path: Path,
    text: str,
    class_name: str,
    body: str,
    body_offset: int,
    category: str,
    doc_surface: str = "",
    doc_module: str = "",
) -> list[dict[str, Any]]:
    out: list[dict[str, Any]] = []
    depth = 0
    lines = body.splitlines()
    line_index = 0
    while line_index < len(lines):
        local_lineno = line_index + 1
        raw = lines[line_index]
        line = strip_line_comment(raw).rstrip()
        if not line.strip() or line.strip().startswith("@"):
            depth = max(0, depth + brace_delta(line))
            line_index += 1
            continue
        if depth != 0:
            depth = max(0, depth + brace_delta(line))
            line_index += 1
            continue

        # Class member signatures may span any number of physical lines and
        # may themselves contain nested function-type parentheses.  Parse one
        # complete logical signature from the source instead of dropping the
        # continuation lines; the inventory is an input to generated ABI
        # wrappers, so silently turning a six-argument constructor into a
        # zero-argument constructor is not an acceptable approximation.
        signature_delta = brace_delta(line)
        if MEMBER_SIGNATURE_START_RE.match(line):
            signature_parts = [line.strip()]
            while parse_member_method_line(" ".join(signature_parts)) is None:
                line_index += 1
                if line_index >= len(lines):
                    break
                continuation = strip_line_comment(lines[line_index]).strip()
                signature_parts.append(continuation)
                signature_delta += brace_delta(continuation)
            line = " ".join(signature_parts)

        method = parse_member_method_line(line)
        if method:
            static, name, params, ret = method
            member = MEMBER_METHOD_RE.match(line)
            signature = normalize_signature(params, ret, source_throws_clause(line, member.end() - 1))
            if category == "native-type" and member.group("generics"):
                signature = member.group("generics") + signature
            kind = "static-method" if static else "method"
            surface, module = stdlib_doc_surface_for_name(doc_surface, doc_module, name)
            entry = item(
                category=category,
                namespace=class_name,
                name=name,
                kind=kind,
                signature=signature,
                source=rel(root, path),
                line=line_for_offset(text, body_offset) + local_lineno - 1,
                doc_surface=surface,
                doc_module=module,
            )
            if member.group("receiver"):
                entry["receiver"] = "ref"
            out.append(entry)
            depth = max(0, depth + signature_delta)
            line_index += 1
            continue
        field = MEMBER_FIELD_RE.match(line)
        if field:
            name = field.group(1)
            surface, module = stdlib_doc_surface_for_name(doc_surface, doc_module, name)
            out.append(
                item(
                    category=category,
                    namespace=class_name,
                    name=name,
                    kind="field",
                    signature=f": {' '.join(field.group(2).strip().split())}",
                    source=rel(root, path),
                    line=line_for_offset(text, body_offset) + local_lineno - 1,
                    doc_surface=surface,
                    doc_module=module,
                )
            )
        depth = max(0, depth + brace_delta(line))
        line_index += 1
    return out


def parse_xray_classes(
    root: Path,
    path: Path,
    category: str,
    exported: set[str] | None = None,
    doc_surface: str = "",
    doc_module: str = "",
) -> list[dict[str, Any]]:
    text = path.read_text(encoding="utf-8")
    out: list[dict[str, Any]] = []
    for match in CLASS_RE.finditer(text):
        class_name = match.group(1)
        if exported is not None and class_name not in exported:
            continue
        open_index = text.find("{", match.end() - 1)
        close_index = matching_brace_index(text, open_index)
        if close_index < 0:
            continue
        out.append(
            item(
                category=category,
                namespace=class_name,
                name=class_name,
                kind="type",
                signature=class_name,
                source=rel(root, path),
                line=line_for_offset(text, match.start()),
                doc_surface=doc_surface,
                doc_module=doc_module,
            )
        )
        out.extend(
            parse_class_body(
                root,
                path,
                text,
                class_name,
                text[open_index + 1 : close_index],
                open_index + 1,
                category,
                doc_surface,
                doc_module,
            )
        )
    return out


def parse_xray_type_aliases(
    root: Path,
    path: Path,
    category: str,
    exported: set[str],
    doc_surface: str,
    doc_module: str,
) -> list[dict[str, Any]]:
    text = path.read_text(encoding="utf-8")
    out: list[dict[str, Any]] = []
    for match in TYPE_ALIAS_RE.finditer(text):
        name = match.group(1)
        if name not in exported:
            continue
        value_start = match.end()
        open_index = value_start if value_start < len(text) and text[value_start] == "{" else -1
        close_index = matching_brace_index(text, open_index) if open_index >= 0 else -1
        if close_index >= 0:
            signature = " ".join(text[value_start : close_index + 1].split())
        else:
            line_end = text.find("\n", value_start)
            if line_end < 0:
                line_end = len(text)
            signature = " ".join(text[value_start:line_end].strip().split())
        out.append(
            item(
                category=category,
                namespace=path.parent.name,
                name=name,
                kind="type",
                signature=signature,
                source=rel(root, path),
                line=line_for_offset(text, match.start()),
                doc_surface=doc_surface,
                doc_module=doc_module,
            )
        )
        if close_index < 0:
            continue
        body = text[open_index + 1 : close_index]
        for raw_field in split_top_level_commas(body):
            field = " ".join(raw_field.strip().split())
            field_match = re.fullmatch(
                r"(?:const\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*:\s*(.+)", field
            )
            if not field_match:
                continue
            out.append(
                item(
                    category=category,
                    namespace=path.parent.name,
                    name=f"{name}.{field_match.group(1)}",
                    kind="field",
                    signature=field_match.group(2).strip(),
                    summary="Type alias field",
                    source=rel(root, path),
                    line=line_for_offset(text, open_index + 1 + body.find(raw_field)),
                    doc_surface=doc_surface,
                    doc_module=doc_module,
                )
            )
    return out




def load_stdlibgen(root: Path):
    tools_dir = root / "tools" / "stdlibgen"
    sys.path.insert(0, str(tools_dir))
    try:
        import stdlibgen  # type: ignore[import-not-found]
    finally:
        try:
            sys.path.remove(str(tools_dir))
        except ValueError:
            pass
    return stdlibgen


def build_def_location_index(root: Path) -> dict[tuple[str, str, str], tuple[str, int]]:
    defs_dir = root / "stdlib" / "defs"
    index: dict[tuple[str, str, str], tuple[str, int]] = {}
    current_module = ""
    block_patterns = (
        ("fn", re.compile(r"fn\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{")),
        ("const", re.compile(r"const\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{")),
        ("handle", re.compile(r"handle\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{")),
        ("struct", re.compile(r"struct\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{")),
        ("enum", re.compile(r"enum\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{")),
    )
    for path in sorted(defs_dir.glob("*.def")):
        for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            line = raw.split("#", 1)[0].strip()
            if not line:
                continue
            module_match = re.fullmatch(r"module\s+([A-Za-z_][A-Za-z0-9_/]*)\s*\{", line)
            if module_match:
                current_module = module_match.group(1)
                continue
            if line == "}" and current_module:
                continue
            if not current_module:
                continue
            for kind, pattern in block_patterns:
                match = pattern.fullmatch(line)
                if not match:
                    continue
                if len(match.groups()) == 1:
                    name = match.group(1)
                else:
                    name = f"{match.group(1)}.{match.group(2)}"
                index[(kind, current_module, name)] = (rel(root, path), lineno)
                break
    return index


def module_inventory_surface(module: str) -> tuple[str, str, str]:
    return "stdlib-module", "stdlib", module


def collect_stdlib_metadata(root: Path) -> list[dict[str, Any]]:
    """Collect source-provenanced API rows consumed by stdlib metadata generation.

    Most rows originate in ``stdlib/defs``, but compiler-module schemas are
    parsed from their Xray semantic source and projected into the same metadata
    tables.  The entry's ``semantic_source`` therefore remains authoritative.
    """
    stdlibgen = load_stdlibgen(root)
    (
        entries,
        constants,
        handles,
        nominal_structs,
        enums,
        _type_methods,
        _native_classes,
        _classes,
        _class_methods,
        _class_fields,
    ) = stdlibgen.parse_def_metadata(root)
    locations = build_def_location_index(root)

    def source_for(kind: str, module: str, name: str, entry: Any = None) -> tuple[str, int]:
        semantic_source = str(getattr(entry, "semantic_source", "") or "")
        if semantic_source:
            return semantic_source, int(getattr(entry, "source_line", 0) or 1)
        location = locations.get((kind, module, name))
        if location is None:
            raise ValueError(f"missing source declaration for {module}.{name} ({kind})")
        return location

    out: list[dict[str, Any]] = []
    for entry in entries:
        source, line = source_for("fn", entry.module, entry.name)
        category, surface, doc_module = module_inventory_surface(entry.module)
        surface, doc_module = stdlib_doc_surface_for_name(surface, doc_module, entry.name)
        out.append(
            item(
                category=category,
                namespace=entry.module,
                name=entry.name,
                kind="function",
                signature=entry.signature,
                summary=entry.doc,
                source=source,
                line=line,
                doc_surface=surface,
                doc_module=doc_module,
            )
        )
    for const in constants:
        source, line = source_for("const", const.module, const.name)
        category, surface, doc_module = module_inventory_surface(const.module)
        surface, doc_module = stdlib_doc_surface_for_name(surface, doc_module, const.name)
        out.append(
            item(
                category=category,
                namespace=const.module,
                name=const.name,
                kind="const",
                signature=const.signature,
                summary=const.doc,
                source=source,
                line=line,
                doc_surface=surface,
                doc_module=doc_module,
            )
        )
    for handle in handles:
        source, line = source_for("handle", handle.module, handle.name)
        category, surface, doc_module = module_inventory_surface(handle.module)
        out.append(
            item(
                category=category,
                namespace=handle.module,
                name=handle.name,
                kind="handle",
                signature=handle.name,
                summary=handle.doc,
                source=source,
                line=line,
                doc_surface=surface,
                doc_module=doc_module,
            )
        )
        for field in handle.fields:
            out.append(
                item(
                    category=category,
                    namespace=handle.module,
                    name=f"{handle.name}.{field.name}",
                    kind="field",
                    signature=f"{'const ' if field.is_const else ''}{field.type}",
                    summary="Handle field",
                    source=source,
                    line=line,
                    doc_surface=surface,
                    doc_module=doc_module,
                )
            )
    for nominal_struct in nominal_structs:
        source, line = source_for("struct", nominal_struct.module, nominal_struct.name, nominal_struct)
        category, surface, doc_module = module_inventory_surface(nominal_struct.module)
        out.append(
            item(
                category=category,
                namespace=nominal_struct.module,
                name=nominal_struct.name,
                kind="type",
                signature=f"struct {nominal_struct.name} {{ "
                + "; ".join(f"{field.name}: {field.type}" for field in nominal_struct.fields)
                + " }",
                summary=nominal_struct.doc,
                source=source,
                line=line,
                doc_surface=surface,
                doc_module=doc_module,
            )
        )
        for field in nominal_struct.fields:
            out.append(
                item(
                    category=category,
                    namespace=nominal_struct.module,
                    name=f"{nominal_struct.name}.{field.name}",
                    kind="field",
                    signature=f"{'const ' if field.is_const else ''}{field.type}",
                    summary="Struct field",
                    source=source,
                    line=line,
                    doc_surface=surface,
                    doc_module=doc_module,
                )
            )
    for enum in enums:
        source, line = source_for("enum", enum.module, enum.name, enum)
        category, surface, doc_module = module_inventory_surface(enum.module)
        out.append(
            item(
                category=category,
                namespace=enum.module,
                name=enum.name,
                kind="enum",
                signature="enum " + enum.name,
                summary=enum.doc,
                source=source,
                line=line,
                doc_surface=surface,
                doc_module=doc_module,
            )
        )
        for variant in enum.variants:
            payload = (
                "(" + ", ".join(variant.payload_types) + ")"
                if variant.payload_types
                else ""
            )
            out.append(
                item(
                    category=category,
                    namespace=enum.module,
                    name=f"{enum.name}.{variant.name}",
                    kind="enum-variant",
                    signature=f"{enum.name}.{variant.name}{payload}",
                    summary="Enum variant",
                    source=source,
                    line=line,
                    doc_surface=surface,
                    doc_module=doc_module,
                )
            )
    internal_owners = {
        (entry.module, entry.name)
        for group in (entries, constants, handles, nominal_structs, enums)
        for entry in group if entry.is_internal
    }
    for row in out:
        row["internal"] = (row["namespace"], row["name"].split(".", 1)[0]) in internal_owners
        if row["internal"]:
            row["doc_surface"] = row["doc_module"] = ""
    return out


def collect_source_intrinsics(root: Path) -> list[dict[str, Any]]:
    """Read the current zero-argument suspend namespace from Source admission."""
    path = root / "src/xir/xxir_source.c"
    text = path.read_text(encoding="utf-8")
    pattern = re.compile(
        r'source_text_same\(ctx, NULL, member->object->as.variable.name, "([^"]+)"\) &&\s*'
        r'source_text_same\(ctx, NULL, member->name, "([^"]+)"\)\) \{\s*'
        r'if \(call->arg_count \|\| call->type_arg_count\).*?'
        r'return source_recipe_record\(ctx, \(XrXirInstruction\) \{XR_XIR_SUSPEND, XR_XIR_UNIT,',
        re.S,
    )
    return [item(category="stdlib-module", namespace=match.group(1), name=match.group(2),
                 kind="function", signature="(): ()", summary="Cooperative task suspension",
                 source=rel(root, path), line=line_for_offset(text, match.start()),
                 doc_surface="stdlib", doc_module=match.group(1))
            for match in pattern.finditer(text)]


def parse_xray_exported_enums(root: Path, path: Path, text: str, module: str) -> list[dict[str, Any]]:
    matches = list(PURE_ENUM_PATTERN.finditer(text))
    if not matches:
        return []
    tokens = lex(text)
    token_indices = {token.start: index for index, token in enumerate(tokens)}
    braces = matching_pairs(tokens, "{", "}")
    out: list[dict[str, Any]] = []
    for match in matches:
        name_index = token_indices.get(match.start(1), 0)
        if (name_index < 2 or tokens[name_index - 2].spelling != "export"
                or tokens[name_index - 1].spelling != "enum"):
            continue
        opening = token_indices.get(match.end() - 1, -1)
        closing = braces.get(opening)
        if closing is None:
            continue
        name = match.group(1)
        doc_surface, doc_module = stdlib_doc_surface_for_name("stdlib", module, name)
        provenance = dict(category="stdlib-module", namespace=module, source=rel(root, path),
                          doc_surface=doc_surface, doc_module=doc_module)
        declaration = " ".join(text[match.start(1):match.end() - 1].split())
        out.append(item(name=name, kind="enum", signature=f"enum {declaration}",
                        line=tokens[name_index].line, **provenance))

        cursor = opening + 1
        while cursor < closing:
            variant = tokens[cursor]
            following = tokens[cursor + 1].spelling
            # Method declarations follow the variant list.
            if (variant.kind != "identifier" or following in {"(", "<"}
                    or variant.spelling in {"static", "ref", "move"}):
                break
            cursor += 1
            qualified = f"{name}.{variant.spelling}"
            signature = qualified
            if following == "{":
                end = braces[cursor]
                fields = split_payload_fields(tokens, cursor + 1, end)
                payload = ", ".join(
                    " ".join(text[field[0].start:field[-1].end].split()) for field in fields
                )
                signature = f"{qualified} {{ {payload} }}"
                cursor = end + 1
            out.append(item(name=qualified, kind="enum-variant", signature=signature,
                            line=variant.line, summary="Enum variant", **provenance))
            if tokens[cursor].spelling != ",":
                break
            cursor += 1
    return out


def collect_pure_stdlib(root: Path) -> list[dict[str, Any]]:
    out: list[dict[str, Any]] = []
    stdlib = root / "stdlib"
    for path in sorted(stdlib.glob("*/*.xr")):
        module = path.parent.name
        if module == "types" or module.startswith("_") or path.stem != module:
            continue
        text = path.read_text(encoding="utf-8")
        exports = parse_exported_names(text)
        if not exports:
            continue
        exported = set(exports)
        for match in TOP_CONST_RE.finditer(text):
            name = match.group(1)
            if name not in exported:
                continue
            surface, doc_module = stdlib_doc_surface_for_name("stdlib", module, name)
            out.append(
                item(
                    category="stdlib-module",
                    namespace=module,
                    name=name,
                    kind="const",
                    signature=f": {infer_const_type(match.group(3), match.group(2))}",
                    source=rel(root, path),
                    line=line_for_offset(text, match.start()),
                    doc_surface=surface,
                    doc_module=doc_module,
                )
            )
        for match, name, params, ret in parse_top_functions(text):
            if name not in exported:
                continue
            surface, doc_module = stdlib_doc_surface_for_name("stdlib", module, name)
            out.append(
                item(
                    category="stdlib-module",
                    namespace=module,
                    name=name,
                    kind="function",
                    signature=normalize_signature(params, ret, source_throws_clause(text, text.find("(", match.start(), match.end()))),
                    summary="Call inside unsafe { }." if match.group("unsafe") else "",
                    source=rel(root, path),
                    line=line_for_offset(text, match.start()),
                    doc_surface=surface,
                    doc_module=doc_module,
                )
            )
        out.extend(parse_xray_exported_enums(root, path, text, module))
        out.extend(
            parse_xray_classes(
                root,
                path,
                "stdlib-module",
                exported=exported,
                doc_surface="stdlib",
                doc_module=module,
            )
        )
        out.extend(
            parse_xray_type_aliases(
                root,
                path,
                "stdlib-module",
                exported,
                "stdlib",
                module,
            )
        )
    return out


def collect_native_declaration(root: Path, path: Path, text: str,
                         doc_surface: str, doc_module: str) -> list[dict[str, Any]]:
    prelude = (root / "stdlib/prelude/builtin_symbols.def").read_text(encoding="utf-8")
    header, members = gen_native_declarations.parse_source(text, prelude)
    identity, name, binders, line, column = header
    owner = {1: ("Array", "array.xr"), 2: ("string", "string.xr"),
             10: ("Map", "map.xr"), 11: ("Set", "set.xr"),
             12: ("i64", "i64.xr"), 13: ("f64", "f64.xr"),
             14: ("bool", "bool.xr"), 15: ("rune", "rune.xr")}.get(identity)
    if not owner or name != owner[0] or path != root / "stdlib/types" / owner[1]:
        raise ValueError("native declaration identity does not belong to this source path")
    header_text = text.splitlines()[line - 1]
    signature = header_text[header_text.index(name):].rsplit("{", 1)[0].strip()
    declaration = item(category="native-type", namespace=name, name=name, kind="type",
                       signature=signature, source=rel(root, path), line=line,
                       doc_surface=doc_surface, doc_module=doc_module)
    declaration.update(native_type_id=identity, declaration_kind=header_text.split()[0], column=column,
                       generic_parameter_count=len(binders), generic_parameter_names=list(binders))
    out = [declaration]
    for member_id, member in enumerate(members, 1):
        if member.method:
            parsed = parse_signature_tail(member.signature, 0)
            if parsed is None:
                raise ValueError("native method has an incomplete signature")
            params, result = parsed
            signature = normalize_signature(params, result, source_throws_clause(member.signature, 0))
            kind = "static-method" if member.static else "method"
        else:
            signature = member.signature
            kind = "field"
        entry = item(category="native-type", namespace=name, name=member.name, kind=kind,
                     signature=signature, source=rel(root, path), line=member.line,
                     doc_surface=doc_surface, doc_module=doc_module,
                     allocation=member.allocation)
        entry.update(native_type_id=identity, native_member_id=member_id,
                     column=member.column, receiver=member.receiver.lower(),
                     operation=member.operation, xir_admitted=member.operation != "NONE",
                     failures=member.failures.split(",") if member.failures not in ("", "none") else [],
                     ownership=member.ownership)
        out.append(entry)
    return out


def collect_native_types(root: Path) -> list[dict[str, Any]]:
    out: list[dict[str, Any]] = []
    cards = {path.stem for path in (root / "spec/source/cards/stdlib").glob("*.json")}
    for path in sorted((root / "stdlib/types").glob("*.xr")):
        text = path.read_text(encoding="utf-8")
        if gen_native_declarations.TYPE_MARKER.search(text):
            doc_module = path.stem if path.stem in cards else ""
            out.extend(collect_native_declaration(root, path, text,
                                            "stdlib" if doc_module else "", doc_module))
            continue
        for match in CLASS_RE.finditer(text):
            class_name = match.group(1)
            doc_module = class_name.lower() if class_name.lower() in cards else ""
            doc_surface = "stdlib" if doc_module else ""
            open_index = text.find("{", match.end() - 1)
            close_index = matching_brace_index(text, open_index)
            if close_index < 0:
                continue
            out.append(
                item(
                    category="native-type",
                    namespace=class_name,
                    name=class_name,
                    kind="type",
                    signature=class_name,
                    source=rel(root, path),
                    line=line_for_offset(text, match.start()),
                    doc_surface=doc_surface,
                    doc_module=doc_module,
                )
            )
            out.extend(
                parse_class_body(
                    root,
                    path,
                    text,
                    class_name,
                    text[open_index + 1 : close_index],
                    open_index + 1,
                    "native-type",
                    doc_surface,
                    doc_module,
                )
            )
    return out


def assertion_signatures(root: Path) -> dict[str, str]:
    """Expose source arguments, excluding the compiler-supplied coordinates."""
    source = (root / "src/xir/xcore_declarations.xr").read_text(encoding="utf-8")
    signatures = {}
    private = ", __line: i64 = 0, __column: i64 = 0"
    for name, signature in re.findall(r"^export fn (\w+)([^\n{}]+)\{\}$", source, re.MULTILINE):
        if name in signatures:
            raise ValueError(f"Duplicate assertion declaration {name}")
        signature = signature.strip()
        if name != "assert":
            suffix = ") throws(TestFailure)"
            if not signature.endswith(private + suffix):
                raise ValueError(f"Invalid assertion coordinates or error type for {name}")
            signature = signature.removesuffix(private + suffix) + suffix
        signatures[name] = signature
    return signatures


def collect_globals(root: Path) -> list[dict[str, Any]]:
    out: list[dict[str, Any]] = []
    core_path = root / "src/shared/xr_core_intrinsic.def"
    core_text = core_path.read_text(encoding="utf-8")
    assertions = assertion_signatures(root)
    for match in re.finditer(
        r"XR_CORE_INTRINSIC\(\s*[A-Z0-9_]+\s*,\s*[0-9]+\s*,\s*\"([^\"]+)\"\s*,\s*([A-Z0-9_]+)",
        core_text,
    ):
        name, category = match.groups()
        if category == "ASSERTION":
            if name not in assertions:
                raise ValueError(f"Missing assertion declaration {name}")
            signature = assertions.pop(name)
        else:
            signature = GLOBAL_SIGNATURES.get(name, "")
        out.append(
            item(
                category="global-builtin",
                namespace="global",
                name=name,
                kind="function",
                signature=signature,
                summary=GLOBAL_SUMMARIES.get(name, ""),
                source=rel(root, core_path),
                line=line_for_offset(core_text, match.start()),
            )
        )
    if assertions:
        raise ValueError(f"Missing assertion intrinsics {sorted(assertions)}")
    return out


def collect_prelude(root: Path) -> list[dict[str, Any]]:
    """Prelude types and enums from registry and source declarations."""
    out: list[dict[str, Any]] = []
    registry = builtin_symbols.load_prelude(root)
    for symbol in registry.by_category("prelude_type"):
        out.append(
            item(
                category="prelude",
                namespace="prelude",
                name=symbol.name,
                kind="type",
                signature=symbol.prelude_kind or "",
                summary=f"Visible without import; native type {symbol.native_type}",
                source=symbol.source,
                line=symbol.line,
            )
        )
    for symbol in registry.by_category("enum"):
        out.append(
            item(
                category="prelude",
                namespace="prelude",
                name=symbol.name,
                kind="enum",
                signature=" | ".join(name for name, _payload in symbol.variants),
                summary="Built-in prelude enum.",
                source=symbol.source,
                line=symbol.line,
            )
        )
    return out


def collect_constraint_predicates(root: Path) -> list[dict[str, Any]]:
    registry = builtin_symbols.load(root)
    out: list[dict[str, Any]] = []
    for symbol in registry.by_category("predicate"):
        entry = item(
            category="constraint-predicate",
            namespace="",
            name=symbol.name,
            kind="predicate",
            signature=symbol.spelling,
            source=rel(root, registry.path),
            line=symbol.line,
        )
        entry["arity"] = symbol.arity
        entry["predicate_identity"] = symbol.predicate_identity
        out.append(entry)
    return out


def collect_interfaces(root: Path) -> list[dict[str, Any]]:
    """Publish declared interfaces without reviving retired analyzer methods."""
    registry = builtin_symbols.load(root)
    return [item(category="interface", namespace=symbol.name, name=symbol.name,
                 kind="interface", signature=symbol.spelling,
                 source=rel(root, registry.path), line=symbol.line)
            for symbol in registry.by_category("interface")]


def collect_keywords(root: Path) -> list[dict[str, Any]]:
    from spec_sources import reserved_keywords
    out: list[dict[str, Any]] = []
    for keyword in reserved_keywords(root):
        out.append(
            item(
                category="language-keyword",
                namespace="keyword",
                name=keyword["name"],
                kind="keyword",
                signature=keyword["token"],
                source=keyword["source"],
                line=keyword["line"],
            )
        )
    return out


def dedupe(items: list[dict[str, Any]]) -> list[dict[str, Any]]:
    seen: dict[tuple[str, str, str, str, str], dict[str, Any]] = {}
    for entry in items:
        key = (
            entry.get("category", ""),
            entry.get("namespace", ""),
            entry.get("name", ""),
            entry.get("kind", ""),
            entry.get("signature", ""),
        )
        if key not in seen:
            seen[key] = entry
    return sorted(seen.values(), key=ITEM_SORT_KEY)


def api_identity(entry: dict[str, Any]) -> tuple[str, str, str, str]:
    return tuple(str(entry.get(field, "")) for field in API_ID_FIELDS)


def api_identity_label(entry: dict[str, Any]) -> str:
    namespace = str(entry.get("namespace", ""))
    name = str(entry.get("name", ""))
    kind = str(entry.get("kind", ""))
    category = str(entry.get("category", ""))
    qualified = str(entry.get("qualified") or (f"{namespace}.{name}" if namespace else name))
    return f"{category}:{kind}:{qualified}"


def api_diff_change(
    *,
    change: str,
    severity: str,
    entry: dict[str, Any],
    old_signature: str = "",
    new_signature: str = "",
    reason: str,
) -> dict[str, Any]:
    return {
        "change": change,
        "severity": severity,
        "category": entry.get("category", ""),
        "namespace": entry.get("namespace", ""),
        "name": entry.get("name", ""),
        "qualified": entry.get("qualified") or (
            f"{entry.get('namespace', '')}.{entry.get('name', '')}"
            if entry.get("namespace")
            else entry.get("name", "")
        ),
        "kind": entry.get("kind", ""),
        "old_signature": old_signature,
        "new_signature": new_signature,
        "reason": reason,
    }


def group_api_items(inventory: dict[str, Any]) -> dict[tuple[str, str, str, str], list[dict[str, Any]]]:
    grouped: dict[tuple[str, str, str, str], list[dict[str, Any]]] = {}
    for entry in inventory.get("items", []):
        grouped.setdefault(api_identity(entry), []).append(entry)
    for entries in grouped.values():
        entries.sort(key=lambda entry: str(entry.get("signature", "")))
    return grouped


def compare_api_inventories(
    old_inventory: dict[str, Any], new_inventory: dict[str, Any]
) -> dict[str, Any]:
    old_items = group_api_items(old_inventory)
    new_items = group_api_items(new_inventory)
    changes: list[dict[str, Any]] = []

    for key in sorted(set(old_items) | set(new_items)):
        old_group = old_items.get(key, [])
        new_group = new_items.get(key, [])
        if not old_group:
            for entry in new_group:
                changes.append(
                    api_diff_change(
                        change="added",
                        severity="additive",
                        entry=entry,
                        new_signature=str(entry.get("signature", "")),
                        reason="API symbol added",
                    )
                )
            continue
        if not new_group:
            for entry in old_group:
                changes.append(
                    api_diff_change(
                        change="removed",
                        severity="breaking",
                        entry=entry,
                        old_signature=str(entry.get("signature", "")),
                        reason="API symbol removed",
                    )
                )
            continue

        if len(old_group) == 1 and len(new_group) == 1:
            old_entry = old_group[0]
            new_entry = new_group[0]
            old_signature = str(old_entry.get("signature", ""))
            new_signature = str(new_entry.get("signature", ""))
            if old_signature != new_signature:
                changes.append(
                    api_diff_change(
                        change="signature_changed",
                        severity="breaking",
                        entry=new_entry,
                        old_signature=old_signature,
                        new_signature=new_signature,
                        reason="API signature changed",
                    )
                )
            continue

        old_by_signature = {str(entry.get("signature", "")): entry for entry in old_group}
        new_by_signature = {str(entry.get("signature", "")): entry for entry in new_group}
        for signature in sorted(set(old_by_signature) - set(new_by_signature)):
            entry = old_by_signature[signature]
            changes.append(
                api_diff_change(
                    change="overload_removed",
                    severity="breaking",
                    entry=entry,
                    old_signature=signature,
                    reason=f"API overload removed from {api_identity_label(entry)}",
                )
            )
        for signature in sorted(set(new_by_signature) - set(old_by_signature)):
            entry = new_by_signature[signature]
            changes.append(
                api_diff_change(
                    change="overload_added",
                    severity="additive",
                    entry=entry,
                    new_signature=signature,
                    reason=f"API overload added to {api_identity_label(entry)}",
                )
            )

    breaking = sum(1 for change in changes if change["severity"] == "breaking")
    additive = sum(1 for change in changes if change["severity"] == "additive")
    return {
        "schema": 1,
        "counts": {
            "changes": len(changes),
            "breaking": breaking,
            "additive": additive,
        },
        "changes": sorted(
            changes,
            key=lambda change: (
                change.get("severity", ""),
                change.get("category", ""),
                change.get("namespace", ""),
                change.get("name", ""),
                change.get("kind", ""),
                change.get("old_signature", ""),
                change.get("new_signature", ""),
            ),
        ),
    }


def build_inventory(root: Path) -> dict[str, Any]:
    items: list[dict[str, Any]] = []
    metadata_items = collect_stdlib_metadata(root)
    items.extend(metadata_items)
    items.extend(collect_source_intrinsics(root))
    items.extend(collect_pure_stdlib(root))
    items.extend(collect_native_types(root))
    items.extend(collect_globals(root))
    items.extend(collect_prelude(root))
    items.extend(collect_constraint_predicates(root))
    items.extend(collect_interfaces(root))
    items.extend(collect_keywords(root))
    items = dedupe(items)
    return {
        "schema": 1,
        "scope": "source-declarations",
        "execution_authority": False,
        "root": str(root),
        "counts": {
            "items": len(items),
            "stdlib_symbols": sum(1 for i in items if i.get("doc_surface") == "stdlib"),
            "categories": len({i["category"] for i in items}),
            "namespaces": len({i["namespace"] for i in items}),
        },
        "items": items,
    }


def stdlib_symbol_index(inventory: dict[str, Any]) -> dict[str, set[str]]:
    index: dict[str, set[str]] = {}
    for entry in inventory.get("items", []):
        if entry.get("doc_surface") != "stdlib":
            continue
        module = entry.get("doc_module") or entry.get("namespace")
        name = entry.get("name", "")
        kind = entry.get("kind", "")
        if not module or not name or kind in {"module"}:
            continue
        namespace = entry.get("namespace", "")
        qualified = entry.get("qualified", name)
        symbol_name = qualified if namespace and namespace != module else name
        index.setdefault(module, set()).add(symbol_name)
    return index


def check_docs(root: Path, inventory: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    cards_dir = root / "spec/source/cards/stdlib"
    docs_dir = root / "docs/knowledge/stdlib"
    required_modules = sorted(stdlib_symbol_index(inventory))
    for module in required_modules:
        if not (cards_dir / f"{module}.json").exists():
            errors.append(f"missing stdlib knowledge card for source API module `{module}`")
        if docs_dir.exists() and not (docs_dir / f"{module}.md").exists():
            errors.append(f"missing generated stdlib knowledge markdown for `{module}`")
    errors.extend(check_stdlib_metadata_source(root, inventory))
    errors.extend(check_stdlib_builtin_dump_residue(inventory))
    errors.extend(check_language_spec_stdlib_residue(root))
    errors.extend(check_boundary_module_inventory(root, inventory))
    return errors


def check_boundary_module_inventory(root: Path, inventory: dict[str, Any]) -> list[str]:
    """Keep API inventory and task-196 module ownership on one module set."""
    scripts_dir = str((root / "scripts").resolve())
    if scripts_dir not in sys.path:
        sys.path.insert(0, scripts_dir)
    from stdlib_manifest import load_manifest

    manifest = load_manifest(root)
    inventoried = {
        entry.get("doc_module") or entry.get("namespace")
        for entry in inventory.get("items", [])
        if entry.get("category") == "stdlib-module"
    }
    return [
        f"stdlib boundary module `{module['name']}` has no source-derived API inventory entries"
        for module in manifest.modules
        if module.get("public", True) and module["name"] not in inventoried
    ]


def check_stdlib_metadata_source(root: Path, inventory: dict[str, Any]) -> list[str]:
    """Require each generated metadata row to retain its semantic source."""
    actual_by_key = {
        (
            entry.get("category", ""),
            entry.get("namespace", ""),
            entry.get("name", ""),
            entry.get("kind", ""),
            entry.get("signature", ""),
        ): entry
        for entry in inventory.get("items", [])
    }
    errors: list[str] = []
    for expected in collect_stdlib_metadata(root):
        key = (
            expected.get("category", ""),
            expected.get("namespace", ""),
            expected.get("name", ""),
            expected.get("kind", ""),
            expected.get("signature", ""),
        )
        actual = actual_by_key.get(key)
        label = f"{expected.get('namespace')}.{expected.get('name')}"
        if actual is None:
            errors.append(f"source-backed stdlib API symbol missing from inventory: {label}")
            continue
        source = actual.get("source", "")
        expected_source = expected.get("source", "")
        if source != expected_source:
            errors.append(
                "stdlib API symbol must use declared semantic source "
                f"{expected_source or '<missing>'}, not {source or '<missing>'}: {label}"
            )
    return errors


def check_stdlib_builtin_dump_residue(inventory: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    for entry in inventory.get("items", []):
        if entry.get("doc_surface") != "stdlib" or entry.get("source") != "xray builtin-dump":
            continue
        module = entry.get("doc_module") or entry.get("namespace")
        name = entry.get("name", "")
        errors.append(
            f"stdlib API symbol must have a source declaration, not builtin-dump: {module}.{name}"
        )
    return errors


def check_language_spec_stdlib_residue(root: Path) -> list[str]:
    stale_patterns = (
        (
            "MCP knowledge fetches API signatures via `xray builtin-dump`",
            "MCP stdlib docs must describe source-derived inventory, not builtin-dump only",
        ),
        (
            "MCP knowledge 通过 `xray builtin-dump` 获取 API 签名",
            "MCP stdlib docs must describe source-derived inventory, not builtin-dump only",
        ),
        (
            "**Authoritative native module list**",
            "stdlib module docs must not call pure-Xray migrated modules native-only",
        ),
        (
            "**真实 native 模块清单**",
            "stdlib module docs must not call pure-Xray migrated modules native-only",
        ),
        (
            "`http` | HTTP / HTTPS client + server + HTTP/2 | `get` `post` `request` `Server`",
            "LANGUAGE_SPEC still lists removed HTTP convenience/server facade APIs",
        ),
        (
            "`http` | HTTP / HTTPS 客户端 + 服务端 + HTTP/2 | `get` `post` `request` `Server`",
            "LANGUAGE_SPEC still lists removed HTTP convenience/server facade APIs",
        ),
    )
    checked_paths = (
        root / "spec/source/sections/016-15-standard-library.md",
        root / "LANGUAGE_SPEC.md",
        root / "LANGUAGE_SPEC_CN.md",
    )
    errors: list[str] = []
    for path in checked_paths:
        if not path.exists():
            continue
        text = path.read_text(encoding="utf-8")
        for pattern, message in stale_patterns:
            if pattern in text:
                errors.append(f"{rel(root, path)}: {message}: {pattern!r}")
    return errors


def render_html(inventory: dict[str, Any]) -> str:
    data = json.dumps(inventory["items"], ensure_ascii=False)
    count = inventory["counts"]["items"]
    stdlib_count = inventory["counts"]["stdlib_symbols"]
    return f"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Xray API Inventory</title>
<style>
:root {{
  color-scheme: light;
  --bg: #f7f8fb;
  --panel: #ffffff;
  --text: #172033;
  --muted: #667085;
  --line: #d8dee9;
  --accent: #147d64;
  --accent-soft: #e5f4ef;
  --warn: #9a5b00;
}}
* {{ box-sizing: border-box; }}
body {{
  margin: 0;
  background: var(--bg);
  color: var(--text);
  font-family: ui-sans-serif, system-ui, -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
  font-size: 14px;
}}
header {{
  padding: 22px 28px 14px;
  border-bottom: 1px solid var(--line);
  background: var(--panel);
}}
h1 {{
  margin: 0 0 8px;
  font-size: 22px;
  font-weight: 700;
  letter-spacing: 0;
}}
.meta {{
  display: flex;
  flex-wrap: wrap;
  gap: 8px;
  color: var(--muted);
}}
.pill {{
  border: 1px solid var(--line);
  border-radius: 6px;
  padding: 4px 8px;
  background: #fff;
}}
main {{ padding: 16px 28px 28px; }}
.toolbar {{
  display: grid;
  grid-template-columns: minmax(240px, 1fr) 180px 180px 150px;
  gap: 10px;
  margin-bottom: 14px;
}}
input, select {{
  width: 100%;
  border: 1px solid var(--line);
  border-radius: 6px;
  padding: 9px 10px;
  background: #fff;
  color: var(--text);
  font: inherit;
}}
.table-wrap {{
  overflow: auto;
  border: 1px solid var(--line);
  border-radius: 8px;
  background: var(--panel);
  max-height: calc(100vh - 170px);
}}
table {{
  width: 100%;
  border-collapse: separate;
  border-spacing: 0;
  min-width: 1180px;
}}
th, td {{
  padding: 8px 10px;
  border-bottom: 1px solid #edf0f4;
  vertical-align: top;
  text-align: left;
}}
th {{
  position: sticky;
  top: 0;
  z-index: 1;
  background: #f0f3f7;
  color: #344054;
  font-weight: 650;
}}
tbody tr:hover {{ background: #f8fbfa; }}
code {{
  font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, "Liberation Mono", monospace;
  font-size: 12px;
}}
.kind {{
  display: inline-block;
  border-radius: 5px;
  padding: 2px 6px;
  background: var(--accent-soft);
  color: var(--accent);
  white-space: nowrap;
}}
.undoc {{ color: var(--warn); }}
.source {{ color: var(--muted); font-size: 12px; }}
.empty {{
  padding: 28px;
  color: var(--muted);
  text-align: center;
}}
@media (max-width: 900px) {{
  header, main {{ padding-left: 16px; padding-right: 16px; }}
  .toolbar {{ grid-template-columns: 1fr; }}
  .table-wrap {{ max-height: none; }}
}}
</style>
</head>
<body>
<header>
  <h1>Xray API Inventory</h1>
  <div class="meta">
    <span class="pill">{count} source-derived items</span>
    <span class="pill">{stdlib_count} stdlib/documented-surface symbols</span>
    <span class="pill">Generated by scripts/gen_api_inventory.py</span>
  </div>
</header>
<main>
  <div class="toolbar">
    <input id="search" type="search" placeholder="Search name, signature, summary, source">
    <select id="category"><option value="">All categories</option></select>
    <select id="namespace"><option value="">All namespaces</option></select>
    <select id="docs"><option value="">All doc states</option><option value="stdlib">Stdlib documented surface</option><option value="none">No stdlib doc surface</option></select>
  </div>
  <div class="table-wrap">
    <table>
      <thead>
        <tr>
          <th>Category</th>
          <th>Namespace</th>
          <th>Name</th>
          <th>Kind</th>
          <th>Signature</th>
          <th>Summary</th>
          <th>Docs</th>
          <th>Source</th>
        </tr>
      </thead>
      <tbody id="rows"></tbody>
    </table>
    <div id="empty" class="empty" hidden>No matching API items.</div>
  </div>
</main>
<script>
const ITEMS = {data};
const rows = document.getElementById('rows');
const empty = document.getElementById('empty');
const search = document.getElementById('search');
const category = document.getElementById('category');
const namespace = document.getElementById('namespace');
const docs = document.getElementById('docs');

function esc(value) {{
  return String(value ?? '').replace(/[&<>"']/g, ch => ({{
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
  }}[ch]));
}}

function fillSelect(select, values) {{
  for (const value of values) {{
    const option = document.createElement('option');
    option.value = value;
    option.textContent = value;
    select.appendChild(option);
  }}
}}

fillSelect(category, [...new Set(ITEMS.map(i => i.category))].sort());
fillSelect(namespace, [...new Set(ITEMS.map(i => i.namespace).filter(Boolean))].sort());

function matches(item) {{
  const q = search.value.trim().toLowerCase();
  if (category.value && item.category !== category.value) return false;
  if (namespace.value && item.namespace !== namespace.value) return false;
  if (docs.value === 'stdlib' && item.doc_surface !== 'stdlib') return false;
  if (docs.value === 'none' && item.doc_surface === 'stdlib') return false;
  if (!q) return true;
  const haystack = [
    item.category, item.namespace, item.name, item.qualified, item.kind,
    item.signature, item.summary, item.source, item.doc_module
  ].join(' ').toLowerCase();
  return haystack.includes(q);
}}

function render() {{
  const shown = ITEMS.filter(matches);
  rows.innerHTML = shown.map(item => `
    <tr>
      <td>${{esc(item.category)}}</td>
      <td><code>${{esc(item.namespace)}}</code></td>
      <td><code>${{esc(item.qualified)}}</code></td>
      <td><span class="kind">${{esc(item.kind)}}</span></td>
      <td><code>${{esc(item.signature)}}</code></td>
      <td>${{esc(item.summary)}}</td>
      <td>${{item.doc_surface === 'stdlib' ? esc(item.doc_module) : '<span class="undoc">not stdlib docs</span>'}}</td>
      <td class="source">${{esc(item.source)}}:${{esc(item.line)}}</td>
    </tr>
  `).join('');
  empty.hidden = shown.length !== 0;
}}

[search, category, namespace, docs].forEach(el => el.addEventListener('input', render));
render();
</script>
</body>
</html>
"""


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path("."))
    parser.add_argument("--json", type=Path, default=None, help="write inventory JSON")
    parser.add_argument("--html", type=Path, default=None, help="write interactive HTML inventory")
    parser.add_argument("--compare-json", type=Path, default=None, help="baseline inventory JSON to diff")
    parser.add_argument("--diff-json", type=Path, default=None, help="write API diff JSON report")
    parser.add_argument("--fail-on-breaking", action="store_true", help="return nonzero on breaking API diff")
    parser.add_argument("--check-docs", action="store_true", help="fail if source API modules lack docs")
    args = parser.parse_args(argv)

    root = args.root.resolve()
    inventory = build_inventory(root)

    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(inventory, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    if args.html:
        args.html.parent.mkdir(parents=True, exist_ok=True)
        args.html.write_text(render_html(inventory), encoding="utf-8")

    diff_report: dict[str, Any] | None = None
    if args.compare_json:
        old_inventory = json.loads(args.compare_json.read_text(encoding="utf-8"))
        diff_report = compare_api_inventories(old_inventory, inventory)
        if args.diff_json:
            args.diff_json.parent.mkdir(parents=True, exist_ok=True)
            args.diff_json.write_text(
                json.dumps(diff_report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
            )

    errors: list[str] = []
    if args.check_docs:
        errors.extend(check_docs(root, inventory))
    if errors:
        for error in errors:
            print(error, file=sys.stderr)
        return 1
    if diff_report is not None and args.fail_on_breaking and diff_report["counts"]["breaking"]:
        for change in diff_report["changes"]:
            if change["severity"] != "breaking":
                continue
            print(
                f"{change['change']}: {change['qualified']} "
                f"{change['old_signature']!r} -> {change['new_signature']!r}",
                file=sys.stderr,
            )
        return 1
    if diff_report is not None and not args.diff_json and not args.json and not args.html:
        print(json.dumps(diff_report, indent=2, ensure_ascii=False))
    elif diff_report is None and not args.json and not args.html:
        print(json.dumps(inventory, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
