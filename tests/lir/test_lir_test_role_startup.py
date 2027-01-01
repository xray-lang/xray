"""Run one selected test of a file, with its hooks, through bytecode and generated C.

The bytecode runs in the process that compiles it. All of the generated C is one
executable, and both have to end in the same way with the same output.
"""

from __future__ import annotations

import argparse
import os
import sys
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import test_actions
from xraytest.artifacts import run_attempt
from xraytest.generated_c import Image, add_arguments, execute, shown, work_folder

REJECTED = b"no matching root-module @test declaration\n"
SESSION = """
#define TEST_ROLE_SESSION_CLOSE_CONTROL 1
#define TEST_ROLE_SESSION_HOST_ONLY 1
#include "test_role_session_selection.h"
"""
# What each test of test-role-session-withdraw.xr prints before its cancellation.
WITHDRAWN = {
    "withdrawal": b"alone cancelled\ntree cancelled\nlate cancelled\ntrue\n",
    "pinned_receive": b"5\nleft\n",
    "pinned_await": b"5\ntree cancelled\n",
    "pinned_turns": b"5\nleft\n",
    "busy": b"partner cancelled\nother cancelled\n2\n",
    "checkpoint": b"2\n",
}
MANAGED_ERROR = '''enum TestRefusal { Denied { reason: string } }
@test
fn denied() throws(TestRefusal) { throw TestRefusal.Denied { reason: "unsupported" } }
'''
SELECTED_EXPECTATION = '''var state: i64 = 41
@test
fn selected() {
    expectEqual(state, 42, "wrong state")
    print(99)
}
'''
CONTEXTUAL_EQUALITY = '''@test
fn contextual() {
    var expected: f64 = 1.0
    expectEqual(1.0, 1)
    expectEqual(expected, 1)
    print(42)
}
'''


@dataclass
class Row:
    """One start: what is compiled, how it is run, and how it ends."""
    source: Path
    test: str
    status: int
    stdout: bytes
    # All of stderr, or a check of it.
    stderr: object = b""
    options: tuple = ()  # Of the compiler.
    run: tuple = ()
    image: str = ""  # The program of another row that this one runs again.


def panic(source: Path, message: str):
    """A failed assertion, at its place in the source."""
    line, text = next((line, text) for line, text in enumerate(source.read_text(encoding="utf-8").splitlines(), 1)
                      if f'assert(false, "{message}")' in text)
    start = f"[Uncaught Panic] E0445: {message}\n    at ".encode()
    end = f"{source.name}:{line}:{text.index('assert(') + 1}\n".encode()
    return lambda error: error.startswith(start) and error.endswith(end) and error.count(b"\n") == 2


def rows(args, work: Path) -> dict[str, Row]:
    fixtures = args.source_root / "tests/lir/programs"
    startup, blocked = fixtures / "test-role-startup.xr", fixtures / "test-role-init-failure.xr"
    (work / "test-role-helper.xr").write_bytes((fixtures / "test-role-helper.xr").read_bytes())

    def written(name: str, text: str) -> Path:
        return test_actions.write_source(work, f"test-role-{name}.xr", text)

    ordinary = written("ordinary-stderr", test_actions.ORDINARY_STDERR)
    imitating = written("panic-stderr", test_actions.PANIC_STDERR)
    message = written("panic-message", test_actions.PANIC_MESSAGE)
    output = written("panic-output", test_actions.PANIC_OUTPUT)
    managed = written("managed-error", MANAGED_ERROR)
    typed, actions = fixtures / "test-role-session-typed-error.xr", fixtures / "test-role-session-actions.xr"
    control = fixtures / "test-role-session-control.xr"
    table = {
        # A test may write the words of the runner. The report follows them as it is.
        "stderr-ordinary": Row(ordinary, "subject", 1, b"", lambda error: error.startswith(
            b"[Test] subject\n[Uncaught Panic] E0413: guest text\n[Test] subject\n[Uncaught Panic] E0445: another copy\n"
            b"[Uncaught Panic] E0445: actual assertion\n[Test] subject\n[Uncaught Panic] E0445: inside\n    at ")),
        "chosen": Row(startup, "chosen_test", 0, b"41\n93\n42\n"),
        "failing": Row(startup, "failing_test", 1, b"41\n93\n43\n", panic(startup, "selected test failure")),
        # A second header in the message is user text. The next file has its own
        # root with the same private name and the same imported helper.
        "multiline": Row(message, "multiline", 1, b"", lambda error: error.startswith(
            b"[Uncaught Panic] E0445: first\n[Test] multiline\n[Uncaught Panic] E0413: still the message\n    at ")
            and error.endswith(b"test-role-panic-message.xr:6:5\n")),
        "next-file": Row(written("panic-next", test_actions.PANIC_NEXT), "multiline", 0, b"42\n"),
        "expect-throws": Row(args.source_root / "demos/07-advanced/testing.xr", "test_exceptions", 0, b""),
        "expectation": Row(written("expectation", SELECTED_EXPECTATION), "selected", 1, b"",
                           b'[Uncaught Error] TestFailure.Failed("wrong state: 41 != 42", 4, 5)\n'),
        "contextual": Row(written("contextual", CONTEXTUAL_EQUALITY), "contextual", 0, b"42\n"),
        "output": Row(output, "subject", 1, b"payload\n", panic(output, "expected")),
        # A String field in a test's error runs on both backends with the same output.
        "session-managed": Row(managed, "denied", 1, b"",
                               b'[Uncaught Error] TestRefusal.Denied("unsupported")\n'),
        "session-typed-error": Row(typed, "typed_failure", 1, b"17\n18\n58\n",
                                   b"[Uncaught Error] TestRefusal.Denied(18)\n", options=("--optimize",)),
        "session-typed-success": Row(typed, "typed_success", 0, b"17\n19\n59\n"),
        "session-diagnostic": Row(
            typed, "diagnostic_failure", 1, b"17\n18\n58\n",
            b'[Uncaught Error] DiagnosticError.Failed(TestDiagnostic(message: "line-18", line: 18))\n',
            options=("--optimize",)),
        "session-pass": Row(actions, "passing_action", 0, b"17\n20\n22\n27\nseed!.\n"),
        "session-panic": Row(actions, "failing_action", 1, b"17\n20\n22\n",
                             panic(actions, "selected inner panic"), options=("--optimize",)),
        "session-sticky": Row(blocked, "blocked_test", 1, b"17\n",
                              panic(blocked, "initializer failure"), run=("--retry-first",)),
        "session-close": Row(fixtures / "test-role-session-close.xr", "selected_close", 1,
                             b"17\n42\n43\n", b"[Uncaught Error] CloseError.Denied(42)\n", run=("--defer-close",)),
        "session-allow": Row(control, "selected_control", 0, b"17\n42\n99\n43\n",
                             run=("--allow-action",)),
        "session-cancel": Row(control, "selected_control", 1, b"17\n42\n43\n",
                              lambda error: error.startswith(b"[Uncaught Cancellation] at "), run=("--cancel-action",),
                              image="session-allow"),
    }
    for test, start in (("line", b"before\n"), ("fragment", b"before"), ("embedded", b""),
                        ("lookalike", b"[Test] lookalike\n[Uncaught Panic] E0413: guest text\n")):
        table["stderr-" + test] = Row(imitating, test, 1, b"", lambda error, start=start: (
            error.startswith(start + b"[Uncaught Panic] E0445:") and b"test-role-panic-stderr.xr:" in error))
    return table


def check_refusals(args, work: Path) -> None:
    fixtures = args.source_root / "tests/lir/programs"
    startup, actions = fixtures / "test-role-startup.xr", fixtures / "test-role-session-actions.xr"
    stdlib = args.source_root / "stdlib"

    def both(source: Path, name: str):
        product = work / ("refused" + name + ".c")
        results = [shown(execute(command, work)) for command in (
            [args.vm_driver, source, "--stdlib", stdlib, "--test-session", name],
            [args.driver, source, product, "--stdlib", stdlib, "--test-session", name])]
        assert not product.exists(), (source, name)
        return results

    for name in ("skipped_test", "imported_test", "ordinary_helper", "local_hook", "chosen", "missing_test"):
        results = both(startup, name)
        assert results == [(1, b"", REJECTED)] * 2, (name, results)
    for name in ("skipped_action", "ordinary_action", "imported_session_test", "before_action", "missing"):
        results = both(actions, name)
        assert results == [(1, b"", REJECTED)] * 2, (name, results)


def check_withdrawals(args, work: Path) -> None:
    """Only bytecode starts tasks in a test session. A native execution withdraws from its
    tasks in test_sched_tasks."""
    source = args.source_root / "tests/lir/programs/test-role-session-withdraw.xr"

    def withdraw(row):
        name, workers = row
        folder = work / f"withdraw-{name}-{workers}"
        (folder / "test-action-empty").mkdir(parents=True)
        result = shown(execute([args.vm_driver, source, "--stdlib", args.source_root / "stdlib", "--test-session",
                                "selected_" + name, "--withdraw-action"], folder,
                               env={**os.environ, "XRAY_WORKERS": workers}))
        assert result[:2] == (1, WITHDRAWN[name] + b"43\n"), (row, result)
        assert result[2].startswith(b"[Uncaught Cancellation] at "), (row, result)

    with ThreadPoolExecutor(2) as pool:
        list(pool.map(withdraw, [(name, workers) for name in WITHDRAWN for workers in ("1", "4")]))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    parser.add_argument("--vm-driver", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args)
    (work / "test-action-empty").mkdir()
    table = rows(args, work)
    host = (Path(__file__).with_name("test_role_session_host.c")).read_text(encoding="ascii")
    stdlib = args.source_root / "stdlib"

    def compile_row(name: str):
        row = table[name]
        vm = shown(execute([args.vm_driver, row.source, "--stdlib", stdlib, "--test-session", row.test, *row.options,
            *row.run], work))
        if row.image:
            return vm, None
        output = work / f"{name}.c"
        emitted = shown(execute([args.driver, row.source, output, "--stdlib", stdlib, "--test-session", row.test,
            *row.options], work))
        assert emitted == (0, b"", b""), (name, emitted)
        return vm, output.read_text(encoding="ascii")

    with ThreadPoolExecutor(2) as pool:
        compiled = dict(zip(table, pool.map(compile_row, table)))
    folder = ("/I" if args.kind == "msvc" else "-I") + str(args.source_root / "tests/lir")
    image = Image(args, work, "roles", shared=SESSION, private=True, options=(folder,))
    for name, (_, text) in compiled.items():
        if text is None:
            continue
        assert "({" not in text, name
        image.add(name, text, host)
    image.build()
    for name, (vm, _) in compiled.items():
        row = table[name]
        native = shown(image.run(row.image or name, *row.run))
        assert native == vm, (name, native, vm)
        assert native[:2] == (row.status, row.stdout), (name, native)
        assert native[2] == row.stderr if isinstance(row.stderr, bytes) else row.stderr(native[2]), (name, native)

    # A failed print ends the process before the expected panic can occur.
    vm = [args.vm_driver, table["output"].source, "--stdlib", stdlib, "--test-session", table["output"].test]
    for command in (vm, [image.path, "output"]):
        reader, writer = os.pipe()
        os.close(reader)
        with os.fdopen(writer, "wb", buffering=0) as closed:
            result = execute(command, work, stdout=closed)
        assert shown(result) == (74, None, b""), (command, result)
    check_refusals(args, work)
    check_withdrawals(args, work)
    print(f"{len(table)} starts of a test agree in both backends")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
