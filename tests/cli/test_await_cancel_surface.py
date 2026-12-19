#!/usr/bin/env python3
"""Public output, terminal status and cleanup observations on both backends."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.diagnostics import fixture_stderr

INVOKE_FIXTURES = Path(__file__).resolve().parents[1] / "fixtures/lir_cli/invoke_try_assert"
INVOKE_CASES = json.loads((INVOKE_FIXTURES / "cases.json").read_text(encoding="utf-8"))


def invoke_case(name: str) -> tuple[Path, str, int, str]:
    case = INVOKE_CASES[name]
    return INVOKE_FIXTURES / f"{name}.xr", case["stdout"], case["exit"], case["stderr"]


BEHAVIOR_FIXTURES = Path(__file__).resolve().parents[1] / "fixtures/lir_cli/await_cancel"
BEHAVIOR_CASES = json.loads((BEHAVIOR_FIXTURES / "cases.json").read_text(encoding="utf-8"))


def behavior_case(name: str) -> tuple[Path, str, int, str]:
    case = BEHAVIOR_CASES[name]
    return BEHAVIOR_FIXTURES / f"{name}.xr", case["stdout"], case["exit"], case["stderr"]


CASES = {
    "never": invoke_case("await_never_aggregates"),
    "missing_try": invoke_case("g11_missing_try"),
    "await_chain": behavior_case("await_chain"),
    "observe": behavior_case("observe"),
    "scope_failure": behavior_case("scope_failure"),
    "scope_independent": behavior_case("scope_independent"),
    "all_cancel": behavior_case("all_cancel"),
    "first_cancel": behavior_case("first_cancel"),
    "closed_send": invoke_case("closed_send"),
    "closed_results": behavior_case("closed_results"),
    "closed_results_fatal": behavior_case("closed_results_fatal"),
    "select_send": invoke_case("select_send"),
    "select_closed": (INVOKE_FIXTURES.parent / "channel_select/guarded_closed.xr", "", 1, "[Uncaught Panic] E0702: cannot send on a closed channel\n"),
    "markers": invoke_case("markers"),
    "timeout_success": behavior_case("timeout_success"),
    "timeout_unit": behavior_case("timeout_unit"),
    "timeout_error": behavior_case("timeout_error"),
    "timeout_cancel": behavior_case("timeout_cancel"),
    "timeout_expired": behavior_case("timeout_expired"),
    "parent_scope_cancel": behavior_case("parent_scope_cancel"),
    "a03_panic_only_pure": invoke_case("a03_panic_only_pure"),
    "a03_a07_a08_spec": behavior_case("a03_a07_a08_spec"),
    "a03_a07_a08_spec_closed": behavior_case("a03_a07_a08_spec_closed"),
    "a02_error_expressions": behavior_case("a02_error_expressions"),
    "a08_direct_throw_mixed": invoke_case("a08_direct_throw_mixed"),
    "a10_consumed_sources": invoke_case("a10_consumed_sources"),
    "a11_generic_business": behavior_case("a11_generic_business"),
    "a10_dead_handler_generic_storage": invoke_case("a10_dead_handler_generic_storage"),
    "a12_declared_indirect": behavior_case("a12_declared_indirect"),
    "a15_separate_channels": behavior_case("a15_separate_channels"),
    "a16_handler_escape": behavior_case("a16_handler_escape"),
    "a17_independent_panic": behavior_case("a17_independent_panic"),
    "a17_independent_panic_assert": behavior_case("a17_independent_panic_assert"),
    "a17_optional_cancellation": behavior_case("a17_optional_cancellation"),
    "a17_assert_cancellation": behavior_case("a17_assert_cancellation"),
    "a17_assert_business": behavior_case("a17_assert_business"),
    "a17_assert_uncaught": behavior_case("a17_assert_uncaught"),
    "a21_cancel_cleanup_fatal": behavior_case("a21_cancel_cleanup_fatal"),
    "timeout_parenthesized_read": behavior_case("timeout_parenthesized_read"),
}

# Keep the legacy case selectors available while the language runner exercises
# each checked refusal through VM, C emission, and native build.
REJECTED = {
    name.removeprefix("g11_"): INVOKE_FIXTURES / f"{name}.xr"
    for name in INVOKE_CASES
    if (name.startswith("g11_") and name != "g11_missing_try") or name == "a10_dead_handler_redundant"
}


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--engine", choices=("vm", "native"), required=True)
    parser.add_argument("--case", choices=(*CASES, *REJECTED))
    args = parser.parse_args()
    binary = args.binary.resolve()
    env = dict(os.environ, PYTHONUTF8="1", NO_COLOR="1")
    failures = []
    with tempfile.TemporaryDirectory(prefix="await-cancel-") as directory:
        for name, source in REJECTED.items():
            if args.case and args.case != name:
                continue
            result = subprocess.run([str(binary), "check", str(source)], cwd=args.root,
                                    env=env, capture_output=True, timeout=30)
            diagnostic = (source.name + INVOKE_CASES[source.stem]["source_error"]).encode("utf-8")
            lines = result.stderr.splitlines()
            matches = bool(lines and lines[0].endswith(diagnostic))
            if result.returncode != 1 or result.stdout or not matches:
                failures.append(f"{name}: expected {diagnostic!r}, got {result.returncode}, {result.stderr!r}")
            else:
                print(f"PASS {args.engine} rejected_{name}")
        for name, (source, stdout, status, stderr) in CASES.items():
            if args.case and args.case != name:
                continue
            refusal = BEHAVIOR_CASES.get(name, {}).get("lowering_error")
            if refusal is not None:
                # Both engines stop at the recorded diagnostic. The expected
                # run stays in the manifest for the build that gets past it.
                product = Path(directory) / name
                command = ["run", str(source)] if args.engine == "vm" else ["build", str(source), "-o", str(product)]
                result = subprocess.run([str(binary), *command], cwd=args.root, env=env, capture_output=True, timeout=30)
                actual = (result.stdout, result.returncode, result.stderr)
                expected = (b"", 1, f"{source}{refusal}\n".encode("utf-8"))
                if actual != expected or product.exists():
                    failures.append(f"{name}: recorded refusal {expected!r}, got {actual!r}")
                else:
                    print(f"REFUSED {args.engine} {name}")
                continue
            command = [str(binary), "run", str(source)]
            if args.engine == "native":
                executable = Path(directory) / (name + (".exe" if os.name == "nt" else ""))
                built = subprocess.run([str(binary), "build", str(source), "-o", str(executable)],
                                       cwd=args.root, env=env, capture_output=True, timeout=30)
                if built.returncode:
                    failures.append(f"{name}: build failed\n{built.stdout!r}\n{built.stderr!r}")
                    continue
                command = [str(executable)]
            result = subprocess.run(command, cwd=args.root, env=env, capture_output=True, timeout=30)
            actual = (result.stdout, result.returncode, result.stderr)
            expected = (stdout.encode(), status, fixture_stderr(stderr, source))
            if actual != expected:
                failures.append(f"{name}: expected {expected!r}, got {actual!r}")
            else:
                print(f"PASS {args.engine} {name}")
    if failures:
        raise AssertionError("\n".join(failures))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
