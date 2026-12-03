#!/usr/bin/env python3
"""Public output, terminal status and cleanup observations on both backends."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

PRELUDE = '''import time
enum Failure { Bad }
fn fail() throws(Failure) { throw Failure.Bad }
fn waiting(readyTx: Sender<i64>) -> i64 {
    defer { print("child-cleanup") }
    readyTx.send(1)
    time.sleep(10000)
    return 7
}
'''

CANCELLABLE_ERROR = '''import time
enum Failure { Bad }
fn waiting(readyTx: Sender<i64>) throws(Failure) -> i64 {
    defer { print("child-cleanup") }
    readyTx.send(1)
    time.sleep(10000)
    return 7
}
'''

INVOKE_FIXTURES = Path(__file__).resolve().parents[1] / "fixtures/lir_cli/invoke_try_assert"
INVOKE_CASES = json.loads((INVOKE_FIXTURES / "cases.json").read_text(encoding="utf-8"))


def invoke_case(name: str) -> tuple[Path, str, int, str]:
    case = INVOKE_CASES[name]
    return INVOKE_FIXTURES / f"{name}.xr", case["stdout"], case["exit"], case["stderr"]


CASES = {
    "never": invoke_case("await_never_aggregates"),
    "await_chain": (PRELUDE + '''fn middle(task: Task<i64>) -> i64 {
    defer { print("middle-cleanup") }
    try { const v = await task; fail(); return v }
    catch (e) { print("caught-middle-error") }
    catch panic (p) { print("caught-middle-panic") }
    return -1
}
fn main() {
    defer { print("root-cleanup") }
    const (readyTx, readyRx) = Channel<i64>(1)
    var task = go waiting(readyTx)
    readyRx.recv()
    var waiter = go middle(task)
    task.cancel()
    try { print(await waiter); fail() }
    catch (e) { print("caught-root-error") }
    catch panic (p) { print("caught-root-panic") }
    print("unreachable")
}
main()
''', "child-cleanup\nmiddle-cleanup\nroot-cleanup\n", 1, "[Uncaught Cancellation]\n"),
    "observe": (PRELUDE + '''const (readyTx, readyRx) = Channel<i64>(1)
var task = go waiting(readyTx)
readyRx.recv()
task.cancel()
print(task.awaitResult().ordinal)
print(task.poll()!.ordinal)
print("alive")
''', "child-cleanup\n3\n3\nalive\n", 0, ""),
    "scope_failure": (PRELUDE + '''fn failing(gateRx: Receiver<i64>) throws(Failure) {
    gateRx.recv()
    throw Failure.Bad
}
fn receive(task: Task<i64>) -> i64 {
    defer { print("helper-cleanup") }
    return await task
}
fn main() {
    const (readyTx, readyRx) = Channel<i64>(1)
    const (gateTx, gateRx) = Channel<i64>(1)
    try {
        scope {
            defer { print("body-cleanup") }
            var task = go waiting(readyTx)
            readyRx.recv()
            go failing(gateRx)
            gateTx.send(1)
            try { print(receive(task)); fail() }
            catch(e) { print("caught-inner-error") }
            catch panic(p) { print("caught-inner-panic") }
            print("unreachable")
        }
    } catch (e: Failure) { print("scope-error") }
    print("alive")
}
main()
''', "child-cleanup\nhelper-cleanup\nbody-cleanup\nscope-error\nalive\n", 0, ""),
    "scope_independent": (PRELUDE + '''fn main() {
    defer { print("root-cleanup") }
    const (readyTx, readyRx) = Channel<i64>(1)
    try {
        scope {
            defer { print("body-cleanup") }
            var task = go waiting(readyTx)
            readyRx.recv()
            task.cancel()
            await task
            fail()
        }
    } catch (e) { print("caught-error") }
    catch panic (p) { print("caught-panic") }
    print("unreachable")
}
main()
''', "child-cleanup\nbody-cleanup\nroot-cleanup\n", 1, "[Uncaught Cancellation]\n"),
    "all_cancel": (PRELUDE + '''fn main() {
    defer { print("root-cleanup") }
    const (readyTx, readyRx) = Channel<i64>(1)
    var task = go waiting(readyTx)
    readyRx.recv()
    task.cancel()
    Task.all([task])
    print("unreachable")
}
main()
''', "child-cleanup\nroot-cleanup\n", 1, "[Uncaught Cancellation]\n"),
    "first_cancel": (PRELUDE + '''fn main() {
    defer { print("root-cleanup") }
    const (readyTx, readyRx) = Channel<i64>(1)
    var task = go waiting(readyTx)
    readyRx.recv()
    task.cancel()
    Task.first([task])
    print("unreachable")
}
main()
''', "child-cleanup\nroot-cleanup\n", 1, "[Uncaught Cancellation]\n"),
    "closed_send": ('''fn send(tx: Sender<string>) {
    defer { print("send-cleanup") }
    tx.send("owned payload")
}
fn main() {
    const (tx, rx) = Channel<string>(1)
    tx.close()
    send(tx)
}
main()
''', "send-cleanup\n", 1, "[Uncaught Panic] E0702: cannot send on a closed channel\n"),
    "closed_results": ('''const (tx, rx) = Channel<string>(1)
tx.close()
print(tx.trySend("owned payload").ordinal)
print(tx.sendTimeout("owned payload", 1).ordinal)
assertPanics(fn() { tx.send("owned payload") })
print("alive")
''', "3\n3\nalive\n", 0, ""),
    "select_send": invoke_case("select_send"),
    "select_closed": ('''fn main() {
    defer { print("select-cleanup") }
    const (tx, rx) = Channel<string>()
    tx.close()
    select { "payload" to tx => { print("unreachable") } }
}
main()
''', "select-cleanup\n", 1, "[Uncaught Panic] E0702: cannot send on a closed channel\n"),
    "markers": invoke_case("markers"),
    "timeout_success": ('''fn value() -> i64 { return 42 }
var task = go value()
print(try Task.timeout(task, 100))
''', "42\n", 0, ""),
    "timeout_unit": ('''fn work() {}
var task = go work()
try Task.timeout(task, 100)
print("unit")
''', "unit\n", 0, ""),
    "timeout_error": (PRELUDE + '''var task = go fail()
try { Task.timeout(task, 100) }
catch(e: Failure) { print("business-error") }
catch(e: Timeout) { print("unexpected-timeout") }
''', "business-error\n", 0, ""),
    "timeout_cancel": (PRELUDE + '''fn main() {
    defer { print("root-cleanup") }
    const (readyTx, readyRx) = Channel<i64>(1)
    var task = go waiting(readyTx)
    readyRx.recv()
    task.cancel()
    try { Task.timeout(task, 10000) } catch(e: Timeout) { print("caught-timeout") }
    catch panic(p) { print("caught-panic") }
    print("unreachable")
}
main()
''', "child-cleanup\nroot-cleanup\n", 1, "[Uncaught Cancellation]\n"),
    "timeout_expired": (PRELUDE + '''fn main() {
    const (readyTx, readyRx) = Channel<i64>(1)
    var task = go waiting(readyTx)
    readyRx.recv()
    var timedOut = false
    try { Task.timeout(task, 0) } catch(e: Timeout) { timedOut = true }
    const terminal = task.awaitResult()
    assert(timedOut)
    print("timeout")
    print(terminal.ordinal)
    print("alive")
}
main()
''', "child-cleanup\ntimeout\n3\nalive\n", 0, ""),
    "parent_scope_cancel": (PRELUDE + '''fn parent(readyTx: Sender<i64>) {
    defer { print("parent-cleanup") }
    scope {
        go waiting(readyTx)
        time.sleep(10000)
    }
}
fn main() {
    defer { print("root-cleanup") }
    const (readyTx, readyRx) = Channel<i64>(1)
    var task = go parent(readyTx)
    readyRx.recv()
    task.cancel()
    await task
    print("unreachable")
}
main()
''', "child-cleanup\nparent-cleanup\nroot-cleanup\n", 1, "[Uncaught Cancellation]\n"),
    "a03_panic_only_pure": invoke_case("a03_panic_only_pure"),
    "a03_a07_a08_spec": ('''enum Failure { Bad }
fn fail() throws(Failure) { throw Failure.Bad }
fn relay() throws(Failure) {
    try { fail() } catch panic { print("unexpected panic") }
}
const (tx, rx) = Channel<i64>(1)
tx.close()
try { tx.send(1) } catch panic (p) { print(p.code) }
try { relay() } catch (e: Failure) { print("business error") }
try { throw Failure.Bad } catch (e: Failure) { print("direct throw") }
''', "702\nbusiness error\ndirect throw\n", 0, ""),
    "a02_error_expressions": ('''enum Failure { Bad }
fn fail() throws(Failure) -> i64 { throw Failure.Bad }
try { print(try fail()) } catch (e: Failure) { print("propagated") }
print((try? fail()) == null)
try { print(try! fail()) } catch panic (p) { print(p.code) }
''', "propagated\ntrue\n446\n", 0, ""),
    "a08_direct_throw_mixed": ('''enum Failure { Bad }
try { throw Failure.Bad }
catch (e: Failure) { print("business") }
catch panic { print("unexpected") }
''', "business\n", 0, ""),
    "a10_consumed_sources": invoke_case("a10_consumed_sources"),
    "a11_generic_business": ('''enum Failure { Bad }
fn maybe() throws(Failure) -> i64 { return 42 }
fn generic<E: Error>(action: fn() throws(E) -> i64) throws(E) -> i64 {
    return try action()
}
print(try generic<Failure>(maybe))
''', "42\n", 0, ""),
    "a10_dead_handler_generic_storage": invoke_case("a10_dead_handler_generic_storage"),
    "a12_declared_indirect": ('''enum Failure { Bad }
fn maybe() throws(Failure) -> i64 { return 42 }
var action: fn() throws(Failure) -> i64 = maybe
print(try action())
''', "42\n", 0, ""),
    "a15_separate_channels": ('''enum Failure { Bad }
fn action(panicNow: bool) throws(Failure) {
    if (panicNow) { assert(false) }
    throw Failure.Bad
}
try { action(false) }
catch (e: Failure) { print("business") }
catch panic { print("unexpected") }
try { action(true) }
catch (e: Failure) { print("unexpected") }
catch panic { print("panic") }
''', "business\npanic\n", 0, ""),
    "a16_handler_escape": ('''enum Failure { First, Second }
fn fail() throws(Failure) { throw Failure.First }
try {
    try { fail() } catch (e: Failure) { throw Failure.Second }
} catch (e: Failure) { print(e.ordinal) }
try {
    try { fail() } catch (e: Failure) { assert(false) }
} catch panic { print("outer panic") }
''', "1\nouter panic\n", 0, ""),
    "a17_independent_panic": ('''enum Failure { Bad }
fn crash() throws(Failure) -> i64 {
    const (tx, rx) = Channel<i64>(1)
    tx.close()
    tx.send(1)
    return 42
}
try { const value = try? crash(); print("unexpected") }
catch panic (p) { print(p.code) }
try { const value = try! crash(); print("unexpected") }
catch panic (p) { print(p.code) }
''', "702\n702\n", 0, ""),
    "a17_optional_cancellation": (CANCELLABLE_ERROR + '''fn main() {
    defer { print("root-cleanup") }
    const (readyTx, readyRx) = Channel<i64>(1)
    var task = go waiting(readyTx)
    readyRx.recv()
    task.cancel()
    try { const value = try? await task; print("unreachable") }
    catch (e: Failure) { print("caught-error") }
    catch panic { print("caught-panic") }
}
main()
''', "child-cleanup\nroot-cleanup\n", 1, "[Uncaught Cancellation]\n"),
    "a17_assert_cancellation": (CANCELLABLE_ERROR + '''fn main() {
    defer { print("root-cleanup") }
    const (readyTx, readyRx) = Channel<i64>(1)
    var task = go waiting(readyTx)
    readyRx.recv()
    task.cancel()
    try { const value = try! await task; print("unreachable") }
    catch (e: Failure) { print("caught-error") }
    catch panic { print("caught-panic") }
}
main()
''', "child-cleanup\nroot-cleanup\n", 1, "[Uncaught Cancellation]\n"),
    "a21_cancel_cleanup_fatal": ('''import time
fn waiting(readyTx: Sender<i64>) -> i64 {
    defer {
        print("child-cleanup")
        assert(false, "cleanup-cancel")
    }
    readyTx.send(1)
    time.sleep(10000)
    return 7
}
fn main() {
    const (readyTx, readyRx) = Channel<i64>(1)
    var task = go waiting(readyTx)
    readyRx.recv()
    task.cancel()
    try {
        const value = await task
        print("unreachable")
    } catch panic (p) {
        print("caught-panic")
    }
}
main()
''', "child-cleanup\n", 70, "[Fatal Cleanup] E0445: cleanup-cancel\n[Prior Cancellation]\n"),
    "timeout_parenthesized_read": ('''fn value() -> i64 { return 42 }
fn main() throws(Timeout) {
    var task = go value()
    var milliseconds = 100
    print(try Task.timeout(((task)), ((milliseconds))))
}
try main()
''', "42\n", 0, ""),
}

# Keep the legacy case selectors available while the language runner exercises
# each checked refusal through VM, C emission, and native build.
REJECTED = {
    name.removeprefix("g11_"): INVOKE_FIXTURES / f"{name}.xr"
    for name in INVOKE_CASES if name.startswith("g11_") or name == "a10_dead_handler_redundant"
}


def case_source(source: str | Path, temporary: Path) -> Path:
    if isinstance(source, Path):
        return source
    temporary.write_text(source, encoding="utf-8")
    return temporary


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
        for name, (code, stdout, status, stderr) in CASES.items():
            if args.case and args.case != name:
                continue
            source = case_source(code, Path(directory) / f"{name}.xr")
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
            expected = (stdout.encode(), status, stderr.encode())
            if actual != expected:
                failures.append(f"{name}: expected {expected!r}, got {actual!r}")
            else:
                print(f"PASS {args.engine} {name}")
    if failures:
        raise AssertionError("\n".join(failures))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
