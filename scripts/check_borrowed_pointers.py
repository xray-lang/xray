#!/usr/bin/env python3
"""Find two kinds of dangling pointers in the compiler's own C code.

  tree    a field takes a name of a syntax node as it is. The syntax tree is
          freed before the program representation that holds the field, so the
          name must be interned or copied into the arena of its new owner.
  growth  a function keeps the address of an array element and grows the same
          array. Growing may move the elements.

The line, or the comment right above it, says `owned:` where the pointer is
known to stay valid, for instance `/* owned: module arena */`.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

FOLDERS = ("src/types", "src/xir", "src/lir", "src/hir")
OWNED = re.compile(r"owned\s*:")
STORE = re.compile(r"(?:->\s*\w+|\.\w+)\s*=(?!=)")
CALL = re.compile(r"\b\w+\s*\(")
NODE_NAME = re.compile(
    r"\b(?:node|decl|ast|expr|stmt|params?|fields?|members?|args?|elem|item|child|children|tn|[pcdes]node|"
    r"type_node|sym_node|ident_node|name_node|ast_node|astnode)\s*->\s*"
    r"(?:names?|ident|identifier|spelling|text|str|string|lexeme|chars|cstr|value_str|str_val|raw|src|"
    r"source_name|type_name|field_name|method_name|module_name)\b")
PLACE = r"([A-Za-z_]\w*(?:\s*(?:->|\.)\s*\w+)*)"
ELEMENT = re.compile(rf"=\s*&\s*{PLACE}\s*\[|=\s*{PLACE}\s*\+\s*\w+\s*;")
GROWTH = re.compile(rf"\b\w*(?:push|append|add|grow|reserve|resize|emplace|insert|extend)\w*\s*\(\s*&?\s*{PLACE}"
                    rf"|{PLACE}\s*=\s*\w*realloc\w*\s*\(", re.IGNORECASE)
FUNCTION = re.compile(r"^[A-Za-z_].*\)\s*\{\s*$")


def place(match: re.Match) -> str:
    return re.sub(r"\s+", "", match.group(1) or match.group(2))


def functions(lines: list[str]):
    """The line ranges of the bodies of top-level functions."""
    index = 0
    while index < len(lines):
        if not FUNCTION.match(lines[index]):
            index += 1
            continue
        start, depth = index + 1, lines[index].count("{") - lines[index].count("}")
        index = start
        while index < len(lines) and depth > 0:
            depth += lines[index].count("{") - lines[index].count("}")
            index += 1
        yield start, index


def problems(name: str, lines: list[str]) -> list[str]:
    found = []
    for index, line in enumerate(lines):
        store = STORE.search(line) if "->" in line else None
        value = line[store.end():] if store else ""
        if (NODE_NAME.search(value) and not CALL.search(value)
                and not OWNED.search(line) and not (index and OWNED.search(lines[index - 1]))):
            found.append(f"{name}:{index + 1}: tree: {line.strip()}")
    for start, end in functions(lines):
        taken, grown = {}, set()
        for index in range(start, end):
            grown.update(place(match) for match in GROWTH.finditer(lines[index]))
            for match in ELEMENT.finditer(lines[index]):
                taken.setdefault(place(match), index)
        found += [f"{name}:{index + 1}: growth: {lines[index].strip()}" for base, index in taken.items()
                  if base in grown and not OWNED.search(lines[index])]
    return found


def self_test() -> None:
    lines = ["void build(void) {", "    result->name = node->name;", "    Item *borrow = &items[0];",
             "    array_push(&items, next);", "}"]
    assert [line.split(": ")[1] for line in problems("a.c", lines)] == ["tree", "growth"]
    lines[1], lines[2] = lines[1].replace("node->name", "copy(node->name)"), lines[2] + " /* owned: fixed size */"
    assert problems("a.c", lines) == []


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    root = parser.parse_args().root
    self_test()
    found = [problem for folder in FOLDERS for path in sorted((root / folder).rglob("*.[ch]"))
             for problem in problems(path.relative_to(root).as_posix(), path.read_text(encoding="utf-8").splitlines())]
    print("\n".join(found) or "borrowed pointers: OK")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
