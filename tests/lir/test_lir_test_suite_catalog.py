"""Check one Source catalog through bytecode and the C emitted by that same invocation."""

from pathlib import Path
import argparse
import hashlib
import json
import os

from test_lir_test_role_startup import invoke
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest.native_suite import native_suite_command
from xraytest.toolchain import add_native_sanitizers


SOURCE = Path("demos/07-advanced/testing.xr")
CRYPTO_SOURCES = (
    "tests/regression/10_stdlib/1400_crypto_hash.xr",
    "tests/regression/10_stdlib/1401_crypto_hmac.xr",
    "tests/regression/10_stdlib/1402_crypto_random.xr",
    "tests/regression/10_stdlib/1403_crypto_sha512.xr",
    "tests/regression/10_stdlib/1404_crypto_aes.xr",
    "tests/regression/10_stdlib/1405_crypto_utils.xr",
    "tests/regression/10_stdlib/1406_crypto_aead.xr",
)
MIGRATED_JSON_CATALOGS = {
    "1000_json": (4, "6c80161ccb3316fbceb41970a60aecfb6e774958f5cfba81b884596f8d575ddc"),
    "1001_json_cjson_compat": (3, "53d1b2a8b8b33120c9feba508a7da5654dd36697a2e2664a1d605aeb77cccdcf"),
    "1003_json_error": (3, "694dc6ae7d3a84e41b3572b1887075259244d0f2c6d9333753b8bca82377ca4b"),
    "1005_json_special": (3, "3333d99ae2fcfedc6e3f10e316fefe1b5c7906299fbbe37f678bc1458eb82b5e"),
    "1007_json_fuzz": (25, "d599e13d4b33a3c815f1b80f9f01026c77691f1d7b39184220896716067369de"),
}
HELPER = b'''export fn initialValue() -> i64 {
    return 41
}

@test
fn imported_test() {
    assert(false, "the imported case entered the guest")
}
'''
# The catalog reports the Closed function IDs after specialization of
# identity and inclusion of the prelude used by expect.
ENTRIES = [("z_first_test", 3, 1, 0), ("skipped_test", 4, 2, 0), ("a_second_test", 5, 1, 0)]


def native_executable(args, root, generated, label, *, optimize=True):
    executable = root / (label + (".exe" if args.kind == "msvc" else "-native"))
    command = native_suite_command(args, generated, executable, optimize=optimize)
    compilation = invoke(root, label + "-compile", command)
    assert compilation[0] == 0, (compilation, root)
    return executable


def catalog(path, source, raw, expected_counts):
    report = json.loads(path.read_bytes())
    assert set(report) == {"schema", "source", "sourceSha256", "entries", "passed", "skipped", "failed"}, report
    assert type(report["schema"]) is int and report["schema"] == 1, report
    assert report["source"] == source, report
    assert report["sourceSha256"] == hashlib.sha256(raw).hexdigest(), report
    assert all(type(report[key]) is int for key in ("passed", "skipped", "failed")), report
    assert tuple(report[key] for key in ("passed", "skipped", "failed")) == expected_counts, report
    rows = report["entries"]
    assert all(set(row) == {"name", "function", "role", "timeout"} for row in rows), report
    assert all(type(row[key]) is int for row in rows for key in ("function", "role", "timeout")), report
    assert len({row["function"] for row in rows}) == len(rows), report
    return report


def vm_products(args, work, root, source):
    generated = work / "suite.c"
    report = work / "vm.json"
    result = invoke(work, "suite-vm", [args.vm_driver, root, args.source_root / "stdlib", source, generated, report])
    return result, generated, report


def vm_suite(args, root, raw, helper=HELPER):
    source = root / SOURCE
    source.parent.mkdir(parents=True)
    source.write_bytes(raw)
    source.with_name("suite-catalog-helper.xr").write_bytes(helper)
    result, generated, report = vm_products(args, root, root, SOURCE.as_posix())
    return result, source, generated, report


def check_suite(args, root, raw, failing=False):
    vm, source, generated, vm_report = vm_suite(args, root, raw)
    assert generated.is_file() and generated.stat().st_size, (vm, root)
    counts = (1, 1, 1) if failing else (2, 1, 0)
    result = catalog(vm_report, SOURCE.as_posix(), raw, counts)
    assert [(row["name"], row["function"], row["role"], row["timeout"]) for row in result["entries"]] == ENTRIES
    # Native must use the catalog baked into the emitted C. The original
    # Source file is no longer available during native compilation or execution.
    source.unlink()
    binary = native_executable(args, root, generated, "suite")
    native_report = root / "native.json"
    native = invoke(root, "suite-native", [binary, native_report])
    assert catalog(native_report, SOURCE.as_posix(), raw, counts) == result, root
    assert native_report.read_bytes() == vm_report.read_bytes(), root
    assert native == vm, (native, vm, root)
    second = b"TEST a_second_test FAIL" if failing else b"TEST a_second_test PASS"
    summary = b"original catalog: 1 PASS, 1 SKIP, 1 FAIL" if failing else b"original catalog: 2 PASS, 1 SKIP"
    stdout = b"\n".join((b"TEST z_first_test PASS", second, summary, b""))
    assert vm[:2] == (int(failing), stdout), (vm, root)
    if failing:
        assert vm[2].splitlines() == [
            b'[Uncaught Error] TestFailure.Failed("suite state did not persist", 22, 5)'
        ], (vm, root)
    else:
        assert not vm[2], (vm, root)
    return result, generated


def check_rejected(args, root, raw, failure, helper=HELPER):
    vm, _, generated, report = vm_suite(args, root, raw, helper)
    assert vm[0] == 1 and not vm[1] and failure in vm[2], (vm, root)
    assert not generated.exists() and not report.exists(), root


def check_nullable_string_comparisons(args, work):
    work.mkdir()
    source = "nullable-string-comparisons.xr"
    raw = b'''fn xrt_nullable_string_equal(left: string?, right: string?) -> bool {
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
    (work / source).write_bytes(raw)
    vm, generated, vm_report = vm_products(args, work, work, source)
    assert vm[0] == 0 and not vm[2], vm
    result = catalog(vm_report, source, raw, (1, 0, 0))
    assert [row["name"] for row in result["entries"]] == ["compare_nullable_strings"], result
    executable = native_executable(args, work, generated, "comparison")
    native_report = work / "native.json"
    native = invoke(work, "suite-native", [executable, native_report])
    assert native == vm, (native, vm)
    assert vm_report.read_bytes() == native_report.read_bytes(), work


def check_string_map_return(args, work):
    work.mkdir()
    source = "string-map-return.xr"
    raw = b'''fn makeTable(key: string, value: string) -> Map<string, string> {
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
    (work / source).write_bytes(raw)
    vm, generated, vm_report = vm_products(args, work, work, source)
    assert vm[0] == 0 and not vm[2], vm
    assert vm[1] == b"TEST tableReturn PASS\noriginal catalog: 1 PASS, 0 SKIP\n", vm
    result = catalog(vm_report, source, raw, (1, 0, 0))
    assert [row["name"] for row in result["entries"]] == ["tableReturn"], result
    executable = native_executable(args, work, generated, "string-map-return")
    native_report = work / "native.json"
    native = invoke(work, "suite-native", [executable, native_report])
    assert native == vm, (native, vm)
    assert vm_report.read_bytes() == native_report.read_bytes(), work


def check_string_map_parameter(args, work):
    work.mkdir()
    source = "string-map-parameter.xr"
    raw = b'''fn tableSize(table: Map<string, string>) -> i64 { return len(table) }
fn invokeSize(size: fn(Map<string, string>) -> i64) -> i64 { return size({"a": "b"}) }
@test
fn indirectTable() { expectEqual(invokeSize(tableSize), 1) }
'''
    (work / source).write_bytes(raw)
    vm, generated, vm_report = vm_products(args, work, work, source)
    assert vm[0] == 0 and not vm[2], vm
    assert vm[1] == b"TEST indirectTable PASS\noriginal catalog: 1 PASS, 0 SKIP\n", vm
    result = catalog(vm_report, source, raw, (1, 0, 0))
    assert [row["name"] for row in result["entries"]] == ["indirectTable"], result
    executable = native_executable(args, work, generated, "string-map-parameter")
    native_report = work / "native.json"
    native = invoke(work, "suite-native", [executable, native_report])
    assert native == vm, (native, vm)
    assert vm_report.read_bytes() == native_report.read_bytes(), work


def check_invoke_string_owners(args, work):
    work.mkdir()
    source = "invoke-string-owners.xr"
    raw = b'''enum ProbeError { Stop { detail: i64 } }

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
    (work / source).write_bytes(raw)
    vm, generated, vm_report = vm_products(args, work, work, source)
    assert vm[0] == 1 and vm[2].splitlines() == [b"[Uncaught Error] ProbeError.Stop(19)"], vm
    assert vm[1].splitlines() == [
        b"TEST owners_reach_normal_successor PASS",
        b"TEST owners_retire_on_error_successor FAIL",
        b"original catalog: 1 PASS, 0 SKIP, 1 FAIL",
    ], vm
    result = catalog(vm_report, source, raw, (1, 0, 1))
    assert [row["name"] for row in result["entries"]] == [
        "owners_reach_normal_successor", "owners_retire_on_error_successor",
    ], result
    executable = native_executable(args, work, generated, "invoke-owners")
    native_report = work / "native.json"
    native = invoke(work, "suite-native", [executable, native_report])
    assert native == vm, (native, vm)
    assert vm_report.read_bytes() == native_report.read_bytes(), work


def check_crypto_catalogs(args, root):
    manifest = json.loads((args.source_root / "tests/smoke/expected/crypto-catalog.json").read_bytes())
    by_source = {suite["source"]: suite for suite in manifest["suites"]}
    for source in CRYPTO_SOURCES:
        expected = by_source[source]
        path = args.source_root / source
        raw = path.read_bytes()
        assert hashlib.sha256(raw.replace(b"\r\n", b"\n")).hexdigest() == expected["sourceCanonicalSha256"], source
        work = root / path.stem
        work.mkdir()
        vm, generated, vm_report = vm_products(args, work, args.source_root, source)
        assert vm[0] == 0 and not vm[2], (vm, source)
        count = len(expected["entries"])
        report = catalog(vm_report, source, raw, (count, 0, 0))
        assert [{key: row[key] for key in ("name", "role", "timeout")} for row in report["entries"]] == expected["entries"]
        assert b"({" not in generated.read_bytes(), generated

        # Large generated Crypto suites need bounded compiler time under sanitizer instrumentation.
        binary = native_executable(args, work, generated, "suite", optimize=False)
        native_report = work / "native.json"
        native = invoke(work, "suite-native", [binary, native_report])
        assert native == vm, (native, vm, source)
        assert native_report.read_bytes() == vm_report.read_bytes(), source


def check_original_catalogs(args, root, *, migrated_json=False):
    translation = "1151_string_translate"
    json_catalogs = {
        "1002_json_string": (39, "171eda9c896b91ed420d96b432f0b0e450b5c3795be9af627401adf71eceb592"),
        "1009_json_number": (21, "9394aaf395d2a08cfe15db7832fe4043d78d3586ab26dc1efcebe7a50d1b50d6"),
    }
    expected_counts = {
        translation: 6,
        "1160_os_basic": 14,
        "1162_os_home": 3,
        "1421_datetime_format": 13,
        "1422_datetime_calc": 21,
    }
    if migrated_json:
        json_catalogs = MIGRATED_JSON_CATALOGS
        expected_counts = {}
    expected_counts.update((name, count) for name, (count, _) in json_catalogs.items())
    translation_tests = [
        "test_translate_basic_ascii", "test_translate_partial", "test_translate_unicode",
        "test_translate_empty_table", "test_translate_with_reverse", "test_translate_changes_the_length",
    ]
    for name, count in expected_counts.items():
        source = f"tests/regression/10_stdlib/{name}.xr"
        path = args.source_root / source
        raw = path.read_bytes()
        if name in json_catalogs:
            assert hashlib.sha256(raw.replace(b"\r\n", b"\n")).hexdigest() == json_catalogs[name][1], source
        work = root / name
        work.mkdir()
        vm, generated, vm_report = vm_products(args, work, args.source_root, source)
        assert vm[0] == 0 and not vm[2], (vm, source)
        plan = catalog(vm_report, source, raw, (count, 0, 0))
        assert all(row["role"] == 1 and row["timeout"] == 0 for row in plan["entries"]), source
        if name == translation:
            assert [row["name"] for row in plan["entries"]] == translation_tests
            canonical = raw.replace(b"\r\n", b"\n")
            assert hashlib.sha256(canonical).hexdigest() == (
                "41cec0595d710927b797eb86f2ec8c696a94ef42a4a871b016bfb9266b103a90")
            assert b"({" not in generated.read_bytes(), generated

        binary = native_executable(args, work, generated, "suite", optimize=False)
        native_report = work / "native.json"
        native = invoke(work, "suite-native", [binary, native_report])
        assert native == vm, (native, vm, source)
        assert native_report.read_bytes() == vm_report.read_bytes(), source



def check_frozen_testing_demo(args, work):
    work.mkdir()
    source = SOURCE.as_posix()
    raw = (args.source_root / source).read_bytes()
    assert hashlib.sha256(raw.replace(b"\r\n", b"\n")).hexdigest() == (
        "639ca5bd215aedd1dbaa6e2cff8f65c099e9cf5d5f6155ffe31bd2a4409468d0")
    vm, generated, vm_report = vm_products(args, work, args.source_root, source)
    assert vm[0] == 0 and not vm[2], (vm, work)
    plan = catalog(vm_report, source, raw, (6, 1, 0))
    assert [(row["name"], row["role"], row["timeout"]) for row in plan["entries"]] == [
        ("test_arithmetic", 1, 0), ("test_strings", 1, 0), ("test_arrays", 1, 0),
        ("test_nullable", 1, 0), ("test_exceptions", 1, 0), ("test_todo", 2, 0),
        ("test_with_timeout", 1, 5000),
    ], plan
    binary = native_executable(args, work, generated, "suite")
    native_report = work / "native.json"
    native = invoke(work, "suite-native", [binary, native_report])
    assert native == vm, (native, vm, work)
    assert native_report.read_bytes() == vm_report.read_bytes(), work


def check_acyclic_deadline(args, work):
    raw = b'''@test(timeout: 5000)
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
    vm, _, generated, vm_report = vm_suite(args, work, raw)
    assert vm == (0, b"44\n45\nTEST returns_with_cleanup PASS\noriginal catalog: 1 PASS, 0 SKIP\n", b""), vm
    plan = catalog(vm_report, SOURCE.as_posix(), raw, (1, 0, 0))
    assert [(row["name"], row["timeout"]) for row in plan["entries"]] == [("returns_with_cleanup", 5000)], plan
    assert generated.read_bytes().count(b"xrt_test_action_deadline_check(") == 2, generated
    binary = native_executable(args, work, generated, "suite")
    native_report = work / "native.json"
    native = invoke(work, "suite-native", [binary, native_report])
    assert native == vm, (native, vm, work)
    assert native_report.read_bytes() == vm_report.read_bytes(), work


def check_deadline_actions(args, work):
    raw = b'''@test(timeout: 40)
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
    vm, _, generated, vm_report = vm_suite(args, work, raw)
    assert vm[0] == 1 and vm[2].count(b"[Test Timeout] at ") == 2, (vm, work)
    for line, expected_site in zip(vm[2].splitlines(), (b":5:5-", b":12:5-"), strict=True):
        assert expected_site in line, (line, work)
    plan = catalog(vm_report, SOURCE.as_posix(), raw, (1, 0, 2))
    assert [(row["name"], row["timeout"]) for row in plan["entries"]] == [
        ("first_test", 40), ("second_test", 80), ("subsequent_test", 0),
    ], plan
    assert [line for line in vm[1].splitlines() if line.isdigit()] == [b"41", b"42", b"43"], (vm, work)
    assert [line for line in vm[1].splitlines() if line.startswith(b"TEST ")] == [
        b"TEST first_test FAIL", b"TEST second_test FAIL", b"TEST subsequent_test PASS",
    ], (vm, work)
    native_report = work / "native.json"
    binary = native_executable(args, work, generated, "suite")
    native = invoke(work, "suite-native", [binary, native_report])
    assert native == vm, (native, vm, work)
    assert native_report.read_bytes() == vm_report.read_bytes(), work


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("vm-driver", "compiler", "include", "source-root", "work"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--library", type=Path, nargs="+", required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    add_native_sanitizers(parser)
    parser.add_argument("--migrated-json", action="store_true")
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    root = attempt_folder("suite-", args.work.resolve())
    if args.migrated_json:
        check_original_catalogs(args, root, migrated_json=True)
        return
    fixture = args.source_root / "tests/lir/programs/test-suite-catalog.xr"
    raw = fixture.read_bytes().replace(b"\r\n", b"\n")

    lf, _ = check_suite(args, root / "lf", raw)
    crlf, generated = check_suite(args, root / "crlf", raw.replace(b"\n", b"\r\n"))
    assert lf["sourceSha256"] != crlf["sourceSha256"] and lf["entries"] == crlf["entries"], root
    check_suite(args, root / "expectation", raw.replace(b"expect(state == 42", b"expect(state == 41"), failing=True)
    # The same failed condition under assert terminates its runner before
    # it can publish a catalog or start another action.
    check_rejected(args, root / "fatal-assert", raw.replace(b"expect(state == 41", b"assert(state == 42"),
                   b"[Uncaught Panic] E0445: suite initializer ran before the first case")
    check_acyclic_deadline(args, root / "acyclic-deadline")
    check_rejected(args, root / "no-runnable", b"@test(skip)\nfn skipped_test() {}\n",
                   b"suite requires a runnable root catalog")
    check_rejected(args, root / "initializer", raw, b"[Uncaught Panic] E0445: initializer failed",
                   helper=HELPER.replace(b"return 41", b'assert(false, "initializer failed")\n    return 41'))

    metadata = b", UINT32_C(2), UINT32_C(0), UINT32_C(4294967295)}"
    prefix, marker, rows = generated.read_bytes().partition(b"static const SuiteRow xrl_suite_rows[]")
    assert marker and rows.count(metadata) == 1, root
    mismatched = root / "crlf" / "mismatched.c"
    mismatched.write_bytes(prefix + marker + rows.replace(metadata, metadata.replace(b"4294967295", b"0")))
    binary = native_executable(args, root / "crlf", mismatched, "mismatched")
    reject_report = root / "crlf" / "reject.json"
    reject = invoke(root / "crlf", "mismatched-native", [binary, reject_report])
    assert reject[:2] == (1, b"") and reject[2].splitlines() == [
        b"generated suite catalog does not match its action table",
    ], (reject, root)
    assert not reject_report.exists(), root
    missing_work = root / "missing-source"
    missing_work.mkdir()
    missing, generated, report = vm_products(args, missing_work, root, "missing.xr")
    assert missing[0] == 1 and b"missing.xr: suite compilation failed" in missing[2], missing
    assert not generated.exists() and not report.exists(), missing_work

    check_nullable_string_comparisons(args, root / "nullable-string-comparisons")
    check_invoke_string_owners(args, root / "invoke-string-owners")
    check_string_map_return(args, root / "string-map-return")
    check_string_map_parameter(args, root / "string-map-parameter")
    check_crypto_catalogs(args, root)
    check_original_catalogs(args, root)
    check_frozen_testing_demo(args, root / "frozen-testing-demo")
    check_deadline_actions(args, root / "deadline-actions")
    print("Executed VM and generated C suite catalogs for LF, CRLF, TestFailure, a guest panic, Crypto, Text, OS, Datetime and JSON")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
