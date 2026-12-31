#!/usr/bin/env python3
"""Check the source tree's structural rules.

  layers   a directory under src/ includes only the directories listed for it
  system   public headers include no operating-system header
  macros   code outside the platform layer tests XR_OS_*, not compiler macros
  alloc    code outside the allocator calls xr_malloc and friends
  suffix   an included C fragment is named .inc.c, .inc.h or .def, not .inc
  size     no further .c file passes 3000 lines, no further .h file 800
  platform a src/os file that a build list names exists for every platform
  comments source text names no document path and no stage of a plan

The size rule names the files that are already over the limit. Splitting one
means deleting its row; the check fails on a row that is no longer needed.
"""

from __future__ import annotations

import argparse
import os
import re
import sys
from pathlib import Path

FOUNDATION = {"include", "base", "os", "shared"}
# hir and xir include each other while the type rules move from xir to hir, and
# the compiler session still owns the parser's string pool.
LAYERS = {
    "include": set(),
    "base": {"os", "shared"},
    "os": {"base", "shared"},
    "shared": {"include", "base"},
    "core": set(),
    "toolchain": FOUNDATION | {"frontend"},
    "frontend": FOUNDATION | {"toolchain"},
    "types": FOUNDATION,
    "hir": FOUNDATION | {"frontend", "types"},
    "module": FOUNDATION | {"frontend", "toolchain", "types", "xir"},
    "xir": FOUNDATION | {"frontend", "hir", "module", "toolchain", "types"},
    "runtime": FOUNDATION,
    "lir": FOUNDATION | {"runtime", "toolchain", "types", "xir"},
    "vm": FOUNDATION | {"lir", "runtime", "types", "xir"},
    "api": FOUNDATION | {"module", "toolchain", "types", "xir"},
    "app": FOUNDATION | {"api", "frontend", "lir", "module", "runtime", "toolchain", "types", "vm", "xir"},
}
# A checker reads the program tree and never what the parser produced.
FORBIDDEN_HEADERS = {"xir": "src/frontend/parser/"}
# The value layouts these files share with the compiler still live in xir.
LAYER_EXCEPTIONS = {
    ("src/runtime/native/xnative_execution.c", "src/xir/xxir_panic.h"),
    ("src/runtime/native/xnative_task.c", "src/types/xty_task_result.h"),
    ("src/runtime/native/xnative_value_plan.h", "src/types/xty_task_result.h"),
}
OVERSIZE = {
    "src/shared/xr_string_core.h",
    "src/vm/register/xrbc_lir.c",
    "src/xir/xxir_source.c",
}
LIMITS = {".c": 3000, ".h": 800}
SYSTEM_HEADERS = re.compile(
    r"^\s*#\s*include\s*<(windows\.h|winsock2?\.h|unistd\.h|pthread\.h|fcntl\.h|sys/|netinet/|"
    r"arpa/|poll\.h|signal\.h|dlfcn\.h|io\.h|process\.h|mach/)", re.M)
RAW_MACRO = re.compile(r"\b(_WIN32|_WIN64|__APPLE__|__linux__|__FreeBSD__|__OpenBSD__|__NetBSD__)\b")
RAW_ALLOC = re.compile(r"(?<![\w.>])(malloc|calloc|realloc|free|strdup)\s*\(")
# These define the platform macros or are used where those do not exist.
MACRO_OWNERS = {"include/xray_export.h", "src/base/xplatform.h", "src/base/xdefs.h", "src/shared/xr_win_utf.h"}
ALLOC_OWNERS = {"src/base/xmalloc.h", "src/base/xposix_compat.h"}
ALLOW_ALLOC = "xr:allow-raw-alloc"
TOKENS = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"', re.S)
INCLUDE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
PLATFORMS = ("unix", "win")
# Documents move and plans end; the code stays.
OUTDATED_TALK = re.compile(r"docs/[\w/.+-]+\.md|本次重构|本阶段|这一步|\bPhase\s*[0-9A-F]\.[0-9]"
                           r"|\b(?:CORO-[0-9]+|[ACFX]-0[0-9])\b")
PLATFORM_SOURCE = re.compile(r"\bsrc/os/[\w./${}]+\.[ch]\b")


def code_only(text: str) -> str:
    return TOKENS.sub(lambda m: re.sub(r"[^\n]", " ", m.group()), text)


def layer_of(path: str) -> str:
    parts = path.split("/")
    return parts[0] if parts[0] == "include" else parts[1]


def resolve(path: str, spelled: str, files: set[str], by_name: dict[str, list[str]]) -> str | None:
    beside = os.path.normpath(os.path.join(os.path.dirname(path), spelled)).replace(os.sep, "/")
    for candidate in (beside, f"src/{spelled}", f"include/{spelled}"):
        if candidate in files:
            return candidate
    matches = [f for f in by_name.get(os.path.basename(spelled), []) if f.endswith("/" + spelled)]
    return matches[0] if len(matches) == 1 else None


def missing_platform_sources(root: Path) -> list[str]:
    """A build configures only its own platform, and a list may spell the
    platform as a variable, so neither a build nor a search for the file name
    shows that another platform still needs the file."""
    lists = [root / "CMakeLists.txt"]
    for top in ("cmake", "src", "tests"):
        lists += sorted(p for p in (root / top).rglob("*") if p.name == "CMakeLists.txt" or p.suffix == ".cmake")
    problems = []
    for path in lists:
        for number, line in enumerate(path.read_text(encoding="utf-8").split("\n"), 1):
            for spelled in PLATFORM_SOURCE.findall(line.split("#")[0]):
                for name in sorted({re.sub(r"\$\{\w+\}", platform, spelled) for platform in PLATFORMS}):
                    if not (root / name).is_file():
                        problems.append(f"{path.relative_to(root).as_posix()}:{number}: {name} does not exist")
    return problems


def check(root: Path) -> list[str]:
    texts = {path.relative_to(root).as_posix(): path.read_text(encoding="utf-8")
             for top in ("src", "include") for path in sorted((root / top).rglob("*"))
             if path.suffix in (".c", ".h", ".def", ".inc")}
    files, by_name = set(texts), {}
    for name in texts:
        by_name.setdefault(os.path.basename(name), []).append(name)
    problems, used = [], set()
    for path, text in texts.items():
        layer = layer_of(path)
        if layer not in LAYERS:
            problems.append(f"{path}: src/{layer} has no entry in the layer table")
            continue
        for match in INCLUDE.finditer(text):
            target = resolve(path, match.group(1), files, by_name)
            if target and target.startswith(FORBIDDEN_HEADERS.get(layer, "-")):
                problems.append(f"{path}: {layer} must not include {target}")
            if target is None or layer_of(target) in (layer, *LAYERS[layer]):
                continue
            edge = (path, target)
            if edge in LAYER_EXCEPTIONS:
                used.add(edge)
            else:
                problems.append(f"{path}: {layer} must not include {layer_of(target)} ({match.group(1)})")
        if layer == "include" and (found := SYSTEM_HEADERS.search(text)):
            problems.append(f"{path}: public header includes a system header ({found.group(1)})")
        if path.endswith(".inc"):
            problems.append(f"{path}: name an included fragment .inc.c, .inc.h or .def")
        source, original = code_only(text).split("\n"), text.split("\n")
        for number, line in enumerate(source, 1):
            if (layer != "os" and path not in MACRO_OWNERS and re.match(r"\s*#\s*(el)?if", line)
                    and (found := RAW_MACRO.search(line))):
                problems.append(f"{path}:{number}: test XR_OS_* instead of {found.group(1)}")
            if (layer != "os" and path not in ALLOC_OWNERS and (found := RAW_ALLOC.search(line))
                    and ALLOW_ALLOC not in original[number - 1]):
                problems.append(f"{path}:{number}: use xr_{found.group(1)}")
        problems += [f"{path}:{text.count(chr(10), 0, found.start()) + 1}: {found.group()} is not for a comment"
                     for found in OUTDATED_TALK.finditer(text)]
        limit, lines = LIMITS.get(Path(path).suffix), text.count("\n")
        if limit and "generated" not in path:
            if lines > limit and path not in OVERSIZE:
                problems.append(f"{path}: {lines} lines, over the limit of {limit}")
            elif lines <= limit and path in OVERSIZE:
                problems.append(f"{path}: back under the limit; delete its OVERSIZE row")
    problems += [f"{a}: no longer includes {b}; delete its exception" for a, b in sorted(LAYER_EXCEPTIONS - used)]
    problems += [f"{path}: OVERSIZE names a missing file" for path in sorted(OVERSIZE - files)]
    return problems + missing_platform_sources(root)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    problems = check(parser.parse_args().root)
    for problem in problems:
        print(problem)
    print(f"architecture: {len(problems)} problem(s)" if problems else "architecture: OK")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
