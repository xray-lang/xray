#!/usr/bin/env python3
"""Verify task-196 stdlib ownership, native boundary and dynamic-surface policy."""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

from stdlib_manifest import (
    MANIFEST_PATH,
    VALID_LAYERS,
    VALID_POLICIES,
    api_inventory,
    def_public_symbols,
    dynamic_public_items,
    loadable_modules,
    load_manifest,
    load_stdlibgen,
    native_entry_binder_modules,
    source_modules,
)

# Policy checks below are about *surfaces*, not about one file: a rename must
# move the invariant with the owner. Scanning the owning trees instead of a
# fixed file list is what keeps a check from silently passing (or crashing) the
# day its file is retired.
SCAN_ROOTS = ("src", "include", "stdlib", "scripts")
SCAN_SUFFIXES = (".c", ".h", ".def", ".xr", ".py", ".cmake", ".txt")
MAX_SCAN_BYTES = 2 * 1024 * 1024


def repository_text(root: Path):
    """Yield (path, text) for every repository source an invariant may live in."""
    for directory in SCAN_ROOTS:
        base = root / directory
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix not in SCAN_SUFFIXES:
                continue
            try:
                if path.stat().st_size > MAX_SCAN_BYTES:
                    continue
                yield path, path.read_text(encoding="utf-8")
            except OSError:
                continue


def require_files(root: Path, relatives, errors: list[str], reason: str) -> dict[str, str]:
    """Read the files a policy is stated in, failing loudly when one is gone."""
    texts: dict[str, str] = {}
    for relative in relatives:
        path = root / relative
        if not path.is_file():
            errors.append(f"{relative}: {reason}")
            continue
        texts[relative] = path.read_text(encoding="utf-8")
    return texts


def check_manifest(root: Path) -> list[str]:
    manifest = load_manifest(root)
    errors: list[str] = []
    if manifest.raw.get("schema") != 3:
        errors.append(f"{MANIFEST_PATH}: schema must be 3")
    if manifest.raw.get("governance", {}).get("export_authority") != (
        "boundary_manifest_semantic_source"
    ):
        errors.append(
            "governance.export_authority must be 'boundary_manifest_semantic_source'"
        )
    names = [str(module.get("name", "")) for module in manifest.modules]
    if not names:
        errors.append(f"{MANIFEST_PATH}: must declare at least one loadable module")
    if len(names) != len(set(names)):
        errors.append(f"{MANIFEST_PATH}: module names must be unique")
    native_entry_binders = native_entry_binder_modules(root)
    canonical_sources = source_modules(root)
    loadable = loadable_modules(root)
    if set(names) != loadable:
        missing = sorted(loadable - set(names))
        stale = sorted(set(names) - loadable)
        if missing:
            errors.append(f"manifest misses loadable modules: {', '.join(missing)}")
        if stale:
            errors.append(f"manifest lists non-loadable modules: {', '.join(stale)}")

    ignored_dirs = {"defs", "types", "__pycache__"}
    source_dirs = {
        path.name
        for path in (root / "stdlib").iterdir()
        if path.is_dir() and path.name not in ignored_dirs and any(path.glob("*.c"))
    }
    untracked_dirs = sorted(source_dirs - set(names))
    if untracked_dirs:
        errors.append(f"stdlib native directories are not in manifest: {', '.join(untracked_dirs)}")

    for module in manifest.modules:
        name = str(module.get("name", ""))
        layer = module.get("layer")
        policy = module.get("policy")
        if layer not in VALID_LAYERS:
            errors.append(f"module {name}: invalid layer {layer!r}")
        if policy not in VALID_POLICIES:
            errors.append(f"module {name}: invalid policy {policy!r}")
        for field in ("semantic_source", "perf_suite"):
            if not module.get(field):
                errors.append(f"module {name}: missing {field}")
        value = module.get("semantic_source")
        if value and not (root / str(value)).is_file():
            errors.append(f"module {name}: semantic_source does not exist: {value}")
        has_binder = name in native_entry_binders
        if has_binder and name in canonical_sources and not module.get("private_native_sources"):
            errors.append(
                f"module {name}: a module with an Xray source reaches its native entries through "
                f"private C sources, which it must declare"
            )
        loader_declarations = [
            field
            for field in ("native_type_exports", "native_fn_exports", "load_time_classes")
            if module.get(field)
        ]
        if loader_declarations and not has_binder:
            errors.append(
                f"module {name}: {', '.join(loader_declarations)} declared but stdlibgen emits "
                f"no binder for this module"
            )
        if name in canonical_sources and not has_binder:
            for field in (
                "public_native",
                "manual_public_native",
                "private_native_sources",
            ):
                if module.get(field):
                    errors.append(f"module {name}: source-only module must not declare {field}")
        if module.get("sourceless_loadable") and (name in canonical_sources or has_binder):
            errors.append(
                f"module {name}: sourceless_loadable is only for a module with neither an Xray "
                f"source nor native entries"
            )
        errors.extend(check_loader_declarations(root, module, name))
    return errors


def check_loader_declarations(root: Path, module: dict, name: str) -> list[str]:
    """Keep the loader declarations honest about what they name.

    These rows replaced hand-written factories, so each one has to be checked
    against the thing it claims to bind rather than trusted as free text.
    """
    errors: list[str] = []

    for row in module.get("native_type_exports", ()):
        builtin = str(row.get("builtin_type", ""))
        if not re.fullmatch(r"XR_T[A-Z0-9_]+", builtin):
            errors.append(
                f"module {name}: native_type_exports {row.get('name')!r} has a malformed "
                f"builtin_type {builtin!r}"
            )
        elif not builtin_type_is_declared(root, builtin):
            errors.append(
                f"module {name}: native_type_exports {row.get('name')!r} names an unknown "
                f"builtin type {builtin}"
            )

    private_sources = [
        path
        for pattern in module.get("private_native_sources", ())
        for path in root.glob(str(pattern))
    ]
    private_text = "\n".join(path.read_text(encoding="utf-8") for path in private_sources)
    for row in module.get("native_fn_exports", ()):
        symbol = str(row.get("vm", ""))
        if not re.search(rf"\b{re.escape(symbol)}\b", private_text):
            errors.append(
                f"module {name}: native_fn_exports {row.get('name')!r} names {symbol!r}, which "
                f"no private_native_sources file defines"
            )

    declared_classes = def_native_classes(root).get(name, set())
    for class_name in module.get("load_time_classes", ()):
        if str(class_name) not in declared_classes:
            errors.append(
                f"module {name}: load_time_classes names {class_name!r}, which is not a "
                f"native_class of this module in stdlib/defs"
            )

    # manual_public_native used to be checked by grepping the factory source.
    # The declarations are the registration now, so they are what it checks.
    declared_names = {str(row.get("name")) for row in module.get("native_type_exports", ())}
    declared_names |= {str(row.get("name")) for row in module.get("native_fn_exports", ())}
    for symbol in sorted(set(module.get("manual_public_native", ()))):
        if symbol.rsplit(".", 1)[-1] not in declared_names:
            errors.append(
                f"module {name}: manual public native {symbol!r} is not declared by any "
                f"native_type_exports or native_fn_exports row"
            )
    return errors


def builtin_type_is_declared(root: Path, builtin: str) -> bool:
    for path in sorted((root / "src").rglob("*.h")):
        if re.search(rf"\b{re.escape(builtin)}\b", path.read_text(encoding="utf-8")):
            return True
    return False


def def_native_classes(root: Path) -> dict[str, set[str]]:
    stdlibgen = load_stdlibgen(root)
    parts = stdlibgen.parse_def_metadata(root)
    classes: dict[str, set[str]] = {}
    for part in parts:
        for entry in part:
            module = getattr(entry, "module", None)
            entry_name = getattr(entry, "name", None)
            if module and entry_name and type(entry).__name__ == "StdlibNativeClassEntry":
                classes.setdefault(module, set()).add(entry_name)
    return classes


def check_builtin_distribution(root: Path) -> list[str]:
    """Keep provider-backed and source-only modules in their exact boundaries.

    ws and http2 left this set once their connection layers became pure Xray:
    they now have no core.def binding blocks and, like http, are loaded from
    source alone. cluster and compress follow the same source-only path.
    """
    errors: list[str] = []
    expected = {"crypto"}
    source_only = {"cluster", "compress", "http2"}
    manifest = load_manifest(root)
    names = set(manifest.by_name)
    core_def = (root / "stdlib/defs/core.def").read_text(encoding="utf-8")
    loader = (root / "src/module/xmodule.c").read_text(encoding="utf-8")
    cmake = (root / "CMakeLists.txt").read_text(encoding="utf-8")
    binders = native_entry_binder_modules(root)
    for name in sorted(expected):
        if name not in names:
            errors.append(f"built-in standard module {name}: missing boundary entry")
        module_dir = root / "stdlib" / name
        if not module_dir.is_dir():
            errors.append(f"built-in standard module {name}: missing stdlib/{name}")
        if not re.search(rf"^module\s+{re.escape(name)}\s*\{{", core_def, re.M):
            errors.append(f"built-in standard module {name}: binding block missing from core.def")
        if name not in binders:
            errors.append(
                f"built-in standard module {name}: no generated native-entry binder, so nothing "
                f"binds its core.def block"
            )
        entry = manifest.by_name.get(name, {})
        if entry.get("perf_suite") != f"stdlib/{name}":
            errors.append(f"built-in standard module {name}: perf_suite must be stdlib/{name}")

    for name in sorted(source_only):
        entry = manifest.by_name.get(name, {})
        if not entry:
            errors.append(f"built-in standard module {name}: missing boundary entry")
        elif not entry.get("def_migration_complete"):
            errors.append(
                f"built-in standard module {name}: source-only migration is not complete"
            )
        if not (root / "stdlib" / name).is_dir():
            errors.append(f"built-in standard module {name}: missing stdlib/{name}")
        if re.search(rf"^module\s+{re.escape(name)}\s*\{{", core_def, re.M):
            errors.append(f"built-in standard module {name}: obsolete binding block remains")
        if name in binders:
            errors.append(
                f"built-in standard module {name}: obsolete native-entry binder remains"
            )
        if entry.get("perf_suite") != f"stdlib/{name}":
            errors.append(f"built-in standard module {name}: perf_suite must be stdlib/{name}")

    forbidden = (
        "packages/official",
        "XR_PACKAGE_",
        "XR_OFFICIAL_PACKAGE",
        *(f"xray/{name}" for name in sorted(expected | source_only)),
    )
    checked = {
        "CMakeLists.txt": cmake,
        "src/module/xmodule.c": loader,
        "stdlib/defs/core.def": core_def,
    }
    for label, text in checked.items():
        for marker in forbidden:
            if marker in text:
                errors.append(f"{label}: removed official-package marker remains: {marker}")

    # Import spellings are ASCII; negative lexer fixtures can contain arbitrary
    # bytes. Scan their complete contents without discarding undecodable data.
    package_import = re.compile((
        r"(?m)^\s*import\s+(?:\{[^}\n]+\}\s+from\s+)?"
        rf"(?:[\"'])?xray/(?:{'|'.join(sorted(expected | source_only))})\b"
    ).encode("ascii"))
    for base in ("stdlib", "tests"):
        for path in sorted((root / base).rglob("*.xr")):
            match = package_import.search(path.read_bytes())
            if match:
                errors.append(
                    f"{path.relative_to(root)}: removed package import remains: "
                    f"{match.group(0).strip().decode('utf-8', errors='backslashreplace')}"
                )

    errors.extend(
        f"obsolete nested http2 path remains: {path.relative_to(root)}"
        for path in (root / "stdlib/http").glob("http2*")
    )
    package_root = root / "packages" / "official"
    if package_root.exists() and any(path.is_file() for path in package_root.rglob("*")):
        errors.append("packages/official must contain no files after the atomic stdlib cutover")
    return errors


def check_builtin_schema(root: Path) -> list[str]:
    """Keep the public Iterator protocol declaration and compiler table aligned."""
    errors: list[str] = []
    declaration = root / "stdlib/types/iterator.xr"
    if not declaration.is_file():
        return ["missing built-in Iterator declaration: stdlib/types/iterator.xr"]
    text = declaration.read_text(encoding="utf-8")
    # Iterator carries the error channel as its second parameter with a default,
    # so the element type stays first and single-parameter uses keep working.
    if not re.search(r"(?m)^class\s+Iterator<T\s*(?:,\s*E\s*:[^>]*)?>\s*\{", text):
        errors.append("stdlib/types/iterator.xr must declare class Iterator<T, E: ... = ...>")
    declared = set(re.findall(r"(?m)^\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(", text))
    expected = {"hasNext", "next", "nth", "iterator", "toString"}
    if declared != expected:
        errors.append(
            "Iterator declaration methods must be exactly "
            "hasNext/next/nth/iterator/toString; got "
            + ", ".join(sorted(declared))
        )

    # The retired analyzer owned an `iterator_methods` interface table. The
    # surface it duplicated now has one owner, so the invariant is that no file
    # reintroduces that table; scanning keeps it attached to the current tree.
    if any(re.search(r"\bXaInterfaceMethod\s+iterator_methods\b", text)
           for _, text in repository_text(root)):
        errors.append(
            "compiler must not register a second Iterator interface method table; "
            "stdlib/types/iterator.xr owns the sealed native class surface"
        )

    items = api_inventory(root).get("items", [])
    iterator_items = {
        str(item.get("name", ""))
        for item in items
        if item.get("category") == "native-type" and item.get("namespace") == "Iterator"
    }
    if iterator_items != expected | {"Iterator"}:
        errors.append("API inventory does not expose the complete Iterator schema")

    declarations = require_files(
        root,
        ["src/shared/xnative_declarations.inc.c"],
        errors,
        "the generated native declaration table is the compiler's Iterator schema",
    )
    table = declarations.get("src/shared/xnative_declarations.inc.c", "")
    if '"Iterator"' not in table:
        errors.append("generated native declaration table has no Iterator identity row")
    unregistered = [name for name in sorted(expected) if f'"{name}"' not in table]
    if unregistered:
        errors.append(
            "generated native declaration table is missing Iterator members: "
            + ", ".join(unregistered)
        )
    return errors


def check_l4_quality(root: Path) -> list[str]:
    """Fail closed on the task-256 algorithm and dynamic-value review."""
    manifest = load_manifest(root)
    errors: list[str] = []
    l4_modules = {
        str(module["name"])
        for module in manifest.modules
        if module.get("layer") == "L4" and module.get("policy") == "xray_semantic"
    }
    governance = manifest.raw.get("governance", {})
    if governance.get("l4_algorithm_review_task") != "task-256":
        errors.append("governance.l4_algorithm_review_task must be task-256")
    reviewed = set(governance.get("l4_algorithm_reviewed", ()))
    if reviewed != l4_modules:
        errors.append(
            "governance.l4_algorithm_reviewed must exactly match L4 xray_semantic modules"
        )

    edge_case = (root / "tests/diff/cases/semantics/stdlib/exact_scalar_parse_contract.xr").read_text(
        encoding="utf-8"
    )
    for needle in ("9223372036854775808", "1.00000000000000011102230246251565404236316680908203125", "1e+"):
        if needle not in edge_case:
            errors.append(f"exact scalar parse differential is missing {needle!r}")
    return errors


def check_l2_thinning(root: Path) -> list[str]:
    """Keep task-256's L2 cutover structural and measurable."""
    manifest = load_manifest(root)
    errors: list[str] = []
    expected_native = {
        "io": set(),
        "os": set(),
        "net": set(),
    }
    expected_sources = {
        "io": "stdlib/io/io.xr",
        "os": "stdlib/os/os.xr",
        "net": "stdlib/net/net.xr",
    }
    for name, native in expected_native.items():
        module = manifest.by_name.get(name, {})
        if module.get("policy") != "xray_semantic":
            errors.append(f"L2 module {name}: policy must be xray_semantic")
        if module.get("semantic_source") != expected_sources[name]:
            errors.append(f"L2 module {name}: semantic source must be {expected_sources[name]}")
        if set(module.get("public_native", ())) != native:
            errors.append(f"L2 module {name}: public_native is outside the terminal primitive/handle set")

    core_def = (root / "stdlib/defs/core.def").read_text(encoding="utf-8")
    for name in expected_native:
        block = re.search(
            rf"(?ms)^module\s+{re.escape(name)}\s*\{{(?P<body>.*?)(?=^module\s+|\Z)",
            core_def,
        )
        if not block:
            errors.append(f"L2 module {name}: missing core.def block")
            continue
        public_primitives = re.findall(r"(?m)^\s+fn\s+(?!__)([A-Za-z_][A-Za-z0-9_]*)\s*\{", block.group("body"))
        if public_primitives:
            errors.append(
                f"L2 module {name}: native functions must be private __* primitives: "
                + ", ".join(sorted(set(public_primitives)))
            )

    required_source_markers = {
        "io": ("class BufReader", "class BufWriter", "class LineIterator", "class FileStat"),
        "os": ("class Process", "class Output", "class Pipe", "enum ProcessError"),
        "net": ("class DialOptions", "class Endpoint", "class IpAddress", "fn lastError"),
    }
    for name, markers in required_source_markers.items():
        text = (root / expected_sources[name]).read_text(encoding="utf-8")
        for marker in markers:
            if marker not in text:
                errors.append(f"L2 module {name}: semantic source is missing {marker}")

    boundary_names = set(expected_native)
    xray_count = 0
    total_count = 0
    for item in api_inventory(root).get("items", []):
        if item.get("internal") or item.get("category") != "stdlib-module":
            continue
        module = str(item.get("doc_module") or item.get("namespace") or "")
        if module not in boundary_names:
            continue
        total_count += 1
        if str(item.get("source", "")).endswith(".xr"):
            xray_count += 1
    ratio = (xray_count / total_count) if total_count else 0.0
    if ratio < 0.85:
        errors.append(
            f"task-256 Xray public-symbol ownership ratio is {ratio:.4%}; expected >= 85%"
        )

    governance = manifest.raw.get("governance", {})
    triggers = set(governance.get("regex_reassessment_triggers", ()))
    expected_triggers = {
        "freestanding_runtime_requires_regex_without_native_library",
    }
    if triggers != expected_triggers:
        errors.append("regex reassessment triggers must match the task-256 terminal decision")

    # io.chdir is the sole owner of a process-working-directory change. The
    # check is about the whole tree, not about the header the old runtime used
    # to keep the alias in: any reintroduction of the retired symbol is a second
    # authority, wherever it lands.
    if re.search(r"\bos\.chdir\b", core_def) or any(
        re.search(r"\bxrt_os_chdir\b", text) for _, text in repository_text(root)
    ):
        errors.append("duplicate os.chdir boundary must not return; io.chdir is the sole owner")
    return errors


def check_semantic_owners(root: Path) -> list[str]:
    manifest = load_manifest(root)
    errors: list[str] = []
    def_symbols = def_public_symbols(root)
    for module in manifest.modules:
        name = str(module["name"])
        source = root / str(module["semantic_source"])
        if module["policy"] == "xray_semantic":
            if source.suffix != ".xr":
                errors.append(f"module {name}: xray_semantic owner must be an .xr source")
            elif not re.search(
                r"(?m)^export\s+(?:(?:final|packed)\s+)?"
                r"(?:fn|class|struct|union|interface|enum|type|const|shared)\b",
                source.read_text(encoding="utf-8"),
            ):
                errors.append(
                    f"module {name}: xray_semantic source has no directly exported declaration"
                )
        declared = set(module.get("public_native", ()))
        manual = set(module.get("manual_public_native", ()))
        actual = def_symbols.get(name, set()) | manual
        if declared != actual:
            missing = sorted(actual - declared)
            stale = sorted(declared - actual)
            if missing:
                errors.append(f"module {name}: public_native misses .def symbols: {', '.join(missing)}")
            if stale:
                errors.append(f"module {name}: public_native has stale symbols: {', '.join(stale)}")
        private_sources = module.get("private_native_sources", ())
        if private_sources and not module.get("private_native_reason"):
            errors.append(f"module {name}: private native sources require private_native_reason")
        for pattern in private_sources:
            if not list(root.glob(str(pattern))):
                errors.append(f"module {name}: private native source pattern matches nothing: {pattern}")
        runtime_adapters = module.get("aot_runtime_adapters", ())
        if runtime_adapters and not module.get("aot_runtime_adapter_reason"):
            errors.append(f"module {name}: AOT runtime adapters require a reason")
        if runtime_adapters and not module.get("aot_helper_forbidden"):
            errors.append(
                f"module {name}: AOT runtime adapters are only valid with module helper residue forbidden"
            )
        expected_prefix = f"xrt_{name}_"
        for symbol in runtime_adapters:
            if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", str(symbol)):
                errors.append(f"module {name}: invalid AOT runtime adapter symbol {symbol!r}")
            elif not str(symbol).startswith(expected_prefix):
                errors.append(
                    f"module {name}: AOT runtime adapter {symbol!r} must use {expected_prefix!r}"
                )
    return errors


def check_error_model_policy(root: Path) -> list[str]:
    """Keep the superseded global Result track out of the prelude.

    User and module-defined enums named Result remain ordinary legal ADTs. This
    gate is intentionally limited to compiler/prelude registration surfaces.
    """
    manifest = load_manifest(root)
    governance = manifest.raw.get("governance", {})
    errors: list[str] = []
    if governance.get("error_model") != "enum_value_channel":
        errors.append("governance.error_model must be 'enum_value_channel'")
    if governance.get("failure_as_data") != "domain_adt":
        errors.append("governance.failure_as_data must be 'domain_adt'")

    forbidden = governance.get("forbidden_prelude_symbols", ())
    if not isinstance(forbidden, list) or not forbidden:
        errors.append("governance.forbidden_prelude_symbols must be a non-empty list")
        return errors

    high_risk_sources = (
        "src/base/xglobal_indices.h",
        "src/base/xbuiltin_enum.h",
        "stdlib/prelude/builtin_symbols.def",
        "src/module/xprelude_runtime.c",
        "src/api/xisolate_runtime.c",
        "scripts/gen_api_inventory.py",
    )
    # The canonical registration surfaces must still exist; if one is renamed
    # the policy has to move with it instead of the check quietly skipping it.
    # The scan below is the owning trees, so it already reads every one of them.
    require_files(
        root,
        high_risk_sources,
        errors,
        "prelude registration surface named by the error-model policy is missing",
    )
    scanned = list(repository_text(root))
    for raw_symbol in forbidden:
        symbol = str(raw_symbol)
        type_decl = root / "stdlib/types" / f"{symbol.lower()}.xr"
        if type_decl.exists():
            errors.append(f"forbidden prelude symbol {symbol}: declaration exists: {type_decl}")

        macro = "XR_GLOBAL_VAR_" + re.sub(r"[^A-Za-z0-9]", "_", symbol).upper()
        patterns = (
            re.compile(rf"\b{re.escape(macro)}\b"),
            re.compile(rf'\bXR_BUILTIN_ENUM\s*\(\s*"{re.escape(symbol)}"'),
            re.compile(rf"\b(?:register|make)_prelude_enum(?:_full)?\s*\([^;]*\"{re.escape(symbol)}\"", re.S),
            re.compile(rf"\bPRELUDE_ENUMS\b[^;]*\(\s*\"{re.escape(symbol)}\"", re.S),
        )
        for source, text in scanned:
            if any(pattern.search(text) for pattern in patterns):
                errors.append(f"forbidden prelude symbol {symbol}: registered by {source}")
    return errors


def check_hosted_abi(root: Path) -> list[str]:
    manifest = load_manifest(root)
    errors: list[str] = []
    object_abi = manifest.raw.get("object_abi", {})
    expected_object_abi = {
        "version": 1,
        "value_layout": "include/xray_value_abi.h",
        "object_header": "src/shared/xr_obj_header.h",
        "entry_abi": "XrValue(XrHostedFragmentContext*,XrValue*,uint32_t;signal)",
        "error_channel": "vm_pending_error",
        "ownership": "borrow_args_owned_result",
        "unsupported_policy": "fail_closed",
    }
    for field, expected in expected_object_abi.items():
        if object_abi.get(field) != expected:
            errors.append(f"object_abi.{field} must be {expected!r}")
    canonical_value = root / "include/xray_value_abi.h"
    if not canonical_value.is_file():
        errors.append("hosted object ABI canonical XrValue header is missing")
    else:
        value_text = canonical_value.read_text(encoding="utf-8")
        if value_text.count("typedef struct XrValue") != 1:
            errors.append("include/xray_value_abi.h must contain the sole hosted XrValue typedef")
        if "XR_HOSTED_OBJECT_ABI_VERSION" not in value_text:
            errors.append("canonical XrValue header must expose XR_HOSTED_OBJECT_ABI_VERSION")
    hosted_abi = root / "include/xray_hosted_fragment_abi.h"
    if not hosted_abi.is_file():
        errors.append("canonical hosted-fragment call ABI header is missing")
    else:
        hosted_text = hosted_abi.read_text(encoding="utf-8")
        for required_symbol in (
            "XR_HOSTED_FRAGMENT_ABI_VERSION",
            "XrHostedFragmentContext",
            "XrHostedFragmentSignal",
            "XrHostedFragmentEntry",
        ):
            if required_symbol not in hosted_text:
                errors.append(f"hosted-fragment ABI is missing {required_symbol}")
    # Two consumers are the ABI's published readers: the runtime header and the
    # frontend value type. Both must consume the canonical layout, and no file
    # may restate it -- that is the invariant the old fixed AOT list carried,
    # and it survives the retirement of those headers as a tree-wide scan.
    value_consumers = (
        "include/runtime.h",
        "src/frontend/types/xvalue.h",
    )
    for relative in value_consumers:
        text = (root / relative).read_text(encoding="utf-8")
        if "xray_value_abi.h" not in text:
            errors.append(f"{relative}: must consume canonical xray_value_abi.h")
    duplicated = [
        str(path.relative_to(root))
        for path, text in repository_text(root)
        if re.search(r"typedef\s+struct\s+XrValue\s*\{", text)
        and path != root / "include/xray_value_abi.h"
    ]
    for relative in duplicated:
        errors.append(f"{relative}: duplicates the canonical hosted XrValue layout")
    return errors


def _dynamic_module(item: dict[str, object]) -> str:
    return str(item.get("doc_module") or item.get("namespace") or "")


def check_dynamic(root: Path, require_clean: bool = False) -> tuple[list[str], dict[str, object]]:
    manifest = load_manifest(root)
    policy = manifest.raw.get("dynamic_audit", {})
    migration_modules = set(policy.get("migration_modules", ()))
    allowlist = tuple(manifest.raw.get("dynamic_allowlist", ()))
    allowed: set[str] = set()
    items = dynamic_public_items(root)
    errors: list[str] = []
    debt: list[dict[str, object]] = []
    required = {"symbol", "direction", "domain", "reason", "owner", "review_task"}
    valid_directions = {"input", "output", "field"}
    valid_domains = {"json_document", "json_wire_payload", "explicit_bridge"}
    for index, entry in enumerate(allowlist, 1):
        missing = sorted(required - set(entry))
        symbol = str(entry.get("symbol", ""))
        label = symbol or f"entry {index}"
        if missing:
            errors.append(f"dynamic_allowlist {label}: missing {', '.join(missing)}")
        if not symbol:
            continue
        if symbol in allowed:
            errors.append(f"dynamic_allowlist contains duplicate symbol: {symbol}")
        allowed.add(symbol)
        if entry.get("direction") not in valid_directions:
            errors.append(f"dynamic_allowlist {symbol}: invalid direction {entry.get('direction')!r}")
        if entry.get("domain") not in valid_domains:
            errors.append(f"dynamic_allowlist {symbol}: invalid domain {entry.get('domain')!r}")
        if not str(entry.get("reason", "")).strip():
            errors.append(f"dynamic_allowlist {symbol}: reason must be non-empty")
        if not str(entry.get("owner", "")).strip():
            errors.append(f"dynamic_allowlist {symbol}: owner must be non-empty")
        if not re.fullmatch(r"task-[0-9]+", str(entry.get("review_task", ""))):
            errors.append(f"dynamic_allowlist {symbol}: review_task must be task-<number>")
    for item in items:
        symbol = str(item.get("qualified", ""))
        module = _dynamic_module(item)
        if symbol in allowed:
            continue
        if module in migration_modules:
            debt.append(
                {
                    "module": module,
                    "symbol": symbol,
                    "signature": item.get("signature", ""),
                    "source": item.get("source", ""),
                    "line": item.get("line", 0),
                }
            )
            continue
        errors.append(
            f"unclassified public Json/unknown surface: {module}:{symbol} "
            f"{item.get('signature', '')} ({item.get('source', '')}:{item.get('line', 0)})"
        )
    actual_symbols = {str(item.get("qualified", "")) for item in items}
    for symbol in sorted(allowed - actual_symbols):
        errors.append(f"dynamic_audit.allowed_symbols contains stale symbol: {symbol}")
    if require_clean and debt:
        errors.append(f"dynamic migration debt remains: {len(debt)} public surfaces")
    report = {
        "schema": 1,
        "allowed_count": sum(1 for item in items if str(item.get("qualified", "")) in allowed),
        "allowlist": list(allowlist),
        "migration_debt_count": len(debt),
        "migration_debt": debt,
    }
    return errors, report


CHECKS = {
    "manifest", "semantic", "l2-thinning", "builtin-schema", "l4-quality", "error-model", "hosted-abi",
    "dynamic", "all"
}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--check", choices=sorted(CHECKS), default="all")
    parser.add_argument("--report-json", type=Path)
    parser.add_argument("--require-clean-dynamic", action="store_true")
    args = parser.parse_args()
    root = Path(args.root).resolve()
    errors: list[str] = []
    report: dict[str, object] = {}
    if args.check in {"manifest", "all"}:
        errors.extend(check_manifest(root))
        errors.extend(check_builtin_distribution(root))
    if args.check in {"semantic", "all"}:
        errors.extend(check_semantic_owners(root))
    if args.check in {"l2-thinning", "all"}:
        errors.extend(check_l2_thinning(root))
    if args.check in {"builtin-schema", "all"}:
        errors.extend(check_builtin_schema(root))
    if args.check in {"l4-quality", "all"}:
        errors.extend(check_l4_quality(root))
    if args.check in {"error-model", "all"}:
        errors.extend(check_error_model_policy(root))
    if args.check in {"hosted-abi", "all"}:
        errors.extend(check_hosted_abi(root))
    if args.check in {"dynamic", "all"}:
        dynamic_errors, report = check_dynamic(root, args.require_clean_dynamic)
        errors.extend(dynamic_errors)
    if args.report_json:
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    if errors:
        print("stdlib boundary gate failed:", file=sys.stderr)
        for error in errors:
            print(f"  {error}", file=sys.stderr)
        return 1
    debt_count = int(report.get("migration_debt_count", 0))
    suffix = f"; {debt_count} classified dynamic migration debts" if report else ""
    print(f"OK: stdlib boundary {args.check} governance is source-consistent{suffix}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
