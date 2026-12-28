"""Shared plumbing for the sanitizer lanes (ASan / UBSan / TSan / LSan).

All four lanes have the same skeleton -- configure a sanitizer build tree, build
it, run a focused surface, decide a verdict -- and each shell script had grown
its own copy of the setup, with the copies drifting. This module owns the parts
that must not drift; a lane declares only what is actually specific to it.

Two invariants are enforced here rather than left to each lane:

  - **A sanitizer lane must not certify a binary it did not sanitize.** The
    configured cache is checked for the expected ENABLE_* flag, so pointing a
    lane at an ordinary build directory fails loudly instead of reporting a
    clean result it never earned.

  - **A reused tree must belong to the requested build.** Its source root,
    generator, build type, compilers, and sanitizer settings are checked before
    use. Ninja then owns incremental freshness for every requested target.
"""

from __future__ import annotations

import json
import ntpath
import os
import shutil
import tempfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import Sequence

from . import platform, proc

# Trees whose contents decide whether a reused binary is stale.
# What a sanitizer binary is built from. `tests` belongs here: the lanes run
# ctest over the unit tests in that tree, so a binary built before a test source
# changed is exactly as stale as one built before a compiler source changed --
# and staleness there is invisible without it.
SOURCE_ROOTS = ("src", "include", "stdlib", "tests", "CMakeLists.txt")


def write_console(stream, text: str) -> None:
    """Write subprocess output without crashing on a narrow console codec.

    Windows may expose a GBK stdout even when test programs emit UTF-8 symbols.
    Preserve the diagnostic as an ASCII escape when the active stream encoding
    cannot represent a character; the sanitizer verdict must never be hidden by
    the reporting path itself.
    """
    encoding = getattr(stream, "encoding", None) or "utf-8"
    safe = text.encode(encoding, errors="backslashreplace").decode(encoding)
    stream.write(safe)


@dataclass
class BuildSpec:
    """How to configure one sanitizer build tree."""

    build_dir: Path
    # CMake cache variables that turn the sanitizer on, e.g. ENABLE_ASAN=ON.
    sanitizer_flags: tuple[str, ...]
    build_type: str = "Debug"
    c_compiler: str = "clang"
    cxx_compiler: str = "clang++"
    # Extra cache variables beyond the sanitizer flags.
    extra_cache: tuple[str, ...] = ()
    targets: tuple[str, ...] = ()          # empty = build everything
    # What proves this tree really is instrumented. Normally the sanitizer
    # flags themselves, but a lane that instruments through raw CMAKE_C_FLAGS
    # rather than an ENABLE_* option has no BOOL to check, so it names the
    # cache line to look for instead. Kept separate from sanitizer_flags
    # because "how to configure" and "how to verify" are not the same question:
    # conflating them either skips the check or invents an option that changes
    # what the build does.
    verify_cache_contains: tuple[str, ...] = ()

    def verification_targets(self) -> "tuple[str, ...]":
        return self.verify_cache_contains or self.sanitizer_flags


def cache_file(build_dir: Path) -> Path:
    return build_dir / "CMakeCache.txt"


def configured_generator(build_dir: Path) -> str | None:
    cache = cache_file(build_dir)
    if not cache.is_file():
        return None
    for line in cache.read_text(encoding="utf-8").splitlines():
        if line.startswith("CMAKE_GENERATOR:INTERNAL="):
            return line.split("=", 1)[1].strip()
    return None


def configured_value(build_dir: Path, name: str) -> str | None:
    """Return one exact CMake cache value, independent of its cache type."""
    cache = cache_file(build_dir)
    if not cache.is_file():
        return None
    prefix = f"{name}:"
    for line in cache.read_text(encoding="utf-8").splitlines():
        if line.startswith(prefix) and "=" in line:
            return line.split("=", 1)[1]
    return None


def _same_path(left: str, right: str) -> bool:
    if platform.IS_WINDOWS:
        return ntpath.normcase(ntpath.normpath(left)) == ntpath.normcase(
            ntpath.normpath(right)
        )
    return Path(left).resolve(strict=False) == Path(right).resolve(strict=False)


def resolve_compiler_command(command: str) -> str:
    """Resolve a compiler driver without making a standard Windows LLVM
    installation depend on a process-global PATH mutation.
    """
    resolved = shutil.which(command)
    if resolved:
        return resolved
    program_files = os.environ.get("ProgramFiles")
    if platform.IS_WINDOWS and program_files:
        candidate = Path(program_files) / "LLVM" / "bin" / platform.exe_name(command)
        if candidate.is_file():
            return str(candidate)
    return command


def activate_windows_msvc_environment(log) -> bool:
    """Make clang-cl builds independent of the caller's terminal setup.

    CMake's Ninja generator deliberately leaves the MSVC and Windows SDK
    system paths in ``INCLUDE``/``LIB`` instead of spelling them into every
    command line.  A sanitizer lane can be launched by CTest from an ordinary
    PowerShell, so inheriting those variables from the caller makes an
    incremental rebuild non-deterministic: clang-cl may either reject standard
    headers or discover an unrelated compatibility header first.
    """
    if not platform.IS_WINDOWS:
        return True

    vswhere = shutil.which("vswhere")
    if not vswhere:
        program_files_x86 = os.environ.get("ProgramFiles(x86)")
        if program_files_x86:
            candidate = (Path(program_files_x86) / "Microsoft Visual Studio" /
                         "Installer" / "vswhere.exe")
            if candidate.is_file():
                vswhere = str(candidate)
    if not vswhere:
        log("vswhere.exe was not found; cannot activate the MSVC SDK environment",
            error=True)
        return False

    found = proc.run([
        vswhere, "-products", "*", "-requires",
        "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
        "-property", "installationPath", "-format", "value", "-latest",
    ], timeout=30)
    if not found.ok:
        log("vswhere.exe could not locate an MSVC x64 toolchain", error=True)
        return False
    installation = next(
        (line.strip() for line in found.stdout.decode("utf-8", "replace").splitlines()
         if line.strip()),
        "",
    )
    vsdevcmd = Path(installation) / "Common7" / "Tools" / "VsDevCmd.bat"
    vsdevcmd_text = str(vsdevcmd)
    if (not vsdevcmd.is_file() or any(char in vsdevcmd_text for char in '"\r\n')):
        log(f"MSVC developer environment script is missing: {vsdevcmd}", error=True)
        return False

    cmd = os.environ.get("COMSPEC") or shutil.which("cmd.exe") or "cmd.exe"
    handle, script_name = tempfile.mkstemp(prefix="xray-vsdevcmd-", suffix=".cmd")
    os.close(handle)
    script = Path(script_name)
    try:
        script.write_text(
            "@echo off\n"
            f'call "{vsdevcmd_text}" -no_logo -arch=x64 -host_arch=x64 >nul\n'
            "if errorlevel 1 exit /b 1\n"
            "set\n",
            encoding="utf-8",
        )
        # A command file avoids cmd.exe's special /c quote stripping around a
        # batch path containing spaces.  /u gives us an encoding-independent
        # environment dump even when the caller uses a non-UTF-8 code page.
        activated = proc.run([cmd, "/d", "/u", "/c", script], timeout=30)
    finally:
        script.unlink(missing_ok=True)
    if not activated.ok:
        detail = activated.stderr.decode("utf-16-le", "replace").strip()
        suffix = f": {detail}" if detail else ""
        log(f"VsDevCmd.bat failed to activate the MSVC x64 environment{suffix}",
            error=True)
        return False

    values: dict[str, str] = {}
    text = activated.stdout.decode("utf-16-le", "replace").lstrip("\ufeff")
    for line in text.splitlines():
        key, separator, value = line.partition("=")
        normalized = key.upper()
        if separator and normalized in {"PATH", "INCLUDE", "LIB", "LIBPATH"}:
            values[normalized] = value
    if not all(values.get(key) for key in ("PATH", "INCLUDE", "LIB")):
        log("VsDevCmd.bat did not publish PATH, INCLUDE, and LIB", error=True)
        return False
    os.environ.update(values)
    log("MSVC x64 SDK environment activated")
    return True


def activate_windows_dynamic_asan_runtime(spec: BuildSpec, log) -> bool:
    """Expose Clang's Windows ASan DLL to every child in this lane.

    Linking records an import of ``clang_rt.asan_dynamic-x86_64.dll``; Windows
    then resolves that import from the executable directory or ``PATH``.  A
    standard LLVM installation keeps the DLL under the compiler resource
    directory, which is intentionally not a process-global PATH entry.  Ask
    the selected compiler for its own resource/runtime roots so this remains
    independent of the LLVM version and installation prefix.
    """
    if not platform.IS_WINDOWS:
        return True

    compiler = resolve_compiler_command(spec.c_compiler)
    roots: list[Path] = []
    for option in ("--print-runtime-dir", "--print-resource-dir"):
        result = proc.run([compiler, option], timeout=30)
        if not result.ok:
            continue
        reported = result.stdout.decode("utf-8", "replace").strip()
        if reported:
            roots.append(Path(reported))

    dll_name = "clang_rt.asan_dynamic-x86_64.dll"
    candidates: list[Path] = []
    for root in roots:
        candidates.extend((root, root / "lib" / "windows"))
    runtime_dir = next(
        (candidate for candidate in candidates
         if (candidate / dll_name).is_file()),
        None,
    )
    if runtime_dir is None:
        log(f"{dll_name} was not found under the selected Clang resource roots",
            error=True)
        return False

    path_entries = os.environ.get("PATH", "").split(os.pathsep)
    runtime_text = str(runtime_dir)
    if not any(entry and Path(entry) == runtime_dir for entry in path_entries):
        os.environ["PATH"] = runtime_text + os.pathsep + os.environ.get("PATH", "")
    log(f"Windows ASan runtime={runtime_text}")
    return True


def verify_configured(build_dir: Path, required_flag: str) -> str | None:
    """None when the tree really has the sanitizer on, else an error message.

    Checked even when the build is skipped: a caller may point the lane at a
    directory it configured itself, and a lane that silently runs a
    non-sanitized binary reports a clean result it never earned.
    """
    cache = cache_file(build_dir)
    if not cache.is_file():
        return None
    text = cache.read_text(encoding="utf-8")

    # Two shapes. `ENABLE_ASAN=ON` is a CMake option and appears as a BOOL
    # entry; a lane that instruments via raw flags instead passes a substring
    # (e.g. "-fsanitize=thread") that must occur somewhere in the cache.
    if "=" in required_flag and not required_flag.startswith("-"):
        name, value = required_flag.split("=", 1)
        actual_value = configured_value(build_dir, name)
        matches = actual_value == value
        if (
            name in {"CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER", "CMAKE_HOME_DIRECTORY"}
            and actual_value
            and value
        ):
            matches = _same_path(actual_value, value)
        if not matches:
            return f"{build_dir} is configured without {required_flag}"
        return None

    if required_flag not in text:
        return f"{build_dir} is configured without {required_flag}"
    return None


def configuration_targets(spec: BuildSpec) -> tuple[str, ...]:
    """The exact cache identity required before this build tree can run."""
    targets = (
        f"CMAKE_BUILD_TYPE={spec.build_type}",
        f"CMAKE_C_COMPILER={resolve_compiler_command(spec.c_compiler)}",
        f"CMAKE_CXX_COMPILER={resolve_compiler_command(spec.cxx_compiler)}",
        *spec.verification_targets(),
    )
    return tuple(dict.fromkeys(targets))


def verify_build_tree(spec: BuildSpec, project_dir: Path) -> str | None:
    """Return the first identity problem in a configured Ninja tree."""
    build_dir = spec.build_dir
    if not cache_file(build_dir).is_file():
        return f"{build_dir} has no CMakeCache.txt"
    actual_source = configured_value(build_dir, "CMAKE_HOME_DIRECTORY")
    expected_source = str(project_dir.resolve(strict=False))
    if actual_source is None or not _same_path(actual_source, expected_source):
        return (
            f"{build_dir} belongs to source root {actual_source!r}, "
            f"expected {expected_source!r}"
        )
    if configured_generator(build_dir) != "Ninja":
        return f"{build_dir} is not configured with Ninja"
    if not (build_dir / "build.ninja").is_file():
        return f"{build_dir} has no build.ninja"
    for required in configuration_targets(spec):
        if problem := verify_configured(build_dir, required):
            return problem
    return None


def stale_source(binary: Path, project_dir: Path) -> Path | None:
    """A source file newer than `binary`, or None when the binary is current."""
    if not binary.is_file():
        return None
    binary_mtime = binary.stat().st_mtime
    for root in SOURCE_ROOTS:
        target = project_dir / root
        if target.is_file():
            if target.stat().st_mtime > binary_mtime:
                return target
            continue
        if not target.is_dir():
            continue
        for path in target.rglob("*"):
            try:
                if path.is_file() and path.stat().st_mtime > binary_mtime:
                    return path
            except OSError:
                continue
    return None


def rebuild_reason(binary: Path, project_dir: Path) -> str | None:
    """Why this lane must build, or None when the existing tree is current.

    The lanes ask this instead of taking a skip-build flag. A flag puts the
    answer in the hands of whoever remembers to set it, and gets it wrong in
    both directions: unset on an unchanged tree it rebuilds a whole sanitized
    compiler for nothing, and set on a changed one the lane used to fail rather
    than build what it needed. The tree already knows which case it is in.

    Deciding by mtime is deliberately eager -- a checkout that only restores a
    file's timestamp triggers a rebuild that ccache then serves from cache.
    Erring the other way would report a clean sanitizer result the current tree
    never earned, which is the one outcome a gate may not produce.
    """
    if not binary.is_file():
        return "no existing binary"
    stale = stale_source(binary, project_dir)
    if stale is not None:
        try:
            stale = stale.relative_to(project_dir)
        except ValueError:
            pass
        return f"{stale} is newer than the binary"
    return None


def configure(spec: BuildSpec, project_dir: Path, jobs: int,
              timeout: float | None, log) -> bool:
    """Configure the tree, reusing an existing one unless its generator differs.

    Ninja is the project's one generator. A Makefiles tree costs the ASan lane
    roughly 700s of near-serial build against ~100s of tests, because CMake's
    recursive make barely parallelizes. CMake cannot switch generators in place,
    so a stale non-Ninja tree is discarded and reconfigured; ccache keeps the
    one-time cost small.
    """
    build_dir = spec.build_dir
    generator = configured_generator(build_dir)
    cache = cache_file(build_dir)
    if cache.is_file():
        actual_source = configured_value(build_dir, "CMAKE_HOME_DIRECTORY")
        expected_source = str(project_dir.resolve(strict=False))
        if actual_source is not None and not _same_path(actual_source, expected_source):
            log(
                f"{build_dir} belongs to source root {actual_source!r}; "
                f"refusing to replace it with {expected_source!r}",
                error=True,
            )
            return False
        if actual_source is None:
            log(f"{build_dir} has no source-root identity; reconfiguring")
            shutil.rmtree(build_dir, ignore_errors=True)
            generator = None

    if generator is not None and generator != "Ninja":
        log(f"{build_dir} was configured with '{generator}'; reconfiguring with Ninja")
        shutil.rmtree(build_dir, ignore_errors=True)
        generator = None

    # CMake writes the cache before it finishes generating build.ninja. An
    # interrupted configure therefore looks like a matching Ninja tree but
    # cannot be built. Reconfigure that incomplete tree instead of treating
    # the cache alone as reusable authority.
    if generator == "Ninja" and not (build_dir / "build.ninja").is_file():
        log(f"{build_dir} has no build.ninja; reconfiguring incomplete Ninja tree")
        shutil.rmtree(build_dir, ignore_errors=True)
        generator = None

    # Reuse requires the sanitizer flags to match too, not just the generator.
    # A tree left behind by an interrupted or differently-configured run can be
    # a perfectly good Ninja tree with the sanitizer OFF; reusing it would build
    # an uninstrumented binary and let the lane report a clean result it never
    # earned. Checked before the build, because verify_configured() afterwards
    # would only turn that into a late failure instead of a correct run.
    if generator is not None:
        mismatched = [flag for flag in configuration_targets(spec)
                      if verify_configured(build_dir, flag) is not None]
        if mismatched:
            log(f"{build_dir} is configured without {', '.join(mismatched)}; reconfiguring")
            shutil.rmtree(build_dir, ignore_errors=True)
            generator = None

    if generator is not None:
        log(f"reusing existing configuration in {build_dir}")
        return True

    if not shutil.which("ninja"):
        log("ninja not found -- install it (brew install ninja / apt-get install ninja-build)",
            error=True)
        return False

    log(f"configuring {build_dir} (Ninja)")
    argv = [
        "cmake", "-S", project_dir, "-B", build_dir, "-G", "Ninja",
        f"-DCMAKE_BUILD_TYPE={spec.build_type}",
        f"-DCMAKE_C_COMPILER={resolve_compiler_command(spec.c_compiler)}",
        f"-DCMAKE_CXX_COMPILER={resolve_compiler_command(spec.cxx_compiler)}",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
    ]
    argv.extend(f"-D{flag}" for flag in spec.sanitizer_flags)
    argv.extend(f"-D{flag}" for flag in spec.extra_cache)
    result = proc.run(argv, timeout=timeout)
    if not result.ok:
        log("configure failed", error=True)
        log(result.combined_text(), error=True)
        return False
    return True


def build(spec: BuildSpec, jobs: int, timeout: float | None, log) -> bool:
    argv = ["cmake", "--build", spec.build_dir, "-j", str(jobs)]
    if spec.targets:
        argv.append("--target")
        argv.extend(spec.targets)
    result = proc.run(argv, timeout=timeout)
    if not result.ok:
        log("build failed", error=True)
        log(result.combined_text()[-8000:], error=True)
        return False
    return True


def _selection(include: str, exclude: str) -> list[str]:
    return (["-R", include] if include else []) + (["-E", exclude] if exclude else [])


def ctest_inventory(build_dir: Path, include: str = "", exclude: str = "") -> set[str]:
    """Ask CTest itself which names its regexes select. Discovery failure is fatal."""
    result = proc.run(["ctest", "--test-dir", str(build_dir), "--show-only=json-v1",
                       *_selection(include, exclude)], timeout=120)
    if not result.ok:
        raise ValueError("CTest discovery failed: " + result.combined_text())
    tests = json.loads(result.stdout)["tests"]
    names = {test["name"] for test in tests}
    if len(names) != len(tests) or "" in names:
        raise ValueError("Duplicate or unnamed CTest registration")
    if include or exclude:
        missing = [test["name"] for test in tests if not test.get("command") or not test["command"][0]]
        if missing:
            raise ValueError(f"Missing CTest commands: {sorted(missing)}")
    return names


def ctest(build_dir: Path, *, include: str = "", exclude: str = "", jobs: int = 1,
          timeout_each: int = 300, timeout: float | None = None,
          junit: Path | None = None) -> proc.ProcResult:
    argv = ["ctest", "--test-dir", str(build_dir), "--output-on-failure",
            "-j", str(jobs), "--timeout", str(timeout_each)]
    argv.extend(_selection(include, exclude))
    if junit is not None:
        argv.extend(["--no-tests=error", "--test-output-size-passed", str(1 << 24),
                     "--test-output-size-failed", str(1 << 24), "--output-junit", str(junit)])
    return proc.run(argv, timeout=timeout)


def default_jobs(env_var: str) -> int:
    """Sanitizer lanes run RUN_SERIAL, so they own the machine: default to all
    cores rather than a fixed number that leaves most of them idle."""
    return platform.env_int(env_var, platform.cpu_count())


class LaneLog:
    """Prefixed progress output, matching the shell lanes' `== [name]` shape."""

    def __init__(self, name: str) -> None:
        self.name = name

    def __call__(self, message: str, *, error: bool = False) -> None:
        import sys

        stream = sys.stderr if error else sys.stdout
        mark = "!!" if error else "=="
        stream.write(f"{mark} [{self.name}] {message}\n")
        stream.flush()
