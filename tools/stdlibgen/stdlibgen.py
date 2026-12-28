#!/usr/bin/env python3
"""
Parse the declarative stdlib .def files.

The .def files name the runtime storage behind the private classes of the
library. Native functions are not declared here: each one is an `@native`
declaration in the module that calls it. The parser intentionally stays small:
flat blocks with key: value properties and no embedded code.

Visibility
----------
Every declaration kind carries a visibility, and `is_internal` is the single
question the surface gates ask of an entry. An internal entry keeps its whole
C-side binding -- `vm:`, `aot:`, `core_slot`, `native_body` and the
rest still name the same C -- but stops counting as part of the module's
public surface, so an `.xr` semantic source can publish over it.

Three spellings decide it, and they differ per kind on purpose:

* `const`, `handle`, `struct` and `enum` default to internal when the
  name starts with `__`, because a leaf reached only from the module's own
  `.xr` body wants a name a caller cannot spell anyway. An explicit
  `visibility:` key overrides that default, which is how a shape that must
  keep a spellable name can still leave the public surface.
* `class` and `native_class` have no prefix rule and take an explicit
  `visibility: "internal"` key only. A class name is a user-visible type name
  that reaches diagnostics, LSP completion and error messages, so `__Buffer`
  would be a worse name rather than a private one.
* `type_method`, `class_method` and `class_field` inherit. A member that
  declares no visibility of its own takes the visibility of the `class` or
  `native_class` with the same name in the same module. That way marking a
  class internal is one line rather than one line per member, and a member
  cannot be left publicly reachable on a class nothing can name. A member may
  still say `visibility: "public"` explicitly to opt out. A member whose owner
  is not a declared class -- `Coro.CoroLocal` has `type_method` rows and no
  class row -- stays public.

Because the declaring class may appear after its members in the file, member
inheritance is resolved once, after the whole `.def` set is parsed.
"""

from __future__ import annotations

import ast
import dataclasses
import re
from pathlib import Path


def resolve_visibility(props: dict[str, object], default: str, context: str) -> str:
    """Read an entry's own visibility, falling back to the kind's default."""
    visibility = str(props.get("visibility", default))
    if visibility not in {"public", "internal"}:
        raise SystemExit(f"{context}: unsupported visibility: {visibility}")
    return visibility


def resolve_member_visibility(props: dict[str, object], context: str) -> str:
    """Read a class member's visibility, where empty means inherit.

    The declaring class may appear after the member in the .def file, so the
    empty answer is resolved once the whole file is parsed.
    """
    visibility = str(props.get("visibility", ""))
    if visibility not in {"", "public", "internal"}:
        raise SystemExit(f"{context}: unsupported visibility: {visibility}")
    return visibility


@dataclasses.dataclass(frozen=True)
class StdlibConstEntry:
    module: str
    name: str
    signature: str
    doc: str
    vm: str
    vm_value: str
    aot: str
    aot_const_kind: str
    value: int
    f64_value: str
    link_object: str
    define: str
    layer: str
    caps: tuple[str, ...]
    visibility: str

    @property
    def symbol(self) -> str:
        return f"{self.module}.{self.name}"

    @property
    def is_internal(self) -> bool:
        return self.visibility == "internal"


@dataclasses.dataclass(frozen=True)
class StdlibHandleFieldEntry:
    name: str
    type: str
    is_const: bool


@dataclasses.dataclass(frozen=True)
class StdlibHandleEntry:
    module: str
    name: str
    doc: str
    fields: tuple[StdlibHandleFieldEntry, ...]
    visibility: str

    @property
    def symbol(self) -> str:
        return f"{self.module}.{self.name}"

    @property
    def is_internal(self) -> bool:
        return self.visibility == "internal"


@dataclasses.dataclass(frozen=True)
class StdlibNominalStructEntry:
    module: str
    name: str
    doc: str
    fields: tuple[StdlibHandleFieldEntry, ...]
    visibility: str
    semantic_source: str = ""
    semantic_authority: str = "stdlib_def"
    source_line: int = 0

    @property
    def symbol(self) -> str:
        return f"{self.module}.{self.name}"

    @property
    def is_internal(self) -> bool:
        return self.visibility == "internal"


@dataclasses.dataclass(frozen=True)
class StdlibEnumVariantEntry:
    name: str
    payload_types: tuple[str, ...]


@dataclasses.dataclass(frozen=True)
class StdlibEnumEntry:
    module: str
    name: str
    doc: str
    variants: tuple[StdlibEnumVariantEntry, ...]
    visibility: str
    semantic_source: str = ""
    semantic_authority: str = "stdlib_def"
    source_line: int = 0

    @property
    def symbol(self) -> str:
        return f"{self.module}.{self.name}"

    @property
    def is_internal(self) -> bool:
        return self.visibility == "internal"


def stable_enum_layout_id(module: str, enum: StdlibEnumEntry) -> int:
    """Mirror xr_enum_layout_nominal_id for source/native enum parity."""

    mask = (1 << 64) - 1

    def byte(hash_value: int, value: int) -> int:
        return ((hash_value ^ value) * 1099511628211) & mask

    def u32(hash_value: int, value: int) -> int:
        for shift in (24, 16, 8, 0):
            hash_value = byte(hash_value, (value >> shift) & 0xFF)
        return hash_value

    def string(hash_value: int, value: str) -> int:
        encoded = value.encode("utf-8")
        hash_value = u32(hash_value, len(encoded))
        for item in encoded:
            hash_value = byte(hash_value, item)
        return hash_value

    hash_value = 1469598103934665603
    hash_value = string(hash_value, "xray.enum.nominal.v1")
    hash_value = string(hash_value, module)
    hash_value = string(hash_value, enum.name)
    hash_value = u32(hash_value, len(enum.variants))
    for variant in enum.variants:
        hash_value = string(hash_value, variant.name)
        hash_value = u32(hash_value, len(variant.payload_types))

    hash_value ^= hash_value >> 30
    hash_value = (hash_value * 0xBF58476D1CE4E5B9) & mask
    hash_value ^= hash_value >> 27
    hash_value = (hash_value * 0x94D049BB133111EB) & mask
    hash_value ^= hash_value >> 31
    return (hash_value & 0xFFFFFFFF) | 0x80000000


@dataclasses.dataclass(frozen=True)
class StdlibTypeMethodEntry:
    module: str
    type_name: str
    name: str
    signature: str
    doc: str
    allocation: str
    receiver_mode: str
    visibility: str
    semantic_source: str = ""
    semantic_authority: str = "stdlib_def"
    source_line: int = 0

    @property
    def symbol(self) -> str:
        return f"{self.type_name}.{self.name}"

    @property
    def is_internal(self) -> bool:
        return self.visibility == "internal"


@dataclasses.dataclass(frozen=True)
class StdlibNativeClassEntry:
    module: str
    name: str
    super_slot: str
    core_slot: str
    native_body_expr: str
    flags: str
    builtin_kind: str
    visibility: str
    source_wrapper: str
    source_storage_field: str
    host_storage: bool = False

    @property
    def symbol(self) -> str:
        return f"{self.module}.{self.name}"

    @property
    def is_internal(self) -> bool:
        return self.visibility == "internal"


@dataclasses.dataclass(frozen=True)
class StdlibClassEntry:
    module: str
    name: str
    super_slot: str
    core_slot: str
    flags: str
    builtin_kind: str
    visibility: str

    @property
    def symbol(self) -> str:
        return f"{self.module}.{self.name}"

    @property
    def is_internal(self) -> bool:
        return self.visibility == "internal"


@dataclasses.dataclass(frozen=True)
class StdlibClassMethodEntry:
    module: str
    class_name: str
    name: str
    vm: str
    argc: str
    flags: str
    visibility: str

    @property
    def symbol(self) -> str:
        return f"{self.class_name}.{self.name}"

    @property
    def is_internal(self) -> bool:
        return self.visibility == "internal"


@dataclasses.dataclass(frozen=True)
class StdlibClassFieldEntry:
    module: str
    class_name: str
    name: str
    flags: str
    visibility: str

    @property
    def symbol(self) -> str:
        return f"{self.class_name}.{self.name}"

    @property
    def is_internal(self) -> bool:
        return self.visibility == "internal"


def strip_comment(line: str) -> str:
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
        if ch == "#" and not in_string:
            break
        out.append(ch)
    return "".join(out).strip()


def parse_scalar(raw: str):
    raw = raw.strip()
    if not raw:
        return ""
    if raw in {"true", "false"}:
        return raw == "true"
    if raw[0] in {'"', "'"}:
        return ast.literal_eval(raw)
    if re.fullmatch(r"-?[0-9]+", raw):
        return int(raw)
    return raw


HANDLE_FIELD_RE = re.compile(
    r"^(const\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*:\s*(.+)$"
)


def split_top_level_csv(raw: str) -> list[str]:
    parts: list[str] = []
    start = 0
    depth = 0
    for i, ch in enumerate(raw):
        if ch in "<([":
            depth += 1
        elif ch in ">)]":
            depth = max(depth - 1, 0)
        elif ch == "," and depth == 0:
            part = raw[start:i].strip()
            if part:
                parts.append(part)
            start = i + 1
    tail = raw[start:].strip()
    if tail:
        parts.append(tail)
    return parts


def parse_handle_fields(raw: str, context: str) -> tuple[StdlibHandleFieldEntry, ...]:
    fields: list[StdlibHandleFieldEntry] = []
    for fragment in split_top_level_csv(raw):
        match = HANDLE_FIELD_RE.fullmatch(fragment)
        if not match:
            raise SystemExit(f"{context}: malformed handle field fragment: {fragment!r}")
        type_str = match.group(3).strip()
        if not type_str:
            raise SystemExit(f"{context}: handle field {match.group(2)!r} requires a type")
        fields.append(
            StdlibHandleFieldEntry(
                name=match.group(2),
                type=type_str,
                is_const=match.group(1) is not None,
            )
        )
    if not fields:
        raise SystemExit(f"{context}: handle requires at least one field")
    return tuple(fields)


def parse_schema_struct_fields(raw: str, context: str) -> tuple[StdlibHandleFieldEntry, ...]:
    """Read declaration-ordered nominal fields without structural alias syntax."""
    fields: list[StdlibHandleFieldEntry] = []
    names: set[str] = set()
    for line in raw.splitlines():
        declaration = line.split("//", 1)[0].strip()
        if not declaration:
            continue
        if declaration.endswith(","):
            raise SystemExit(f"{context}: nominal struct fields are separated by newlines")
        parsed = parse_handle_fields(declaration.rstrip(";"), context)
        if len(parsed) != 1 or ";" in parsed[0].type:
            raise SystemExit(f"{context}: each nominal struct field requires its own declaration")
        field = parsed[0]
        if field.name in names:
            raise SystemExit(f"{context}: duplicate struct field {field.name!r}")
        names.add(field.name)
        fields.append(field)
    if not fields:
        raise SystemExit(f"{context}: nominal struct requires at least one field")
    return tuple(fields)


ENUM_VARIANT_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)(?:\((.*)\))?$")


def parse_enum_variants(raw: str, context: str) -> tuple[StdlibEnumVariantEntry, ...]:
    variants: list[StdlibEnumVariantEntry] = []
    seen: set[str] = set()
    for fragment in split_top_level_csv(raw):
        match = ENUM_VARIANT_RE.fullmatch(fragment.strip())
        if not match:
            raise SystemExit(f"{context}: malformed enum variant: {fragment!r}")
        name = match.group(1)
        if name in seen:
            raise SystemExit(f"{context}: duplicate enum variant: {name}")
        seen.add(name)
        payload_raw = match.group(2)
        payload_types = tuple(split_top_level_csv(payload_raw)) if payload_raw is not None else ()
        if payload_raw is not None and not payload_types:
            raise SystemExit(f"{context}: enum variant {name!r} requires payload types")
        variants.append(StdlibEnumVariantEntry(name=name, payload_types=payload_types))
    if not variants:
        raise SystemExit(f"{context}: enum requires at least one variant")
    return tuple(variants)


@dataclasses.dataclass(frozen=True)
class CompilerModuleSchema:
    """Xray-syntax declarations consumed by a compiler-owned namespace."""

    module: str
    semantic_source: str
    nominal_structs: tuple[StdlibNominalStructEntry, ...]
    enums: tuple[StdlibEnumEntry, ...]
    intrinsic_methods: tuple[StdlibTypeMethodEntry, ...]


COMPILER_MODULE_RE = re.compile(
    r"^\s*//\s*@compiler-module\s+([A-Za-z_][A-Za-z0-9_]*)\s*$", re.MULTILINE
)
COMPILER_ENUM_RE = re.compile(
    r"^\s*enum\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{", re.MULTILINE
)
COMPILER_STRUCT_RE = re.compile(
    r"^\s*struct\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{", re.MULTILINE
)
COMPILER_CLASS_RE = re.compile(
    r"^\s*class\s+([A-Za-z_][A-Za-z0-9_]*)(?:<[^>{]+>)?\s*\{", re.MULTILINE
)
COMPILER_INTRINSIC_RE = re.compile(
    r"^\s*//\s*@compiler-intrinsic(?:\s+allocation=(no_heap|may_heap))?\s*$"
)
COMPILER_METHOD_RE = re.compile(
    r"^\s*(?:(ref|move)\s+)?([A-Za-z_][A-Za-z0-9_]*)"
    r"(?:<[^>{]+>)?\s*(\([^)]*\))\s*(?:->\s*(.+?))?\s*$"
)


def matching_source_brace(text: str, open_index: int, context: str) -> int:
    """Find a schema declaration's closing brace."""
    depth = 0
    for index in range(open_index, len(text)):
        char = text[index]
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return index
    raise SystemExit(f"{context}: declaration has no matching closing brace")


def source_line(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def source_top_level_lines(body: str) -> list[tuple[int, str]]:
    """Return source lines that begin at class-body depth zero.

    This small lexer is sufficient to distinguish fields from constructor and
    method bodies without teaching stdlibgen the whole Xray grammar. Braces
    and comment markers inside strings are ignored.
    """
    result: list[tuple[int, str]] = []
    depth = 0
    in_string = False
    escaped = False
    in_line_comment = False
    line_no = 1
    line_start_depth = 0
    line: list[str] = []
    index = 0
    while index < len(body):
        ch = body[index]
        next_ch = body[index + 1] if index + 1 < len(body) else ""
        if in_line_comment:
            if ch == "\n":
                if line_start_depth == 0:
                    stripped = "".join(line).strip()
                    if stripped:
                        result.append((line_no, stripped))
                line = []
                line_no += 1
                line_start_depth = depth
                in_line_comment = False
            index += 1
            continue
        if not in_string and ch == "/" and next_ch == "/":
            in_line_comment = True
            index += 2
            continue
        if escaped:
            escaped = False
        elif in_string and ch == "\\":
            escaped = True
        elif ch == '"':
            in_string = not in_string
        elif not in_string and ch == "{":
            depth += 1
        elif not in_string and ch == "}":
            depth -= 1
        if ch == "\n":
            if line_start_depth == 0:
                stripped = "".join(line).strip()
                if stripped:
                    result.append((line_no, stripped))
            line = []
            line_no += 1
            line_start_depth = depth
        else:
            line.append(ch)
        index += 1
    if line_start_depth == 0:
        stripped = "".join(line).strip()
        if stripped:
            result.append((line_no, stripped))
    return result


def validate_source_provider_bridges(
    root: Path,
    native_classes: list[StdlibNativeClassEntry],
) -> None:
    """Freeze module-private source-wrapper/provider bridge contracts."""
    providers = [entry for entry in native_classes if entry.source_wrapper]
    for provider in providers:
        path = root / "stdlib" / provider.module / f"{provider.module}.xr"
        if not path.is_file():
            raise SystemExit(f"{provider.symbol}: source provider wrapper requires {path}")
        text = path.read_text(encoding="utf-8")
        class_re = re.compile(
            rf"^\s*export\s+class\s+{re.escape(provider.source_wrapper)}"
            r"(?:\s+implements\s+[A-Za-z_][A-Za-z0-9_]*"
            r"(?:\s*,\s*[A-Za-z_][A-Za-z0-9_]*)*)?\s*\{",
            re.MULTILINE,
        )
        matches = list(class_re.finditer(text))
        if len(matches) != 1:
            raise SystemExit(
                f"{provider.symbol}: expected exactly one exported source class without an open modifier "
                f"{provider.module}.{provider.source_wrapper}, found {len(matches)}"
            )
        match = matches[0]
        open_index = text.find("{", match.start())
        close_index = matching_source_brace(
            text,
            open_index,
            f"{path}:{source_line(text, match.start())}: {provider.source_wrapper}",
        )
        body_start_line = source_line(text, open_index + 1)
        body = text[open_index + 1 : close_index]
        field_re = re.compile(
            r"^(?:(public|private)\s+)?(static\s+)?(?:const\s+)?"
            r"([A-Za-z_][A-Za-z0-9_]*)\s*:\s*"
            r"([A-Za-z_][A-Za-z0-9_]*)(?:\s*=.*)?$"
        )
        fields: list[tuple[int, str, bool, str, str]] = []
        for relative_line, line in source_top_level_lines(body):
            field_match = field_re.fullmatch(line)
            if not field_match:
                continue
            visibility = field_match.group(1) or "public"
            fields.append(
                (
                    body_start_line + relative_line - 1,
                    visibility,
                    field_match.group(2) is not None,
                    field_match.group(3),
                    field_match.group(4),
                )
            )
        storage_fields = [field for field in fields if field[3] == provider.source_storage_field]
        if len(storage_fields) != 1:
            raise SystemExit(
                f"{provider.symbol}: source wrapper {provider.source_wrapper} must declare "
                f"exactly one {provider.source_storage_field} storage field, "
                f"found {len(storage_fields)}"
            )
        field_line, visibility, is_static, field_name, field_type = storage_fields[0]
        if is_static:
            raise SystemExit(
                f"{path}:{field_line}: {provider.source_wrapper}.{field_name} must be an "
                "instance field"
            )
        if visibility != "private":
            raise SystemExit(
                f"{path}:{field_line}: {provider.source_wrapper}.{field_name} must be private"
            )
        if field_type != provider.name:
            raise SystemExit(
                f"{path}:{field_line}: {provider.source_wrapper}.{field_name} must have exact "
                f"storage type {provider.name}, found {field_type}"
            )


def source_decl_doc(text: str, offset: int, name: str, fallback: str) -> str:
    """Read the `// Name - ...` sentence immediately above a declaration."""
    prefix = text[:offset].splitlines()
    while prefix and not prefix[-1].strip():
        prefix.pop()
    if not prefix:
        return fallback
    match = re.fullmatch(
        rf"\s*//\s*{re.escape(name)}\s*(?:-|—|:)\s*(.+?)\s*", prefix[-1]
    )
    if not match:
        return fallback
    return match.group(1).removesuffix(".")


def parse_compiler_intrinsic_methods(
    root: Path,
    path: Path,
    module: str,
    text: str,
    class_match: re.Match[str],
) -> list[StdlibTypeMethodEntry]:
    """Parse explicitly marked methods from one compiler-schema class."""
    class_name = class_match.group(1)
    open_index = text.find("{", class_match.start())
    close_index = matching_source_brace(
        text, open_index, f"{path}:{source_line(text, class_match.start())}: {class_name}"
    )
    body = text[open_index + 1 : close_index]
    body_line = source_line(text, open_index + 1)
    pending_doc: list[str] = []
    pending_allocation: str | None = None
    methods: list[StdlibTypeMethodEntry] = []
    for index, raw in enumerate(body.splitlines(), body_line):
        stripped = raw.strip()
        if not stripped:
            continue
        if stripped.startswith("//"):
            intrinsic = COMPILER_INTRINSIC_RE.fullmatch(raw)
            if intrinsic:
                pending_allocation = intrinsic.group(1) or ""
            else:
                pending_doc.append(stripped[2:].strip().removesuffix("."))
            continue
        method = COMPILER_METHOD_RE.fullmatch(raw)
        if not method:
            raise SystemExit(f"{path}:{index}: unsupported compiler-schema class member")
        if pending_allocation is None:
            raise SystemExit(
                f"{path}:{index}: {module}.{class_name}.{method.group(2)} must carry "
                "an @compiler-intrinsic marker"
            )
        receiver_mode = method.group(1) or "read"
        return_type = (method.group(4) or "()").strip()
        methods.append(
            StdlibTypeMethodEntry(
                module=module,
                type_name=class_name,
                name=method.group(2),
                signature=f"{method.group(3)}: {return_type}",
                doc=" ".join(pending_doc) or "Compiler intrinsic",
                allocation=pending_allocation,
                receiver_mode=receiver_mode,
                visibility="public",
                semantic_source=path.resolve().relative_to(root.resolve()).as_posix(),
                semantic_authority="compiler_intrinsic",
                source_line=index,
            )
        )
        pending_doc = []
        pending_allocation = None
    return methods


def parse_compiler_module_schemas(root: Path) -> list[CompilerModuleSchema]:
    """Parse Xray declarations that define compiler-owned module namespaces.

    A schema is selected by its own `@compiler-module` marker, not by a module
    name embedded in this parser. Ordinary enums and nominal structs remain
    Xray-owned declarations. Only class methods carrying a per-method
    `@compiler-intrinsic` marker cross into compiler-owned lowering.
    """
    schemas: list[CompilerModuleSchema] = []
    types_dir = root / "stdlib" / "types"
    for path in sorted(types_dir.glob("*.xr")):
        text = path.read_text(encoding="utf-8")
        markers = list(COMPILER_MODULE_RE.finditer(text))
        if not markers:
            continue
        if len(markers) != 1:
            raise SystemExit(f"{path}: compiler schema requires exactly one @compiler-module")
        module = markers[0].group(1)
        if re.search(r"^\s*type\s+\w+\s*=\s*\{", text, re.MULTILINE):
            raise SystemExit(f"{path}: structural object aliases were removed; declare a struct")
        semantic_source = path.resolve().relative_to(root.resolve()).as_posix()
        nominal_structs: list[StdlibNominalStructEntry] = []
        enums: list[StdlibEnumEntry] = []
        intrinsic_methods: list[StdlibTypeMethodEntry] = []

        for match in COMPILER_STRUCT_RE.finditer(text):
            name = match.group(1)
            open_index = text.find("{", match.start())
            line = source_line(text, match.start())
            close_index = matching_source_brace(
                text, open_index, f"{path}:{line}: {module}.{name}"
            )
            fields = parse_schema_struct_fields(
                text[open_index + 1 : close_index],
                f"{path}:{line}: {module}.{name}",
            )
            nominal_structs.append(
                StdlibNominalStructEntry(
                    module=module,
                    name=name,
                    doc=source_decl_doc(text, match.start(), name, "Nominal struct"),
                    fields=fields,
                    visibility="public",
                    semantic_source=semantic_source,
                    semantic_authority="xray_schema",
                    source_line=line,
                )
            )

        for match in COMPILER_ENUM_RE.finditer(text):
            name = match.group(1)
            open_index = text.find("{", match.start())
            line = source_line(text, match.start())
            close_index = matching_source_brace(
                text, open_index, f"{path}:{line}: {module}.{name}"
            )
            variants = parse_enum_variants(
                " ".join(text[open_index + 1 : close_index].splitlines()),
                f"{path}:{line}: {module}.{name}",
            )
            enums.append(
                StdlibEnumEntry(
                    module=module,
                    name=name,
                    doc=source_decl_doc(text, match.start(), name, "Enum type"),
                    variants=variants,
                    visibility="public",
                    semantic_source=semantic_source,
                    semantic_authority="xray_schema",
                    source_line=line,
                )
            )

        for match in COMPILER_CLASS_RE.finditer(text):
            intrinsic_methods.extend(
                parse_compiler_intrinsic_methods(root, path, module, text, match)
            )

        if not nominal_structs and not enums and not intrinsic_methods:
            raise SystemExit(f"{path}: @compiler-module {module} declares no schema rows")
        schemas.append(
            CompilerModuleSchema(
                module=module,
                semantic_source=semantic_source,
                nominal_structs=tuple(nominal_structs),
                enums=tuple(enums),
                intrinsic_methods=tuple(intrinsic_methods),
            )
        )
    return schemas


def parse_def_metadata(
    root: Path,
) -> tuple[
    list[StdlibConstEntry],
    list[StdlibHandleEntry],
    list[StdlibNominalStructEntry],
    list[StdlibEnumEntry],
    list[StdlibTypeMethodEntry],
    list[StdlibNativeClassEntry],
    list[StdlibClassEntry],
    list[StdlibClassMethodEntry],
    list[StdlibClassFieldEntry],
]:
    defs_dir = root / "stdlib" / "defs"
    constants: list[StdlibConstEntry] = []
    handles: list[StdlibHandleEntry] = []
    nominal_structs: list[StdlibNominalStructEntry] = []
    enums: list[StdlibEnumEntry] = []
    type_methods: list[StdlibTypeMethodEntry] = []
    native_classes: list[StdlibNativeClassEntry] = []
    classes: list[StdlibClassEntry] = []
    class_methods: list[StdlibClassMethodEntry] = []
    class_fields: list[StdlibClassFieldEntry] = []
    if not defs_dir.exists():
        raise SystemExit(f"missing stdlib defs directory: {defs_dir}")

    current_module: str | None = None
    current_kind: str | None = None
    current_name: str | None = None
    props: dict[str, object] = {}

    def finish_entry(path: Path, line_no: int) -> None:
        nonlocal current_kind, current_name, props
        if current_module is None or current_kind is None or current_name is None:
            return
        caps_raw = str(props.get("caps", ""))
        caps = tuple(c for c in (s.strip() for s in caps_raw.split(",")) if c)
        link_raw = props.get("link_object", False)
        if link_raw is True:
            link_object = f"{current_module}.{current_name}"
        elif link_raw is False:
            link_object = ""
        else:
            link_object = str(link_raw)

        if current_kind == "const":
            missing = [k for k in ("signature", "doc", "vm", "aot_const") if k not in props]
            if missing:
                names = ", ".join(missing)
                raise SystemExit(f"{path}:{line_no}: {current_module}.{current_name} missing {names}")
            aot_const_kind = str(props["aot_const"])
            if aot_const_kind not in {"helper_value", "int64", "float64"}:
                raise SystemExit(
                    f"{path}:{line_no}: unsupported aot_const for {current_module}.{current_name}: {aot_const_kind}"
                )
            if aot_const_kind == "helper_value" and not str(props.get("aot", "")):
                raise SystemExit(
                    f"{path}:{line_no}: {current_module}.{current_name} helper_value requires aot"
                )
            value = props.get("value", 0)
            if aot_const_kind == "int64" and not isinstance(value, int):
                raise SystemExit(
                    f"{path}:{line_no}: {current_module}.{current_name} int64 constant requires integer value"
                )
            f64_value = "0.0"
            if aot_const_kind == "float64":
                f64_value = c_float_const_expr(
                    str(value), f"{current_module}.{current_name} float64 constant value"
                )
            constants.append(
                StdlibConstEntry(
                    module=current_module,
                    name=current_name,
                    signature=str(props["signature"]),
                    doc=str(props["doc"]),
                    vm=str(props["vm"]),
                    vm_value=c_vm_value_expr(str(props.get("vm_value", "")), f"{current_module}.{current_name}"),
                    aot=str(props.get("aot", "")),
                    aot_const_kind=aot_const_kind,
                    value=int(value) if isinstance(value, int) else 0,
                    f64_value=f64_value,
                    link_object=link_object,
                    define=str(props.get("define", "")),
                    layer=str(props.get("layer", "")),
                    caps=caps,
                    visibility=resolve_visibility(
                        props,
                        "internal" if current_name.startswith("__") else "public",
                        f"{path}:{line_no}: {current_module}.{current_name}",
                    ),
                )
            )
        elif current_kind == "handle":
            missing = [k for k in ("fields",) if k not in props]
            if missing:
                names = ", ".join(missing)
                raise SystemExit(f"{path}:{line_no}: {current_module}.{current_name} missing {names}")
            fields = parse_handle_fields(
                str(props["fields"]), f"{path}:{line_no}: {current_module}.{current_name}"
            )
            handles.append(
                StdlibHandleEntry(
                    module=current_module,
                    name=current_name,
                    doc=str(props.get("doc", "Native handle type")),
                    fields=fields,
                    visibility=resolve_visibility(
                        props,
                        "internal" if current_name.startswith("__") else "public",
                        f"{path}:{line_no}: {current_module}.{current_name}",
                    ),
                )
            )
        elif current_kind == "struct":
            missing = [k for k in ("fields",) if k not in props]
            if missing:
                names = ", ".join(missing)
                raise SystemExit(f"{path}:{line_no}: {current_module}.{current_name} missing {names}")
            fields = parse_handle_fields(
                str(props["fields"]), f"{path}:{line_no}: {current_module}.{current_name}"
            )
            nominal_structs.append(
                StdlibNominalStructEntry(
                    module=current_module,
                    name=current_name,
                    doc=str(props.get("doc", "Nominal struct")),
                    fields=fields,
                    visibility=resolve_visibility(
                        props,
                        "internal" if current_name.startswith("__") else "public",
                        f"{path}:{line_no}: {current_module}.{current_name}",
                    ),
                )
            )
        elif current_kind == "enum":
            missing = [k for k in ("variants",) if k not in props]
            if missing:
                names = ", ".join(missing)
                raise SystemExit(f"{path}:{line_no}: {current_module}.{current_name} missing {names}")
            enums.append(
                StdlibEnumEntry(
                    module=current_module,
                    name=current_name,
                    doc=str(props.get("doc", "Native enum type")),
                    variants=parse_enum_variants(
                        str(props["variants"]),
                        f"{path}:{line_no}: {current_module}.{current_name}",
                    ),
                    visibility=resolve_visibility(
                        props,
                        "internal" if current_name.startswith("__") else "public",
                        f"{path}:{line_no}: {current_module}.{current_name}",
                    ),
                )
            )
        elif current_kind == "type_method":
            missing = [k for k in ("signature", "doc") if k not in props]
            if missing:
                names = ", ".join(missing)
                raise SystemExit(f"{path}:{line_no}: {current_module}.{current_name} missing {names}")
            type_name, method_name = str(current_name).split(".", 1)
            allocation = str(props.get("allocation", ""))
            if allocation not in {"", "no_heap", "may_heap"}:
                raise SystemExit(
                    f"{path}:{line_no}: unsupported allocation contract for "
                    f"{current_module}.{current_name}: {allocation}"
                )
            receiver_mode = str(props.get("receiver_mode", "read"))
            if receiver_mode not in {"read", "ref", "move"}:
                raise SystemExit(
                    f"{path}:{line_no}: unsupported receiver mode for "
                    f"{current_module}.{current_name}: {receiver_mode}"
                )
            type_methods.append(
                StdlibTypeMethodEntry(
                    module=current_module,
                    type_name=type_name,
                    name=method_name,
                    signature=str(props["signature"]),
                    doc=str(props["doc"]),
                    allocation=allocation,
                    receiver_mode=receiver_mode,
                    visibility=resolve_member_visibility(
                        props, f"{path}:{line_no}: {current_module}.{current_name}"
                    ),
                )
            )
        elif current_kind == "native_class":
            host_storage = props.get("host_storage", False)
            if type(host_storage) is not bool:
                raise SystemExit(f"{path}:{line_no}: host_storage must be a boolean")
            visibility = resolve_visibility(
                props, "public", f"{path}:{line_no}: {current_module}.{current_name}"
            )
            if host_storage and (visibility != "internal" or props.keys() - {"host_storage", "visibility"}):
                raise SystemExit(f"{path}:{line_no}: host storage must be internal and fieldless")
            missing = [k for k in ("core_slot",) if k not in props and not host_storage]
            if missing:
                names = ", ".join(missing)
                raise SystemExit(f"{path}:{line_no}: {current_module}.{current_name} missing {names}")
            body_symbol = str(props.get("native_body", "")).strip()
            body_expr = str(props.get("native_body_expr", "")).strip()
            if not host_storage and bool(body_symbol) == bool(body_expr):
                raise SystemExit(
                    f"{path}:{line_no}: {current_module}.{current_name} requires exactly one "
                    "of native_body or native_body_expr"
                )
            native_body_expr = f"&{body_symbol}" if body_symbol else body_expr
            source_wrapper = str(props.get("source_wrapper", "")).strip()
            source_storage_field = str(props.get("source_storage_field", "")).strip()
            if bool(source_wrapper) != bool(source_storage_field):
                raise SystemExit(
                    f"{path}:{line_no}: {current_module}.{current_name} source_wrapper and "
                    "source_storage_field must be declared together"
                )
            if source_wrapper and not re.fullmatch(r"[A-Z][A-Za-z0-9_]*", source_wrapper):
                raise SystemExit(
                    f"{path}:{line_no}: {current_module}.{current_name} source_wrapper must be "
                    "an exported source type name"
                )
            if source_storage_field and not re.fullmatch(
                r"_[A-Za-z_][A-Za-z0-9_]*", source_storage_field
            ):
                raise SystemExit(
                    f"{path}:{line_no}: {current_module}.{current_name} source_storage_field "
                    "must be a private-looking field name"
                )
            native_classes.append(
                StdlibNativeClassEntry(
                    module=current_module,
                    name=current_name,
                    super_slot=str(props.get("super_slot", "")),
                    core_slot=str(props.get("core_slot", "")),
                    native_body_expr=native_body_expr,
                    flags=str(props.get("flags", "XR_CLASS_BUILTIN | XR_CLASS_HAS_NATIVE_BODY")),
                    builtin_kind=str(props.get("builtin_kind", "")),
                    visibility=visibility,
                    source_wrapper=source_wrapper,
                    source_storage_field=source_storage_field,
                    host_storage=host_storage,
                )
            )
        elif current_kind == "class":
            missing = [k for k in ("core_slot",) if k not in props]
            if missing:
                names = ", ".join(missing)
                raise SystemExit(f"{path}:{line_no}: {current_module}.{current_name} missing {names}")
            classes.append(
                StdlibClassEntry(
                    module=current_module,
                    name=current_name,
                    super_slot=str(props.get("super_slot", "")),
                    core_slot=str(props["core_slot"]),
                    flags=str(props.get("flags", "XR_CLASS_BUILTIN")),
                    builtin_kind=str(props.get("builtin_kind", "")),
                    visibility=resolve_visibility(
                        props, "public", f"{path}:{line_no}: {current_module}.{current_name}"
                    ),
                )
            )
        elif current_kind == "class_method":
            missing = [k for k in ("vm", "argc") if k not in props]
            if missing:
                names = ", ".join(missing)
                raise SystemExit(f"{path}:{line_no}: {current_module}.{current_name} missing {names}")
            class_name, method_name = str(current_name).split(".", 1)
            class_methods.append(
                StdlibClassMethodEntry(
                    module=current_module,
                    class_name=class_name,
                    name=method_name,
                    vm=str(props["vm"]),
                    argc=str(props["argc"]),
                    flags=str(props.get("flags", "0")),
                    visibility=resolve_member_visibility(
                        props, f"{path}:{line_no}: {current_module}.{current_name}"
                    ),
                )
            )
        elif current_kind == "class_field":
            class_name, field_name = str(current_name).split(".", 1)
            class_fields.append(
                StdlibClassFieldEntry(
                    module=current_module,
                    class_name=class_name,
                    name=field_name,
                    flags=str(props.get("flags", "0")),
                    visibility=resolve_member_visibility(
                        props, f"{path}:{line_no}: {current_module}.{current_name}"
                    ),
                )
            )
        else:
            raise SystemExit(f"{path}:{line_no}: unsupported block kind: {current_kind}")
        current_kind = None
        current_name = None
        props = {}

    for path in sorted(defs_dir.glob("*.def")):
        for line_no, raw_line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            line = strip_comment(raw_line)
            if not line:
                continue
            m = re.fullmatch(
                r"module\s+([A-Za-z_][A-Za-z0-9_]*(?:/[A-Za-z_][A-Za-z0-9_]*)?)\s*\{",
                line,
            )
            if m:
                if current_module is not None or current_kind is not None:
                    raise SystemExit(f"{path}:{line_no}: nested module block")
                current_module = m.group(1)
                continue
            m = re.fullmatch(r"const\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{", line)
            if m:
                if current_module is None or current_kind is not None:
                    raise SystemExit(f"{path}:{line_no}: const outside module or nested const")
                current_kind = "const"
                current_name = m.group(1)
                props = {}
                continue
            m = re.fullmatch(r"handle\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{", line)
            if m:
                if current_module is None or current_kind is not None:
                    raise SystemExit(f"{path}:{line_no}: handle outside module or nested handle")
                current_kind = "handle"
                current_name = m.group(1)
                props = {}
                continue
            m = re.fullmatch(r"struct\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{", line)
            if m:
                if current_module is None or current_kind is not None:
                    raise SystemExit(f"{path}:{line_no}: struct declaration outside module or nested struct declaration")
                current_kind = "struct"
                current_name = m.group(1)
                props = {}
                continue
            m = re.fullmatch(r"enum\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{", line)
            if m:
                if current_module is None or current_kind is not None:
                    raise SystemExit(f"{path}:{line_no}: enum outside module or nested enum")
                current_kind = "enum"
                current_name = m.group(1)
                props = {}
                continue
            m = re.fullmatch(
                r"type_method\s+([A-Za-z_][A-Za-z0-9_]*)\.([A-Za-z_][A-Za-z0-9_]*)\s*\{",
                line,
            )
            if m:
                if current_module is None or current_kind is not None:
                    raise SystemExit(
                        f"{path}:{line_no}: type_method outside module or nested type_method"
                    )
                current_kind = "type_method"
                current_name = f"{m.group(1)}.{m.group(2)}"
                props = {}
                continue
            m = re.fullmatch(r"native_class\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{", line)
            if m:
                if current_module is None or current_kind is not None:
                    raise SystemExit(
                        f"{path}:{line_no}: native_class outside module or nested native_class"
                    )
                current_kind = "native_class"
                current_name = m.group(1)
                props = {}
                continue
            m = re.fullmatch(r"class\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{", line)
            if m:
                if current_module is None or current_kind is not None:
                    raise SystemExit(f"{path}:{line_no}: class outside module or nested class")
                current_kind = "class"
                current_name = m.group(1)
                props = {}
                continue
            m = re.fullmatch(
                r"class_method\s+([A-Za-z_][A-Za-z0-9_]*)\.([A-Za-z_][A-Za-z0-9_:]*)\s*\{",
                line,
            )
            if m:
                if current_module is None or current_kind is not None:
                    raise SystemExit(
                        f"{path}:{line_no}: class_method outside module or nested class_method"
                    )
                current_kind = "class_method"
                current_name = f"{m.group(1)}.{m.group(2)}"
                props = {}
                continue
            m = re.fullmatch(
                r"class_field\s+([A-Za-z_][A-Za-z0-9_]*)\.([A-Za-z_][A-Za-z0-9_]*)\s*\{",
                line,
            )
            if m:
                if current_module is None or current_kind is not None:
                    raise SystemExit(
                        f"{path}:{line_no}: class_field outside module or nested class_field"
                    )
                current_kind = "class_field"
                current_name = f"{m.group(1)}.{m.group(2)}"
                props = {}
                continue
            if line == "}":
                if current_kind is not None:
                    finish_entry(path, line_no)
                elif current_module is not None:
                    current_module = None
                else:
                    raise SystemExit(f"{path}:{line_no}: stray closing brace")
                continue
            if current_kind is None:
                raise SystemExit(f"{path}:{line_no}: property outside a declaration block")
            if ":" not in line:
                raise SystemExit(f"{path}:{line_no}: expected key: value")
            key, value = line.split(":", 1)
            key = key.strip()
            if key in props:
                raise SystemExit(f"{path}:{line_no}: duplicate declaration property: {key}")
            props[key] = parse_scalar(value)

        # The closing brace cannot assign a different file as the declaration source.
        if current_module is not None or current_kind is not None:
            raise SystemExit(f"{path}: unterminated stdlib .def block")

    # A member that declared no visibility of its own takes the visibility of
    # the class it hangs off, so marking a class internal is one line rather
    # than one line per member. A member whose owner is not a declared class --
    # Coro.CoroLocal has type_method rows and no class row -- stays public.
    class_visibility = {
        (entry.module, entry.name): entry.visibility
        for entry in (*native_classes, *classes)
    }

    provider_wrappers: dict[tuple[str, str], str] = {}
    for entry in native_classes:
        if not entry.source_wrapper:
            continue
        if not entry.is_internal:
            raise SystemExit(
                f"{entry.symbol}: source provider storage must have internal visibility"
            )
        key = (entry.module, entry.source_wrapper)
        previous = provider_wrappers.get(key)
        if previous:
            raise SystemExit(
                f"duplicate source provider wrapper {entry.module}.{entry.source_wrapper}: "
                f"{previous} and {entry.name}"
            )
        provider_wrappers[key] = entry.name

    validate_source_provider_bridges(root, native_classes)
    def inherit(entry, owner: str):
        if entry.visibility:
            return entry
        return dataclasses.replace(
            entry, visibility=class_visibility.get((entry.module, owner), "public")
        )

    type_methods = [inherit(e, e.type_name) for e in type_methods]
    class_methods = [inherit(e, e.class_name) for e in class_methods]
    class_fields = [inherit(e, e.class_name) for e in class_fields]

    struct_keys = {(entry.module, entry.name) for entry in nominal_structs}
    enum_keys = {(entry.module, entry.name) for entry in enums}
    intrinsic_keys = {(entry.module, entry.type_name, entry.name) for entry in type_methods}
    for schema in parse_compiler_module_schemas(root):
        for entry in schema.nominal_structs:
            key = (entry.module, entry.name)
            if key in struct_keys:
                raise SystemExit(
                    f"{entry.semantic_source}:{entry.source_line}: duplicate nominal struct schema "
                    f"{entry.module}.{entry.name}"
                )
            struct_keys.add(key)
            nominal_structs.append(entry)
        for entry in schema.enums:
            key = (entry.module, entry.name)
            if key in enum_keys:
                raise SystemExit(
                    f"{entry.semantic_source}:{entry.source_line}: duplicate enum schema "
                    f"{entry.module}.{entry.name}"
                )
            enum_keys.add(key)
            enums.append(entry)
        for entry in schema.intrinsic_methods:
            key = (entry.module, entry.type_name, entry.name)
            if key in intrinsic_keys:
                raise SystemExit(
                    f"{entry.semantic_source}:{entry.source_line}: duplicate intrinsic method "
                    f"{entry.module}.{entry.type_name}.{entry.name}"
                )
            intrinsic_keys.add(key)
            type_methods.append(entry)

    return (
        constants,
        handles,
        nominal_structs,
        enums,
        type_methods,
        native_classes,
        classes,
        class_methods,
        class_fields,
    )


def parse_constants(root: Path) -> list[StdlibConstEntry]:
    constants, _, _, _, _, _, _, _, _ = parse_def_metadata(root)
    return constants


def parse_handles(root: Path) -> list[StdlibHandleEntry]:
    _, handles, _, _, _, _, _, _, _ = parse_def_metadata(root)
    return handles


def parse_nominal_structs(root: Path) -> list[StdlibNominalStructEntry]:
    _, _, nominal_structs, _, _, _, _, _, _ = parse_def_metadata(root)
    return nominal_structs


def parse_enums(root: Path) -> list[StdlibEnumEntry]:
    _, _, _, enums, _, _, _, _, _ = parse_def_metadata(root)
    return enums


def parse_type_methods(root: Path) -> list[StdlibTypeMethodEntry]:
    _, _, _, _, type_methods, _, _, _, _ = parse_def_metadata(root)
    return type_methods


def parse_native_classes(root: Path) -> list[StdlibNativeClassEntry]:
    _, _, _, _, _, native_classes, _, _, _ = parse_def_metadata(root)
    return native_classes


def parse_classes(root: Path) -> list[StdlibClassEntry]:
    _, _, _, _, _, _, classes, _, _ = parse_def_metadata(root)
    return classes


_C_IDENT_RE = r"[A-Za-z_][A-Za-z0-9_]*"
_C_NUM_RE = r"(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?"
_C_FLOAT_ATOM_RE = rf"(?:{_C_IDENT_RE}|{_C_NUM_RE})"
_C_FLOAT_EXPR_RE = rf"-?{_C_FLOAT_ATOM_RE}(?:\s*[*+/-]\s*-?{_C_FLOAT_ATOM_RE})?"


def c_float_const_expr(value: str, context: str) -> str:
    value = value.strip()
    if not value or not re.fullmatch(_C_FLOAT_EXPR_RE, value):
        raise SystemExit(f"{context}: unsupported C float constant expression: {value!r}")
    return value


def c_vm_value_expr(value: str, context: str) -> str:
    if not value:
        return ""
    allowed = (
        r"xr_int\([A-Za-z_][A-Za-z0-9_]*\)"
        rf"|xr_float\({_C_FLOAT_EXPR_RE}\)"
        r"|xrs_string_value_c\(isolate, [A-Za-z_][A-Za-z0-9_]*(?:\(\))?\)"
    )
    if not re.fullmatch(allowed, value):
        raise SystemExit(f"{context}: unsupported VM constant value expression: {value!r}")
    return value
