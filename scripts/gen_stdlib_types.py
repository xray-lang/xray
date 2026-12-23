#!/usr/bin/env python3
"""
xray - Lightweight typed scripting with native concurrency
https://www.xray-lang.org

Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
Licensed under the MIT License

gen_stdlib_types.py - Generate analyzer builtin type declarations

KEY CONCEPT:
  Uses stdlib/defs/*.def plus explicitly marked stdlib/types/*.xr compiler
  schemas as the analyzer source for in-tree native and intrinsic modules.
  Exported declarations in pure-Xray stdlib modules are merged only into the
  LSP stdlib table so editor metadata follows migrated modules without
  reintroducing analyzer-level native handles. C annotations are kept only for
  --xrd mode, where third-party native modules can generate declarations from
  their own C source.

  Supports two output modes:
    --embed (default): Generate xanalyzer_builtins_generated.h (for stdlib)
    --xrd <file.c>:    Generate .xrd declaration file (for third-party modules)

USAGE:
  python3 scripts/gen_stdlib_types.py                    # embed mode
  python3 scripts/gen_stdlib_types.py --check            # verify generated header
  python3 scripts/gen_stdlib_types.py --xrd my_db.c      # xrd mode

This ensures type declarations stay in sync with runtime implementations.
"""

import argparse
import copy
import difflib
import hashlib
import re
import sys
from pathlib import Path

# Project root
PROJECT_ROOT = Path(__file__).parent.parent

# Output files (embed mode)
LSP_OUTPUT_FILE = PROJECT_ROOT / "src" / "app" / "lsp" / "xlsp_stdlib_generated.inc.c"
STDLIBGEN_TOOL_DIR = PROJECT_ROOT / "tools" / "stdlibgen"
STDLIB_DIR = PROJECT_ROOT / "stdlib"

# Pattern to match method/function definitions in C
# e.g., XR_DEFINE_BUILTIN(array_push, "push", "(item: T): int", "Push item to end")
# The doc string may use C adjacent-string concatenation across lines;
# _join_adjacent_strings() collapses those before this regex runs.
METHOD_PATTERN = re.compile(
    r'XR_DEFINE_BUILTIN\s*\(\s*'
    r'(\w+)\s*,\s*'           # C function name
    r'"([^"]+)"\s*,\s*'       # Method/function name
    r'"([^"]+)"\s*,\s*'       # Signature
    r'"([^"]+)"\s*\)'         # Documentation
)

# Collapse C adjacent string literals ("a" "b" -> "ab") so that
# multi-line XR_DEFINE_BUILTIN doc strings match METHOD_PATTERN.
_ADJACENT_STR = re.compile(r'"\s*\n?\s*"')


def write_if_changed(path: Path, content: str) -> bool:
    """Write generated metadata only when its bytes actually change."""
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists() and path.read_text(encoding='utf-8') == content:
        return False
    with path.open('w', encoding='utf-8', newline='\n') as handle:
        handle.write(content)
    return True


def _join_adjacent_strings(text: str) -> str:
    return _ADJACENT_STR.sub('', text)

# Pattern to match module-level constants registered at runtime, e.g.
#   xr_module_add_export(isolate, mod, "DEBUG", xr_int(XR_LOG_DEBUG))
#   xr_module_add_export(isolate, mod, "PI",    xr_float(M_PI))
#   xr_module_add_export(isolate, mod, "sep",   xrs_string_value_c(isolate, "/"))
# The constructor (xr_int / xr_float / xr_bool / xrs_string_value_c) is the
# single signal we have for the constant's runtime type — capture it so we
# can synthesise a typed entry in the analyzer table without forcing every
# stdlib module to spell out the type via XR_DEFINE_BUILTIN.
EXPORT_PATTERN = re.compile(
    r'xr_module_add_export\s*\(\s*'
    r'\w+\s*,\s*'                                         # isolate arg
    r'\w+\s*,\s*'                                         # module arg
    r'"([^"]+)"\s*,\s*'                                   # export name
    r'(xr_int|xr_float|xr_bool|xrs_string_value_c)\s*\('  # value constructor
)

# Map runtime constructors to xray surface type names.
EXPORT_TYPE_MAP = {
    'xr_int': 'int',
    'xr_float': 'float',
    'xr_bool': 'bool',
    'xrs_string_value_c': 'string',
}

# Pattern to match type class definitions (for builtin types like Array, String)
TYPE_CLASS_PATTERN = re.compile(
    r'// @type\s+(\w+)'
)

# Pattern to match module declarations
MODULE_PATTERN = re.compile(
    r'// @module\s+(\w+)'
)

# Pattern to match handle type declarations
# e.g., // @handle Connection { const fd: int, const type: string, const tls: bool }
HANDLE_PATTERN = re.compile(
    r'// @handle\s+(\w+)\s*\{([^}]+)\}'
)

# Pattern to parse individual handle fields
HANDLE_FIELD_PATTERN = re.compile(
    r'(const\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*:\s*'
    r'([A-Za-z_][A-Za-z0-9_]*(?:<[^,{}]+>)?\??)'
)

PURE_EXPORT_PATTERN = re.compile(
    r'^(?:export)\s+(?:(?:final|packed|unsafe|nosuspend)\s+)*'
    r'(?:fn|class|struct|union|interface|enum|type|const|shared)\s+'
    r'(?P<name>[A-Za-z_][A-Za-z0-9_]*)',
    re.M,
)
PURE_DOC_PATTERN = re.compile(
    r'^\s*//\s*([A-Za-z_][A-Za-z0-9_]*)(?:<[^>]+>)?\s*(?:-|—|:)\s*(.+)$',
    re.M,
)
PURE_FN_PATTERN = re.compile(
    r'^(?:@[A-Za-z_][^\n]*\n)*(?:export\s+)?(?P<unsafe>unsafe\s+)?(?:nosuspend\s+)?fn\s+'
    r'(?P<name>[A-Za-z_][A-Za-z0-9_]*)(?:<[^>{]+>)?\s*'
    r'(?P<params>\((?:[^(){}]|\([^(){}]*\)|\{\s*\})*\))\s*'
    r'(?:throws\s*\((?P<error>[^(){}\n]+)\)\s*)?'
    r'(?:->\s*(?P<result>[^{\n]+))?\s*\{',
    re.M,
)
PURE_CLASS_PATTERN = re.compile(
    r'^(?:@[A-Za-z_][^\n]*\n)*(?:export\s+)?'
    r'(?:(?:final\s+)?class|(?:packed\s+)?struct|union)\s+'
    r'([A-Za-z_][A-Za-z0-9_]*)(?:<[^>{]+>)?[^\n{]*\{',
    re.M,
)
PURE_ENUM_PATTERN = re.compile(
    r'^(?:@[A-Za-z_][^\n]*\n)*(?:export\s+)?enum\s+'
    r'([A-Za-z_][A-Za-z0-9_]*)(?:<[^>{]+>)?\s*\{',
    re.M,
)
PURE_CLASS_FIELD_PATTERN = re.compile(
    r'^\s+([A-Za-z_][A-Za-z0-9_]*)\s*:\s*([^=\n]+)$',
    re.M,
)
PURE_CONST_PATTERN = re.compile(
    r'^(?:@[A-Za-z_][^\n]*\n)*(?:export\s+)?const\s+'
    r'([A-Za-z_][A-Za-z0-9_]*)\s*(?::\s*([^=\n]+))?\s*=\s*([^\n]+)',
    re.M,
)


def parse_handle_fields(fields_str):
    """Parse handle field declarations."""
    fields = []
    for match in HANDLE_FIELD_PATTERN.finditer(fields_str):
        is_const = match.group(1) is not None
        name = match.group(2)
        type_str = match.group(3)
        fields.append({
            'name': name,
            'type': type_str,
            'is_const': is_const,
        })
    return fields


def split_top_level_commas(text):
    parts = []
    start = 0
    angle = 0
    paren = 0
    for i, ch in enumerate(text):
        if ch == '<':
            angle += 1
        elif ch == '>' and angle > 0:
            angle -= 1
        elif ch == '(':
            paren += 1
        elif ch == ')' and paren > 0:
            paren -= 1
        elif ch == ',' and angle == 0 and paren == 0:
            parts.append(text[start:i].strip())
            start = i + 1
    tail = text[start:].strip()
    if tail:
        parts.append(tail)
    return parts


def normalize_type(type_str):
    t = (type_str or "").strip()
    return t


def normalize_params(params):
    inner = params.strip()
    if inner.startswith('(') and inner.endswith(')'):
        inner = inner[1:-1].strip()
    if not inner:
        return ""

    normalized = []
    for raw in split_top_level_commas(inner):
        if '=' not in raw:
            if ':' in raw:
                name, type_name = raw.split(':', 1)
                normalized.append(f"{name.strip()}: {normalize_type(type_name)}")
            else:
                normalized.append(raw)
            continue
        before_default = raw.split('=', 1)[0].strip()
        if ':' not in before_default:
            normalized.append(before_default)
            continue
        name, type_name = before_default.split(':', 1)
        normalized.append(f"{name.strip()}?: {normalize_type(type_name)}")
    return ", ".join(normalized)


def normalize_function_signature(params, ret_type, error_type=None):
    ret = normalize_type(ret_type) if ret_type else "()"
    effect = f" throws({normalize_type(error_type)})" if error_type else ""
    return f"({normalize_params(params)}){effect}: {ret}"


def infer_const_type(annotation, value):
    if annotation:
        return normalize_type(annotation)
    v = (value or "").strip()
    if v.startswith('"'):
        return "string"
    if re.fullmatch(r'-?(?:0x[0-9A-Fa-f]+|\d+)', v):
        return "i64"
    if re.fullmatch(r'-?\d+\.\d+', v):
        return "f64"
    if v in ("true", "false"):
        return "bool"
    literal = re.fullmatch(r'([A-Z][A-Za-z0-9_]*)\{(?:[^{}]*\})?', v)
    if literal:
        return literal.group(1)
    return "unknown"


def exported_names_from_xray(content):
    return [match.group('name') for match in PURE_EXPORT_PATTERN.finditer(content)]


def doc_map_from_xray(content):
    docs = {}
    for match in PURE_DOC_PATTERN.finditer(content):
        docs.setdefault(match.group(1), match.group(2).strip())
    return docs


def matching_brace_index(content, open_index):
    depth = 0
    for i in range(open_index, len(content)):
        ch = content[i]
        if ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
            if depth == 0:
                return i
    return -1


def parse_pure_class_fields(content, class_match):
    open_index = content.find('{', class_match.end() - 1)
    if open_index < 0:
        return []
    close_index = matching_brace_index(content, open_index)
    if close_index < 0:
        return []
    body = content[open_index + 1:close_index]
    fields = []
    for match in PURE_CLASS_FIELD_PATTERN.finditer(body):
        name = match.group(1)
        if name.startswith('_'):
            continue
        fields.append({
            'name': name,
            'type': normalize_type(match.group(2)),
            'is_const': False,
        })
    return fields


def scan_pure_xray_module(filepath, module_name):
    content = filepath.read_text(encoding='utf-8')
    exports = exported_names_from_xray(content)
    if not exports:
        return None
    exported = set(exports)
    docs = doc_map_from_xray(content)

    functions = {}
    for match in PURE_FN_PATTERN.finditer(content):
        name = match.group('name')
        if name not in exported:
            continue
        unsafe = match.group('unsafe') is not None
        doc = docs.get(name, '')
        functions[name] = {
            'func': name,
            'name': name,
            'signature': normalize_function_signature(
                match.group('params'), match.group('result'), match.group('error')),
            'doc': f"Call inside unsafe {{ }}. {doc}".rstrip() if unsafe else doc,
            'unsafe': unsafe,
        }

    constants = {}
    for match in PURE_CONST_PATTERN.finditer(content):
        name = match.group(1)
        if name not in exported:
            continue
        constants[name] = {
            'name': name,
            'signature': f": {infer_const_type(match.group(2), match.group(3))}",
            'doc': docs.get(name, ''),
        }

    classes = {}
    for match in PURE_CLASS_PATTERN.finditer(content):
        name = match.group(1)
        if name not in exported:
            continue
        classes[name] = {
            'name': name,
            'fields': parse_pure_class_fields(content, match),
            'doc': docs.get(name, 'Class type'),
        }

    enums = {}
    for match in PURE_ENUM_PATTERN.finditer(content):
        name = match.group(1)
        if name not in exported:
            continue
        enums[name] = {
            'name': name,
            'fields': [],
            'doc': docs.get(name, 'Enum type'),
        }

    ordered = {
        'module': module_name,
        'handles': [],
        'methods': [],
        'handle_methods': {},
        'constants': [],
    }
    for name in exports:
        if name in classes:
            ordered['handles'].append(classes[name])
        elif name in enums:
            ordered['handles'].append(enums[name])
        elif name in functions:
            ordered['methods'].append(functions[name])
        elif name in constants:
            ordered['constants'].append(constants[name])

    if not ordered['handles'] and not ordered['methods'] and not ordered['constants']:
        return None
    return ordered


def load_pure_xray_modules():
    """Load exported declarations from pure-Xray stdlib modules."""
    modules = {}
    if not STDLIB_DIR.exists():
        return modules
    for filepath in sorted(STDLIB_DIR.glob("*/*.xr")):
        module_name = filepath.parent.name
        if module_name == "types" or module_name.startswith("_"):
            continue
        if filepath.stem != module_name:
            continue
        mod_data = scan_pure_xray_module(filepath, module_name)
        if mod_data:
            modules[module_name] = mod_data
    return modules


def merge_pure_xray_modules(module_results, pure_modules):
    added = 0
    for mod_name, pure_data in sorted(pure_modules.items()):
        mod_data = module_results.setdefault(mod_name, {
            'handles': [],
            'nominal_structs': [],
            'enums': [],
            'classes': [],
            'methods': [],
            'handle_methods': {},
            'constants': [],
        })
        for key, name_key in (('methods', 'name'), ('constants', 'name'), ('handles', 'name')):
            existing = {item[name_key] for item in mod_data.get(key, [])}
            for item in pure_data.get(key, []):
                if item[name_key] in existing:
                    continue
                mod_data.setdefault(key, []).append(item)
                existing.add(item[name_key])
                added += 1
    return added


def scan_file(filepath):
    """Scan a C file for builtin definitions.

    When a file contains both ``// @module`` and ``// @type`` annotations,
    XR_DEFINE_BUILTIN entries *before* the ``@type`` marker are module-level
    functions, and entries *after* it are instance methods on the type.
    """
    try:
        with open(filepath, 'r', encoding='utf-8') as f:
            content = f.read()
    except Exception as e:
        print(f"Warning: Cannot read {filepath}: {e}", file=sys.stderr)
        return None

    # Collapse C adjacent string literals so multi-line doc strings
    # in XR_DEFINE_BUILTIN are matched by the single-string regex.
    content = _join_adjacent_strings(content)

    result = {
        'type': None,          # @type annotation (for builtin types)
        'module': None,        # @module annotation (for C modules)
        'handles': [],         # @handle annotations
        'methods': [],         # XR_DEFINE_BUILTIN entries (module-level functions)
        'type_methods': [],    # XR_DEFINE_BUILTIN entries after @type (instance methods)
        'handle_methods': {},  # TypeName -> [methods] from "TypeName.method" convention
        'constants': [],       # xr_module_add_export(...) entries (typed constants)
    }

    # Find @type annotation (record position for method splitting)
    type_pos = None
    for match in TYPE_CLASS_PATTERN.finditer(content):
        result['type'] = match.group(1)
        type_pos = match.start()

    # Find @module annotation
    for match in MODULE_PATTERN.finditer(content):
        result['module'] = match.group(1)

    # Find @handle annotations
    for match in HANDLE_PATTERN.finditer(content):
        handle_name = match.group(1)
        fields = parse_handle_fields(match.group(2))
        result['handles'].append({
            'name': handle_name,
            'fields': fields,
        })

    # Find XR_DEFINE_BUILTIN entries.
    # Names containing a dot (e.g. "SqliteDB.exec") denote instance methods
    # on a handle type; they are grouped under handle_methods[TypeName].
    # When both @module and @type are present, entries after @type go into
    # type_methods (instance methods) rather than methods (module functions).
    for match in METHOD_PATTERN.finditer(content):
        func_name, method_name, signature, doc = match.groups()
        if '.' in method_name:
            type_name, meth = method_name.split('.', 1)
            result['handle_methods'].setdefault(type_name, []).append({
                'func': func_name,
                'name': meth,
                'signature': signature,
                'doc': doc,
            })
        else:
            entry = {
                'func': func_name,
                'name': method_name,
                'signature': signature,
                'doc': doc,
            }
            if type_pos is not None and match.start() > type_pos:
                result['type_methods'].append(entry)
            else:
                result['methods'].append(entry)

    # Find xr_module_add_export(...) constant registrations and surface them
    # as analyzer-visible members. These are *not* methods, so signature is
    # stored as ": <type>" (matches the convention already used by hand-
    # maintained entries) and is_method is forced to false at emission time.
    seen = set()
    for match in EXPORT_PATTERN.finditer(content):
        const_name, ctor = match.group(1), match.group(2)
        if const_name in seen:
            continue
        seen.add(const_name)
        const_type = EXPORT_TYPE_MAP.get(ctor)
        if not const_type:
            continue
        result['constants'].append({
            'name': const_name,
            'signature': f": {const_type}",
            # No reliable way to derive a meaningful sentence from C source,
            # so emit an empty doc string — analyzer/LSP behaviour is the
            # same; only the in-IDE hover text is empty.
            'doc': '',
        })

    if (not result['methods'] and not result['type_methods']
            and not result['handles']
            and not result['constants'] and not result['handle_methods']):
        return None

    return result


def load_def_module_methods():
    """Load migrated module functions from stdlib/defs/*.def."""
    sys.path.insert(0, str(STDLIBGEN_TOOL_DIR))
    try:
        from stdlibgen import parse_defs
    except Exception as e:
        raise SystemExit(f"Error: cannot import stdlibgen parser: {e}") from e
    finally:
        try:
            sys.path.remove(str(STDLIBGEN_TOOL_DIR))
        except ValueError:
            pass

    modules = {}
    for entry in parse_defs(PROJECT_ROOT):
        modules.setdefault(entry.module, []).append({
            'func': entry.vm,
            'name': entry.name,
            'signature': entry.signature,
            'doc': entry.doc,
            'is_internal': entry.is_internal,
            'vm_binding': entry.vm_binding,
            'effect': getattr(entry, 'effect', ''),
            'allocation': getattr(entry, 'allocation', ''),
            'return_ownership': getattr(entry, 'return_ownership', ''),
            'semantic_intrinsic': getattr(entry, 'semantic_intrinsic', False),
        })
    return modules


def load_def_module_constants():
    """Load migrated module constants from stdlib/defs/*.def."""
    sys.path.insert(0, str(STDLIBGEN_TOOL_DIR))
    try:
        from stdlibgen import parse_constants
    except Exception as e:
        raise SystemExit(f"Error: cannot import stdlibgen parser: {e}") from e
    finally:
        try:
            sys.path.remove(str(STDLIBGEN_TOOL_DIR))
        except ValueError:
            pass

    modules = {}
    for entry in parse_constants(PROJECT_ROOT):
        modules.setdefault(entry.module, []).append({
            'name': entry.name,
            'signature': entry.signature,
            'doc': entry.doc,
        })
    return modules


def load_def_module_handles():
    """Load migrated handle declarations from stdlib/defs/*.def."""
    sys.path.insert(0, str(STDLIBGEN_TOOL_DIR))
    try:
        from stdlibgen import parse_handles
    except Exception as e:
        raise SystemExit(f"Error: cannot import stdlibgen parser: {e}") from e
    finally:
        try:
            sys.path.remove(str(STDLIBGEN_TOOL_DIR))
        except ValueError:
            pass

    modules = {}
    for entry in parse_handles(PROJECT_ROOT):
        modules.setdefault(entry.module, []).append({
            'name': entry.name,
            'fields': [
                {
                    'name': field.name,
                    'type': field.type,
                    'is_const': field.is_const,
                }
                for field in entry.fields
            ],
        })
    return modules


def load_def_module_nominal_structs():
    """Load nominal struct declarations from stdlib/defs/*.def."""
    sys.path.insert(0, str(STDLIBGEN_TOOL_DIR))
    try:
        from stdlibgen import parse_nominal_structs
    except Exception as e:
        raise SystemExit(f"Error: cannot import stdlibgen parser: {e}") from e
    finally:
        try:
            sys.path.remove(str(STDLIBGEN_TOOL_DIR))
        except ValueError:
            pass

    modules = {}
    for entry in parse_nominal_structs(PROJECT_ROOT):
        modules.setdefault(entry.module, []).append({
            'name': entry.name,
            'doc': entry.doc,
            'fields': [
                {
                    'name': field.name,
                    'type': field.type,
                    'is_const': field.is_const,
                }
                for field in entry.fields
            ],
        })
    return modules


def load_def_module_classes():
    """Load native class declarations from stdlib/defs/*.def.

    `native_class` and `class` differ only in whether the runtime attaches a
    native body; for naming a type inside the module's own .xr source they are
    the same thing, so both kinds land in one list.
    """
    sys.path.insert(0, str(STDLIBGEN_TOOL_DIR))
    try:
        from stdlibgen import parse_classes, parse_native_classes
    except Exception as e:
        raise SystemExit(f"Error: cannot import stdlibgen parser: {e}") from e
    finally:
        try:
            sys.path.remove(str(STDLIBGEN_TOOL_DIR))
        except ValueError:
            pass

    modules = {}
    for entry in list(parse_native_classes(PROJECT_ROOT)) + list(parse_classes(PROJECT_ROOT)):
        modules.setdefault(entry.module, []).append({
            'name': entry.name,
            'is_internal': entry.is_internal,
            'source_wrapper': getattr(entry, 'source_wrapper', ''),
            'source_storage_field': getattr(entry, 'source_storage_field', ''),
        })
    return modules


def load_def_module_enums():
    """Load native module enum declarations from stdlib/defs/*.def."""
    sys.path.insert(0, str(STDLIBGEN_TOOL_DIR))
    try:
        from stdlibgen import parse_enums
    except Exception as e:
        raise SystemExit(f"Error: cannot import stdlibgen parser: {e}") from e
    finally:
        try:
            sys.path.remove(str(STDLIBGEN_TOOL_DIR))
        except ValueError:
            pass

    modules = {}
    for entry in parse_enums(PROJECT_ROOT):
        modules.setdefault(entry.module, []).append({
            'name': entry.name,
            'doc': entry.doc,
            'variants': [
                {'name': variant.name, 'payload_types': list(variant.payload_types)}
                for variant in entry.variants
            ],
        })
    return modules


def load_def_type_methods():
    """Load migrated builtin type methods from stdlib/defs/*.def."""
    sys.path.insert(0, str(STDLIBGEN_TOOL_DIR))
    try:
        from stdlibgen import parse_type_methods
    except Exception as e:
        raise SystemExit(f"Error: cannot import stdlibgen parser: {e}") from e
    finally:
        try:
            sys.path.remove(str(STDLIBGEN_TOOL_DIR))
        except ValueError:
            pass

    types = {}
    for entry in parse_type_methods(PROJECT_ROOT):
        types.setdefault(entry.type_name, []).append({
            'name': entry.name,
            'signature': entry.signature,
            'doc': entry.doc,
            'allocation': getattr(entry, 'allocation', ''),
            'receiver_mode': getattr(entry, 'receiver_mode', 'read'),
        })
    return types


def merge_def_module_methods(module_results, def_methods):
    """Merge .def methods into module declarations."""
    replaced = 0
    added = 0
    for mod_name, methods in sorted(def_methods.items()):
        mod_data = module_results.setdefault(mod_name, {
            'handles': [],
            'nominal_structs': [],
            'enums': [],
            'classes': [],
            'methods': [],
            'handle_methods': {},
            'constants': [],
        })
        by_name = {}
        for idx, method in enumerate(mod_data.get('methods', [])):
            by_name.setdefault(method['name'], idx)
        for method in methods:
            idx = by_name.get(method['name'])
            if idx is None:
                mod_data.setdefault('methods', []).append(method)
                by_name[method['name']] = len(mod_data['methods']) - 1
                added += 1
            else:
                mod_data['methods'][idx] = method
                replaced += 1
    return replaced, added


def merge_def_module_constants(module_results, def_constants):
    """Overlay .def constants onto C-scanned module declarations."""
    replaced = 0
    added = 0
    for mod_name, constants in sorted(def_constants.items()):
        mod_data = module_results.setdefault(mod_name, {
            'handles': [],
            'nominal_structs': [],
            'enums': [],
            'classes': [],
            'methods': [],
            'handle_methods': {},
            'constants': [],
        })
        by_name = {}
        for idx, const in enumerate(mod_data.get('constants', [])):
            by_name.setdefault(const['name'], idx)
        for const in constants:
            idx = by_name.get(const['name'])
            if idx is None:
                mod_data.setdefault('constants', []).append(const)
                by_name[const['name']] = len(mod_data['constants']) - 1
                added += 1
            else:
                mod_data['constants'][idx] = const
                replaced += 1
    return replaced, added


def merge_def_module_handles(module_results, def_handles):
    """Overlay .def handles onto C-scanned module declarations."""
    replaced = 0
    added = 0
    for mod_name, handles in sorted(def_handles.items()):
        mod_data = module_results.setdefault(mod_name, {
            'handles': [],
            'nominal_structs': [],
            'enums': [],
            'classes': [],
            'methods': [],
            'handle_methods': {},
            'constants': [],
        })
        by_name = {}
        for idx, handle in enumerate(mod_data.get('handles', [])):
            by_name.setdefault(handle['name'], idx)
        for handle in handles:
            idx = by_name.get(handle['name'])
            if idx is None:
                mod_data.setdefault('handles', []).append(handle)
                by_name[handle['name']] = len(mod_data['handles']) - 1
                added += 1
            else:
                mod_data['handles'][idx] = handle
                replaced += 1
    return replaced, added


def merge_def_module_nominal_structs(module_results, def_nominal_structs):
    """Overlay .def object-shape declarations onto module metadata."""
    added = 0
    for mod_name, nominal_structs in sorted(def_nominal_structs.items()):
        mod_data = module_results.setdefault(mod_name, {
            'handles': [],
            'nominal_structs': [],
            'enums': [],
            'classes': [],
            'methods': [],
            'handle_methods': {},
            'constants': [],
        })
        existing = {nominal_struct['name'] for nominal_struct in mod_data.get('nominal_structs', [])}
        for nominal_struct in nominal_structs:
            if nominal_struct['name'] in existing:
                raise SystemExit(f"duplicate native object-shape declaration: {mod_name}.{nominal_struct['name']}")
            mod_data.setdefault('nominal_structs', []).append(nominal_struct)
            existing.add(nominal_struct['name'])
            added += 1
    return added


def merge_def_module_enums(module_results, def_enums):
    """Overlay .def enum declarations onto module metadata."""
    added = 0
    for mod_name, enums in sorted(def_enums.items()):
        mod_data = module_results.setdefault(mod_name, {
            'handles': [],
            'nominal_structs': [],
            'enums': [],
            'classes': [],
            'methods': [],
            'handle_methods': {},
            'constants': [],
        })
        existing = {enum['name'] for enum in mod_data.get('enums', [])}
        for enum in enums:
            if enum['name'] in existing:
                raise SystemExit(f"duplicate native enum declaration: {mod_name}.{enum['name']}")
            mod_data.setdefault('enums', []).append(enum)
            existing.add(enum['name'])
            added += 1
    return added


def merge_def_module_classes(module_results, def_classes):
    """Overlay .def native class declarations onto module metadata."""
    added = 0
    for mod_name, classes in sorted(def_classes.items()):
        mod_data = module_results.setdefault(mod_name, {
            'handles': [],
            'nominal_structs': [],
            'enums': [],
            'classes': [],
            'methods': [],
            'handle_methods': {},
            'constants': [],
        })
        existing = {class_decl['name'] for class_decl in mod_data.get('classes', [])}
        for class_decl in classes:
            if class_decl['name'] in existing:
                raise SystemExit(f"duplicate native class declaration: {mod_name}.{class_decl['name']}")
            mod_data.setdefault('classes', []).append(class_decl)
            existing.add(class_decl['name'])
            added += 1
    return added


def merge_def_type_methods(type_results, def_type_methods):
    """Overlay .def type methods onto C-scanned builtin type declarations."""
    replaced = 0
    added = 0
    for type_name, methods in sorted(def_type_methods.items()):
        current = type_results.setdefault(type_name, [])
        by_name = {}
        for idx, method in enumerate(current):
            by_name.setdefault(method['name'], idx)
        for method in methods:
            idx = by_name.get(method['name'])
            if idx is None:
                current.append(method)
                by_name[method['name']] = len(current) - 1
                added += 1
            else:
                current[idx] = method
                replaced += 1
    return replaced, added


def c_string(value):
    """Escape a Python string as a C string literal body."""
    if value is None:
        value = ""
    return (str(value)
            .replace('\\', '\\\\')
            .replace('"', '\\"')
            .replace('\n', '\\n')
            .replace('\r', '\\r')
            .replace('\t', '\\t'))


def stable_enum_layout_id(module_name, enum):
    """Mirror xr_enum_layout_nominal_id for analyzer/runtime parity."""
    mask = (1 << 64) - 1

    def byte(hash_value, value):
        return ((hash_value ^ value) * 1099511628211) & mask

    def u32(hash_value, value):
        for shift in (24, 16, 8, 0):
            hash_value = byte(hash_value, (value >> shift) & 0xff)
        return hash_value

    def string(hash_value, value):
        encoded = value.encode('utf-8')
        hash_value = u32(hash_value, len(encoded))
        for item in encoded:
            hash_value = byte(hash_value, item)
        return hash_value

    hash_value = 1469598103934665603
    hash_value = string(hash_value, 'xray.enum.nominal.v1')
    hash_value = string(hash_value, module_name)
    hash_value = string(hash_value, enum['name'])
    hash_value = u32(hash_value, len(enum['variants']))
    for variant in enum['variants']:
        hash_value = string(hash_value, variant['name'])
        hash_value = u32(hash_value, len(variant.get('payload_types', [])))

    hash_value ^= hash_value >> 30
    hash_value = (hash_value * 0xbf58476d1ce4e5b9) & mask
    hash_value ^= hash_value >> 27
    hash_value = (hash_value * 0x94d049bb133111eb) & mask
    hash_value ^= hash_value >> 31
    return (hash_value & 0xffffffff) | 0x80000000


def c_ident(value):
    """Return a stable C identifier fragment for generated symbol names."""
    ident = re.sub(r'[^0-9A-Za-z_]', '_', value).lower()
    if not ident:
        return "unnamed"
    if ident[0].isdigit():
        ident = "_" + ident
    return ident


def c_module_ident(value):
    """Preserve existing module symbol spelling while mangling owner/name paths."""
    ident = re.sub(r'[^0-9A-Za-z_]', '_', value)
    if not ident:
        return "unnamed"
    if ident[0].isdigit():
        ident = "_" + ident
    return ident


def lsp_signature(signature):
    """Convert analyzer/member signatures to the display form LSP expects."""
    sig = (signature or "").strip()
    if not sig:
        return ""
    if sig.startswith(":"):
        return sig[1:].strip()
    if sig.startswith("fn"):
        return sig
    if sig.startswith("("):
        return "fn" + sig
    return sig


def lsp_kind_for_member(member):
    signature = (member.get('signature') or "").strip()
    if member.get('is_method'):
        return "XLSP_SYM_FUNCTION"
    if signature.startswith(":"):
        return "XLSP_SYM_CONSTANT"
    if '(' in signature:
        return "XLSP_SYM_FUNCTION"
    return "XLSP_SYM_PROPERTY"


def _effect_body(member):
    raw = (member.get('effect') or '').strip()
    if raw.startswith('@errors(') and raw.endswith(')'):
        raw = raw[len('@errors('):-1].strip()
    if raw.startswith('errors(') and raw.endswith(')'):
        raw = raw[len('errors('):-1].strip()
    return raw


def effect_error_refs(member):
    raw = _effect_body(member)
    if not raw or raw == 'nothrow':
        return []
    return [part.strip() for part in split_top_level_commas(raw) if part.strip()]


def effect_is_nothrow(member):
    """A member explicitly declared `nothrow` proves NO_THROW; the analyzer's
    throw-effect bit is NO_THROW instead of the fail-closed MAY_THROW default."""
    return _effect_body(member) == 'nothrow'


def effect_contract_init(member, error_var=None, error_count=0):
    """C initializer for XaEffectContract, mirroring the type-method path:
    an explicit `nothrow` emits XA_EFFECT_CONTRACT_NOTHROW, an error list emits
    XA_EFFECT_CONTRACT_ERRORS, and anything else stays MISSING (fail-closed)."""
    if error_var:
        return f"{{XA_EFFECT_CONTRACT_ERRORS, {error_var}, {error_count}}}"
    if effect_is_nothrow(member):
        return "{XA_EFFECT_CONTRACT_NOTHROW, NULL, 0}"
    return "{0}"


def allocation_contract_init(member):
    value = (member.get('allocation') or '').strip()
    if value == 'no_heap':
        return 'XA_ALLOCATION_CONTRACT_NO_HEAP'
    if value == 'may_heap':
        return 'XA_ALLOCATION_CONTRACT_MAY_HEAP'
    return 'XA_ALLOCATION_CONTRACT_MISSING'


def return_ownership_contract_init(member):
    value = (member.get('return_ownership') or '').strip()
    if value == 'fresh':
        return 'XA_BUILTIN_RETURN_FRESH'
    if value == 'borrowed_static':
        return 'XA_BUILTIN_RETURN_BORROWED_STATIC'
    match = re.fullmatch(r'borrowed_param:([0-9]+)', value)
    if match:
        return f'XA_BUILTIN_RETURN_BORROWED_PARAM_{match.group(1)}'
    return 'XA_BUILTIN_RETURN_UNKNOWN'


def receiver_mode_contract_init(member):
    value = (member.get('receiver_mode') or 'read').strip()
    modes = {
        'read': 'XR_PARAM_READ',
        'ref': 'XR_PARAM_REF',
        'move': 'XR_PARAM_MOVE',
    }
    try:
        return modes[value]
    except KeyError as exc:
        raise SystemExit(f"unsupported builtin receiver mode: {value}") from exc


def generate_header(type_results, module_results):
    """Generate the embedded header file content."""
    lines = [
        "/*",
        " * AUTO-GENERATED FILE - DO NOT EDIT",
        " * Generated by scripts/gen_stdlib_types.py",
        " * Sources: stdlib definition files and compiler schemas",
        " *",
        " * xanalyzer_builtins_generated.h - Generated builtin type declarations",
        " */",
        "",
        "#ifndef XANALYZER_BUILTINS_GENERATED_H",
        "#define XANALYZER_BUILTINS_GENERATED_H",
        "",
        "#include \"xanalyzer_builtins.h\"",
        "",
        "/* clang-format off */",
        "",
    ]

    # Builtin type members (Array, String, etc.)
    if type_results:
        lines.append("// ======== Builtin Type Members ========")
        lines.append("")
        for type_name, methods in sorted(type_results.items()):
            if not methods:
                continue
            lines.append(f"// {type_name} methods")
            lines.append(f"static const XaBuiltinMember g_gen_{type_name.lower()}_members[] = {{")
            for m in methods:
                is_method = "true" if '(' in m['signature'] else "false"
                allocation = allocation_contract_init(m)
                receiver_mode = receiver_mode_contract_init(m)
                return_ownership = return_ownership_contract_init(m)
                lines.append(
                    f'    {{"{c_string(m["name"])}", "{c_string(m["signature"])}", '
                    f'"{c_string(m["doc"])}", {is_method}, false, false, false, false, '
                    f'{{0}}, {allocation}, {receiver_mode}, {return_ownership}}},')
            lines.append("};")
            lines.append(f"#define GEN_{type_name.upper()}_MEMBER_COUNT {len(methods)}")
            lines.append("")

    # C module declarations (net, ws, http, etc.)
    if module_results:
        lines.append("// ======== C Module Declarations ========")
        lines.append("")

        for mod_name, mod_data in sorted(module_results.items()):
            mod_ident = c_module_ident(mod_name)
            mod_macro = mod_ident.upper()
            # Handle types
            for handle in mod_data.get('handles', []):
                var_name = f"g_gen_{mod_ident}_{handle['name'].lower()}_fields"
                lines.append(f"// {mod_name}.{handle['name']} handle fields")
                lines.append(f"static const XaBuiltinHandleField {var_name}[] = {{")
                for f in handle['fields']:
                    is_const = "true" if f['is_const'] else "false"
                    lines.append(
                        f'    {{"{c_string(f["name"])}", "{c_string(f["type"])}", '
                        f'{is_const}}},')
                lines.append("};")
                lines.append("")

            # Handle array
            if mod_data.get('handles'):
                lines.append(f"static const XaBuiltinHandle g_gen_{mod_ident}_handles[] = {{")
                for handle in mod_data['handles']:
                    var_name = f"g_gen_{mod_ident}_{handle['name'].lower()}_fields"
                    lines.append(
                        f'    {{"{c_string(handle["name"])}", {var_name}, '
                        f'{len(handle["fields"])}, NULL, 0}},')
                lines.append("};")
                lines.append(f"#define GEN_{mod_macro}_HANDLE_COUNT {len(mod_data['handles'])}")
                lines.append("")

            # Nominal structs returned by compiler-owned module functions.
            for nominal_struct in mod_data.get('nominal_structs', []):
                field_var = f"g_gen_{mod_ident}_{nominal_struct['name'].lower()}_struct_fields"
                lines.append(f"// {mod_name}.{nominal_struct['name']} struct fields")
                lines.append(f"static const XaBuiltinStructField {field_var}[] = {{")
                for field in nominal_struct['fields']:
                    lines.append(
                        f'    {{"{c_string(field["name"])}", "{c_string(field["type"])}"}},'
                    )
                lines.append("};")
                lines.append("")
            if mod_data.get('nominal_structs'):
                lines.append(f"static const XaBuiltinNominalStruct g_gen_{mod_ident}_nominal_structs[] = {{")
                for nominal_struct in mod_data['nominal_structs']:
                    field_var = f"g_gen_{mod_ident}_{nominal_struct['name'].lower()}_struct_fields"
                    lines.append(
                        f'    {{"{c_string(nominal_struct["name"])}", "{c_string(nominal_struct["doc"])}", '
                        f'{field_var}, {len(nominal_struct["fields"])}}},'
                    )
                lines.append("};")
                lines.append(f"#define GEN_{mod_macro}_NOMINAL_STRUCT_COUNT {len(mod_data['nominal_structs'])}")
                lines.append("")

            # Module-scoped enum declarations. Payload types are kept as
            # declaration strings and parsed by the analyzer on import.
            for enum in mod_data.get('enums', []):
                prefix = f"g_gen_{mod_ident}_{enum['name'].lower()}"
                for index, variant in enumerate(enum['variants']):
                    payload_types = variant.get('payload_types', [])
                    if not payload_types:
                        continue
                    payload_var = f"{prefix}_variant_{index}_payloads"
                    lines.append(f"static const char *const {payload_var}[] = {{")
                    for payload_type in payload_types:
                        lines.append(f'    "{c_string(payload_type)}",')
                    lines.append("};")
                    lines.append("")
                variants_var = f"{prefix}_variants"
                lines.append(f"static const XaBuiltinEnumVariant {variants_var}[] = {{")
                for index, variant in enumerate(enum['variants']):
                    payload_types = variant.get('payload_types', [])
                    payload_ref = f"{prefix}_variant_{index}_payloads" if payload_types else "NULL"
                    lines.append(
                        f'    {{"{c_string(variant["name"])}", {payload_ref}, '
                        f'{len(payload_types)}}},'
                    )
                lines.append("};")
                lines.append("")
            if mod_data.get('enums'):
                lines.append(f"static const XaBuiltinEnum g_gen_{mod_ident}_enums[] = {{")
                for enum in mod_data['enums']:
                    variants_var = f"g_gen_{mod_ident}_{enum['name'].lower()}_variants"
                    lines.append(
                        f'    {{"{c_string(enum["name"])}", "{c_string(enum["doc"])}", '
                        f'{variants_var}, {len(enum["variants"])}, '
                        f'UINT32_C({stable_enum_layout_id(mod_name, enum)})}},'
                    )
                lines.append("};")
                lines.append(f"#define GEN_{mod_macro}_ENUM_COUNT {len(mod_data['enums'])}")
                lines.append("")

            # Native classes. Only the name travels: it is what lets the
            # module's own .xr body name the type. Internal classes are emitted
            # too -- the analyzer registers them unexported.
            if mod_data.get('classes'):
                lines.append(f"static const XaBuiltinClass g_gen_{mod_ident}_classes[] = {{")
                for class_decl in mod_data['classes']:
                    internal = "true" if class_decl.get("is_internal") else "false"
                    lines.append(
                        f'    {{"{c_string(class_decl["name"])}", {internal}, '
                        f'"{c_string(class_decl.get("source_wrapper", ""))}", '
                        f'"{c_string(class_decl.get("source_storage_field", ""))}"}},'
                    )
                lines.append("};")
                lines.append(f"#define GEN_{mod_macro}_CLASS_COUNT {len(mod_data['classes'])}")
                lines.append("")

            # Function declarations.
            #
            # Methods (functions with signatures) come first, followed by
            # typed constants surfaced from xr_module_add_export(). Both
            # share the XaBuiltinMember table so the analyzer / LSP can
            # resolve `mod.foo` uniformly regardless of whether `foo` is a
            # callable or a constant. The is_method bit is what drives the
            # downstream behavioural fork.
            method_entries = list(mod_data.get('methods', []))
            constant_entries = list(mod_data.get('constants', []))
            total = len(method_entries) + len(constant_entries)
            if total > 0:
                method_effect_vars = {}
                for idx, m in enumerate(method_entries):
                    errors = effect_error_refs(m)
                    if not errors:
                        continue
                    var_name = f"g_gen_{mod_ident}_{c_ident(m['name'])}_{idx}_errors"
                    method_effect_vars[idx] = (var_name, errors)
                    lines.append(f"static const char *{var_name}[] = {{")
                    for error_ref in errors:
                        lines.append(f'    "{c_string(error_ref)}",')
                    lines.append("};")
                    lines.append("")
                lines.append(f"// {mod_name} module functions")
                lines.append(f"static const XaBuiltinMember g_gen_{mod_ident}_functions[] = {{")
                for idx, m in enumerate(method_entries):
                    is_method = "true" if '(' in m['signature'] else "false"
                    is_yieldable = "true" if m.get("vm_binding") == "yieldable" else "false"
                    effect = method_effect_vars.get(idx)
                    if effect:
                        var_name, errors = effect
                        effect_init = effect_contract_init(m, var_name, len(errors))
                    else:
                        effect_init = effect_contract_init(m)
                    allocation = allocation_contract_init(m)
                    receiver_mode = receiver_mode_contract_init(m)
                    return_ownership = return_ownership_contract_init(m)
                    lines.append(
                        f'    {{"{c_string(m["name"])}", "{c_string(m["signature"])}", '
                        f'"{c_string(m["doc"])}", {is_method}, false, '
                        f'{"true" if m.get("is_internal") else "false"}, '
                        f'{"true" if m.get("semantic_intrinsic") else "false"}, '
                        f'{is_yieldable}, {effect_init}, {allocation}, {receiver_mode}, '
                        f'{return_ownership}}},')
                if constant_entries:
                    lines.append(f"    // Module constants (is_method=false)")
                    for c in constant_entries:
                        lines.append(
                            f'    {{"{c_string(c["name"])}", "{c_string(c["signature"])}", '
                            f'"{c_string(c["doc"])}", false, false, false, false, false, '
                            f'{{0}}, XA_ALLOCATION_CONTRACT_MISSING, XR_PARAM_READ, '
                            f'XA_BUILTIN_RETURN_UNKNOWN}},')
                lines.append("};")
                lines.append(f"#define GEN_{mod_macro}_FUNCTION_COUNT {total}")
                lines.append("")

        # Module registry
        lines.append("// Module registry")
        lines.append("static const XaBuiltinModule g_gen_builtin_modules[] = {")
        for mod_name, mod_data in sorted(module_results.items()):
            mod_ident = c_module_ident(mod_name)
            mod_macro = mod_ident.upper()
            # A module emits a function table when it has methods OR typed
            # constants; constants alone are enough to need a non-NULL slot.
            has_function_slot = bool(mod_data.get('methods') or mod_data.get('constants'))
            func_ref = f"g_gen_{mod_ident}_functions" if has_function_slot else "NULL"
            func_count = f"GEN_{mod_macro}_FUNCTION_COUNT" if has_function_slot else "0"
            handle_ref = f"g_gen_{mod_ident}_handles" if mod_data.get('handles') else "NULL"
            handle_count = f"GEN_{mod_macro}_HANDLE_COUNT" if mod_data.get('handles') else "0"
            nominal_struct_ref = f"g_gen_{mod_ident}_nominal_structs" if mod_data.get('nominal_structs') else "NULL"
            nominal_struct_count = f"GEN_{mod_macro}_NOMINAL_STRUCT_COUNT" if mod_data.get('nominal_structs') else "0"
            enum_ref = f"g_gen_{mod_ident}_enums" if mod_data.get('enums') else "NULL"
            enum_count = f"GEN_{mod_macro}_ENUM_COUNT" if mod_data.get('enums') else "0"
            class_ref = f"g_gen_{mod_ident}_classes" if mod_data.get('classes') else "NULL"
            class_count = f"GEN_{mod_macro}_CLASS_COUNT" if mod_data.get('classes') else "0"
            lines.append(
                f'    {{"{c_string(mod_name)}", {func_ref}, {func_count}, '
                f'{handle_ref}, {handle_count}, {nominal_struct_ref}, {nominal_struct_count}, '
                f'{enum_ref}, {enum_count}, {class_ref}, {class_count}}},')
        lines.append("};")
        lines.append(f"#define GEN_BUILTIN_MODULE_COUNT {len(module_results)}")
        lines.append("")

    lines.append("/* clang-format on */")
    lines.append("")
    lines.append("#endif  // XANALYZER_BUILTINS_GENERATED_H")
    lines.append("")

    return "\n".join(lines)


def generate_lsp_include(module_results):
    """Generate LSP stdlib module declarations from the same module metadata."""
    lines = [
        "/*",
        " * AUTO-GENERATED FILE - DO NOT EDIT",
        " * Generated by scripts/gen_stdlib_types.py",
        " * Sources: stdlib definition files and compiler schemas",
        " *",
        " * xlsp_stdlib_generated.inc.c - Generated LSP stdlib declarations",
        " */",
        "",
        "/* clang-format off */",
        "",
    ]

    emitted_modules = []
    for mod_name, mod_data in sorted(module_results.items()):
        symbols = []
        for m in mod_data.get('methods', []):
            if m.get('is_internal'):
                continue
            entry = dict(m)
            entry['is_method'] = True
            symbols.append(entry)
        for c in mod_data.get('constants', []):
            entry = dict(c)
            entry['is_method'] = False
            symbols.append(entry)
        for handle in mod_data.get('handles', []):
            symbols.append({
                'name': handle['name'],
                'signature': f"type {handle['name']}",
                'doc': handle.get('doc') or "Native handle type",
                'lsp_kind': "XLSP_SYM_CLASS",
            })
        for nominal_struct in mod_data.get('nominal_structs', []):
            fields = ", ".join(
                f"{field['name']}: {field['type']}" for field in nominal_struct.get('fields', [])
            )
            symbols.append({
                'name': nominal_struct['name'],
                'signature': f"struct {nominal_struct['name']} {{ {fields} }}",
                'doc': nominal_struct.get('doc') or "Nominal struct",
                'lsp_kind': "XLSP_SYM_CLASS",
            })
        for enum in mod_data.get('enums', []):
            symbols.append({
                'name': enum['name'],
                'signature': f"enum {enum['name']}",
                'doc': enum.get('doc') or "Native enum type",
                'lsp_kind': "XLSP_SYM_CLASS",
            })

        if not symbols:
            continue

        mod_ident = c_ident(mod_name)
        array_name = f"g_xlsp_stdlib_{mod_ident}_symbols"
        count_name = f"GEN_XLSP_STDLIB_{mod_ident.upper()}_SYMBOL_COUNT"
        lines.append(f"// {mod_name} module symbols")
        lines.append(f"static const XlspSymbolInfo {array_name}[] = {{")
        for sym in symbols:
            kind = sym.get('lsp_kind') or lsp_kind_for_member(sym)
            sig = lsp_signature(sym.get('signature'))
            doc = sym.get('doc') or ""
            lines.append(
                f'    {{"{c_string(sym["name"])}", {kind}, "{c_string(sig)}", '
                f'"{c_string(doc)}", NULL, 0}},')
        lines.append("};")
        lines.append(f"#define {count_name} {len(symbols)}")
        lines.append("")
        emitted_modules.append((mod_name, array_name, count_name))

    lines.append("static const XlspModuleInfo g_xlsp_stdlib_modules[] = {")
    for mod_name, array_name, count_name in emitted_modules:
        module_doc = f"{mod_name} standard library module"
        lines.append(
            f'    {{"{c_string(mod_name)}", "{c_string(module_doc)}", '
            f'{array_name}, {count_name}}},')
    lines.append("};")
    lines.append("static const int g_xlsp_stdlib_module_count =")
    lines.append("    sizeof(g_xlsp_stdlib_modules) / sizeof(g_xlsp_stdlib_modules[0]);")
    lines.append("")
    lines.append("/* clang-format on */")
    lines.append("")
    return "\n".join(lines)


def generate_xrd(mod_data):
    """Generate .xrd declaration file content."""
    lines = []
    mod_name = mod_data.get('module', 'unknown')
    lines.append(f"// {mod_name}.xrd (auto-generated from C source by gen_stdlib_types.py)")
    lines.append("")

    # Handle types
    for handle in mod_data.get('handles', []):
        fields_str = ", ".join(
            f"{'const ' if f['is_const'] else ''}{f['name']}: {f['type']}"
            for f in handle['fields']
        )
        lines.append(f"type {handle['name']} = {{ {fields_str} }}")
    if mod_data.get('handles'):
        lines.append("")

    # Functions
    for m in mod_data.get('methods', []):
        prefix = "unsafe fn" if m.get('unsafe') else "fn"
        lines.append(f"export {prefix} {m['name']}{m['signature']}")

    # Typed constants (registered via xr_module_add_export at runtime).
    # Surface as `export const NAME: type` in the .xrd so downstream
    # tooling (analyzer / LSP / docs generator) sees them as values
    # rather than callables.
    for c in mod_data.get('constants', []):
        # signature is stored as ": type"; strip the leading ": " to
        # produce a clean `: type` annotation in the output.
        type_name = c['signature'].lstrip(': ').strip()
        lines.append(f"export const {c['name']}: {type_name}")

    # Handle instance methods (from "TypeName.method" convention)
    handle_methods = mod_data.get('handle_methods', {})
    if handle_methods:
        lines.append("")
        for type_name in sorted(handle_methods.keys()):
            for m in handle_methods[type_name]:
                lines.append(f"fn {type_name}.{m['name']}{m['signature']}")

    lines.append("")
    return "\n".join(lines)


def check_file(path, content, label):
    if not path.exists():
        print(f"missing generated {label}: {path}", file=sys.stderr)
        return 1
    current = path.read_text(encoding='utf-8')
    if current == content:
        return 0
    print(f"stale generated {label}: {path}", file=sys.stderr)
    diff = difflib.unified_diff(
        current.splitlines(),
        content.splitlines(),
        fromfile=str(path),
        tofile=f"{path} (regenerated)",
        lineterm="",
    )
    for line in list(diff)[:160]:
        print(line, file=sys.stderr)
    return 1


def check_outputs(lsp_content):
    return check_file(LSP_OUTPUT_FILE, lsp_content, "LSP stdlib table")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--xrd", metavar="FILE", help="generate .xrd declarations from one C file")
    parser.add_argument("--check", action="store_true", help="verify generated embed header is current")
    args = parser.parse_args()

    # --xrd mode: generate .xrd from a single C file
    if args.xrd:
        if args.check:
            print("Error: --check is only valid in embed mode", file=sys.stderr)
            return 1
        filepath = Path(args.xrd)
        if not filepath.exists():
            print(f"Error: File not found: {filepath}", file=sys.stderr)
            return 1

        result = scan_file(filepath)
        if not result:
            print(f"Error: No XR_DEFINE_BUILTIN or xr_module_add_export found "
                  f"in {filepath}", file=sys.stderr)
            return 1

        mod_data = {
            'module': result['module'] or filepath.stem,
            'handles': result['handles'],
            'methods': result['methods'],
            'handle_methods': result['handle_methods'],
            'constants': result['constants'],
        }
        print(generate_xrd(mod_data))
        return 0

    # --embed mode (default): generate in-tree stdlib metadata from declarations.
    print("Loading stdlib definitions and compiler schemas...", file=sys.stderr)

    type_results = {}    # type_name -> [methods]
    module_results = {}  # .def-backed module_name -> {handles, methods}

    def_methods = load_def_module_methods()
    replaced, added = merge_def_module_methods(module_results, def_methods)
    def_constants = load_def_module_constants()
    const_replaced, const_added = merge_def_module_constants(module_results, def_constants)
    def_handles = load_def_module_handles()
    handle_replaced, handle_added = merge_def_module_handles(module_results, def_handles)
    nominal_struct_added = merge_def_module_nominal_structs(module_results, load_def_module_nominal_structs())
    enum_added = merge_def_module_enums(module_results, load_def_module_enums())
    class_added = merge_def_module_classes(module_results, load_def_module_classes())
    def_type_methods = load_def_type_methods()
    type_method_replaced, type_method_added = merge_def_type_methods(
        type_results, def_type_methods
    )

    lsp_module_results = copy.deepcopy(module_results)
    pure_modules = load_pure_xray_modules()
    pure_added = merge_pure_xray_modules(lsp_module_results, pure_modules)

    total_types = len(type_results)
    total_modules = len(module_results)
    total_methods = sum(len(m) for m in type_results.values())
    total_functions = sum(len(m['methods']) for m in module_results.values())
    total_constants = sum(len(m.get('constants', [])) for m in module_results.values())

    print(f"\nTotal: {total_methods} type methods across {total_types} types, "
          f"{total_functions} module functions and {total_constants} constants "
          f"across {total_modules} modules", file=sys.stderr)
    print(f"Def module methods: {added} functions loaded "
          f"({replaced} overload rows folded) from stdlib/defs/*.def", file=sys.stderr)
    print(f"Def constants: {const_added} constants loaded "
          f"({const_replaced} replaced) from stdlib/defs/*.def", file=sys.stderr)
    print(f"Def handles: {handle_added} handles loaded "
          f"({handle_replaced} replaced) from stdlib/defs/*.def", file=sys.stderr)
    print(f"Declarative nominal structs: {nominal_struct_added} nominal structs loaded", file=sys.stderr)
    print(f"Declarative enums: {enum_added} enums loaded", file=sys.stderr)
    print(f"Def classes: {class_added} native classes loaded from stdlib/defs/*.def", file=sys.stderr)
    print(f"Declarative type methods: {type_method_added} methods loaded "
          f"({type_method_replaced} replaced)", file=sys.stderr)
    print(f"Pure-Xray modules: {pure_added} exported symbols loaded "
          f"from stdlib/*/*.xr", file=sys.stderr)

    # Generate embed outputs
    lsp_content = generate_lsp_include(lsp_module_results)

    if args.check:
        return check_outputs(lsp_content)

    # Write outputs
    write_if_changed(LSP_OUTPUT_FILE, lsp_content)

    print(f"Generated: {LSP_OUTPUT_FILE}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
