"""Run a selected Source test through register bytecode and real generated C."""
from pathlib import Path
import argparse
import json
import os
import subprocess
import sys
import tempfile

from test_lir_pipeline_eval import compile_command
from xraytest.toolchain import add_native_sanitizers

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest import proc, test_actions
from xraytest.lir_refusal import paranoid_build, require_refusal
from xraytest.artifacts import complete_native_artifacts


REJECTED = b"no matching root-module @test declaration"
# What each test of test-role-session-withdraw.xr prints before its cancellation.
WITHDRAWN = {
    "withdrawal": b"alone cancelled\ntree cancelled\nlate cancelled\ntrue\n",
    "pinned_receive": b"5\nleft\n",
    "pinned_await": b"5\ntree cancelled\n",
    "pinned_turns": b"5\nleft\n",
    "busy": b"partner cancelled\nother cancelled\n2\n",
    "checkpoint": b"2\n",
}


def invoke(root, name, command, *, env=None, timeout=30, stdout=subprocess.PIPE):
    # The limit is that of an ordinary build.
    timeout = proc.scaled_timeout(timeout)
    argv = [str(value) for value in command]
    (root / (name + ".command.json")).write_text(json.dumps(argv, indent=2) + "\n", encoding="utf-8")
    completed = subprocess.run(argv, cwd=root, env=env, stdout=stdout, stderr=subprocess.PIPE, timeout=timeout)
    if completed.stdout is not None:
        (root / (name + ".stdout")).write_bytes(completed.stdout)
    (root / (name + ".stderr")).write_bytes(completed.stderr)
    (root / (name + ".exit")).write_text(str(completed.returncode) + "\n", encoding="ascii")
    return completed.returncode, completed.stdout, completed.stderr


def native_path(args, root, label):
    return root / (label + (".exe" if args.kind == "msvc" else "-native"))


def run_entry(args, root, source, label, *options, session=False, run_options=()):
    selection = ["--stdlib", args.source_root / "stdlib", *options]
    generated = root / (label + ".c")
    vm = invoke(root, label + "-vm", [args.vm_driver, source, *selection, *run_options])
    emission = invoke(root, label + "-emit", [args.driver, source, generated, *selection])
    assert emission == (0, b"", b""), (emission, root)
    assert b"({" not in generated.read_bytes(), (generated, root)
    binary = native_path(args, root, label)
    command = compile_command(args, generated, binary)
    if session:
        host = args.source_root / "tests/lir/test_role_session_host.c"
        command.insert(command.index(generated) + 1, host)
        if args.kind == "msvc":
            command = ["/Fo" + str(root) + os.sep if isinstance(arg, str) and arg.startswith("/Fo")
                       else arg for arg in command]
            command.insert(1, "/D_CRT_SECURE_NO_WARNINGS")
    compilation = invoke(root, label + "-compile", command)
    assert compilation[0] == 0, (compilation, root)
    native = invoke(root, label + "-native", [binary, *run_options])
    assert vm == native, (label, vm, native, root)
    return native


def assert_panic(result, source, expected_stdout, message):
    prefix = b"[Uncaught Panic] E0445: " + message + b"\n"
    assert result[:2] == (1, expected_stdout), result
    first, location = result[2].splitlines()
    assert first + b"\n" == prefix, result
    assert location.startswith(b"    at "), result
    line, text = next((line, text) for line, text in enumerate(source.read_bytes().splitlines(), 1)
                      if b'assert(false, "' + message + b'")' in text)
    column = text.index(b"assert(") + 1
    assert location.endswith(f"{source.name}:{line}:{column}".encode("ascii")), result


def assert_rejected(args, root, source, label, *entry_options, lowering=None):
    generated = root / ("reject-" + label + ".c")
    options = ["--stdlib", args.source_root / "stdlib", *entry_options]
    vm = invoke(root, label + "-reject-vm", [args.vm_driver, source, *options])
    native = invoke(root, label + "-reject-emit", [args.driver, source, generated, *options])
    if lowering is not None and paranoid_build(args.vm_driver, args.driver):
        require_refusal(args.driver, "test_lir_test_role_startup/" + label, source, lowering,
                        (vm, native), (generated,), text_mode=True)
        return
    assert vm[:2] == native[:2] == (1, b"") and not generated.exists(), (label, vm, native, root)
    if lowering is None:
        assert vm == native and vm[2].splitlines() == [REJECTED], (label, vm, native, root)
    else:
        assert native[2].splitlines() == [b"lowering: " + lowering], (native, root)
        lines = vm[2].splitlines()
        assert len(lines) == 1 and lines[0].startswith(b"lir_vm_run: lower "), (vm, root)
        problem, metadata, _ = lines[0].partition(b" [function=")
        assert metadata and problem.endswith(b": " + lowering), (vm, root)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("driver", "vm-driver", "compiler", "include", "source-root", "work"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--library", type=Path, nargs="+", required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    add_native_sanitizers(parser)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="test-role-", dir=args.work.resolve()))
    fixtures = args.source_root / "tests/lir/programs"
    source = fixtures / "test-role-startup.xr"
    initializer_failure = fixtures / "test-role-init-failure.xr"
    (root / "test-role-helper.xr").write_bytes((fixtures / "test-role-helper.xr").read_bytes())
    stderr_source = test_actions.write_source(root, "test-role-panic-stderr.xr", test_actions.PANIC_STDERR)
    ordinary = test_actions.write_source(root, "test-role-ordinary-stderr.xr", test_actions.ORDINARY_STDERR)
    actual = run_entry(args, root, ordinary, "stderr-ordinary", "--test", "subject")
    assert actual[:2] == (1, b""), (actual, root)
    assert actual[2].startswith(b"[Test] subject\n[Uncaught Panic] E0413: guest text\n"
                                b"[Test] subject\n[Uncaught Panic] E0445: another copy\n"
                                b"[Uncaught Panic] E0445: actual assertion\n"
                                b"[Test] subject\n[Uncaught Panic] E0445: inside\n    at "), (actual, root)
    for test, prefix in (
            ("line", b"before\n"), ("fragment", b"before"),
            ("lookalike", b"[Test] lookalike\n[Uncaught Panic] E0413: guest text\n"),
            ("embedded", b"")):
        result = run_entry(args, root, stderr_source, "stderr-" + test, "--test", test)
        assert result[:2] == (1, b""), (result, root)
        assert result[2].startswith(prefix + b"[Uncaught Panic] E0445:"), (result, root)
        assert b"test-role-panic-stderr.xr:" in result[2], (result, root)

    assert run_entry(args, root, source, "chosen_test", "--test", "chosen_test") == (0, b"41\n42\n", b""), root
    assert_panic(run_entry(args, root, source, "failing_test", "--test", "failing_test"), source,
                 b"41\n43\n", b"selected test failure")
    # A second header in the message is user text. The next file has its own
    # root with the same private name and the same imported helper.
    message = test_actions.write_source(root, "test-role-panic-message.xr", test_actions.PANIC_MESSAGE)
    fatal = run_entry(args, root, message, "multiline", "--test", "multiline")
    assert fatal[:2] == (1, b""), (fatal, root)
    assert fatal[2].startswith(b"[Uncaught Panic] E0445: first\n[Test] multiline\n"
                               b"[Uncaught Panic] E0413: still the message\n    at "), (fatal, root)
    assert fatal[2].endswith(b"test-role-panic-message.xr:6:5\n"), (fatal, root)
    following = test_actions.write_source(root, "test-role-panic-next.xr", test_actions.PANIC_NEXT)
    assert run_entry(args, root, following, "next-file", "--test", "multiline") == (
        0, b"42\n", b""), root
    assert_panic(run_entry(args, root, initializer_failure, "blocked_test", "--test", "blocked_test"), initializer_failure,
                 b"17\n", b"initializer failure")

    testing = args.source_root / "demos/07-advanced/testing.xr"
    assert run_entry(args, root, testing, "frozen-expect-throws",
                     "--test", "test_exceptions") == (0, b"", b""), root
    failing = root / "selected-expectation.xr"
    failing.write_bytes(b'''var state: i64 = 41
@test
fn selected() {
    expectEqual(state, 42, "wrong state")
    print(99)
}
''')
    assert run_entry(args, root, failing, "selected-expectation", "--test", "selected") == (
        1, b"", b'[Uncaught Error] TestFailure.Failed("wrong state", 4, 5)\n'), root

    contextual = root / "contextual-equality.xr"
    contextual.write_bytes(b'''@test
fn contextual() {
    var expected: f64 = 1.0
    expectEqual(1.0, 1)
    expectEqual(expected, 1)
    print(42)
}
''')
    assert run_entry(args, root, contextual, "contextual-equality", "--test", "contextual") == (
        0, b"42\n", b""), root

    ordinary = invoke(root, "ordinary-vm", [args.vm_driver, source, "--stdlib", args.source_root / "stdlib"])
    assert ordinary == (0, b"41\n", b""), (ordinary, root)

    for name in ("skipped_test", "imported_test", "ordinary_helper", "local_hook", "chosen", "missing_test"):
        assert_rejected(args, root, source, name, "--test", name)
    assert_rejected(args, root, source, "deadline_test", "--test", "deadline_test",
                    lowering=b"test-role startup with a deadline is not supported by LIR lowering yet")
    assert_rejected(args, root, source, "typed_failure_test", "--test", "typed_failure_test",
                    lowering=b"test-role startup signature or typed errors is not supported by LIR lowering yet")

    # A failed print ends the process before the expected panic can occur.
    output = test_actions.write_source(root, "test-role-panic-output.xr", test_actions.PANIC_OUTPUT)
    assert_panic(run_entry(args, root, output, "panic-output", "--test", "subject"),
                 output, b"payload\n", b"expected")
    vm = [args.vm_driver, output, "--stdlib", args.source_root / "stdlib", "--test", "subject"]
    for kind, command in (("vm", vm), ("native", [native_path(args, root, "panic-output")])):
        reader, writer = os.pipe()
        os.close(reader)
        with os.fdopen(writer, "wb", buffering=0) as stream:
            result = invoke(root, "panic-output-closed-" + kind, command, stdout=stream)
        assert result == (74, None, b""), (kind, result, root)

    session = fixtures / "test-role-session.xr"
    assert run_entry(args, root, session, "session-init", "--test-plan") == (0, b"17\n41\n", b""), root
    assert run_entry(args, root, session, "session-optimized", "--test-plan", "--optimize") == (0, b"17\n41\n", b""), root
    assert_panic(run_entry(args, root, initializer_failure, "session-blocked", "--test-plan"),
                 initializer_failure, b"17\n", b"initializer failure")
    assert_rejected(args, root, source, "session-deadline", "--test-plan",
                    lowering=b"test-role startup with a deadline is not supported by LIR lowering yet")
    managed_error = root / "managed-test-error.xr"
    managed_error.write_text(
        'enum TestRefusal { Denied { reason: string } }\n'
        '@test\nfn denied() throws(TestRefusal) { throw TestRefusal.Denied { reason: "unsupported" } }\n',
        encoding="utf-8")
    # A String field in a test's error runs on both backends with the same output.
    assert run_entry(args, root, managed_error, "session-managed-plan", "--test-plan") == (0, b"", b""), root
    assert run_entry(args, root, managed_error, "session-managed-error", "--test-session", "denied",
                     session=True) == (1, b"", b'[Uncaught Error] TestRefusal.Denied("unsupported")\n'), root
    typed_error = fixtures / "test-role-session-typed-error.xr"
    assert run_entry(args, root, typed_error, "session-typed-init", "--test-plan") == (0, b"17\n", b""), root
    assert run_entry(args, root, typed_error, "session-typed-error", "--test-session", "typed_failure",
                     "--optimize", session=True) == (
                         1, b"17\n18\n58\n", b"[Uncaught Error] TestRefusal.Denied(18)\n"), root
    assert run_entry(args, root, typed_error, "session-typed-success", "--test-session", "typed_success",
                     session=True) == (0, b"17\n19\n59\n", b""), root

    assert run_entry(args, root, typed_error, "session-diagnostic-error", "--test-session", "diagnostic_failure",
                     "--optimize", session=True) == (
                         1, b"17\n18\n58\n",
                         b'[Uncaught Error] DiagnosticError.Failed(TestDiagnostic(message: "line-18", line: 18))\n'), root

    actions = fixtures / "test-role-session-actions.xr"
    assert run_entry(args, root, actions, "file-pass", "--test-session", "passing_action",
                     session=True) == (0, b"17\n20\n22\n27\nseed!.\n", b""), root
    assert_panic(run_entry(args, root, actions, "file-panic", "--test-session", "failing_action",
                           "--optimize", session=True), actions, b"17\n20\n22\n",
                 b"selected inner panic")
    assert_panic(run_entry(args, root, initializer_failure, "file-sticky", "--test-session", "blocked_test",
                           session=True, run_options=("--retry-first",)),
                 initializer_failure, b"17\n", b"initializer failure")
    pending = fixtures / "test-role-session-close.xr"
    assert run_entry(args, root, pending, "file-close", "--test-session", "selected_close",
                     session=True, run_options=("--defer-close",)) == (
                         1, b"17\n42\n43\n", b"[Uncaught Error] CloseError.Denied(42)\n"), root
    controlled = fixtures / "test-role-session-control.xr"
    (root / "test-action-empty").mkdir()
    assert run_entry(args, root, controlled, "file-allow", "--test-session", "selected_control",
                     session=True, run_options=("--allow-action",)) == (0, b"17\n42\n99\n43\n", b""), root
    cancelled_vm = invoke(root, "file-cancel-vm", [args.vm_driver, controlled, "--stdlib",
        args.source_root / "stdlib", "--test-session", "selected_control", "--cancel-action"])
    controlled_native = root / ("file-allow.exe" if args.kind == "msvc" else "file-allow-native")
    cancelled_native = invoke(root, "file-cancel-native", [controlled_native, "--cancel-action"])
    assert cancelled_vm == cancelled_native, (cancelled_vm, cancelled_native, root)
    code, stdout, stderr = cancelled_native
    assert (code, stdout) == (1, b"17\n42\n43\n"), (code, stdout, root)
    assert stderr.startswith(b"[Uncaught Cancellation] at "), (stderr, root)
    # A native test session starts no tasks; test_sched_tasks withdraws from
    # the tasks of a native execution.
    for name, expected in WITHDRAWN.items():
        for workers in ("1", "4"):
            (root / "test-action-withdrawn").unlink(missing_ok=True)
            withdrawn = invoke(root, f"file-withdraw-{name}-{workers}", [args.vm_driver,
                fixtures / "test-role-session-withdraw.xr", "--stdlib", args.source_root / "stdlib",
                "--test-session", "selected_" + name, "--withdraw-action"], env={**os.environ, "XRAY_WORKERS": workers})
            assert withdrawn[:2] == (1, expected + b"43\n"), (name, workers, withdrawn, root)
            assert withdrawn[2].startswith(b"[Uncaught Cancellation] at "), (name, workers, withdrawn, root)
    for name in ("skipped_action", "ordinary_action", "imported_session_test", "before_action", "missing"):
        assert_rejected(args, root, actions, "file-" + name, "--test-session", name)
    complete_native_artifacts(root)
    print(f"Selected test startup, session initialization and rejection passed through both backends. Artifacts at {root}")


if __name__ == "__main__":
    main()
