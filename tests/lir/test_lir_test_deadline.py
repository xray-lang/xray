"""Compare a guarded test deadline in register code and actual generated C."""

import argparse
import os
from pathlib import Path
import re

from test_lir_test_role_startup import invoke
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest.lir_refusal import paranoid_build, require_refusal
from xraytest.native_suite import compile_command
from xraytest.toolchain import add_native_sanitizers


def run_pair(args, work, source, mode, expected_location, *, stdout=b"91\n41\n", message=b""):
    work.mkdir()
    generated = work / "deadline.c"
    limit = 5 if mode == "timer" else 30
    vm = invoke(work, "vm", [args.driver, source, args.source_root / "stdlib", generated, mode], timeout=limit)
    if mode == "expectation":
        assert vm[:2] == (0, b"41\n") and generated.is_file(), (vm, work)
        assert vm[2].splitlines() == [b'[Uncaught Error] TestFailure.Failed("' + message + b'", 5, 5)'], (vm, work)
    elif expected_location is None:
        assert vm == (0, b"", b""), (vm, work)
        text = generated.read_bytes()
        probe = re.search(rb"xrt_test_action_deadline_check\(.*, (\d+)\);", text)
        assert probe, work
        rows = text.split(b"static const XrtSourceLocation xrl_locations[] = {", 1)[1].split(b"};", 1)[0]
        locations = [line for line in rows.splitlines() if line.lstrip().startswith(b"{")]
        ordinal = int(probe[1])
        assert 0 < ordinal <= len(locations), (ordinal, work)
        site = locations[ordinal - 1]
        assert b"testing.xr" in site and b"UINT32_C(64), UINT32_C(5), UINT32_C(64), UINT32_C(41)" in site, site
    else:
        assert vm[:2] == (0, stdout) and generated.is_file(), (vm, work)
        assert vm[2].startswith(b"timeout ") and os.fsencode(source.name) + expected_location in vm[2], (vm, work)
        assert len(vm[2].splitlines()) == 1, (vm, work)

    native = work / ("deadline.exe" if args.kind == "msvc" else "deadline-native")
    command = compile_command(args, generated, native)
    if args.tsan:
        command.extend(("-fsanitize=thread", "-fno-omit-frame-pointer"))
    define = ("/D" if args.kind == "msvc" else "-D") + "XR_TEST_DEADLINE_NATIVE"
    position = command.index(generated)
    command[position:position] = [define, args.source_root / "tests/lir/test_lir_test_deadline.c"]
    if args.kind == "msvc":
        command = ["/Fo" + str(work) + os.sep if isinstance(arg, str) and arg.startswith("/Fo") else arg for arg in command]
    compiled = invoke(work, "compile", command)
    assert compiled[0] == 0, (compiled, work)
    result = invoke(work, "native", [native, mode], timeout=limit)
    assert result == vm, (result, vm, work)


def reject(args, work, mode, source_bytes):
    work.mkdir()
    source = work / "test.xr"
    source.write_bytes(source_bytes)
    generated = work / "unexpected.c"
    vm = invoke(work, "refusal", [args.driver, source, args.source_root / "stdlib", generated, mode])
    if mode in ("declared", "suspending") and paranoid_build(args.driver):
        require_refusal(args.driver, "test_lir_test_deadline/" + mode, source,
                        b"test deadline requires a synchronous action throwing only TestFailure",
                        (vm,), (generated,), text_mode=True)
    else:
        assert vm == (0, b"", b"") and not generated.exists(), (vm, work)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("driver", "compiler", "include", "source-root", "work"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--library", type=Path, nargs="+", required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    add_native_sanitizers(parser)
    parser.add_argument("--tsan", action="store_true")
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    work = attempt_folder("timed-", args.work.resolve())
    programs = args.source_root / "tests/lir/programs"
    run_pair(args, work / "automatic", programs / "test-role-deadline-automatic.xr", "automatic", b":5:5-7:6")
    acyclic = work / "acyclic.xr"
    acyclic.write_bytes(b'''@test(timeout: 50)
fn expires_before_return() {
    defer { print(91) }
    print(90)
    return
}

@test
fn subsequent() { print(41) }
''')
    run_pair(args, work / "acyclic", acyclic, "acyclic", b":5:5-5:5", stdout=b"90\n91\n41\n")
    timer = work / "timer.xr"
    timer.write_bytes(b'''import time
@test(timeout: 50)
fn expires_during_sleep() {
    defer { print(91) }
    time.sleep(10000)
    print(99)
}
@test
fn subsequent() { print(41) }
''')
    run_pair(args, work / "timer", timer, "timer", b":5:5-5:5")
    run_pair(args, work / "frozen", args.source_root / "demos/07-advanced/testing.xr", "frozen", None)
    # The text of the two values is made between two looks at the clock.
    for name, compared, message in (
            ("integer", b'sum, 46, "within budget"', b"within budget: 45 != 46"),
            ("float", b"0.5, 1.0", b"0.5 != 1.0"),
            ("bool", b"sum > 45, true", b"false != true"),
            ("byte", b"7 as u8, 9 as u8", b"7 != 9")):
        expectation = work / f"expectation-{name}.xr"
        expectation.write_bytes(b'''@test(timeout: 5000)
fn fails_before_timeout() {
    var sum = 0
    for (i in 0..10) { sum = sum + i }
    expectEqual(''' + compared + b''')
}
@test
fn subsequent() { print(41) }
''')
        run_pair(args, work / f"expectation-{name}", expectation, "expectation", None, message=message)
    reject(args, work / "declared", "declared", b'''enum Other { Bad }
@test(timeout: 50)
fn additional_error() throws(Other) { throw Other.Bad }
''')
    reject(args, work / "cross-frame", "cross-frame", b'''fn step(n: i64) -> i64 { return n + 1 }
@test(timeout: 50)
fn expires() {
    var ticks = 0
    while (true) { ticks = step(ticks) }
}
@test
fn subsequent() {}
''')
    reject(args, work / "suspending", "suspending", b'''import time
@test(timeout: 50)
fn expires() {
    while (true) { time.sleep(1) }
}
''')


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
