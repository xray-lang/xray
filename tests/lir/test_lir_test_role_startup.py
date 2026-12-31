"""Start one selected test, or a session of a file's tests, through bytecode and generated C.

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
from xraytest.generated_c import Image, add_arguments, execute, own_main, shown, work_folder
from xraytest.lir_refusal import paranoid_build, require_refusal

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
    start: tuple
    status: int
    stdout: bytes
    # All of stderr, or a check of it.
    stderr: object = b""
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
    managed, session = written("managed-error", MANAGED_ERROR), fixtures / "test-role-session.xr"
    typed, actions = fixtures / "test-role-session-typed-error.xr", fixtures / "test-role-session-actions.xr"
    control = fixtures / "test-role-session-control.xr"
    table = {
        # A test may write the words of the runner. The report follows them as it is.
        "stderr-ordinary": Row(ordinary, ("--test", "subject"), 1, b"", lambda error: error.startswith(
            b"[Test] subject\n[Uncaught Panic] E0413: guest text\n[Test] subject\n[Uncaught Panic] E0445: another copy\n"
            b"[Uncaught Panic] E0445: actual assertion\n[Test] subject\n[Uncaught Panic] E0445: inside\n    at ")),
        "chosen": Row(startup, ("--test", "chosen_test"), 0, b"41\n42\n"),
        "failing": Row(startup, ("--test", "failing_test"), 1, b"41\n43\n", panic(startup, "selected test failure")),
        # A second header in the message is user text. The next file has its own
        # root with the same private name and the same imported helper.
        "multiline": Row(message, ("--test", "multiline"), 1, b"", lambda error: error.startswith(
            b"[Uncaught Panic] E0445: first\n[Test] multiline\n[Uncaught Panic] E0413: still the message\n    at ")
            and error.endswith(b"test-role-panic-message.xr:6:5\n")),
        "next-file": Row(written("panic-next", test_actions.PANIC_NEXT), ("--test", "multiline"), 0, b"42\n"),
        "blocked": Row(blocked, ("--test", "blocked_test"), 1, b"17\n", panic(blocked, "initializer failure")),
        "expect-throws": Row(args.source_root / "demos/07-advanced/testing.xr", ("--test", "test_exceptions"), 0, b""),
        "expectation": Row(written("expectation", SELECTED_EXPECTATION), ("--test", "selected"), 1, b"",
                           b'[Uncaught Error] TestFailure.Failed("wrong state: 41 != 42", 4, 5)\n'),
        "contextual": Row(written("contextual", CONTEXTUAL_EQUALITY), ("--test", "contextual"), 0, b"42\n"),
        "output": Row(output, ("--test", "subject"), 1, b"payload\n", panic(output, "expected")),
        "plan": Row(session, ("--test-plan",), 0, b"17\n41\n"),
        "plan-optimized": Row(session, ("--test-plan", "--optimize"), 0, b"17\n41\n"),
        "plan-blocked": Row(blocked, ("--test-plan",), 1, b"17\n", panic(blocked, "initializer failure")),
        # A String field in a test's error runs on both backends with the same output.
        "plan-managed": Row(managed, ("--test-plan",), 0, b""),
        "session-managed": Row(managed, ("--test-session", "denied"), 1, b"",
                               b'[Uncaught Error] TestRefusal.Denied("unsupported")\n'),
        "plan-typed": Row(typed, ("--test-plan",), 0, b"17\n"),
        "session-typed-error": Row(typed, ("--test-session", "typed_failure", "--optimize"), 1, b"17\n18\n58\n",
                                   b"[Uncaught Error] TestRefusal.Denied(18)\n"),
        "session-typed-success": Row(typed, ("--test-session", "typed_success"), 0, b"17\n19\n59\n"),
        "session-diagnostic": Row(
            typed, ("--test-session", "diagnostic_failure", "--optimize"), 1, b"17\n18\n58\n",
            b'[Uncaught Error] DiagnosticError.Failed(TestDiagnostic(message: "line-18", line: 18))\n'),
        "session-pass": Row(actions, ("--test-session", "passing_action"), 0, b"17\n20\n22\n27\nseed!.\n"),
        "session-panic": Row(actions, ("--test-session", "failing_action", "--optimize"), 1, b"17\n20\n22\n",
                             panic(actions, "selected inner panic")),
        "session-sticky": Row(blocked, ("--test-session", "blocked_test"), 1, b"17\n",
                              panic(blocked, "initializer failure"), run=("--retry-first",)),
        "session-close": Row(fixtures / "test-role-session-close.xr", ("--test-session", "selected_close"), 1,
                             b"17\n42\n43\n", b"[Uncaught Error] CloseError.Denied(42)\n", run=("--defer-close",)),
        "session-allow": Row(control, ("--test-session", "selected_control"), 0, b"17\n42\n99\n43\n",
                             run=("--allow-action",)),
        "session-cancel": Row(control, ("--test-session", "selected_control"), 1, b"17\n42\n43\n",
                              lambda error: error.startswith(b"[Uncaught Cancellation] at "), run=("--cancel-action",),
                              image="session-allow"),
    }
    for test, start in (("line", b"before\n"), ("fragment", b"before"), ("embedded", b""),
                        ("lookalike", b"[Test] lookalike\n[Uncaught Panic] E0413: guest text\n")):
        table["stderr-" + test] = Row(imitating, ("--test", test), 1, b"", lambda error, start=start: (
            error.startswith(start + b"[Uncaught Panic] E0445:") and b"test-role-panic-stderr.xr:" in error))
    return table


def check_refusals(args, work: Path) -> None:
    fixtures = args.source_root / "tests/lir/programs"
    startup, actions = fixtures / "test-role-startup.xr", fixtures / "test-role-session-actions.xr"
    stdlib = args.source_root / "stdlib"

    def both(source: Path, *start):
        product = work / ("refused" + start[-1] + ".c")
        results = [shown(execute(command, work)) for command in (
            [args.vm_driver, source, "--stdlib", stdlib, *start],
            [args.driver, source, product, "--stdlib", stdlib, *start])]
        assert not product.exists(), (source, start)
        return results, product

    for name in ("skipped_test", "imported_test", "ordinary_helper", "local_hook", "chosen", "missing_test"):
        results, _ = both(startup, "--test", name)
        assert results == [(1, b"", REJECTED)] * 2, (name, results)
    for name in ("skipped_action", "ordinary_action", "imported_session_test", "before_action", "missing"):
        results, _ = both(actions, "--test-session", name)
        assert results == [(1, b"", REJECTED)] * 2, (name, results)
    deadline = "test-role startup with a deadline is not supported by LIR lowering yet"
    for start, line, refusal in (
            (("--test", "deadline_test"), 44, deadline), (("--test-plan",), 44, deadline),
            (("--test", "typed_failure_test"), 51,
             "test-role startup signature or typed errors is not supported by LIR lowering yet")):
        results, product = both(startup, *start)
        if paranoid_build(args.vm_driver, args.driver):
            require_refusal(args.driver, startup, f":{line}:4: {refusal}", results, (product,), text_mode=True)
            continue
        vm, native = results
        assert native == (1, b"", f"lowering: {refusal}\n".encode()), native
        problem, metadata, _ = vm[2].partition(b" [function=")
        assert vm[:2] == (1, b"") and vm[2].count(b"\n") == 1 and metadata, vm
        assert problem.startswith(b"lir_vm_run: lower ") and problem.endswith(b": " + refusal.encode()), vm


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
        vm = shown(execute([args.vm_driver, row.source, "--stdlib", stdlib, *row.start, *row.run], work))
        if row.image:
            return vm, None
        output = work / f"{name}.c"
        emitted = shown(execute([args.driver, row.source, output, "--stdlib", stdlib, *row.start], work))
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
        if "--test-session" in table[name].start:
            image.add(name, text, host)
        else:
            image.add(name, own_main(text), "")
    image.build()
    for name, (vm, _) in compiled.items():
        row = table[name]
        native = shown(image.run(row.image or name, *row.run))
        assert native == vm, (name, native, vm)
        assert native[:2] == (row.status, row.stdout), (name, native)
        assert native[2] == row.stderr if isinstance(row.stderr, bytes) else row.stderr(native[2]), (name, native)

    # A failed print ends the process before the expected panic can occur.
    vm = [args.vm_driver, table["output"].source, "--stdlib", stdlib, *table["output"].start]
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
