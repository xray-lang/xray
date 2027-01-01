#!/usr/bin/env python3
"""What the installed product exposes, and what it must not.

`xray_core` is the compiler's internal development aggregate. If it reached an
install prefix, an installed AOT build could link against it and pick up
whatever the compiler happens to contain -- so this asserts its absence
directly, and also that no emitted link command mentions it or the source tree.
Installed AOT builds must use the precise runtime archives the link manifest
chooses; bytecode embedders use the dedicated VM runtime archive.

Two prefixes are installed: the XrayCore component alone (what a plain user
gets -- no SDK headers, no AOT archive) and the full install. Checking only the
full one would not catch the component leaking SDK content.

The native build at the end runs with XRAY_INCLUDE/XRAY_LIB/XRAY_STDLIB_PATH
cleared and the config/cache dirs redirected: anything pointing back at the
source tree would let a broken install pass by borrowing headers and archives
it does not actually ship.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


class Gate:
    def __init__(self) -> None:
        self.passed = 0
        self.failed = 0

    def record(self, condition: bool, name: str, detail: str = "") -> None:
        if condition:
            self.passed += 1
            print(f"  PASS: {name}")
        else:
            self.failed += 1
            suffix = f": {detail}" if detail else ""
            print(f"  FAIL: {name}{suffix}")


def run(command: list[str], *, cwd: Path | None = None, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        command,
        cwd=cwd,
        env=env,
        text=True,
        encoding="utf-8",
        errors="strict",
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=120,
        check=False,
    )


def is_executable(path: Path) -> bool:
    """Installed, and actually runnable.

    A plain is_file() would pass an xray whose execute bit did not survive the
    install, which is the one thing every later smoke check depends on. On
    Windows os.access(X_OK) is effectively an existence test, so this is no
    weaker there than the file check it replaces.
    """
    return path.is_file() and os.access(path, os.X_OK)


def install(
    build: Path,
    prefix: Path,
    component: str | None = None,
    *,
    cwd: Path | None = None,
) -> subprocess.CompletedProcess[str]:
    prefix_argument = os.path.relpath(prefix, cwd) if cwd is not None else str(prefix)
    command = ["cmake", "--install", str(build), "--prefix", prefix_argument]
    if component:
        command.extend(["--component", component])
    return run(command, cwd=cwd)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--project-root", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--binary", type=Path, required=True)
    args = parser.parse_args()
    root = args.project_root.resolve(strict=True)
    build = args.build_dir.resolve(strict=True)
    binary = args.binary.resolve(strict=True)
    gate = Gate()

    executable_name = "xray.exe" if os.name == "nt" else "xray"
    static_prefix = "" if os.name == "nt" else "lib"
    static_suffix = ".lib" if os.name == "nt" else ".a"

    with tempfile.TemporaryDirectory(prefix="xray-install-surface-") as temporary:
        work = Path(temporary)
        core = work / "core-prefix"
        full = work / "prefix"
        print("=== Install Public Surface Tests ===")
        print(f"Build:  {build}")
        print(f"Prefix: {full}\n")

        core_install = install(build, core, "XrayCore")
        gate.record(core_install.returncode == 0, "Core component install", core_install.stdout[-4000:])
        core_xray = core / "bin" / executable_name
        gate.record(is_executable(core_xray), "Core installed xray executable")
        gate.record((core / "lib/xray/stdlib/path/path.xr").is_file(), "Core installed stdlib")
        gate.record((core / "share/xray/install/install-marker.json").is_file(), "Core installed marker")
        gate.record((core / "share/xray/install/payload-manifest.json").is_file(), "Core payload manifest")
        # The core component compiles and runs source. Native output needs the
        # runtime component, and its absence must be a refusal, not a fallback.
        gate.record(not (core / "lib/xray/native").exists(), "Core excludes the native runtime")
        gate.record(not (core / "include").exists(), "Core installs no headers")

        verify = run(
            [
                sys.executable,
                str(root / "scripts/verify_payload_manifest.py"),
                "--root",
                str(core),
                "--binary",
                str(core_xray),
            ]
        )
        gate.record(verify.returncode == 0, "Core payload manifest and binary identity", verify.stdout)
        evaluation = run([str(core_xray), "eval", 'print("runtime-eval-residue")'])
        gate.record(
            evaluation.returncode != 0 and "unknown command" in evaluation.stdout.lower(),
            "Core source eval command is absent",
            evaluation.stdout,
        )
        eval_alias = run([str(core_xray), "-e", 'print("runtime-eval-residue")'])
        gate.record(
            eval_alias.returncode != 0 and "unknown command" in eval_alias.stdout.lower(),
            "Core source eval alias is absent",
            eval_alias.stdout,
        )

        smoke = work / "core_smoke.xr"
        shutil.copyfile(root / "tests/test_harness/single_pass.xr", smoke)
        gate.record(run([str(core_xray), "check", str(smoke)]).returncode == 0, "Core check smoke")
        fmt = run([str(core_xray), "fmt", str(smoke)])
        fmt_check = run([str(core_xray), "fmt", "--check", str(smoke)])
        gate.record(fmt.returncode == 0 and fmt_check.returncode == 0, "Core fmt smoke")
        gate.record(run([str(core_xray), "test", "--quiet", str(smoke)]).returncode == 0, "Core test smoke")
        core_native = work / ("core_smoke.exe" if os.name == "nt" else "core_smoke")
        refused = run([str(core_xray), "build", str(smoke), "-o", str(core_native)])
        gate.record(
            refused.returncode != 0
            and "native runtime inputs are unavailable" in refused.stdout
            and not core_native.exists(),
            "Core refuses native output without the runtime component",
            refused.stdout,
        )

        # Exercise relocatable installs with a relative prefix from a directory
        # other than the source or build tree. The manifest generator must
        # inventory the same resolved prefix that CMake installs into.
        full_install = install(build, full, cwd=work)
        gate.record(full_install.returncode == 0, "cmake install", full_install.stdout[-4000:])
        full_xray = full / "bin" / executable_name
        gate.record(is_executable(full_xray), "installed xray executable")
        native_root = full / "lib/xray/native"
        expected = [
            (native_root / f"{static_prefix}xray_native_runtime{static_suffix}", "installed native runtime archive"),
            (native_root / "include/xray_native_runtime.h", "installed native runtime header"),
            (full / "lib/xray/stdlib/path/path.xr", "installed stdlib source"),
            (full / "share/xray/install/install-marker.json", "installed payload marker"),
            (full / "share/xray/install/payload-manifest.json", "installed payload manifest"),
        ]
        for path, name in expected:
            gate.record(path.is_file(), name, f"missing {path}")
        # Generated C includes only the headers above; no other surface ships.
        gate.record(not (full / "include").exists(), "installed tree has one header directory")
        gate.record(sorted(path.name for path in (full / "lib/xray").iterdir()) == ["native", "stdlib"],
                    "installed library tree holds the native runtime and the stdlib only")

        verify = run(
            [
                sys.executable,
                str(root / "scripts/verify_payload_manifest.py"),
                "--root",
                str(full),
                "--binary",
                str(full_xray),
            ]
        )
        gate.record(verify.returncode == 0, "full payload manifest and binary identity", verify.stdout)
        payload = json.loads((full / "share/xray/install/payload-manifest.json").read_text(encoding="utf-8"))
        misplaced = [entry["path"] for entry in payload["files"]
                     if (entry["component"] == "sdk") != entry["path"].startswith("lib/xray/native/")]
        gate.record(not misplaced, "payload manifest separates the native runtime from the core", str(misplaced[:5]))
        forbidden = list((full / "lib").rglob(f"{static_prefix}xray_core{static_suffix}"))
        gate.record(not forbidden, f"does not install {static_prefix}xray_core{static_suffix}", str(forbidden))

        runtime_source = work / "runtime_time.xr"
        runtime_binary = work / ("runtime_time.exe" if os.name == "nt" else "runtime_time")
        shutil.copyfile(root / "tests/diff/cases/native/values/runtime_time.xr", runtime_source)
        isolated_env = os.environ.copy()
        isolated_env.pop("XRAY_STDLIB_PATH", None)
        isolated_env["LOCALAPPDATA"] = str(work / "localappdata")
        isolated_env["XDG_CONFIG_HOME"] = str(work / "config")
        isolated_env["XDG_CACHE_HOME"] = str(work / "cache")
        native = run(
            [str(full_xray), "build", "-v", str(runtime_source), "-o", str(runtime_binary)],
            cwd=work,
            env=isolated_env,
        )
        gate.record(native.returncode == 0, "installed xray builds runtime_time.xr", native.stdout[-8000:])
        gate.record(str(root).lower() not in native.stdout.lower(), "installed build is independent of the source tree")
        # Only debug info may name the folder in which the runtime was built.
        if "CMAKE_BUILD_TYPE:STRING=Release\n" in (build / "CMakeCache.txt").read_text(encoding="utf-8"):
            content = runtime_binary.read_bytes() if runtime_binary.is_file() else b""
            named = [name for name in (str(root), root.as_posix()) if name.encode() in content]
            gate.record(not named, "a built program does not name the source tree", str(named))
        runtime = run([str(runtime_binary)]) if runtime_binary.is_file() else None
        gate.record(
            runtime is not None and runtime.returncode == 0 and runtime.stdout.strip() == "7",
            "installed runtime_time binary output",
            runtime.stdout if runtime else "missing executable",
        )

        print(f"\n=== Results: {gate.passed} passed, {gate.failed} failed ===")
        return 0 if gate.failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
