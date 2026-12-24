"""Inspect built artifacts: symbol tables and disassembly.

Several AOT gates assert what a binary is *made of* rather than what it does --
which symbols it leaves undefined, whether a hot function stayed straight-line,
whether generated storage was emitted const. Each shell script grew its own
nm/objdump invocation with its own fallbacks; this is the one implementation.

Tool selection is by probe, not by assumption: llvm-nm and llvm-objdump when
present, otherwise the platform's nm/objdump, otherwise otool on macOS. A gate
that finds no disassembler skips rather than passing vacuously.
"""

from __future__ import annotations

import re
import shutil
from dataclasses import dataclass
from pathlib import Path
from typing import Sequence

from . import proc

# Darwin's nm prefixes C symbols with '_'; callers match on the bare name.
_LEADING_UNDERSCORE = re.compile(r"^_")


def strip_underscore(symbol: str) -> str:
    return _LEADING_UNDERSCORE.sub("", symbol)


def _first_tool(names: Sequence, env_override: "str | None" = None) -> "str | None":
    import os

    if env_override:
        candidate = os.environ.get(env_override)
        if candidate and shutil.which(candidate):
            return shutil.which(candidate)
    for name in names:
        found = shutil.which(name)
        if found:
            return found
    return None


def find_nm() -> "str | None":
    return _first_tool(("llvm-nm", "nm"), "LLVM_NM")


def find_dumpbin() -> "str | None":
    return _first_tool(("dumpbin",), "DUMPBIN")


def find_disassembler() -> "tuple | None":
    """(path, argv_template_kind) for the best available disassembler."""
    llvm = shutil.which("llvm-objdump")
    if llvm:
        return llvm, "llvm-objdump"
    objdump = shutil.which("objdump")
    if objdump:
        return objdump, "objdump"
    otool = shutil.which("otool")
    if otool:
        return otool, "otool"
    return None


def symbols(binary: Path, *, undefined_only: bool = False,
            global_only: bool = False,
            timeout: float | None = 120) -> "Optional[list[str]]":
    """Symbol lines from nm, or None when nm is unavailable or fails.

    `undefined_only` asks for the undefined set (-u), which is what the ABI
    gates compare against an allow-list.

    `global_only` asks for external symbols (-g), defined AND undefined. A
    containment gate needs both: a binary that merely *references* a compiler
    symbol is linked against the compiler just as surely as one that defines
    it, and -U (defined only) would not see that.
    """
    tool = find_nm()
    if not tool:
        dumpbin = find_dumpbin()
        if not dumpbin or undefined_only:
            return None
        mode = "/linkermember:1" if binary.suffix.lower() in {".a", ".lib"} else "/symbols"
        result = proc.run([dumpbin, "/nologo", mode, binary], timeout=timeout)
        if not result.ok:
            return None
        return result.stdout.decode("utf-8", "replace").splitlines()
    if undefined_only:
        flags = ["-u"]
    elif global_only:
        flags = ["-g"]
    else:
        flags = ["-U"]
    result = proc.run([tool, *flags, binary], timeout=timeout)
    if not result.ok and not undefined_only:
        # -U (defined only) is not universal; plain nm is the fallback.
        result = proc.run([tool, binary], timeout=timeout)
    if not result.ok:
        return None
    return result.stdout.decode("utf-8", "replace").splitlines()


_DUMPBIN_LINKER_MEMBER = re.compile(r"^\s*[0-9A-Fa-f]+\s+([^\s]+)\s*$")
_DUMPBIN_OBJECT_SYMBOL = re.compile(
    r"^\s*[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+"
    r"(?P<section>UNDEF|SECT[0-9A-Fa-f]+|ABS|DEBUG)\s+.*?"
    r"(?P<storage>External|WeakExternal|Static|Label|Function|File|Section|CLRToken)"
    r"\s+\|\s*(?P<symbol>\S+)\s*$",
    re.IGNORECASE,
)
_DUMPBIN_SYMBOL_ROW_START = re.compile(r"^\s*[0-9A-Fa-f]+(?:\s|$)")


class SymbolInspectionError(RuntimeError):
    """An installed artifact inspector failed or returned malformed output."""


def parse_defined_symbol_names(text: str, kind: str) -> list[str]:
    """Parse external definitions from nm or dumpbin linker-member output."""
    names: set[str] = set()
    for line in text.splitlines():
        if kind == "dumpbin":
            match = _DUMPBIN_LINKER_MEMBER.match(line)
            if match:
                names.add(strip_underscore(match.group(1)))
            continue
        parts = line.split()
        if len(parts) >= 2 and parts[-2].upper() != "U":
            names.add(strip_underscore(parts[-1]))
    return sorted(names)


def defined_symbol_names(binary: Path, timeout: float | None = 120
                         ) -> "Optional[list[str]]":
    """Sorted external definitions, or None when no supported inspector works."""
    nm = find_nm()
    if nm:
        result = proc.run([nm, "-g", "--defined-only", binary], timeout=timeout)
        if not result.ok:
            result = proc.run([nm, "-g", binary], timeout=timeout)
        if result.ok:
            return parse_defined_symbol_names(
                result.stdout.decode("utf-8", "replace"), "nm"
            )
    dumpbin = find_dumpbin()
    if dumpbin:
        result = proc.run(
            [dumpbin, "/nologo", "/linkermember:1", binary], timeout=timeout
        )
        if result.ok:
            return parse_defined_symbol_names(
                result.stdout.decode("utf-8", "replace"), "dumpbin"
            )
    return None


def parse_dumpbin_undefined_symbol_names(text: str) -> "Optional[list[str]]":
    """Parse external undefined symbols from ``dumpbin /symbols`` output."""
    names: set[str] = set()
    for line in text.splitlines():
        symbol_row = (
            "|" in line or
            "external" in line.lower() or
            _DUMPBIN_SYMBOL_ROW_START.match(line) is not None
        )
        if not symbol_row:
            continue
        match = _DUMPBIN_OBJECT_SYMBOL.match(line)
        if not match:
            return None
        if (match.group("section").upper() != "UNDEF" or
                match.group("storage").lower() not in ("external", "weakexternal")):
            continue
        symbol = match.group("symbol")
        if symbol:
            names.add(strip_underscore(symbol))
    return sorted(names)


# GNU nm leaves the value and the size of an undefined symbol blank, the others
# print both. A row with only one of them is cut off.
_NM_UNDEFINED_SYMBOL = re.compile(
    r"^(?P<symbol>\S+)\s+(?P<kind>[A-Za-z?])"
    r"(?:\s+(?P<value>[0-9A-Fa-f]+|-)\s+(?P<size>[0-9A-Fa-f]+|-))?\s*$"
)


def parse_nm_undefined_symbol_names(text: str) -> "Optional[list[str]]":
    """Parse GNU, LLVM, Darwin, and COFF ``nm -u -P`` rows fail-closed."""
    names: set[str] = set()
    for line in text.splitlines():
        if not line.strip():
            continue
        match = _NM_UNDEFINED_SYMBOL.match(line)
        if not match:
            return None
        if match.group("kind") not in ("U", "w", "v"):
            return None
        names.add(strip_underscore(match.group("symbol")))
    return sorted(names)


def undefined_symbol_names(binary: Path, timeout: float | None = 120
                           ) -> "Optional[list[str]]":
    """Sorted undefined symbols, or None only when no inspector is installed."""
    nm = find_nm()
    if nm:
        result = proc.run([nm, "-u", "-P", binary], timeout=timeout)
        if result.ok:
            names = parse_nm_undefined_symbol_names(
                result.stdout.decode("utf-8", "replace")
            )
            if names is None:
                raise SymbolInspectionError("nm returned malformed undefined-symbol rows")
            return names

    dumpbin = find_dumpbin()
    if dumpbin:
        result = proc.run([dumpbin, "/nologo", "/symbols", binary], timeout=timeout)
        if result.ok:
            names = parse_dumpbin_undefined_symbol_names(
                result.stdout.decode("utf-8", "replace")
            )
            if names is None:
                raise SymbolInspectionError(
                    "dumpbin returned malformed undefined-symbol rows"
                )
            return names
        raise SymbolInspectionError("installed object symbol inspectors failed")
    if nm:
        raise SymbolInspectionError("installed nm failed")
    return None


def disassemble(binary: Path, timeout: float | None = 300) -> "str | None":
    """Disassembly text, or None when no disassembler is installed."""
    found = find_disassembler()
    if not found:
        return None
    tool, kind = found
    if kind == "llvm-objdump":
        argv = [tool, "--no-show-raw-insn", "-d", binary]
    elif kind == "objdump":
        argv = [tool, "-d", binary]
    else:
        argv = [tool, "-tvV", binary]
    result = proc.run(argv, timeout=timeout)
    if not result.ok:
        return None
    return result.stdout.decode("utf-8", "replace")


# A symbol's body ends where the next symbol label begins. Both the
# `<name>:` (objdump) and `name:` (otool) label forms terminate it.
_LABEL_RE = re.compile(r"<[A-Za-z_.$][A-Za-z0-9_.$]*>:|^_?[A-Za-z_.$][A-Za-z0-9_.$]*:")


def extract_symbol_body(disassembly: str, symbol: str) -> str:
    """The disassembled body of one symbol, tolerating the '_' prefix."""
    start = re.compile(r"<_?" + re.escape(symbol) + r">:|^_?" + re.escape(symbol) + r":")
    out: list[str] = []
    active = False
    for line in disassembly.splitlines():
        if not active:
            if start.search(line):
                active = True
                out.append(line)
            continue
        if _LABEL_RE.search(line):
            break
        out.append(line)
    return "\n".join(out)


# Calls and conditional branches, across x86 / ARM / RISC-V mnemonics.
CONTROL_FLOW_RE = re.compile(
    r"[\s](call[a-z]*|bl|blr|cbz|cbnz|tbz|tbnz|b\.[a-z]+|j[a-z]+)[\s]", re.IGNORECASE
)


def has_control_flow(body: str) -> bool:
    """Whether a disassembled body contains a call or conditional branch.

    Used by the straight-line gates: an unchecked scalar load/store must not
    re-enter a helper or take a bounds branch.
    """
    return bool(CONTROL_FLOW_RE.search(body))
