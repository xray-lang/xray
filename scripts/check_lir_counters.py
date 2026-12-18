#!/usr/bin/env python3
"""Check the LIR source counters and list comparisons that need classification.

The inventory records physical source positions. The compact baseline tracks
counts and a multiset of reviewed expressions, so line movement is harmless.
"""
from __future__ import annotations

import argparse
import bisect
from collections import Counter
import json
from pathlib import Path
import re
import sys


OPS = "src/lir/xlir_ops.def"
HEADER = "src/lir/xlir.h"
BASELINE = "scripts/lir_counters_baseline.json"
COUNTERS = ("lower_unsupported_calls", "lir_operations", "stdlib_name_comparisons",
            "other_unsupported_sites")
COMPARE = {"memcmp", "strcmp", "strncmp", "strcasecmp", "strncasecmp", "_stricmp", "_strnicmp", "bcmp"}
TOKEN = re.compile(
    r"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|"""
    r"""\w+|->|==|!=|\S""", re.DOTALL,
)
# Each operation must contribute exactly one member via the table.
OP_ENUM = """enum XrLirOp { XR_LIR_OP_INVALID , # define XR_LIR_OP ( name , text , arity )
             XR_LIR_ # # name , # include "xlir_ops.def" # undef XR_LIR_OP XR_LIR_OP_COUNT }"""
# This macro forwards the original function and adds the source location.
SITE_MACRO = """# define lower_unsupported ( . . . ) LOWER_RECORD ( lower_unsupported , __VA_ARGS__ )"""


def arguments(words: list[str], start: int) -> tuple[list[list[str]], int]:
    """Read arguments from an opening parenthesis, including nested expressions."""
    depth = 0
    args = []
    begin = start + 1
    for i in range(begin, len(words)):
        word = words[i]
        if not depth and word in (",", ")"):
            args.append(words[begin:i])
            if word == ")":
                return args, i
            begin = i + 1
        elif word in ("[", "(", "{"):
            depth += 1
        elif word in ("]", ")", "}"):
            depth -= 1
    raise ValueError(f"unterminated argument list for {words[start - 1]}")


def unwrap(words: list[str], i: int) -> tuple[int, int]:
    """Return the indices surrounding a possibly parenthesized identifier."""
    left, right = i - 1, i + 1
    while left >= 0 and right < len(words) and words[left] == "(" and words[right] == ")":
        left -= 1
        right += 1
    return left, right


def classify(expr: list[str], bindings: dict[str, str]) -> str:
    """Recognize a name field or a known string literal through simple aliases."""
    for i, word in enumerate(expr):
        if i and expr[i - 1] in (".", "->"):
            if word == "name":
                return "field"
        elif word.startswith('"'):
            return word
        elif word in bindings:
            return bindings[word]
    return ""


def fixed_name(args: list[list[str]], bindings: dict[str, str]) -> bool:
    left, right = (classify(arg, bindings) for arg in args[:2])
    literal = right if left == "field" else left if right == "field" else ""
    # Coordinates and compiler-generated symbol suffixes are reviewed separately.
    return literal.startswith('"') and not literal.startswith(('"stdlib-module-', '"$'))


def bind_variable(words: list[str], i: int, bindings: dict[str, str]) -> None:
    # Track local char pointers, arrays and tables, including designated entries.
    j = i - 1
    if words[j] == "]":
        while j > 0 and words[j] != "[":
            j -= 1
        j -= 1
    if j < 1 or not words[j].isidentifier() or words[j - 1] in (".", "->"):
        return
    if "char" not in words[max(0, j - 4):j] and words[j] not in bindings:
        return
    end = words.index(";", i + 1)
    value = classify(words[i + 1:end], bindings)
    if value:
        bindings[words[j]] = value
    else:
        bindings.pop(words[j], None)


def validate_enum(words: list[str]) -> None:
    starts = [i for i, word in enumerate(words)
              if word == "enum" and words[i + 1:i + 3] == ["XrLirOp", "{"]]
    expected = OP_ENUM.split()
    if len(starts) != 1 or words[starts[0]:starts[0] + len(expected)] != expected:
        raise ValueError(f"{HEADER}: XrLirOp must expand exactly the operation table")


def scan(path: str, text: str, sites: dict[str, list[str]]) -> None:
    # Splicing precedes comment recognition. Keep physical coordinates for diagnostics.
    spliced = text.replace("\\\n", "")
    if path not in (OPS, HEADER) and not any(
            word in spliced for word in (*COMPARE, "XR_LIR_UNSUPPORTED", "lower_unsupported")):
        return
    lines = [0] + [m.end() for m in re.finditer("\n", text)]
    splices = [m.start() for m in re.finditer(r"\\\n", text)]
    words, positions, offsets = [], [], []
    shift = 0
    for match in TOKEN.finditer(spliced):
        if match[0].startswith(("/*", "//")):
            continue
        while shift < len(splices) and splices[shift] <= match.start() + 2 * shift:
            shift += 1
        words.append(match[0])
        offsets.append(match.start())
        positions.append(match.start() + 2 * shift)

    def location(i: int) -> str:
        start = positions[i]
        line = bisect.bisect_right(lines, start)
        return f"{path}:{line}:{start - lines[line - 1] + 1}"

    def record(key: str, i: int, detail: str = "") -> None:
        sites.setdefault(key, []).append(location(i) + (f" {detail}" if detail else ""))

    if path == HEADER:
        validate_enum(words)
    if path == OPS:
        i = 0
        while i < len(words):
            if words[i:i + 2] != ["XR_LIR_OP", "("]:
                raise ValueError(f"{location(i)}: expected XR_LIR_OP")
            args, end = arguments(words, i + 1)
            if (len(args) != 3 or len(args[0]) != 1 or not re.fullmatch(r"[A-Z]\w*", args[0][0])
                    or not all(args)):
                raise ValueError(f"{location(i)}: malformed operation")
            record("lir_operations", i, args[0][0])
            i = end + 1
        return

    scopes: list[dict[str, str]] = [{}]
    helper_depth = enum_depth = 0
    forwarding = None
    for i, word in enumerate(words):
        prev = words[i - 1] if i else ""
        following = words[i + 1] if i + 1 < len(words) else ""
        if word == "{":
            local = scopes[-1].copy()
            if len(scopes) == 1 and prev == ")" and local:
                # A function parameter shadows a file-scope constant of the same name.
                j = i - 2
                while j >= 0 and words[j] != "(":
                    local.pop(words[j], None)
                    j -= 1
            scopes.append(local)
            if "enum" in words[max(0, i - 2):i]:
                enum_depth = len(scopes)
        elif word == "}":
            if helper_depth == len(scopes):
                helper_depth = 0
            if enum_depth == len(scopes):
                enum_depth = 0
            if len(scopes) > 1:
                scopes.pop()
        elif word == "=":
            bind_variable(words, i, scopes[-1])
        elif word == "define" and prev == "#":
            newline = spliced.find("\n", offsets[i])
            end = len(words) if newline == -1 else bisect.bisect_left(offsets, newline)
            if following == "lower_unsupported":
                if words[i - 1:end] != SITE_MACRO.split():
                    raise ValueError(f"{location(i)}: unexpected lower_unsupported macro")
                record("lower_unsupported_macro_definitions", i + 1)
                forwarding = words.index(following, i + 2, end)
            elif following in COMPARE:
                raise ValueError(f"{location(i)}: redefined comparison {following}")
            elif i + 2 < end and (words[i + 2] != "(" or offsets[i + 2] > offsets[i + 1] + len(following)):
                value = classify(words[i + 2:end], scopes[-1])
                if value:
                    scopes[-1][following] = value
        elif word == "lower_unsupported":
            if i == forwarding or prev == "define":
                continue
            left, right = unwrap(words, i)
            if words[right:right + 1] != ["("]:
                raise ValueError(f"{location(i)}: indirect lower_unsupported reference")
            if left >= 0 and words[left] == "bool":
                _, end = arguments(words, right)
                if words[end + 1:end + 2] == ["{"]:
                    helper_depth = len(scopes) + 1
                    record("lower_unsupported_definitions", i)
            else:
                record("lower_unsupported_calls", i)
        elif word == "XR_LIR_UNSUPPORTED":
            record("unsupported_references", i)
            left, right = unwrap(words, i)
            if ((left >= 0 and words[left] in ("==", "!=", "case"))
                    or (right < len(words) and words[right] in ("==", "!="))):
                record("unsupported_tests", i)
            elif enum_depth and prev in ("{", ",") and following in (",", "}", "="):
                record("unsupported_declarations", i)
            elif helper_depth and not sites.get("unsupported_in_helper"):
                record("unsupported_in_helper", i)
            else:
                record("other_unsupported_sites", i)
        elif word in COMPARE:
            _, start = unwrap(words, i)
            if words[start:start + 1] != ["("]:
                raise ValueError(f"{location(i)}: indirect comparison {word}")
            args, end = arguments(words, start)
            if len(args) < 2 or not all(args):
                raise ValueError(f"{location(i)}: malformed comparison {word}")
            key = "stdlib_name_comparisons" if fixed_name(args, scopes[-1]) else "other_comparisons"
            expression = word + "".join(words[start:end + 1])
            if key == "other_comparisons":
                # Keep literal bindings in the review key even if the call text is unchanged.
                for arg in args[:2]:
                    value = classify(arg, scopes[-1])
                    if value.startswith('"') and value not in arg:
                        expression += " " + value
            record(key, i, expression)


def inventory(root: Path) -> dict:
    sites = {key: [] for key in (*COUNTERS, "other_comparisons")}
    if not (root / OPS).is_file() or not (root / HEADER).is_file():
        raise ValueError(f"missing LIR header or operation table in {root}")
    for file in sorted((root / "src/lir").rglob("*")):
        if file.is_file() and file.name != "CMakeLists.txt":
            if file.suffix not in {".c", ".h", ".def", ".inc"}:
                raise ValueError(f"unclassified LIR source: {file}")
            scan(file.relative_to(root).as_posix(), file.read_text(encoding="utf-8"), sites)
    ops = sites["lir_operations"]
    if not ops or len({item.split()[-1] for item in ops}) != len(ops):
        raise ValueError("empty or duplicate LIR operations")
    for key in ("lower_unsupported_definitions", "lower_unsupported_macro_definitions",
                "unsupported_declarations"):
        if len(sites.get(key, [])) > 1:
            raise ValueError(f"duplicate {key}: {sites[key]}")
    if sites["lower_unsupported_calls"] and not sites.get("lower_unsupported_definitions"):
        raise ValueError("missing lower_unsupported definition")
    return {"schema": 1, "counts": {key: len(sites[key]) for key in COUNTERS}, "sites": sites}


def baseline(report: dict) -> dict:
    """Keep multiplicity and file identity, but exclude physical line numbers."""
    if report["schema"] != 1 or set(report["counts"]) != set(COUNTERS):
        raise ValueError("invalid counter inventory")
    for key in COUNTERS:
        count = report["counts"][key]
        items = report["sites"][key]
        if (type(count) is not int or count < 0 or not isinstance(items, list)
                or count != len(items) or len(set(items)) != count):
            raise ValueError(f"invalid inventory for {key}")
    reviewed = [re.sub(r":\d+:\d+ ", " ", site, count=1) for site in report["sites"]["other_comparisons"]]
    return {"schema": 1, "counts": dict(report["counts"]), "reviewed_comparisons": sorted(reviewed)}


def regressions(before: dict, report: dict) -> list[str]:
    after = baseline(report)
    if before["schema"] != 1 or set(before["counts"]) != set(COUNTERS):
        raise ValueError("invalid baseline")
    errors = []
    for key in COUNTERS:
        old, new = before["counts"][key], after["counts"][key]
        if type(old) is not int or old < 0:
            raise ValueError(f"invalid baseline for {key}")
        if new > old:
            errors.append(f"{key}: {old} -> {new}")
    reviewed = before["reviewed_comparisons"]
    if not isinstance(reviewed, list) or not all(isinstance(item, str) and item for item in reviewed):
        raise ValueError("invalid reviewed comparisons")
    added = Counter(after["reviewed_comparisons"]) - Counter(reviewed)
    for site in added.elements():
        errors.append(f"unreviewed LIR comparison: {site}")
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args(argv)
    root = args.root.resolve()
    limits = args.baseline or root / BASELINE
    if args.report and limits.resolve() == args.report.resolve():
        parser.error("the report would overwrite its baseline")
    try:
        report = inventory(root)
        if args.report:
            args.report.parent.mkdir(parents=True, exist_ok=True)
            args.report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(report["counts"]))
        prior = json.loads(limits.read_text(encoding="utf-8"))
        errors = regressions(prior, report)
        # A checked-in ceiling must shrink with the source. Otherwise a later
        # change could silently add back operations or resurrect a review entry.
        if not errors and limits.resolve() == (root / BASELINE).resolve() and prior != baseline(report):
            errors.append("stale LIR baseline: commit the reduced counts and reviewed comparisons")
        if errors:
            print("\n".join(errors), file=sys.stderr)
            return 1
    except (KeyError, OSError, ValueError, TypeError, IndexError) as error:
        print(f"invalid LIR counter input: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
