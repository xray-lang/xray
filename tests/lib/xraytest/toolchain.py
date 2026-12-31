"""The options with which a test compiles and links against the native runtime of its build."""

from __future__ import annotations

import hashlib
import json
import ntpath
import re
import subprocess
from pathlib import Path
from typing import Sequence

from . import platform

CC_DRIVER_GNU = "gnu"
CC_DRIVER_MSVC = "msvc"


def native_c11_options(compiler, *, driver: str) -> "list[str]":
    """Use the selected driver's C11 mode, including native MSVC atomics."""
    if driver == CC_DRIVER_MSVC:
        options = ["/std:c11"]
        if ntpath.basename(str(compiler)).lower() in ("cl", "cl.exe"):
            options.append("/experimental:c11atomics")
        return options
    return ["-std=c11"]


def install_native_runtime(build: Path, prefix: Path, logs: Path) -> Path:
    """Receive the actual runtime component without recreating its inventory."""
    build, prefix, logs = build.resolve(), prefix.resolve(), logs.resolve()
    cache = dict(re.findall(r'^([^#/:\n]+):[^=\n]+=(.*)$',
                           (build / "CMakeCache.txt").read_text(encoding="utf-8"), re.M))
    command = [cache["CMAKE_COMMAND"], "--install", str(build), "--prefix", str(prefix),
               "--component", "XrayRuntime"]
    logs.mkdir(parents=True, exist_ok=True)
    (logs / "runtime-install.command.json").write_text(json.dumps(command, indent=2) + "\n", encoding="utf-8")
    try:
        result = subprocess.run(command, capture_output=True, timeout=30)
    except subprocess.TimeoutExpired as failure:
        (logs / "runtime-install.stdout").write_bytes(failure.stdout or b"")
        (logs / "runtime-install.stderr").write_bytes(failure.stderr or b"")
        (logs / "runtime-install.exit").write_text("TIMEOUT\n", encoding="ascii")
        raise
    (logs / "runtime-install.stdout").write_bytes(result.stdout)
    (logs / "runtime-install.stderr").write_bytes(result.stderr)
    (logs / "runtime-install.exit").write_text(str(result.returncode) + "\n", encoding="ascii")
    assert result.returncode == 0, (command, result.stdout, result.stderr)
    runtime = prefix / "lib/xray/native"
    assert (runtime / "include/xray_native_runtime.h").is_file(), runtime
    archives = [path for path in runtime.iterdir() if path.is_file() and path.suffix in (".a", ".lib")]
    assert len(archives) == 1 and archives[0].name in ("xray_native_runtime.lib", "libxray_native_runtime.a"), archives
    files = [{"path": str(path.relative_to(prefix)), "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}
             for path in sorted(runtime.rglob("*")) if path.is_file()]
    (logs / "runtime-install.files.json").write_text(json.dumps(files, indent=2) + "\n", encoding="utf-8")
    return runtime


def add_native_sanitizers(parser) -> None:
    """Receive the runtime build's instrumentation from the CTest registration."""
    parser.add_argument("--asan", action="store_true")
    parser.add_argument("--ubsan", action="store_true")
    parser.add_argument("--ubsan-runtime", type=Path)


def native_sanitizer_flags(args) -> tuple[list[str], list[str]]:
    """Return compiler-driver options and any extra inputs for the MSVC linker."""
    windows = args.kind == CC_DRIVER_MSVC
    standalone = windows and args.ubsan and not args.asan
    if standalone != bool(args.ubsan_runtime):
        raise ValueError("only standalone Windows UBSan requires a separate runtime library")
    if windows:
        flags = ["/fsanitize=address", "/Z7"] if args.asan else []
        clang = "clang" in ntpath.basename(str(args.compiler)).lower()
        if args.ubsan and not clang:
            raise ValueError("Windows UBSan requires clang-cl")
        if clang and (args.ubsan or args.asan):
            flags.append("/clang:-fsanitize=undefined")
        return flags, [str(args.ubsan_runtime)] if standalone else []
    # Address-instrumented clients also check undefined behavior. The driver
    # must see the sanitizer selection again when linking separate objects.
    if args.asan:
        return ["-fsanitize=address,undefined"], []
    if args.ubsan:
        return ["-fsanitize=undefined"], []
    return [], []


def archive_link_arguments(archives: Sequence, *, driver: str) -> list[str]:
    """Format validated archives for the selected host linker.

    ELF validation archives have reciprocal dependencies and need rescanning.
    Windows and Darwin retain the caller's existing archive order.
    """
    arguments = [str(archive) for archive in archives]
    if arguments and driver != CC_DRIVER_MSVC and not platform.IS_WINDOWS and not platform.IS_DARWIN:
        return ["-Wl,--start-group", *arguments, "-Wl,--end-group"]
    return arguments
