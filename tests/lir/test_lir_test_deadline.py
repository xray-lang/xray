"""End a test that runs out of time, in bytecode and in generated C.

The driver compiles two tests, runs them as bytecode and writes their C. All of the
C is one executable, and both backends report the same place of the source.
"""

from __future__ import annotations

import argparse
import re
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import Image, add_arguments, execute, shown, work_folder
from xraytest.lir_refusal import paranoid_build, require_refusal

NEXT = '''
@test
fn subsequent() { print(41) }
'''
ACYCLIC = '''@test(timeout: 50)
fn expires_before_return() {
    defer { print(91) }
    print(90)
    return
}
''' + NEXT
TIMER = '''import time
@test(timeout: 50)
fn expires_during_sleep() {
    defer { print(91) }
    time.sleep(10000)
    print(99)
}
''' + NEXT
# The text of the two values is made between two looks at the clock.
EXPECTATIONS = {
    "integer": ('sum, 46, "within budget"', "within budget: 45 != 46"),
    "float": ("0.5, 1.0", "0.5 != 1.0"),
    "bool": ("sum > 45, true", "false != true"),
    "unsigned": ("sum as u16, 47 as u16", "45 != 47"),
    "byte": ("7 as u8, 9 as u8", "7 != 9"),
}
EXPECTATION = '''@test(timeout: 5000)
fn fails_before_timeout() {
    var sum = 0
    for (i in 0..10) { sum = sum + i }
    expectEqual(COMPARED)
}
''' + NEXT
# A formatter can pass a local counter to a scalar specialization. Reading or changing
# it inside the nested call is not a text operation.
COUNTER = '''fn render(remaining: ref i64) -> string {
    ACTION
}
fn message() -> string {
    var remaining = 1
    return render(ref remaining)
}
fn fail(line: i64, column: i64) throws(TestFailure) {
    throw TestFailure.Failed { message: message(), line: line, column: column }
}
@test(timeout: 5000)
fn timed() { fail(10, 5) }
''' + NEXT
# A deadline needs a test that runs in one frame, or that suspends without a loop, and
# that throws TestFailure alone.
REFUSED = {
    "counter-read": COUNTER.replace("ACTION", 'return "${remaining}"'),
    "counter-write": COUNTER.replace("ACTION", 'remaining = 0; return "changed"'),
    "declared": '''enum Other { Bad }
@test(timeout: 50)
fn additional_error() throws(Other) { throw Other.Bad }
''',
    "cross-frame": '''fn step(n: i64) -> i64 { return n + 1 }
@test(timeout: 50)
fn expires() {
    var ticks = 0
    while (true) { ticks = step(ticks) }
}
''' + NEXT,
    "suspending": '''import time
@test(timeout: 50)
fn expires() {
    while (true) { time.sleep(1) }
}
''',
}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args)

    def written(name: str, text: str) -> Path:
        path = work / f"{name}.xr"
        path.write_bytes(text.encode("ascii"))
        return path

    def timeout(name: str, place: str):
        return lambda error: re.fullmatch(rf"timeout [^\n]*{re.escape(name)}\.xr{place}\n".encode(), error)

    # Name: source, mode, stdout, and all of stderr or a check of it.
    automatic = args.source_root / "tests/lir/programs/test-role-deadline-automatic.xr"
    table = {
        "automatic": (automatic, "automatic", b"91\n41\n", timeout(automatic.stem, ":5:5-7:6")),
        "acyclic": (written("acyclic", ACYCLIC), "acyclic", b"90\n91\n41\n", timeout("acyclic", ":5:5-5:5")),
        "timer": (written("timer", TIMER), "timer", b"91\n41\n", timeout("timer", ":5:5-5:5")),
        "demo": (args.source_root / "demos/07-advanced/testing.xr", "frozen", b"", b""),
    }
    for name, (compared, message) in EXPECTATIONS.items():
        table[name] = (written(name, EXPECTATION.replace("COMPARED", compared)), "expectation", b"41\n",
                       f'[Uncaught Error] TestFailure.Failed("{message}", 5, 5)\n'.encode())

    def run_bytecode(name: str) -> tuple:
        source, mode, stdout, stderr = table[name]
        generated = work / f"{name}.c"
        result = shown(execute([args.driver, source, args.source_root / "stdlib", generated, mode], work))
        assert result[:2] == (0, stdout), (name, result)
        assert result[2] == stderr if isinstance(stderr, bytes) else stderr(result[2]), (name, result)
        return result, generated.read_text(encoding="ascii")

    with ThreadPoolExecutor(2) as pool:
        compiled = dict(zip(table, pool.map(run_bytecode, table)))

    # The loop of the demo looks at the clock with its own place of the source.
    text = compiled["demo"][1]
    places = text.partition("static const XrtSourceLocation xrl_locations[] = {")[2].partition("};")[0]
    places = [line for line in places.splitlines() if line.lstrip().startswith("{")]
    place = places[int(re.search(r"xrt_test_action_deadline_check\(.*, (\d+)\);", text)[1]) - 1]
    assert "testing.xr" in place and "UINT32_C(64), UINT32_C(5), UINT32_C(64), UINT32_C(41)" in place, place

    client = Path(__file__).with_name("test_deadline_native.c").read_text(encoding="ascii")
    folder = ("/I" if args.kind == "msvc" else "-I") + str(args.source_root / "tests/lir")
    image = Image(args, work, "deadlines", private=True, options=(folder,))
    for name, (_, text) in compiled.items():
        image.add(name, text, client)
    image.build()
    for name, (bytecode, _) in compiled.items():
        native = shown(image.run(name, table[name][1]))
        assert native == bytecode, (name, native, bytecode)

    for name, text in REFUSED.items():
        source, generated = written(name, text), work / f"{name}.c"
        mode = "cross-frame" if name.startswith("counter-") else name
        result = shown(execute([args.driver, source, args.source_root / "stdlib", generated, mode], work))
        if mode != "cross-frame" and paranoid_build(args.driver):
            cycle = " on a cycle" if name == "suspending" else ""
            require_refusal(args.driver, source, ":3:4: test deadline requires a synchronous action throwing only "
                            f"TestFailure{cycle} is not supported by LIR lowering yet",
                            (result,), (generated,), text_mode=True)
        else:
            assert result == (0, b"", b"") and not generated.exists(), (name, result)
    print(f"{len(table)} deadlines agree in both backends")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
