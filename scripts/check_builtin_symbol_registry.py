#!/usr/bin/env python3
"""Built-in symbol registry gate.

The registry combines builtin_symbols.def and the source-defined TestFailure
and TaskFailures.

The specification's built-in symbol registry (§2.2.1, both languages) is generated
from the registry: ``--write`` writes it, and the check fails when the checked-in
tables differ. Every symbol of the registry has a program in the catalogue
``tests/fixtures/lir_cli/builtin_symbols``, which states whether the compiler knows
the name yet; a program carries the lowercase name of its symbol.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import builtin_symbols  # noqa: E402

SPEC_SECTION = "spec/source/sections/003-2-type-system.md"
PROGRAMS = "tests/fixtures/lir_cli/builtin_symbols"

BEGIN = "<!-- xr-builtin-registry:begin -->"
END = "<!-- xr-builtin-registry:end -->"

HEADINGS = {
    "cn": {
        "title": "#### 2.2.1 内置符号登记表",
        "lead": (
            "下表根据 `stdlib/prelude/builtin_symbols.def`、`stdlib/prelude/test_failure.xr` 和 `stdlib/prelude/task_failures.xr` 生成，列出无需 import 即可命名的符号。"
            "表外的大写名字必须来自 import 或用户声明。"
        ),
        "types": "**内置类型**",
        "enums": "**内置 enum**",
        "ifaces": "**内置约束接口**",
        "predicates": "**内置约束谓词**",
        "hints": "**故意不提供的名字**",
        "col_symbol": "符号",
        "col_kind": "构造",
        "col_variants": "变体",
        "col_hint": "诊断提示（编译器原文）",
        "prelude": "prelude",
        "resolver": "解析器内建",
    },
    "en": {
        "title": "#### 2.2.1 Built-in symbol registry",
        "lead": (
            "This table lists names available without an import. It is generated from "
            "`stdlib/prelude/builtin_symbols.def`, `stdlib/prelude/test_failure.xr` and `stdlib/prelude/task_failures.xr`. "
            "Any other capitalized name comes from an import or a user declaration."
        ),
        "types": "**Built-in types**",
        "enums": "**Built-in enums**",
        "ifaces": "**Built-in constraint interfaces**",
        "predicates": "**Built-in constraint predicates**",
        "hints": "**Deliberately absent names**",
        "col_symbol": "Symbol",
        "col_kind": "Construction",
        "col_variants": "Variants",
        "col_hint": "Diagnostic hint",
        "prelude": "prelude",
        "resolver": "resolver built-in",
    },
}

def spec_path(root: Path) -> Path:
    return root / SPEC_SECTION


def render_registry(registry: builtin_symbols.Registry, lang: str) -> str:
    t = HEADINGS[lang]
    lines: list[str] = [BEGIN, "", t["title"], "", t["lead"], "", t["types"], ""]
    lines.append(f'| {t["col_symbol"]} | {t["col_kind"]} |')
    lines.append("|--|--|")
    for symbol in sorted(
        registry.by_category("prelude_type")
        + registry.by_category("type")
        + registry.by_category("namespace_type"),
        key=lambda s: s.name,
    ):
        kind = t["prelude"] if symbol.category == "prelude_type" else t["resolver"]
        lines.append(f"| `{symbol.spelling}` | {kind} |")

    lines += ["", t["enums"], ""]
    lines.append(f'| {t["col_symbol"]} | {t["col_variants"]} |')
    lines.append("|--|--|")
    for symbol in registry.by_category("enum"):
        variants = " \\| ".join(f"`{name}`" for name, _payload in symbol.variants)
        lines.append(f"| `{symbol.spelling}` | {variants} |")

    lines += ["", t["ifaces"], ""]
    lines.append(f'| {t["col_symbol"]} |')
    lines.append("|--|")
    for symbol in sorted(registry.by_category("interface"), key=lambda s: s.name):
        lines.append(f"| `{symbol.spelling}` |")

    lines += ["", t["predicates"], ""]
    lines.append(f'| {t["col_symbol"]} |')
    lines.append("|--|")
    for symbol in sorted(registry.by_category("predicate"), key=lambda s: s.name):
        lines.append(f"| `{symbol.spelling}` |")

    lines += ["", t["hints"], ""]
    lines.append(f'| {t["col_symbol"]} | {t["col_hint"]} |')
    lines.append("|--|--|")
    for symbol in registry.by_category("hint"):
        lines.append(f"| `{symbol.name}` | {symbol.hint} |")

    lines += ["", END]
    return "\n".join(lines)


def splice(text: str, registry: builtin_symbols.Registry) -> str:
    """Replace (or insert) the generated registry inside each language block."""
    out = text
    for lang in ("cn", "en"):
        block = render_registry(registry, lang)
        marker_re = re.compile(re.escape(BEGIN) + r".*?" + re.escape(END), re.S)
        # Each language block owns exactly one region. Find the block bounds
        # first so the cn region is not overwritten with the en table.
        open_tag = f"<!-- xr-spec:{lang} -->"
        close_tag = f"<!-- /xr-spec:{lang} -->"
        start = out.index(open_tag)
        end = out.index(close_tag)
        segment = out[start:end]
        if marker_re.search(segment):
            segment = marker_re.sub(lambda _m: block, segment, count=1)
        else:
            anchor = "\n### 2.3 " if lang == "cn" else "\n### 2.3 "
            insert_at = segment.index(anchor)
            segment = segment[:insert_at] + "\n" + block + "\n" + segment[insert_at:]
        out = out[:start] + segment + out[end:]
    return out


def check_tables(root: Path, registry: builtin_symbols.Registry, write: bool) -> list[str]:
    path = spec_path(root)
    text = path.read_text(encoding="utf-8")
    updated = splice(text, registry)
    if updated == text:
        return []
    if write:
        path.write_text(updated, encoding="utf-8")
        print(f"regenerated built-in symbol registry in {SPEC_SECTION}")
        return []
    return [
        f"{SPEC_SECTION}: built-in symbol registry is stale; "
        f"run scripts/check_builtin_symbol_registry.py --write"
    ]


def check_programs(root: Path, registry: builtin_symbols.Registry) -> list[str]:
    present = {path.stem for path in (root / PROGRAMS).glob("*.xr")}
    needed = {symbol.name.split(".", 1)[0]: symbol.name for symbol in registry.surface}
    return [f"{PROGRAMS}/{name.lower()}.xr is missing: no program names `{symbol}`"
            for name, symbol in needed.items() if name.lower() not in present]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=Path(__file__).resolve().parents[1], type=Path)
    parser.add_argument(
        "--write", action="store_true", help="regenerate the specification registry in place"
    )
    args = parser.parse_args()

    root: Path = args.root
    registry = builtin_symbols.load_prelude(root)
    if not any(s.source == builtin_symbols.DEF_RELPATH for s in registry.surface):
        print("error: builtin_symbols.def produced no symbols", file=sys.stderr)
        return 1

    errors = check_tables(root, registry, args.write) + check_programs(root, registry)

    if errors:
        for error in errors:
            print(error, file=sys.stderr)
        print(f"\n{len(errors)} built-in symbol registry violation(s)", file=sys.stderr)
        return 1

    print(f"builtin symbol registry OK: {len(registry.surface)} language-surface symbols")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
