#!/usr/bin/env python3
"""Generate embedded standard-library source and native-entry metadata.

Every script module has one canonical source at
``stdlib/<module>/<module>.xr`` and one bare module name. Explicit
dependency sources are keyed by their complete logical paths.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import os
import re
import sys
import tempfile
from pathlib import Path


def c_ident(name: str) -> str:
    out = []
    for ch in name:
        if ch.isalnum():
            out.append(ch)
        else:
            out.append("_")
    ident = "".join(out).strip("_")
    return ident or "module"


def c_string_bytes(data: bytes) -> str:
    lines: list[str] = []
    for i in range(0, len(data), 18):
        chunk = data[i : i + 18]
        escaped = "".join(f"\\{b:03o}" for b in chunk)
        lines.append(f'    "{escaped}"')
    lines.append('    ""')
    return "\n".join(lines)


def canonical_module_name(root: Path, path: Path) -> str | None:
    rel = path.relative_to(root)
    if len(rel.parts) == 3 and rel.parts[0] == "stdlib":
        module_dir = rel.parts[1]
        return module_dir if rel.name == f"{module_dir}.xr" else None
    return None


def collect_entries(root: Path, sources: list[Path]) -> list[tuple[str, Path, bytes]]:
    entries: list[tuple[str, Path, bytes]] = []
    seen: set[str] = set()
    for src in sources:
        path = src.resolve()
        name = canonical_module_name(root, path)
        if name is None:
            raise RuntimeError(f"non-canonical stdlib module source: {path}")
        if name in seen:
            raise RuntimeError(f"duplicate stdlib module source: {name}")
        seen.add(name)
        data = path.read_bytes()
        if b"\0" in data:
            raise RuntimeError(f"NUL in embedded stdlib source: {name}")
        entries.append((name, path, data))
    entries.sort(key=lambda item: item[0])
    return entries


def collect_submodules(root: Path, sources: list[Path], owners: set[str]) -> list[tuple[str, bytes]]:
    entries: dict[str, bytes] = {}
    for source in sources:
        path = source.resolve()
        relative = path.relative_to(root / "stdlib")
        parts = relative.with_suffix("").parts
        # JSON is a prelude namespace with private sources and no bare module.
        private_json = bool(parts) and parts[0] == "json"
        segment = r"[A-Za-z_][A-Za-z_0-9]*(?:-[A-Za-z_0-9]+)*" if private_json else r"[A-Za-z_][A-Za-z_0-9]*"
        if (relative.suffix != ".xr" or len(parts) < 2 or (not private_json and parts[0] not in owners)
                or (len(parts) == 2 and parts[0] == parts[1])
                or any(re.fullmatch(segment, part) is None for part in parts)):
            raise RuntimeError(f"invalid embedded stdlib submodule: {relative}")
        logical = relative.as_posix()
        if logical in entries:
            raise RuntimeError(f"duplicate embedded stdlib submodule: {logical}")
        data = path.read_bytes()
        if b"\0" in data:
            raise RuntimeError(f"NUL in embedded stdlib submodule: {logical}")
        entries[logical] = data
    return sorted(entries.items())


def derive_binder_modules(root: Path) -> set[str]:
    """Ask stdlibgen which modules it emits a native-entry binder for."""
    generator_path = root / "tools" / "stdlibgen" / "stdlibgen.py"
    sys.path.insert(0, str(generator_path.parent))
    spec = importlib.util.spec_from_file_location("xray_stdlibgen_for_embedding", generator_path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load stdlib metadata generator: {generator_path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module.derive_binder_modules(root)


def source_descriptors(
    entries: list[tuple[str, Path, bytes]], binder_modules: set[str]
) -> list[tuple[str, str, bool]]:
    descriptors = sorted(
        (name, f"xr_stdlib_src_{c_ident(name)}_{idx}") for idx, (name, _p, _d) in enumerate(entries))
    return [(name, source, name in binder_modules) for name, source in descriptors]


def emit_sources(root: Path, entries: list[tuple[str, Path, bytes]],
                 descriptors: list[tuple[str, str, bool]],
                 submodules: list[tuple[str, bytes]]) -> str:
    out = ["/* Auto-generated source metadata. Do not edit by hand. */", ""]
    logical_sources = []
    for idx, (name, path, data) in enumerate(entries):
        symbol = f"xr_stdlib_src_{c_ident(name)}_{idx}"
        logical_sources.append((f"{name}/{name}.xr", symbol, data))
        rel = path.relative_to(root).as_posix()
        out.append(f"/* {rel} */")
        out.append(f"static const char {symbol}[] =")
        out.append(c_string_bytes(data))
        out.append(";")
        out.append("")

    for index, (logical, data) in enumerate(submodules):
        symbol = f"xr_stdlib_submodule_{index}"
        out.extend([f"/* stdlib/{logical} */", f"static const char {symbol}[] =",
                    c_string_bytes(data), ";", ""])
        logical_sources.append((logical, symbol, data))

    out.append("static const XrStdlibLogicalSource xr_stdlib_logical_sources[] = {")
    for logical, symbol, data in sorted(logical_sources):
        # Match xr_module_source_fingerprint on exactly the octets emitted above.
        digest = hashlib.sha256(b"xray-module-source-v1\0" + len(data).to_bytes(8, "little") + data).digest()
        fingerprint = ", ".join(f"0x{byte:02x}" for byte in digest)
        initializer = "{{" + fingerprint + "}}"
        out.append(f'    {{"{logical}", {symbol}, {initializer}}},')
    out.extend(["};", ""])
    out.append("static const XrStdlibSourceDescriptor xr_stdlib_source_descriptors[] = {")
    for name, source_symbol, bound in descriptors:
        out.append(f'    {{"{name}", {source_symbol}, {str(bound).lower()}}},')
    out.append("};")
    out.append("")
    out.append(
        "static const size_t xr_stdlib_source_descriptor_count = "
        "sizeof(xr_stdlib_source_descriptors) / sizeof(xr_stdlib_source_descriptors[0]);"
    )
    out.append("")
    return "\n".join(out)


def write_if_changed(path: Path, content: str) -> bool:
    if path.is_file() and path.read_text(encoding="utf-8") == content:
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")
    return True


def self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="xray-stdlib-source-embedding-") as directory:
        root = Path(directory).resolve()
        table = root / "embedded.inc"
        assert write_if_changed(table, "first\n")
        fixed_time = 1_700_000_000_000_000_000
        os.utime(table, ns=(fixed_time, fixed_time))
        assert not write_if_changed(table, "first\n")
        assert table.stat().st_mtime_ns == fixed_time
        assert write_if_changed(table, "second\n")
        assert table.read_text(encoding="utf-8") == "second\n"
        assert table.stat().st_mtime_ns != fixed_time
        module_dir = root / "stdlib" / "demo"
        module_dir.mkdir(parents=True)
        canonical_source = module_dir / "demo.xr"
        noncanonical_source = module_dir / "helper.xr"
        canonical_source.write_text("export fn ready() -> bool { return true }\n", encoding="utf-8")
        noncanonical_source.write_text("fn helper() {}\n", encoding="utf-8")
        selected = [("demo", canonical_source, canonical_source.read_bytes())]
        rows = source_descriptors(selected, {"demo", "not-selected"})
        assert rows == [("demo", "xr_stdlib_src_demo_0", True)]
        assert source_descriptors(selected, set()) == [("demo", "xr_stdlib_src_demo_0", False)]
        submodules = collect_submodules(root, [noncanonical_source], {"demo"})
        assert submodules == [("demo/helper.xr", noncanonical_source.read_bytes())]
        source_text = emit_sources(root, selected, rows, submodules)
        assert '{"demo/helper.xr", xr_stdlib_submodule_0, {{' in source_text
        assert '{"demo/demo.xr", xr_stdlib_src_demo_0, {{' in source_text
        for sources, owners in (([noncanonical_source, noncanonical_source], {"demo"}),
                                ([noncanonical_source], set()), ([canonical_source], {"demo"})):
            try:
                collect_submodules(root, sources, owners)
            except RuntimeError:
                pass
            else:
                raise AssertionError("invalid embedded submodule accepted")
        assert 'XrStdlibSourceDescriptor' in source_text
        for label, sources in (
            ("duplicate", [canonical_source, canonical_source]),
            ("non-canonical", [noncanonical_source]),
        ):
            try:
                collect_entries(root, sources)
            except RuntimeError:
                pass
            else:
                print(
                    f"stdlib source descriptor self-test: {label} input accepted",
                    file=sys.stderr,
                )
                return 1
        for path in (canonical_source, noncanonical_source):
            path.write_bytes(b"valid\x00ignored")
            try:
                if path == canonical_source:
                    collect_entries(root, [path])
                else:
                    collect_submodules(root, [path], {"demo"})
            except RuntimeError as error:
                assert "NUL" in str(error)
            else:
                raise AssertionError("embedded NUL accepted")
    print("stdlib source embedding self-test: PASS")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--root", type=Path)
    parser.add_argument("--source-output", type=Path)
    parser.add_argument("--submodule-source", action="append", type=Path, default=[])
    parser.add_argument("sources", nargs="*", type=Path)
    args = parser.parse_args()

    if args.self_test:
        if args.root is not None:
            cluster = args.root / "stdlib" / "cluster"
            expected = int(cluster / "cluster.xr" in args.sources)
            if args.submodule_source.count(cluster / "_task_watch.xr") != expected:
                parser.error("the cluster task watcher must be selected exactly with its owner")
        return self_test()
    if args.root is None:
        parser.error("--root is required")
    if args.source_output is None:
        parser.error("--source-output is required")
    if not args.sources:
        parser.error("at least one stdlib source is required")

    root = args.root.resolve()
    entries = collect_entries(root, args.sources)

    try:
        descriptors = source_descriptors(entries, derive_binder_modules(root))
        submodules = collect_submodules(root, args.submodule_source, {name for name, _, _ in entries})
        source_text = emit_sources(root, entries, descriptors, submodules)
    except (RuntimeError, ValueError) as exc:
        print(f"generate_stdlib_embedded.py: {exc}", file=sys.stderr)
        return 1

    write_if_changed(args.source_output, source_text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
