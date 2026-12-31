#!/usr/bin/env python3
"""Run tests in a tree that a sanitizer instruments.

    scripts/sanitize.py address           AddressSanitizer and UndefinedBehaviorSanitizer
    scripts/sanitize.py leak              the same with leak reports; Linux only
    scripts/sanitize.py thread            ThreadSanitizer; not on Windows
    scripts/sanitize.py address -R NAME   a selection; every option of CTest works

Each kind has a build tree of its own (build-asan, build-lsan, build-tsan), which every run
configures again, so a tree without the instrumentation cannot pass for one that has it.
tests/quarantine.txt judges the result, and a report of a sanitizer is never a known failure.

Environment: XR_BUILD_DIR names another tree; see t.py for the rest. A value of ASAN_OPTIONS,
UBSAN_OPTIONS, LSAN_OPTIONS or TSAN_OPTIONS replaces the one of this script.
"""

from __future__ import annotations

import os
import shutil
import sys
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests/lib"))
import t  # noqa: E402
from affected_tests import Failure, run_tool  # noqa: E402
from xraytest import buildlock, msvc, platform, proc  # noqa: E402

UBSAN = "print_stacktrace=1:halt_on_error=1"
ASAN = "abort_on_error=1:symbolize=1:strict_string_checks=1:detect_stack_use_after_return=1"
RUNTIME = "clang_rt.asan_dynamic-x86_64.dll"


@dataclass
class Kind:
    folder: str
    switches: "tuple[str, ...]"
    environment: "dict[str, str]"
    hosts: "tuple[str, ...]" = ("darwin", "linux", "win32")
    # The tests of a run that names none.
    selection: "list[str]" = field(default_factory=list)


KINDS = {
    "address": Kind("build-asan", ("ENABLE_ASAN", "ENABLE_UBSAN"),
                    {"ASAN_OPTIONS": ASAN + ":detect_leaks=0", "UBSAN_OPTIONS": UBSAN}),
    "leak": Kind("build-lsan", ("ENABLE_ASAN", "ENABLE_UBSAN"),
                 {"ASAN_OPTIONS": ASAN + ":detect_leaks=1", "UBSAN_OPTIONS": UBSAN,
                  "LSAN_OPTIONS": f"suppressions={ROOT / 'scripts/lsan.supp'}:print_suppressions=0"},
                 ("linux",), ["-R", "^test_"]),
    # Every race of a test is reported, not only the first.
    "thread": Kind("build-tsan", ("ENABLE_TSAN",), {"TSAN_OPTIONS": "halt_on_error=0:exitcode=86"},
                   ("darwin", "linux"), ["-L", "^(concurrency|native-runtime)$"]),
}


def compilers() -> "tuple[str, str]":
    if not platform.IS_WINDOWS:
        return "clang", "clang++"
    found = shutil.which("clang-cl") or Path(os.environ.get("ProgramFiles", ""), "LLVM/bin/clang-cl.exe")
    if not Path(found).is_file():
        raise Failure("clang-cl was not found; install LLVM or put it on PATH")
    return (Path(found).as_posix(),) * 2


def expose_windows_runtime(compiler: str) -> None:
    """Instrumented programs load this library, and only the compiler knows where it is."""
    resources = Path(run_tool([compiler, "--print-resource-dir"]).strip())
    folder = next((path for path in (resources / "lib/windows", resources / "lib/x86_64-pc-windows-msvc")
                   if (path / RUNTIME).is_file()), None)
    if folder is None:
        raise Failure(f"{compiler} comes without {RUNTIME}")
    os.environ["PATH"] = str(folder) + os.pathsep + os.environ.get("PATH", "")


def configure(kind: Kind, build: Path) -> None:
    c, cxx = compilers()
    options = ["CMAKE_BUILD_TYPE=Debug", f"CMAKE_C_COMPILER={c}", f"CMAKE_CXX_COMPILER={cxx}",
               "XR_XIR_PARANOID=ON", *(f"{switch}=ON" for switch in kind.switches)]
    if platform.IS_WINDOWS:
        expose_windows_runtime(c)
        # The runtime replaces the allocator of the release CRT only.
        options.append("CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL")
    command = ["cmake", "-S", ROOT, "-B", build, "-G", "Ninja", *(f"-D{option}" for option in options)]
    if proc.run_passthrough(command):
        raise Failure("CMake could not configure the instrumented tree")


def main(arguments: "list[str]") -> int:
    if not arguments or arguments[0] not in KINDS:
        print(__doc__.strip(), file=sys.stdout if arguments[:1] in (["-h"], ["--help"]) else sys.stderr)
        return 0 if arguments[:1] in (["-h"], ["--help"]) else 2
    kind = KINDS[arguments[0]]
    if sys.platform not in kind.hosts:
        print(f"sanitize.py: no {arguments[0]} sanitizer on {sys.platform}", file=sys.stderr)
        return 2
    for name, value in kind.environment.items():
        os.environ.setdefault(name, value)
    build = Path(os.environ.get("XR_BUILD_DIR", ROOT / kind.folder))
    return t.guarded(build, lambda: (msvc.activate(), configure(kind, build),
                                     t.run(build, arguments[1:] or kind.selection))[-1])


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
