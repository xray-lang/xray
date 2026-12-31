"""Run every test of a file through bytecode and through the C that the same process emitted.

Each suite runs as bytecode while it is compiled. The generated C of all suites is one
executable, and each native run has to write the same report and the same output.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import Image, add_arguments, execute, shown, work_folder

DEMO = "demos/07-advanced/testing.xr"
# Files of the regression corpus, whose libraries run here as native code. The corpus runs them as bytecode.
LIBRARIES = ("1000_json", "1001_json_cjson_compat", "1002_json_string", "1003_json_error", "1005_json_special",
             "1007_json_fuzz", "1009_json_number", "1151_string_translate", "1160_os_basic", "1162_os_home",
             "1421_datetime_format", "1422_datetime_calc")
HELPER = b'''export fn initialValue() -> i64 {
    return 41
}

@test
fn imported_test() {
    assert(false, "the imported case entered the guest")
}
'''
# The report has the function numbers after the generic function and the
# declarations that `expect` uses were added.
ENTRIES = [("z_first_test", 3, 1, 0), ("skipped_test", 4, 2, 0), ("a_second_test", 5, 1, 0)]
NULLABLE = b'''fn xrt_nullable_string_equal(left: string?, right: string?) -> bool {
    return false
}

fn make_text(value: string) -> string? {
    return value + "!"
}

@test
fn compare_nullable_strings() {
    const shared = make_text("live")
    const other = make_text("other")
    assert(!xrt_nullable_string_equal(shared, shared))
    var numbers: Array<i64> = [11, 22]
    const view: Slice<i64> = numbers[0:2]
    const first = view[0]
    const equal = shared == shared
    const distinct = shared != other
    const second = view[1]
    assert(first == 11 && second == 22)
    assert(equal && distinct)
    expectEqual(shared, make_text("live"))
    assert(shared != null)
}
'''
MAP_RETURN = b'''fn makeTable(key: string, value: string) -> Map<string, string> {
    return {key: value + "!"}
}

@test
fn tableReturn() {
    const first = makeTable("a", "b")
    const second = makeTable("a", "another")
    expectEqual(len(first), 1)
    expectEqual(first.get("a")!, "b!")
    expectEqual(second.get("a")!, "another!")
}
'''
MAP_PARAMETER = b'''fn tableSize(table: Map<string, string>) -> i64 { return len(table) }
fn invokeSize(size: fn(Map<string, string>) -> i64) -> i64 { return size({"a": "b"}) }
@test
fn indirectTable() { expectEqual(invokeSize(tableSize), 1) }
'''
INVOKE_OWNERS = b'''enum ProbeError { Stop { detail: i64 } }

fn guarded(allow: bool) throws(ProbeError) -> i64 {
    if (!allow) { throw ProbeError.Stop { detail: 19 } }
    return 21
}

fn make(label: string) -> string {
    return label + "!"
}

fn exercise(allow: bool) throws(ProbeError | TestFailure) {
    const first = make("first")
    const a = try! guarded(true)
    const second = make("second")
    const b = guarded(allow)
    expectEqual(first, "first!")
    expectEqual(second, "second!")
    expectEqual(a + b, 42)
}

@test
fn owners_reach_normal_successor() throws(ProbeError) {
    exercise(true)
}

@test
fn owners_retire_on_error_successor() throws(ProbeError) {
    exercise(false)
}
'''
ACYCLIC_DEADLINE = b'''@test(timeout: 5000)
fn returns_with_cleanup() {
    var choice: i64 = 42
    const use_early_return = choice == 42
    defer { print(45) }
    if (use_early_return) {
        print(44)
        return
    }
    print(46)
}
'''
DEADLINES = b'''@test(timeout: 40)
fn first_test() {
    defer { print(41) }
    var ticks = 0
    while (true) { ticks = ticks + 1 }
}

@test(timeout: 80)
fn second_test() {
    defer { print(42) }
    var ticks = 0
    while (true) { ticks = ticks + 1 }
}

@test
fn subsequent_test() { print(43) }
'''
METADATA = ", UINT32_C(2), UINT32_C(0), UINT32_C(4294967295)}"


@dataclass
class Suite:
    root: Path
    source: str
    entries: list          # (name, role, timeout), or (name, function, role, timeout).
    counts: tuple          # Passed, skipped, failed.
    stdout: bytes | None = None
    stderr: object = b""   # All of stderr, or a check of it.
    text: str = ""         # The generated C.
    vm: tuple = ()


class Catalogue:
    def __init__(self, args, work: Path):
        self.args, self.work = args, work

    def compile(self, name: str, root: Path, source: str) -> tuple:
        generated, report = self.work / f"{name}.c", self.work / f"{name}.json"
        result = shown(execute([self.args.vm_driver, root, self.args.source_root / "stdlib", source, generated,
                                report], self.work))
        return result, generated, report

    def write(self, name: str, raw: bytes, helper: bytes = HELPER) -> Path:
        root = self.work / name
        root.mkdir()
        (root / "suite.xr").write_bytes(raw)
        (root / "suite-catalog-helper.xr").write_bytes(helper)
        return root

    def run_bytecode(self, name: str, suite: Suite) -> None:
        suite.vm, generated, report = self.compile(name, suite.root, suite.source)
        status, stdout, stderr = suite.vm
        assert status == (suite.counts[2] != 0), (name, suite.vm)
        assert stderr == suite.stderr if isinstance(suite.stderr, bytes) else suite.stderr(stderr), (name, suite.vm)
        assert suite.stdout is None or stdout == suite.stdout, (name, suite.vm)
        raw = (suite.root / suite.source).read_bytes()
        table = json.loads(report.read_bytes())
        rows = table.pop("entries")
        assert table == {"schema": 1, "source": suite.source, "sourceSha256": hashlib.sha256(raw).hexdigest(),
                         "passed": suite.counts[0], "skipped": suite.counts[1], "failed": suite.counts[2]}, (name, table)
        assert all(list(row) == ["name", "function", "role", "timeout"] for row in rows), (name, rows)
        assert len({row["function"] for row in rows}) == len(rows), (name, rows)
        wide = len(suite.entries[0]) == 4
        seen = [tuple(row.values()) if wide else (row["name"], row["role"], row["timeout"]) for row in rows]
        assert seen == suite.entries, (name, seen, suite.entries)
        suite.text = generated.read_text(encoding="ascii")
        assert "({" not in suite.text, name

    def check_refusals(self, raw: bytes) -> None:
        """A suite that cannot be compiled, or whose tests cannot start, leaves no file."""
        fatal = b"[Uncaught Panic] E0445: suite initializer ran before the first case"
        broken = HELPER.replace(b"return 41", b'assert(false, "initializer failed")\n    return 41')
        for name, text, helper, message in (
                # The condition that `expect` reports ends the whole run under `assert`.
                ("fatal-assert", raw.replace(b"expect(state == 41", b"assert(state == 42"), HELPER, fatal),
                ("no-runnable", b"@test(skip)\nfn skipped_test() {}\n", HELPER, b"suite requires a runnable root catalog"),
                ("initializer", raw, broken, b"[Uncaught Panic] E0445: initializer failed"),
                ("missing", None, HELPER, b"suite.xr: suite compilation failed")):
            root = self.write(name, text or b"", helper)
            if text is None:
                (root / "suite.xr").unlink()
            result, generated, report = self.compile(name, root, "suite.xr")
            assert result[:2] == (1, b"") and message in result[2], (name, result)
            assert not generated.exists() and not report.exists(), name


def suites(args, catalogue: Catalogue, raw: bytes) -> dict[str, Suite]:
    def written(name, text, *rest, **choices):
        return Suite(catalogue.write(name, text), "suite.xr", *rest, **choices)

    passed = b"TEST z_first_test PASS\nTEST a_second_test PASS\noriginal catalog: 2 PASS, 1 SKIP\n"
    table = {
        "lf": written("lf", raw, ENTRIES, (2, 1, 0), passed),
        "crlf": written("crlf", raw.replace(b"\n", b"\r\n"), ENTRIES, (2, 1, 0), passed),
        "expectation": written(
            "expectation", raw.replace(b"expect(state == 42", b"expect(state == 41"), ENTRIES, (1, 1, 1),
            b"TEST z_first_test PASS\nTEST a_second_test FAIL\noriginal catalog: 1 PASS, 1 SKIP, 1 FAIL\n",
            b'[Uncaught Error] TestFailure.Failed("suite state did not persist", 22, 5)\n'),
        "acyclic-deadline": written(
            "acyclic-deadline", ACYCLIC_DEADLINE, [("returns_with_cleanup", 1, 5000)], (1, 0, 0),
            b"44\n45\nTEST returns_with_cleanup PASS\noriginal catalog: 1 PASS, 0 SKIP\n"),
        "nullable-strings": written("nullable-strings", NULLABLE, [("compare_nullable_strings", 1, 0)], (1, 0, 0)),
        "map-return": written("map-return", MAP_RETURN, [("tableReturn", 1, 0)], (1, 0, 0)),
        "map-parameter": written("map-parameter", MAP_PARAMETER, [("indirectTable", 1, 0)], (1, 0, 0)),
        "invoke-owners": written(
            "invoke-owners", INVOKE_OWNERS,
            [("owners_reach_normal_successor", 1, 0), ("owners_retire_on_error_successor", 1, 0)], (1, 0, 1),
            b"TEST owners_reach_normal_successor PASS\nTEST owners_retire_on_error_successor FAIL\n"
            b"original catalog: 1 PASS, 0 SKIP, 1 FAIL\n", b"[Uncaught Error] ProbeError.Stop(19)\n"),
        "deadlines": written(
            "deadlines", DEADLINES, [("first_test", 1, 40), ("second_test", 1, 80), ("subsequent_test", 1, 0)],
            (1, 0, 2), b"41\nTEST first_test FAIL\n42\nTEST second_test FAIL\n43\nTEST subsequent_test PASS\n"
            b"original catalog: 1 PASS, 0 SKIP, 2 FAIL\n",
            lambda error: re.fullmatch(rb"\[Test Timeout\] at [^\n]*:5:5-[^\n]*\n"
                                       rb"\[Test Timeout\] at [^\n]*:12:5-[^\n]*\n", error)),
        "demo": Suite(args.source_root, DEMO, [
            ("test_arithmetic", 1, 0), ("test_strings", 1, 0), ("test_arrays", 1, 0), ("test_nullable", 1, 0),
            ("test_exceptions", 1, 0), ("test_todo", 2, 0), ("test_with_timeout", 1, 5000)], (6, 1, 0)),
    }
    for name in LIBRARIES:
        source = f"tests/regression/10_stdlib/{name}.xr"
        tests = re.findall(r"^@test\nfn (\w+)", (args.source_root / source).read_text(encoding="utf-8"), re.MULTILINE)
        assert tests, source
        table[name] = Suite(args.source_root, source, [(test, 1, 0) for test in tests], (len(tests), 0, 0))
    return table


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vm-driver", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args)
    catalogue = Catalogue(args, work)
    raw = (args.source_root / "tests/lir/programs/test-suite-catalog.xr").read_bytes().replace(b"\r\n", b"\n")
    table = suites(args, catalogue, raw)
    with ThreadPoolExecutor(2) as pool:
        list(pool.map(lambda item: catalogue.run_bytecode(*item), table.items()))
    assert table["acyclic-deadline"].text.count("xrt_test_action_deadline_check(") == 2
    catalogue.check_refusals(raw)

    client = Path(__file__).with_name("lir_test_suite_native.c").read_text(encoding="ascii")
    folder = ("/I" if args.kind == "msvc" else "-I") + str(args.source_root / "tests/lir")
    image = Image(args, work, "suites", private=True, options=(folder,))
    for name, suite in table.items():
        image.add(name, suite.text, client)
    generated, marker, rows = table["lf"].text.partition("static const SuiteRow xrl_suite_rows[]")
    assert marker and rows.count(METADATA) == 1
    image.add("mismatched", generated + marker + rows.replace(METADATA, METADATA.replace("4294967295", "0")), client)
    image.build(optimize=False)

    # The generated C has the whole catalogue. It does not read the source.
    for name in ("lf", "crlf"):
        (table[name].root / "suite.xr").unlink()
    for name, suite in table.items():
        report = work / f"{name}-native.json"
        native = shown(image.run(name, report))
        assert native == suite.vm, (name, native, suite.vm)
        assert report.read_bytes() == (work / f"{name}.json").read_bytes(), name
    report = work / "mismatched.json"
    image.expect("mismatched", report, status=1, stderr=b"generated suite catalog does not match its action table\n")
    assert not report.exists()
    print(f"{len(table)} suites have the same report from bytecode and generated C")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
