#!/usr/bin/env python3
"""Focused ASan+UBSan lane: the compiler's memory-safety defense line.

Builds the compiler with AddressSanitizer + UndefinedBehaviorSanitizer and runs
a focused, time-bounded surface that reliably reproduces the compiler
memory-safety accident classes this lane exists for:

  1. all C unit tests
  2. a fast backend-diff subset (VM vs native, task-190 cases)
  3. two real workloads compiled end-to-end to C: the xxhash port and the
     committed bili-analysis-server fixture

Leaks are deliberately OFF (detect_leaks=0): Apple/Homebrew clang ships ASan
without a leak detector, and process-exit leaks are the separate lsan_strict
lane's job. ASan/UBSan themselves stay fully on and abort on first error.

ONE IMPLEMENTATION, ALL PLATFORMS. This replaces three drifted scripts:
run_asan_focused.sh (214 lines), run_asan_focused.ps1 (104), and
run_asan_focused_windows.ps1 (221). The drift was not cosmetic -- the .ps1 ran
only the bili fixture, skipping both the xxhash workload and the backend-diff
subset, while claiming the same lane name. It also had no reference from
CMakeLists or CI: dead code that could only rot.

Environment overrides:
    XR_ASAN_JOBS          parallel build/test jobs (default: all cores)
    XR_ASAN_BUILD_DIR     ASan build directory (default: build-asan)
    XR_ASAN_CTEST_REGEX   unit test name regex (default: ^test_)
    XR_ASAN_CTEST_EXCLUDE unit tests kept out of the memory-safety surface
    XR_ASAN_CTEST_SERIAL_REGEX subprocess tests kept out of the saturated lane
    XR_ASAN_DIFF_REGEX    backend-diff subset regex
    XR_ASAN_XXHASH_MAIN   path to the xxhash port entry
    XR_ASAN_BILI_MAIN     path to the committed bili fixture
    XR_BUILD_LOCK_TIMEOUT build-tree lease wait in seconds (default: 600)
"""

from __future__ import annotations

import os
import re
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
from pathlib import Path


def _bootstrap() -> None:
    lib = Path(__file__).resolve().parent.parent / "tests" / "lib"
    if str(lib) not in sys.path:
        sys.path.insert(0, str(lib))


_bootstrap()
from xraytest import buildlock, platform, proc, quarantine, sanitizer  # noqa: E402

PROJECT_DIR = Path(__file__).resolve().parent.parent
LANE = "asan_focused"

# Native-toolchain / subprocess integration tests are out of the memory-safety
# surface: they drive a full native AOT compile+link (assuming the default
# build/ cache layout) or run the compiler as a subprocess under tight
# hardcoded timeouts, so under ASan they fail for environmental reasons
# (slowdown, cache mismatch) rather than any memory bug.
# test_xi_cgen is a Release code-shape contract: many assertions intentionally
# pin cache/elision decisions that a Debug sanitizer build is allowed to change.
# This lane still exercises the sanitized compiler and C generator below via
# real AOT workloads and the backend-diff subset.
DEFAULT_CTEST_EXCLUDE = (
    "native_error_abi|param_mode_diagnostics|param_contract|test_cli_toolchain|"
    "test_lsp_protocol_transcript|test_xi_cgen|test_xr_program_aot_providers"
)
# These tests start short-lived subprocesses under public protocol timeouts;
# run them serially so a saturated ASan lane cannot consume those budgets
# through scheduler starvation.
DEFAULT_SERIAL_REGEX = "^(test_cli_toolchain|test_lsp_protocol_transcript)$"
DEFAULT_DIFF_REGEX = "task190_.*_backend_diff"

ASAN_OPTIONS = ("detect_leaks=0:abort_on_error=1:symbolize=1:"
                "strict_string_checks=1:detect_stack_use_after_return=1")
UBSAN_OPTIONS = "print_stacktrace=1:halt_on_error=1"

USAGE = """usage: run_asan_focused.py [-h|--help]

Run the ASan+UBSan lane. Select its build tree with XR_ASAN_BUILD_DIR; all execution settings are explicit
environment variables documented in this module's header.

"""


# A known language refusal cannot excuse a sanitizer finding or a dead
# subprocess. Some drivers include the exit code or stderr in a JSON report.
FATAL = re.compile(
    rb"(?:Address|UndefinedBehavior|Leak)Sanitizer:|:\d+:\d+: runtime error:|"
    rb"interception_win:|DEADLYSIGNAL|TimeoutExpired|timed out waiting for LSP response|"
    rb"(?:exit_code|returncode)[\"']?\s*[:=]\s*(?:-[1-9]\d*|0x[c-f][\da-f]{7}|[23]\d{9})\b", re.I)


def check_group(report: Path, selected: set[str], registered: set[str],
                entries: list[quarantine.Entry], build_dir: Path, result: proc.ProcResult) -> list[str]:
    """Require complete, normal execution before comparing known failures."""
    results = quarantine.read_junit(report)
    problems = []
    if not selected <= registered:
        problems.append(f"unregistered tests: {sorted(selected - registered)}")
    if selected != results.keys():
        problems.append(f"missing {sorted(selected - results.keys())}, "
                        f"unexpected {sorted(results.keys() - selected)}")
    failed = any(state == "fail" for state, _ in results.values())
    if result.timed_out or result.returncode != (8 if failed else 0):
        problems.append(f"CTest exit={result.returncode}, timed out={result.timed_out}")
    for case in ET.parse(report).iter("testcase"):
        name = case.attrib["name"]
        failure = case.find("failure")
        wanted = "fail" if failure is not None else "run"
        if (case.find("skipped") is not None or case.find("error") is not None or
                case.get("status") != wanted or
                (failure is not None and failure.get("message") != "Failed")):
            problems.append(f"{name}: abnormal or missing execution")
        if failure is not None and not results[name][1].strip():
            problems.append(f"{name}: missing failure output")
        if FATAL.search(ET.tostring(case, encoding="utf-8")):
            problems.append(f"{name}: sanitizer or process failure")
    if FATAL.search(result.stdout) or FATAL.search(result.stderr):
        problems.append("sanitizer or process failure in CTest output")
    problems.extend(quarantine.compare(entries, results, registered,
                                       quarantine.host_name(), quarantine.build_name(build_dir)))
    return problems


def run_group(log, build_dir: Path, evidence: Path, registered: set[str],
              entries: list[quarantine.Entry], label: str, include: str,
              exclude: str, jobs: int, timeout_each: int,
              timeout: float | None) -> bool:
    log(f"{label}: regex={include}, exclude={exclude}, jobs={jobs}")
    try:
        selected = sanitizer.ctest_inventory(build_dir, include, exclude)
        if not selected:
            if label == "unit":
                log("no matching unit tests", error=True)
                return False
            log(f"{label}: no matching tests registered")
            return True
        report = evidence / f"{label}.xml"
        result = sanitizer.ctest(build_dir, include=include, exclude=exclude, jobs=jobs,
                                 timeout_each=timeout_each, timeout=timeout, junit=report)
        (evidence / f"{label}.stdout").write_bytes(result.stdout)
        (evidence / f"{label}.stderr").write_bytes(result.stderr)
        problems = check_group(report, selected, registered, entries, build_dir, result)
    except (OSError, ValueError, KeyError, ET.ParseError, quarantine.QuarantineError) as error:
        log(f"{label}: {error}", error=True)
        return False
    if problems:
        sanitizer.write_console(sys.stdout, result.combined_text())
        for problem in problems:
            log(f"{label}: {problem}", error=True)
        return False
    log(f"{label}: {len(selected)} results match the table")
    return True


def compile_workload(log, xray: Path, main: Path, label: str,
                     timeout: float | None, required: bool,
                     evidence: Path | None = None) -> bool:
    """AOT-compile a real workload to C only. Exercises the whole front end and
    code generator on code far larger than any unit test."""
    if not main.is_file():
        if required:
            log(f"required {label} fixture missing at {main}", error=True)
            return False
        log(f"{label} not found at {main}; skipping real-workload compile")
        return True

    project = main.parent.parent
    handle, out_path = tempfile.mkstemp(prefix=f"asan_{label}_", suffix=".c")
    os.close(handle)
    out = Path(out_path)
    try:
        log(f"AOT-compiling (emit C only) {label}: {main}")
        result = proc.run([xray, "build", main, "--native", "--c-only", "-o", out],
                          cwd=project, timeout=timeout)
        if evidence is not None:
            (evidence / f"{label}.stdout").write_bytes(result.stdout)
            (evidence / f"{label}.stderr").write_bytes(result.stderr)
        if (not result.ok or FATAL.search(result.stdout) or FATAL.search(result.stderr)
                or not out.is_file() or not out.stat().st_size):
            log(f"{label} AOT emit failed", error=True)
            sanitizer.write_console(sys.stderr, result.combined_text()[-8000:])
            return False
        log(f"{label} AOT emit OK: {out.stat().st_size} bytes")
        return True
    finally:
        out.unlink(missing_ok=True)


def _run_main(argv: list[str]) -> int:
    log = sanitizer.LaneLog(LANE)
    jobs = sanitizer.default_jobs("XR_ASAN_JOBS")
    build_dir = PROJECT_DIR / os.environ.get("XR_ASAN_BUILD_DIR", "build-asan")
    timeout = platform.env_timeout("XR_ASAN_TIMEOUT", 3600)

    ctest_regex = os.environ.get("XR_ASAN_CTEST_REGEX", "^test_")
    ctest_exclude = os.environ.get("XR_ASAN_CTEST_EXCLUDE", DEFAULT_CTEST_EXCLUDE)
    serial_regex = os.environ.get("XR_ASAN_CTEST_SERIAL_REGEX", DEFAULT_SERIAL_REGEX)
    diff_regex = os.environ.get("XR_ASAN_DIFF_REGEX", DEFAULT_DIFF_REGEX)

    if "XR_ASAN_BUILD_TARGETS" in os.environ:
        log(
            "this lane builds everything; "
            "XR_ASAN_BUILD_TARGETS is not allowed",
            error=True,
        )
        return 1

    xxhash_main = Path(os.environ.get(
        "XR_ASAN_XXHASH_MAIN",
        str(PROJECT_DIR.parent / "xray-ports" / "ports" / "xxhash" / "src" / "main.xr")))
    bili_main = Path(os.environ.get(
        "XR_ASAN_BILI_MAIN",
        str(PROJECT_DIR / "tests/meta/fixtures/bili-analysis-server/src/main.xr")))

    os.environ["ASAN_OPTIONS"] = ASAN_OPTIONS
    os.environ["UBSAN_OPTIONS"] = UBSAN_OPTIONS
    os.environ["PYTHONUTF8"] = "1"
    os.environ["PYTHONIOENCODING"] = "utf-8"
    os.environ["XRAY_STDLIB_PATH"] = str(PROJECT_DIR / "stdlib")

    log(f"ROOT={PROJECT_DIR}")
    log(f"build dir={build_dir.name} jobs={jobs}")

    c_compiler = "clang-cl" if platform.IS_WINDOWS else "clang"
    cxx_compiler = "clang-cl" if platform.IS_WINDOWS else "clang++"
    resolved_c_compiler = Path(sanitizer.resolve_compiler_command(c_compiler)).as_posix()
    resolved_cxx_compiler = Path(sanitizer.resolve_compiler_command(cxx_compiler)).as_posix()
    spec = sanitizer.BuildSpec(
        build_dir=build_dir,
        sanitizer_flags=(
            "ENABLE_ASAN=ON",
            "ENABLE_UBSAN=ON",
        ),
        # clang-cl's ASan runtime interposes the release UCRT allocator.  A
        # Debug-profile build that links ucrtbased.dll instead reports false
        # cross-allocator bad-free failures from _putenv_s before reaching the
        # code under test.  Keep Debug code generation while selecting the
        # supported dynamic release CRT explicitly.
        extra_cache=("CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL",),
        # VsDevCmd can put its own clang-cl first on PATH. Use the same
        # drivers for runtime discovery, configuration and cache verification.
        c_compiler=resolved_c_compiler,
        cxx_compiler=resolved_cxx_compiler,
        verify_cache_contains=(
            "ENABLE_ASAN=ON",
            "ENABLE_UBSAN=ON",
            "CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL",
            f"CMAKE_C_COMPILER={resolved_c_compiler}",
            f"CMAKE_CXX_COMPILER={resolved_cxx_compiler}",
        ),
    )

    if not sanitizer.activate_windows_msvc_environment(log):
        return 1
    if not sanitizer.activate_windows_dynamic_asan_runtime(spec, log):
        return 1

    xray = build_dir / platform.exe_name("xray")
    if not sanitizer.configure(spec, PROJECT_DIR, jobs, timeout, log):
        return 1
    log("incrementally building the complete ASan/UBSan tree")
    # Ninja, not the CLI timestamp, owns target-level dependency freshness.
    # Invoking it on every run is cheap when current and cannot omit changed
    # tests, scripts, generated inputs, or deleted dependencies from the gate.
    if not sanitizer.build(spec, jobs, timeout, log):
        return 1

    problem = sanitizer.verify_build_tree(spec, PROJECT_DIR)
    if problem:
        log(problem, error=True)
        return 1
    if not (xray.is_file() and os.access(xray, os.X_OK)):
        log(f"ASan xray binary not found at {xray}", error=True)
        return 1

    try:
        registered = sanitizer.ctest_inventory(build_dir)
        entries = quarantine.parse((PROJECT_DIR / "tests/quarantine.txt").read_text(encoding="utf-8"))
    except (OSError, ValueError, KeyError, quarantine.QuarantineError) as error:
        log(f"cannot load test inventory: {error}", error=True)
        return 1
    evidence = Path(tempfile.mkdtemp(prefix="asan-results-", dir=build_dir))
    log(f"evidence={evidence}")
    # Keep the complete evidence even when an earlier group failed.
    groups = (("unit", ctest_regex, ctest_exclude, jobs, 300),
              ("serial", serial_regex, "", 1, 300),
              ("diff", diff_regex, "", jobs, 600))
    outcomes = [run_group(log, build_dir, evidence, registered, entries, *group, timeout)
                for group in groups]
    for main, label, required in ((xxhash_main, "xxhash", False), (bili_main, "bili", True)):
        try:
            outcomes.append(compile_workload(log, xray, main, label, timeout, required, evidence))
        except OSError as error:
            log(f"{label}: {error}", error=True)
            outcomes.append(False)
    if not all(outcomes):
        return 1

    log("PASS")
    return 0


def main(argv: list[str]) -> int:
    arguments = argv[1:]
    if arguments:
        if len(arguments) == 1 and arguments[0] in ("-h", "--help"):
            print(USAGE, end="")
            return 0
        print(f"run_asan_focused.py: unrecognized arguments: {' '.join(arguments)}",
              file=sys.stderr)
        return 2

    build_dir = PROJECT_DIR / os.environ.get("XR_ASAN_BUILD_DIR", "build-asan")
    log = sanitizer.LaneLog(LANE)
    try:
        lease = buildlock.BuildTreeLock(build_dir)
        started = time.perf_counter()
        with lease:
            log(f"build-tree lease acquired after "
                f"{time.perf_counter() - started:.3f}s: {lease.build_dir}")
            return _run_main(argv)
    except (ValueError, TimeoutError) as error:
        log(f"build-tree lease failed: {error}", error=True)
        return 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
