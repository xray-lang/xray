"""Exercise real Catalog-backed register VM and native programs."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import tempfile

from test_lir_pipeline_eval import compile_command
from test_lir_test_role_startup import invoke
from xraytest.toolchain import add_native_sanitizers


# The groups compare the VM with native programs, so most of them compile the
# generated C without optimization: a JSON program is over a megabyte of C, and
# optimizing it takes most of a group's time. The groups named here still
# optimize, and cover the plain catalog, scalar and collection decoding, class
# decoding and encoding. The test_lir_cli_* tests use the flags of `xray build`.
OPTIMIZED_GROUPS = frozenset(("root", "json_public", "json_public_class_defaults", "json_public_aggregate_encode"))


def require(condition, evidence):
    if not condition:
        raise RuntimeError(evidence)


def check_native_pair(args, work, generated, binary, vm, expected, *, document_reader=False):
    require(vm == (0, expected, b"") and generated.is_file() and not binary.exists(), (vm, work))
    command = generated_compile_command(args, generated, binary, document_reader=document_reader)
    build = invoke(work, "native-build", command, timeout=args.host_c_compile_timeout or 30)
    require(build[0] == 0 and binary.is_file(), (build, work))
    native = invoke(work, "native", [binary])
    require(native == vm, (vm, native, work))


def run_case(args, work, fixtures, binding, root, expected, *, closure=None):
    work.mkdir()
    generated = work / "consumer.c"
    binary = work / ("consumer.exe" if os.name == "nt" else "consumer")
    provider = fixtures / "provider"
    consumer = fixtures / "consumer"
    guest = [
        binding, provider, provider / "time/catalog_count.xr", consumer,
        consumer / "main.xr", root, generated, fixtures / "provider-input.xr",
    ]
    if closure:
        guest.append(closure)
    if expected is None:
        mismatch = (1, b"", b"Source status 1 at 0:0: module graph build failed\n")
        for mode in ("vm", "native"):
            result = invoke(work, mode, [args.driver, mode, *guest])
            require(result == mismatch, (mode, result, work))
            require(not generated.exists() and not binary.exists(), work)
        return

    # The same lowered entry is emitted and run in the register VM.
    vm = invoke(work, "vm-and-emit", [args.driver, "both", *guest])
    check_native_pair(args, work, generated, binary, vm, expected)


def run_transitive(args, work):
    fixtures = work / "transitive-fixtures"
    entries = {
        "provider/time/catalog_leaf.xr": b"export fn seed() -> i64 { return 17 }\n",
        "provider-input.xr": (
            b'import "std/time/catalog_leaf" as leaf\n'
            b'export fn count() -> i64 { return leaf.seed() + 25 }\n'
        ),
        "consumer/main.xr": (
            b'import "std/time/catalog_count" as provider\n'
            b'import "./helper" as helper\n'
            b'print(provider.count())\nprint(helper.direct())\n'
        ),
        "consumer/helper.xr": (
            b'import "std/time/catalog_leaf" as leaf\n'
            b'export fn direct() -> i64 { return leaf.seed() }\n'
        ),
    }
    for name, text in entries.items():
        path = fixtures / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text)
    root = fixtures / "provider"
    run_case(args, work / "transitive-native", fixtures, "native", root, b"42\n17\n", closure="transitive")
    run_case(args, work / "transitive-slash", fixtures, "slash", root.as_posix(), b"42\n17\n", closure="transitive")


def run_generic_forward(args, work, fixtures):
    root = work / "generic-fixtures"
    shutil.copytree(fixtures / "generic_forward", root)
    provider = root / "provider"
    (provider / "time").mkdir(parents=True)
    run_case(args, work / "generic-forward", root, "native", provider, b"ok\ntrue\nok\nmono\ntrue\n")


def run_json_parse(args, work, fixtures):
    root = work / "json-parse-fixtures"
    shutil.copytree(fixtures / "json_number", root)
    provider = root / "provider"
    (provider / "time").mkdir(parents=True)
    run_case(args, work / "json-parse", root, "native", provider,
             ("42\n-0.0\nOutOfRange\nfalse\nTypeMismatch\n中文🦀\nA🚀界\nInvalidSyntax\nTypeMismatch\n"
              "2\n雪\n🚀\nTypeMismatch\n").encode("utf-8"),
             closure="json-parse")


def run_invoke_defaults(args, work, fixtures):
    cases = (
        ("invoke_default", None, b"49\n80\ntrue\n"),
        ("json_comptime_default", "json-parse", b"42\n-0.0\n"),
        ("json_imported_default", "json-parse", b"17\n9\n"),
    )
    for name, closure, expected in cases:
        source = work / f"{name}-fixtures"
        shutil.copytree(fixtures / name, source)
        provider = source / "provider"
        (provider / "time").mkdir(parents=True)
        run_case(args, work / name, source, "native", provider, expected, closure=closure)


COLD_RANGE = struct.Struct("<6I")
COLD_ASSERTIONS = ((13, 18, 13, 38), (14, 19, 14, 40))
COLD_CASES = {
    "success": (0, b"5\n", b""),
    "first-rejected": (1, b"", b"[Uncaught Panic] E0446: try! failed: RejectedValue.First\n"),
    "second-rejected": (1, b"", b"[Uncaught Panic] E0446: try! failed: RejectedValue.Second\n"),
    "dynamic-divisor-zero": (1, b"", b"[Uncaught Panic] E0420: division by zero\n"),
}


def cold_range_trailer(packet, panic_sites):
    require(packet[:8] == b"XRCHK\0\0\0" and len(packet) >= 68, "Checked header")
    require(struct.unpack_from("<Q", packet, 24)[0] == len(packet) - 64, "Checked length")
    require(hashlib.sha256(packet[:32] + packet[64:]).digest() == packet[32:64], "Checked digest")
    matches = []
    for count in range(2, (len(packet) - 68) // COLD_RANGE.size + 1):
        start = len(packet) - 4 - count * COLD_RANGE.size
        if struct.unpack_from("<I", packet, start)[0] != count:
            continue
        rows = list(COLD_RANGE.iter_unpack(packet[start + 4:]))
        positions = {row[:2]: row[2:] for row in rows}
        if {positions.get(site) for site in panic_sites} == set(COLD_ASSERTIONS):
            matches.append((start, rows))
    require(len(matches) == 1, ("Library range trailer", len(matches)))
    start, rows = matches[0]
    keys = [row[:2] for row in rows]
    require(keys == sorted(set(keys)), ("range ordering", keys))
    require(panic_sites[0][0] == panic_sites[1][0] and
            (panic_sites[0][0], 0, 12, 11, 12, 16) in rows, "check declaration")
    return start, rows


def cold_seal(data):
    data = bytearray(data)
    struct.pack_into("<Q", data, 24, len(data) - 64)
    data[32:64] = hashlib.sha256(data[:32] + data[64:]).digest()
    return bytes(data)


def check_cold_rejections(args, work, root, packet, panic_sites):
    start, rows = cold_range_trailer(packet, panic_sites)
    target = next(index for index, row in enumerate(rows) if row[:2] == panic_sites[0])
    variants = {
        "duplicate": [rows[0], *rows],
        "order": [rows[1], rows[0], *rows[2:]],
        "missing-panic": rows[:target] + rows[target + 1:],
        "invalid-point": [*rows[:-1], (rows[-1][0], 0xffffffff, *rows[-1][2:])],
        "reversed-span": [*rows[:target], (*rows[target][:4], 1, 1), *rows[target + 1:]],
    }
    packets = {}
    for label, changed in variants.items():
        trailer = struct.pack("<I", len(changed)) + b"".join(COLD_RANGE.pack(*row) for row in changed)
        packets[label] = cold_seal(packet[:start] + trailer)
    packets["truncated"] = cold_seal(packet[:-1])
    corrupt = bytearray(packet)
    corrupt[32] ^= 1
    packets["inner-digest"] = bytes(corrupt)
    packets["outer-digest"] = packet
    for label, data in packets.items():
        case = work / label
        case.mkdir()
        path, digest = case / "provider.checked", case / "provider.sha256"
        path.write_bytes(data)
        outer = bytearray(hashlib.sha256(data).digest())
        mode = "cold-reject"
        if label == "outer-digest":
            outer[0] ^= 1
            mode = "cold-reject-digest"
        digest.write_bytes(outer)
        result = invoke(case, "read-and-admit", [args.driver, mode, root, path, digest])
        require(result == (0, b"", b""), (label, result, case))


def run_cold_assertions(args, work, fixtures):
    work = work / "cold-assertion"
    root = work / "stdlib"
    source = root / "time/cold_assertion.xr"
    source.parent.mkdir(parents=True)
    fixtures = fixtures / "cold_assertion"
    shutil.copyfile(fixtures / "provider-input.xr", source)
    consumer = work / "consumer"
    shutil.copytree(fixtures / "consumer", consumer)
    packet, digest = work / "provider.checked", work / "provider.sha256"
    produced = invoke(work, "produce", [args.driver, "cold-produce", root, source, packet])
    require(produced[0] == 0 and not produced[2] and packet.is_file(), (produced, work))
    lines = produced[1].splitlines()
    require(len(lines) == 2 and all(re.fullmatch(rb"[0-9]+ [0-9]+", line) for line in lines), produced)
    panic_sites = [tuple(map(int, line.split())) for line in lines]
    require(len(set(panic_sites)) == 2, panic_sites)
    source.rename(work / "removed-provider.xr")
    content = packet.read_bytes()
    digest.write_bytes(hashlib.sha256(content).digest())
    check_cold_rejections(args, work, root, content, panic_sites)
    expected_locations = {*COLD_ASSERTIONS, (15, 5, 15, 5)}
    for name, expected in COLD_CASES.items():
        case = work / name
        case.mkdir()
        generated = case / "consumer.c"
        binary = case / ("consumer.exe" if os.name == "nt" else "consumer")
        require(not source.exists(), source)
        command = [args.driver, "cold-execute", root, packet, digest, consumer, consumer / f"{name}.xr"]
        vm = invoke(case, "vm-and-emit", [*command, generated, source, name],
                    env=dict(os.environ, XRAY_BACKTRACE="0"))
        require(vm == expected and generated.is_file() and not binary.exists(), (vm, case))
        if expected[0]:
            trace = invoke(case, "vm-trace", [*command, case / "traced.c", source, name],
                           env=dict(os.environ, XRAY_BACKTRACE="1"))
            line, column = {"first-rejected": (13, 18), "second-rejected": (14, 19),
                            "dynamic-divisor-zero": (15, 5)}[name]
            prefix = expected[2] + b"Stack trace:\n    at "
            require(trace[:2] == expected[:2] and trace[2].startswith(prefix), (trace, case))
            frame, newline, rest = trace[2][len(prefix):].partition(b"\n")
            if os.name == "nt":
                frame = frame.replace(b"\\", b"/")
            target = os.fsencode(source.as_posix()) + f":{line}:{column}".encode("ascii")
            require(newline and frame == target and re.fullmatch(rb"(?:    at [^\n]+:\d+:\d+\n)*", rest), (trace, case))
        locations = {tuple(map(int, re.findall(rb"UINT32_C\(([0-9]+)\)", line)))
                     for line in generated.read_bytes().splitlines() if b"cold_assertion.xr" in line}
        require(expected_locations <= locations, (locations, case))
        build = invoke(case, "native-build", generated_compile_command(args, generated, binary))
        require(build[0] == 0 and binary.is_file(), (build, case))
        native = invoke(case, "native", [binary])
        require(native == vm and not source.exists(), (vm, native, case))


def run_cold_scalar_format(args, work, fixtures):
    work = work / "plain-scalar-format"
    root = work / "stdlib"
    source = root / "time/plain_scalar_format.xr"
    source.parent.mkdir(parents=True)
    fixtures = fixtures / "plain_scalar_format"
    shutil.copyfile(fixtures / "provider.xr", source)
    consumer = work / "consumer"
    shutil.copytree(fixtures / "consumer", consumer)
    packet, digest = work / "provider.checked", work / "provider.sha256"
    produced = invoke(work, "produce", [args.driver, "cold-produce", root, source, packet])
    require(produced == (0, b"", b"") and packet.is_file(), (produced, work))
    digest.write_bytes(hashlib.sha256(packet.read_bytes()).digest())
    source.rename(work / "removed-provider.xr")

    prefix = [args.driver, "cold-format", root, packet, digest, consumer]
    generated = work / "consumer.c"
    binary = work / ("format-program.exe" if os.name == "nt" else "format-program")
    require(not source.exists(), source)
    vm = invoke(work, "vm-and-emit", [*prefix, consumer / "success.xr", generated, "both"])
    expected = b"-9223372036854775808\n18446744073709551615\n-0.0\n1.25\ntrue\n12\n"
    require(vm == (0, expected, b"") and generated.is_file(), (vm, work))
    build = invoke(work, "native-build", generated_compile_command(args, generated, binary))
    require(build[0] == 0 and binary.is_file(), (build, work))
    native = invoke(work, "native", [binary])
    require(native == vm and not source.exists(), (vm, native, work))

    rejected = work / "rejected.c"
    results = [invoke(work, f"reject-{mode}", [*prefix, consumer / "wrong-type.xr", rejected, mode])
               for mode in ("vm", "native")]
    mismatch = b"Source status 3 at 3:21: expression cannot satisfy its declared type\n"
    require(results == [(1, b"", mismatch)] * 2, (results, work))
    require(not rejected.exists() and not source.exists(), work)


def produce_cold_packet(args, work, root, provider, *, mode="cold-produce", env=None):
    packet, digest = work / "provider.checked", work / "provider.sha256"
    result = invoke(work, "produce", [args.driver, mode, root, provider, packet], env=env)
    require(result == (0, b"", b"") and packet.is_file(), (result, work))
    digest.write_bytes(hashlib.sha256(packet.read_bytes()).digest())
    return packet, digest


def run_cold_pair(args, work, mode, root, packet, digest, consumer, expected, *, env=None, document_reader=False):
    work.mkdir()
    generated = work / "consumer.c"
    binary = work / ("consumer.exe" if os.name == "nt" else "consumer")
    vm = invoke(work, "vm-and-emit", [args.driver, mode, root, packet, digest, consumer.parent,
                consumer, generated, "both"], env=env)
    document_modes = ("cold-dynamic", "cold-encode", "cold-generic-encode", "cold-generic-record-encode",
                      "cold-generic-class-encode", "cold-parse", "cold-require", "cold-generic-path",
                      "cold-class-forwarder", "cold-class-model-forwarder", "cold-rest-forwarder", "cold-path-forwarder",
                      "cold-edit", "cold-merge", "cold-rest-parse")
    check_native_pair(args, work, generated, binary, vm, expected,
                      document_reader=document_reader or mode in document_modes)

def generated_compile_command(args, generated, binary, *, document_reader=False):
    # An instrumented document reader takes too long to optimize in any group.
    optimize = args.optimize and not ((args.asan or args.ubsan) and document_reader)
    return compile_command(args, generated, binary, optimize=optimize)


def build_public_json_document(args, work, fixture, binary, *, env=None):
    if args.asan or args.ubsan or args.host_c_compile_timeout is not None or not args.optimize:
        # An ordinary `xray build` always optimizes, so compile its C here for any other level.
        # This also keeps the Xray command at 30 seconds when the host C toolchain needs longer.
        source = work / "public-json.c"
        emit = invoke(work, "emit", [args.binary, "build", "--c-only", fixture, "-o", source], env=env)
        require(emit[0] == 0 and source.is_file(), (emit, work))
        command = generated_compile_command(args, source, binary, document_reader=True)
    else:
        command = [args.binary, "build", "--native", fixture, "-o", binary]
    build = invoke(work, "build", command, env=env, timeout=args.host_c_compile_timeout or 30)
    require(build[0] == 0 and binary.is_file(), (build, work))


def run_public_json_document(args, work, fixture_name):
    work.mkdir()
    fixture = args.source_root / "tests/fixtures/lir_cli/json_scalar" / (fixture_name + ".xr")
    expected = fixture.with_suffix(".out").read_bytes()
    binary = work / ("public-json.exe" if os.name == "nt" else "public-json")
    vm = invoke(work, "vm", [args.binary, "run", fixture])
    require(vm == (0, expected, b""), (vm, work))
    build_public_json_document(args, work, fixture, binary)
    native = invoke(work, "native", [binary])
    require(native == vm, (vm, native, work))


def run_json_public_panic(args, work, fixture_name, message):
    work.mkdir()
    fixture = args.source_root / "tests/fixtures/lir_cli/json_scalar" / (fixture_name + ".xr")
    binary = work / (fixture_name + (".exe" if os.name == "nt" else ""))
    vm = invoke(work, "vm", [args.binary, "run", fixture])
    build_public_json_document(args, work, fixture, binary)
    native = invoke(work, "native", [binary])
    require(vm == native and vm[:2] == (1, b"") and vm[2].splitlines()[0] == message,
            (vm, native, work))


def run_json_rune_range(args, work):
    work.mkdir()
    fixture = args.source_root / "tests/fixtures/lir_cli/json_scalar/rune_range_reject.xr"
    binary = work / ("rune-range.exe" if os.name == "nt" else "rune-range")
    vm = invoke(work, "vm", [args.binary, "run", fixture])
    build_public_json_document(args, work, fixture, binary)
    native = invoke(work, "native", [binary])
    message = b"[Uncaught Panic] E0422: numeric conversion is out of range"
    require(vm == native and vm[:2] == (1, b"") and vm[2].splitlines()[0] == message,
            (vm, native, work))


def run_json_public_controls(args, work):
    work.mkdir()
    cases = {
        "readonly": (b'const root: JSON.Object = {"a": 1}\ntry! JSON.set(root, ["a"], 2)\n',
                     b"JSON path editing requires a mutable root binding"),
        "readonly-index": (b'const root: JSON.Object = {"entry": JSON.value<JSON.Object>({"x": 1})}\n'
                           b'try! JSON.set(root["entry"], ["x"], 2)\n',
                           b"value mutation requires a mutable named root"),
        "readonly-array-index": (b'const roots: Array<JSON.Value> = [JSON.value<JSON.Object>({"x": 1})]\n'
                                 b'try! JSON.set(roots[0], ["x"], 2)\n',
                                 b"value mutation requires a mutable named root"),
        "readonly-class-field": (b'class Box { const root: JSON.Value; init(root: JSON.Value) { this.root = root } }\n'
                                 b'const box = Box(JSON.value(1))\ntry! JSON.set(box.root, ["x"], 2)\n',
                                 b"field access is not permitted"),
        "private-class-field": (b'class Box { private root: JSON.Value; init(root: JSON.Value) { this.root = root } }\n'
                                b'const box = Box(JSON.value(1))\ntry! JSON.remove(box.root, ["x"])\n',
                                b"field access is not permitted"),
        "readonly-struct-binding": (b'struct Box { root: JSON.Object }\n'
                                    b'const root: JSON.Object = {"x": 1}\nconst box = Box{root: root}\n'
                                    b'try! JSON.remove(box.root, ["x"])\n',
                                    b"value mutation requires a mutable named root"),
        "readonly-struct-field": (b'struct Box { const root: JSON.Object }\n'
                                  b'const root: JSON.Object = {"x": 1}\nvar box = Box{root: root}\n'
                                  b'try! JSON.set(box.root, ["x"], 2)\n',
                                  b"field access is not permitted"),
        "temporary": (b'try! JSON.remove(JSON.value<JSON.Object>({"a": 1}), ["a"])\n',
                      b"JSON path editing requires a mutable root binding"),
        "decode-rune": (b'const value = JSON.decode<rune>(JSON.value("A"))\n',
                        b"JSON decoding target has no admitted decoder"),
        "decode-explicit-init": (b'struct R { x: i64; init(x: i64) { this.x = x + 10 } }\n'
                                 b'const value = JSON.decodeObject<R>({"x": 3})\n',
                                 b"JSON record does not satisfy JSON.Decodable"),
        "get-explicit-init": (b'struct R { x: i64; init(x: i64) { this.x = x + 10 } }\n'
                              b'const root: JSON.Object = {"x": 3}\n'
                              b'const value = JSON.get<R>(root, [])\n',
                              b"JSON record does not satisfy JSON.Decodable"),
        "decode-private-field": (b'struct R { private x: i64 }\n'
                                  b'const value = JSON.decodeObject<R>({"x": 3})\n',
                                  b"JSON record does not satisfy JSON.Decodable"),
        "decode-private-default": (b'struct R { private x: i64 = 1 }\n'
                                    b'const value = JSON.decodeObject<R>({})\n',
                                    b"JSON record does not satisfy JSON.Decodable"),
        "decode-underived-class": (b'class R { x: i64; init(x: i64) { this.x = x } }\n'
                                    b'const value = JSON.decodeObject<R>({"x": 3})\n',
                                    b"JSON class decoding requires a concrete @derive(JSON) class without a base class"),
        "decode-private-init": (b'@derive(JSON)\nclass R { x: i64; private init(x: i64) { this.x = x } }\n'
                                 b'const value = JSON.decodeObject<R>({"x": 3})\n',
                                 b"JSON class decoding requires an accessible public explicit constructor"),
        "decode-class-mismatched-init": (b'@derive(JSON)\nclass R { x: i64; init(input: i64) { this.x = input } }\n'
                                          b'const value = JSON.decodeObject<R>({"x": 3})\n',
                                          b"JSON class constructor parameters must match the declared field names"),
        "decode-class-private-field": (b'@derive(JSON)\nclass R { private x: i64; init(x: i64) { this.x = x } }\n'
                                         b'const value = JSON.decodeObject<R>({"x": 3})\n',
                                         b"JSON class constructor requires exact public fields without declaration defaults"),
        "decode-class-throwing-init": (b'enum Fault { Failed }\n'
                                         b'@derive(JSON)\nclass R { x: i64; init(x: i64) throws(Fault) { this.x = x } }\n'
                                         b'const value = JSON.decodeObject<R>({"x": 3})\n',
                                         b"JSON class constructor must take ordinary READ parameters and cannot throw or suspend"),
        "decode-class-default-parameter": (b'@derive(JSON)\nclass R { x: i64; init(x: i64 = 1) { this.x = x } }\n'
                                             b'const value = JSON.decodeObject<R>({"x": 3})\n',
                                             b"JSON class constructor requires exact public fields without declaration defaults"),
        "parse-class-private-init": (b'@derive(JSON)\nclass R { x: i64; private init(x: i64) { this.x = x } }\n'
                                      b'const value = try! JSON.parse<R>("{\\"x\\":3}")\n',
                                      b"JSON class decoding requires an accessible public explicit constructor"),
        "parse-rest-class-private-init": (b'@derive(JSON)\nclass R { x: i64; private init(x: i64) { this.x = x } }\n'
                                           b'const value = JSON.parseWithRest<R>("{\\"x\\":3}")\n',
                                           b"JSON class decoding requires an accessible public explicit constructor"),
        "parse-class-ordinary-generic-call": (b'fn ordinary<T: JSON.Decodable>(value: T) -> T { return value }\n'
                                               b'@derive(JSON)\nclass R { x: i64; init(x: i64) { this.x = x } }\n'
                                               b'const value = ordinary<R>(R(3))\n',
                                               b"type argument does not prove the declared constraint"),
        "decode-nested-class-private-init": (b'@derive(JSON)\nclass R { x: i64; private init(x: i64) { this.x = x } }\n'
                                             b'struct Parent { item: R }\n'
                                             b'const value = JSON.decodeObject<Parent>({})\n',
                                             b"JSON class decoding requires an accessible public explicit constructor"),
        "decode-nullable-class-private-init": (b'@derive(JSON)\nclass R { x: i64; private init(x: i64) { this.x = x } }\n'
                                               b'struct Parent { item: R? }\n'
                                               b'const value = JSON.decodeObject<Parent>({})\n',
                                               b"JSON class decoding requires an accessible public explicit constructor"),
        "parse-class-with-declaration-initializer": (b'@derive(JSON)\nclass R { x: i64; init(x: i64) { this.x = x } }\n'
                                                      b'@derive(JSON)\nclass Parent { item: R? = null; init(item: R?) { this.item = item } }\n'
                                                      b'const value = try! JSON.parse<Parent>("{\\"item\\":null}")\n',
                                                      b"JSON class constructor requires exact public fields without declaration defaults"),
        "nested-class-ordinary-generic-call": (b'fn ordinary<T: JSON.Decodable>(value: T) -> T { return value }\n'
                                                b'@derive(JSON)\nclass R { x: i64; init(x: i64) { this.x = x } }\n'
                                                b'struct Parent { item: R }\n'
                                                b'const value = ordinary<Parent>(Parent{item: R(3)})\n',
                                                b"type argument does not prove the declared constraint"),
        "encode-absent-private-field": (b'struct R { private x: i64 }\n'
                                         b'const value: R? = null\n'
                                         b'print(try! JSON.stringify(value))\n',
                                         b"type argument does not prove the declared constraint: "
                                         b"JSON encoding of private fields requires @derive(JSON)"),
        "decode-nested-json-array": (b'struct R { items: Array<Array<JSON.Value>> }\n'
                                     b'const items: Array<JSON.Value> = [JSON.value<Array<JSON.Value>>([1])]\n'
                                     b'const input: JSON.Object = {"items": JSON.value(items)}\n'
                                     b'const value = JSON.decodeObject<R>(input)\n',
                                     b"JSON record field has no admitted value decoder"),
        "unhandled": (b'var root: JSON.Object = {"a": 1}\nfn unhandled() { JSON.remove(root, ["a"]) }\n',
                      b"E0331: escaping error exceeds the declared throws type; catch it or declare throws "
                      b"(uncovered: `json.PathError`)"),
    }
    for name, (code, message) in cases.items():
        source = work / (name + ".xr")
        source.write_bytes(code)
        generated = work / (name + ".c")
        for mode, command in (
            ("vm", [args.binary, "run", source]),
            ("c", [args.binary, "build", "--c-only", source, "-o", generated]),
        ):
            code, output, diagnostic = invoke(work, f"{name}-{mode}", command)
            require(code == 1 and output == b"" and diagnostic.rstrip().endswith(message) and
                    not generated.exists(), (code, output, diagnostic, work))


def run_warm_ctfe_pair(args, warm, root, provider, consumer, expected, *, document_reader=False):
    warm.mkdir()
    generated = warm / "consumer.c"
    binary = warm / ("consumer.exe" if os.name == "nt" else "consumer")
    vm = invoke(warm, "vm-and-emit", [args.driver, "both", "disk", root, provider,
                consumer.parent, consumer, root, generated, provider])
    check_native_pair(args, warm, generated, binary, vm, expected, document_reader=document_reader)


def run_ctfe_reachable_frames(args, work, fixtures):
    fixtures /= "ctfe_reachable_frames"
    case = work / "ctfe-reachable-frames"
    root = case / "stdlib"
    provider = root / "time/plain_scalar_format.xr"
    provider.parent.mkdir(parents=True)
    shutil.copyfile(fixtures / "provider.xr", provider)
    consumer = fixtures / "consumer/main.xr"
    expected = b"5\n11\n12\n"

    reached_json = consumer.parent / "reached_json.xr"
    run_warm_ctfe_pair(args, case / "warm", root, provider, consumer, expected)
    run_warm_ctfe_pair(args, case / "warm-json", root, provider, reached_json, b"11\n")

    packet, digest = produce_cold_packet(args, case, root, provider)
    provider.rename(case / "removed-provider.xr")
    require(not provider.exists(), provider)
    run_cold_pair(args, case / "cold", "cold-format", root, packet, digest, consumer, expected)
    run_cold_pair(args, case / "cold-json", "cold-format", root, packet, digest, reached_json, b"11\n")

    negatives = (
        ("reached_effect", b"Source status 3 at 6:15: comptime requires an admitted deterministic closed-value call closure\n"),
    )
    for name, diagnostic in negatives:
        rejected = case / f"{name}.c"
        entry = consumer.parent / f"{name}.xr"
        for mode in ("vm", "native"):
            result = invoke(case, f"{name}-{mode}", [args.driver, "cold-format", root, packet, digest,
                            consumer.parent, entry, rejected, mode])
            require(result == (1, b"", diagnostic) and not rejected.exists() and not provider.exists(), result)


def run_generic_ctfe_reachable_frames(args, work, fixtures):
    fixtures /= "generic_ctfe_reachable_frames"
    case = work / "generic-ctfe-reachable-frames"
    root = case / "stdlib"
    provider = root / "time/plain_scalar_format.xr"
    provider.parent.mkdir(parents=True)
    shutil.copyfile(fixtures / "provider.xr", provider)
    consumers = fixtures / "consumer"
    json_consumer = consumers / "json.xr"
    json_output = b"42\nint\n"

    run_warm_ctfe_pair(args, case / "warm-json", root, provider, json_consumer, json_output)

    packet, digest = produce_cold_packet(args, case, root, provider)
    provider.rename(case / "removed-provider.xr")
    require(not provider.exists(), provider)
    run_cold_pair(args, case / "cold-json", "cold-format", root, packet, digest, json_consumer, json_output)
    run_cold_pair(args, case / "cold-union", "cold-format", root, packet, digest, consumers / "union.xr",
                  b"42\n7\n")

    rejected = (
        ("division", b"Source status 3 at 3:29: comptime division by zero\n"),
        ("reached-union", b"Source status 8 at 5:7: comptime thunk pipeline failed complete receiving\n"),
    )
    for name, diagnostic in rejected:
        for mode in ("vm", "native"):
            label = f"{name}-{mode}"
            generated = case / f"{label}.c"
            result = invoke(case, label, [args.driver, "cold-format", root, packet, digest,
                            consumers, consumers / f"{name}.xr", generated, mode])
            require(result == (1, b"", diagnostic) and not generated.exists(), (label, result, case))


def run_cold_maps(args, work, fixtures):
    fixtures /= "cold_map"
    for name in ("provider", "rejected-provider"):
        case = work / f"cold-map-{name}"
        root = case / "stdlib"
        provider = root / "time/plain_map.xr"
        provider.parent.mkdir(parents=True)
        shutil.copyfile(fixtures / f"{name}.xr", provider)
        packet, digest = produce_cold_packet(args, case, root, provider)
        provider.rename(case / "removed-provider.xr")
        require(not provider.exists(), provider)
        if name == "provider":
            run_cold_pair(args, case / "execute", "cold-map", root, packet, digest,
                          fixtures / "consumer.xr", b"42\n-1\nalpha\nmissing\ntrue\nfalse\n")
        else:
            result = invoke(case, "checked-read-and-reject", [args.driver, "cold-reject-map", root, packet, digest])
            require(result == (0, b"", b""), (result, case))
        require(not provider.exists(), provider)


def run_cold_record_map_calls(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/cold_record_map_calls"
    case = work / "cold-record-map-calls"
    root = case / "stdlib"
    provider = root / "time/plain_map.xr"
    provider.parent.mkdir(parents=True)
    shutil.copyfile(fixtures / "provider.xr", provider)
    packet, digest = produce_cold_packet(args, case, root, provider)
    provider.rename(case / "removed-provider.xr")
    require(not provider.exists(), provider)
    expected = ("true\n9007199254740993\n既雪\n9007199254740993\n新雪\n-3\nz\na\n"
                "true\ntrue\n既雪\n").encode("utf-8")
    run_cold_pair(args, case / "execute", "cold-map", root, packet, digest,
                  fixtures / "consumer.xr", expected)
    require(not provider.exists(), provider)


def run_cold_json_objects(args, work):
    case = work / "cold-json-objects"
    root = case / "stdlib"
    namespace = root / "json"
    # The frozen consumers import ./json/...; a nested provider directory
    # preserves those imports and the source bytes under the JSON authority.
    nested = namespace / "json"
    shutil.copytree(args.source_root / "stdlib/json", nested)
    provider = namespace / "object_cold_root.xr"
    provider.write_bytes(
        b'import {jsonIntegerObject} from "./json/integer-object-decoding"\n'
        b'import {jsonScalarObject} from "./json/scalar-object-decoding"\n'
        b'import {jsonQuote} from "./json/string-encoding"\n'
    )
    packet, digest = produce_cold_packet(args, case, root, provider, mode="cold-produce-object")
    provider.rename(case / "removed-root.xr")
    nested.rename(case / "removed-json")
    require(not provider.exists() and not nested.exists(), namespace)

    fixtures = args.source_root / "tests/unit/xir/json_objects"
    for name in ("valid", "invalid"):
        consumer = namespace / f"{name}.xr"
        shutil.copyfile(fixtures / consumer.name, consumer)
        expected = (fixtures / f"{name}.out").read_bytes().replace(b"\r\n", b"\n")
        run_cold_pair(args, case / name, "cold-object", root, packet, digest, consumer, expected)
        require(not provider.exists() and not nested.exists(), namespace)


def prepare_cold_json_dynamic_document(args, case):
    root = case / "stdlib"
    owners = ("json", "prelude")
    for name in owners:
        shutil.copytree(args.source_root / "stdlib" / name, root / name)
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    provider = root / "json" / "dynamic-document.xr"
    packet, digest = produce_cold_packet(args, case, root, provider, mode="cold-produce-dynamic", env=env)
    for name in owners:
        (root / name).rename(case / f"removed-{name}")
    require(all(not (root / name).exists() for name in owners), root)
    return root, packet, digest, env


def run_cold_json_dynamic_document(args, work):
    case = work / "cold-json-dynamic-document"
    root, packet, digest, env = prepare_cold_json_dynamic_document(args, case)
    namespace = root / "json"
    namespace.mkdir()
    fixtures = args.source_root / "tests/unit/xir/json_dynamic_document"
    for name in ("valid", "invalid"):
        fixture = fixtures / f"{name}.xr"
        consumer = namespace / fixture.name
        source = fixture.read_text(encoding="utf-8").replace('from "./json/', 'from "./')
        consumer.write_text(source, encoding="utf-8")
        expected = fixture.with_suffix(".out").read_bytes().replace(b"\r\n", b"\n")
        run_cold_pair(args, case / name, "cold-dynamic", root, packet, digest, consumer, expected, env=env)

    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    for fixture_stem, evidence in (
        ("public_dynamic_parse", case / "materialize"),
        ("public_contains_path", work / "public-json-path-cold"),
        ("public_get_path", work / "public-json-get-path-cold"),
        ("public_record_decode", work / "public-json-record-decode-cold"),
        ("public_record_path_get", work / "public-json-record-path-cold"),
        ("invoke_live_nullable_record", work / "invoke-live-nullable-record-cold"),
    ):
        fixture = fixtures / f"{fixture_stem}.xr"
        consumer = namespace / fixture.name
        shutil.copyfile(fixture, consumer)
        expected = fixture.with_suffix(".out").read_bytes()
        run_cold_pair(args, evidence, "cold-dynamic", root, packet, digest, consumer, expected, env=env)
    require(not (namespace / "dynamic-document.xr").exists() and not (root / "prelude").exists(), root)


def run_cold_json_require_path(args, work, fixtures_to_run):
    case = work / "cold-json-require"
    root = case / "stdlib"
    owners = ("json", "prelude")
    for name in owners:
        shutil.copytree(args.source_root / "stdlib" / name, root / name)
    provider = root / "json" / "path-require.xr"
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, case, root, provider, mode="cold-produce-require", env=env)
    for name in owners:
        (root / name).rename(case / f"removed-{name}")

    namespace = root / "json"
    namespace.mkdir()
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumers = set()
    for name, evidence in fixtures_to_run:
        fixture = fixtures / f"{name}.xr"
        consumer = namespace / fixture.name
        shutil.copyfile(fixture, consumer)
        consumers.add(consumer)
        run_cold_pair(args, work / evidence, "cold-require", root,
                      packet, digest, consumer, fixture.with_suffix(".out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == consumers and not (root / "prelude").exists(), root)


def run_cold_json_edit_path(args, work):
    case = work / "cold-json-edit"
    root = case / "stdlib"
    paths = ("json/path-editing.xr", "json/types.xr", "json/value.xr")
    for name in paths:
        target = root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(args.source_root / "stdlib" / name, target)
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, case, root, root / paths[0], mode="cold-produce-edit", env=env)
    (root / "json").rename(case / "removed-json")

    consumers = set()
    for name, evidence in (("public_path_edit", "public-json-path-edit-cold"),
                           ("public_array_path_edit", "public-json-array-path-edit-cold"),
                           ("public_class_path_edit", "public-json-class-path-edit-cold"),
                           ("public_struct_path_edit", "public-json-struct-path-edit-cold")):
        fixture = args.source_root / "tests/fixtures/lir_cli/json_scalar" / f"{name}.xr"
        consumer = root / "json" / fixture.name
        consumer.parent.mkdir(exist_ok=True)
        shutil.copyfile(fixture, consumer)
        consumers.add(consumer)
        run_cold_pair(args, work / evidence, "cold-edit", root, packet, digest, consumer,
                      fixture.with_suffix(".out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == consumers and not (root / "prelude").exists(), root)


def copy_json_merge_sources(args, namespace):
    sources = [namespace / name for name in ("merge-rest.xr", "types.xr", "typed-encoding.xr", "value.xr")]
    for source in sources:
        shutil.copyfile(args.source_root / "stdlib/json" / source.name, source)
    return sources


def run_cold_json_merge_rest(args, work):
    case = work / "cold-json-merge"
    root = case / "stdlib"
    namespace = root / "json"
    namespace.mkdir(parents=True)
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    sources = copy_json_merge_sources(args, namespace)
    packet, digest = produce_cold_packet(args, case, root, sources[0], mode="cold-produce-merge", env=env)
    for source in sources:
        source.rename(case / f"removed-{source.name}")
    fixture = args.source_root / "tests/fixtures/lir_cli/json_scalar/public_merge_rest.xr"
    consumer = namespace / fixture.name
    shutil.copyfile(fixture, consumer)
    run_cold_pair(args, work / "public-json-merge-cold", "cold-merge", root,
                  packet, digest, consumer, fixture.with_suffix(".out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == {consumer}, root)


def run_cold_json_parse_with_rest(args, work):
    case = work / "cold-json-parse-with-rest"
    root = case / "stdlib"
    owners = ("json", "prelude")
    for name in owners:
        shutil.copytree(args.source_root / "stdlib" / name, root / name)
    provider = root / "json" / "record-with-rest.xr"
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, case, root, provider, mode="cold-produce-rest-parse", env=env)
    for name in owners:
        (root / name).rename(case / f"removed-{name}")
    namespace = root / "json"
    namespace.mkdir()
    consumers = set()
    for name, evidence in (("public_parse_with_rest", "public-json-parse-with-rest-cold"),
                           ("public_json_field_defaults", "public-json-field-defaults-cold"),
                           ("public_derived_class_parse_rest", "public-json-derived-class-rest-cold"),
                           ("public_nested_class_parse_rest", "public-json-nested-class-rest-cold"),
                           ("public_nullable_class_parse_rest", "public-json-nullable-class-rest-cold"),
                           ("public_nullable_class_default_rest", "public-json-nullable-class-default-rest-cold"),
                           ("public_readonly_f64_map_class_rest", "public-json-readonly-f64-map-class-rest-cold"),
                           ("public_readonly_bool_map_class_rest", "public-json-readonly-bool-map-class-rest-cold"),
                           ("public_integer_array_record", "public-json-integer-array-record-cold"),
                           ("public_string_array_record", "public-json-string-array-record-cold"),
                           ("public_integer_map_record", "public-json-integer-map-record-cold"),
                           ("public_string_map_record", "public-json-string-map-record-cold"),
                           ("public_bool_float_array_record", "public-json-bool-float-array-record-cold"),
                           ("public_value_array_record", "public-json-value-array-record-cold")):
        fixture = args.source_root / "tests/fixtures/lir_cli/json_scalar" / f"{name}.xr"
        consumer = namespace / fixture.name
        source = fixture.with_name("cold_value_array_record.xr") if name == "public_value_array_record" else fixture
        shutil.copyfile(source, consumer)
        consumers.add(consumer)
        run_cold_pair(args, work / evidence, "cold-rest-parse", root,
                      packet, digest, consumer, fixture.with_suffix(".out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == consumers and not (root / "prelude").exists(), root)


def run_cold_json_parse_cases(args, work, cases, *, require_path=False):
    case = work / "cold-json-record-parse"
    root = case / "stdlib"
    owners = ("json", "prelude")
    for name in owners:
        shutil.copytree(args.source_root / "stdlib" / name, root / name)
    provider = root / "json" / "scalar-document-decoding.xr"
    produce_mode, consume_mode = "cold-produce-parse", "cold-parse"
    if require_path:
        provider.write_bytes(b'import {jsonRequirePathValue} from "./path-require"\n' + provider.read_bytes())
        produce_mode, consume_mode = "cold-produce-generic-path", "cold-generic-path"
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, case, root, provider, mode=produce_mode, env=env)
    for name in owners:
        (root / name).rename(case / f"removed-{name}")

    namespace = root / "json"
    namespace.mkdir()
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumers = set()
    for name, evidence in cases:
        fixture = fixtures / f"{name}.xr"
        consumer = namespace / fixture.name
        shutil.copyfile(fixture, consumer)
        consumers.add(consumer)
        run_cold_pair(args, work / evidence, consume_mode, root,
                      packet, digest, consumer, fixture.with_suffix(".out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == consumers and not (root / "prelude").exists(), root)


def run_cold_json_record_parse(args, work):
    cases = (
        ("public_record_parse", "public-json-record-parse-cold"),
        ("public_nested_record_parse", "public-json-nested-record-parse-cold"),
        ("public_generic_record_parse", "public-json-generic-record-parse-cold"),
        ("public_generic_class_parse", "public-json-generic-class-parse-cold"),
        ("public_generic_class_default_policy", "public-json-generic-class-default-cold"),
        ("public_generic_class_multihop", "public-json-generic-class-multihop-cold"),
        ("public_derived_class_parse", "public-json-derived-class-parse-cold"),
        ("public_nested_class_parse", "public-json-nested-class-parse-cold"),
        ("public_nullable_class_parse", "public-json-nullable-class-parse-cold"),
        ("public_nullable_class_default_parse", "public-json-nullable-class-default-parse-cold"),
        ("public_numeric_arrays", "public-json-numeric-arrays-cold"),
        ("public_bool_array_parse", "public-json-bool-array-parse-cold"),
        ("public_integer_map_parse", "public-json-integer-map-parse-cold"),
        ("public_string_map_parse", "public-json-string-map-parse-cold"),
        ("public_nullable_string_map_parse", "public-json-nullable-string-map-parse-cold"),
        ("public_nullable_integer_map_parse", "public-json-nullable-integer-map-parse-cold"),
        ("public_nullable_object_parse", "public-json-nullable-object-parse-cold"),
        ("public_nullable_value_parse", "public-json-nullable-value-parse-cold"),
        ("public_nullable_value_array_parse", "public-json-nullable-value-array-parse-cold"),
        ("public_nullable_scalars_parse", "public-json-nullable-scalars-parse-cold"),
        ("public_dynamic_generic_parse", "public-json-dynamic-generic-parse-cold"),
        ("public_value_array_parse", "public-json-value-array-parse-cold"),
        ("public_dynamic_record_parse", "public-json-dynamic-record-parse-cold"),
    )
    run_cold_json_parse_cases(args, work, cases)


def run_cold_json_encoding(args, work):
    case = work / "cold-json-encoding"
    root = case / "stdlib"
    owners = ("json", "prelude")
    for name in owners:
        shutil.copytree(args.source_root / "stdlib" / name, root / name)

    provider = root / "json" / "dynamic-encoding.xr"
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, case, root, provider, mode="cold-produce-encode", env=env)
    for name in owners:
        (root / name).rename(case / f"removed-{name}")
    require(all(not (root / name).exists() for name in owners), root)

    # Both public calls resolve the writer and its dependencies from the
    # relocated Checked package. Only the calling sources are present.
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    namespace = root / "json"
    namespace.mkdir()
    consumers = []
    for fixture_stem, evidence_name in (
        ("public_dynamic_stringify", "public-json-encode-cold"),
        ("public_record_stringify", "public-json-record-encode-cold"),
        ("public_nullable_record_encode", "public-json-nullable-record-encode-cold"),
        ("public_typed_array_encode", "public-json-typed-array-encode-cold"),
        ("public_typed_integer_map_encode", "public-json-typed-integer-map-encode-cold"),
        ("public_typed_string_map_encode", "public-json-typed-string-map-encode-cold"),
        ("public_tuple_encode", "public-json-tuple-encode-cold"),
        ("public_rune_encode", "public-json-rune-encode-cold"),
        ("public_union_encode", "public-json-union-encode-cold"),
    ):
        fixture = fixtures / f"{fixture_stem}.xr"
        consumer = namespace / fixture.name
        shutil.copyfile(fixture, consumer)
        consumers.append(consumer)
        expected = fixture.with_suffix(".out").read_bytes()
        run_cold_pair(args, work / evidence_name, "cold-encode", root,
                      packet, digest, consumer, expected, env=env)
    require(set(root.rglob("*.xr")) == set(consumers), root)


def run_cold_stringable(args, work, fixtures):
    fixtures /= "stringable"
    case = work / "cold-stringable"
    root = case / "stdlib"
    namespace = root / "time"
    namespace.mkdir(parents=True)
    provider = namespace / "stringable_provider.xr"
    shutil.copyfile(fixtures / provider.name, provider)
    shutil.copyfile(args.source_root / "stdlib/time/time.xr", namespace / "time.xr")
    consumer = fixtures / "consumer.xr"
    expected = b"make\nchild\nmake\n<child>\nrecord\n"
    run_warm_ctfe_pair(args, case / "warm", root, provider, consumer, expected)

    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, case, root, provider, mode="cold-produce-stringable", env=env)
    namespace.rename(case / "removed-time")
    namespace.mkdir()
    require(not list(root.rglob("*.xr")) and not (root / "prelude").exists(), root)
    cold_consumer = namespace / consumer.name
    shutil.copyfile(consumer, cold_consumer)
    run_cold_pair(args, case / "cold", "cold-stringable", root, packet, digest, cold_consumer, expected, env=env)

    for name, message in (
        ("consumer_no_witness", b"value has no admitted builtin display"),
        ("consumer_nonsuspending", b"narrow -> toString -> sleep -> __sleep (suspending operation)"),
    ):
        source = namespace / f"{name}.xr"
        shutil.copyfile(fixtures / source.name, source)
        generated = case / f"{name}.c"
        cold = invoke(case, name, [args.driver, "cold-stringable", root, packet, digest,
                      source.parent, source, generated, "both"], env=env)
        require(cold[:2] == (1, b"") and cold[2].rstrip().endswith(message) and not generated.exists(), cold)


def run_root_controls(args, work):
    fixtures = (args.source_root / "tests/fixtures/lir_catalog_root").resolve()
    same, other = fixtures / "provider", fixtures / "other"
    cases = (
        ("native", "native", same, b"42\n"),
        ("slash", "slash", same.as_posix(), b"42\n"),
        ("wrong-root", "slash", other, None),
        ("same-source-only", "disk", same, b"73\n"),
        ("other-source-only", "disk", other, b"99\n"),
    )
    for name, binding, root, output in cases:
        run_case(args, work / name, fixtures, binding, root, output)
    run_transitive(args, work)
    run_generic_forward(args, work, fixtures)
    run_json_parse(args, work, fixtures)
    run_invoke_defaults(args, work, fixtures)
    run_cold_assertions(args, work, fixtures)
    run_cold_scalar_format(args, work, fixtures)
    run_cold_stringable(args, work, fixtures)
    run_ctfe_reachable_frames(args, work, fixtures)
    run_generic_ctfe_reachable_frames(args, work, fixtures)
    run_cold_maps(args, work, fixtures)


def run_json_lexical_record_map(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    consumer = fixtures / "record-map-consumer.xr"
    run_json_class_forwarder_case(args, work / "record-map",
                                 fixtures / "record-map-provider.xr", consumer,
                                 consumer.with_suffix(".out").read_bytes())
    run_public_json_document(args, work / "row-constructors", "public_record_map_row_constructors")
    run_json_public_panic(args, work / "late-row-ctor", "indexed_record_map_row_late_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.TypeMismatch")
    rows = fixtures / "root-row-consumer.xr"
    private = b"JSON class decoding requires an accessible public explicit constructor"
    run_json_class_forwarder_case(args, work / "root-row-constructors",
                                 fixtures / "root-row-provider.xr", rows,
                                 rows.with_suffix(".out").read_bytes(),
                                 extra_denials=(("array", fixtures / "root-row-private-array.xr", private),
                                                ("optional-array", fixtures / "root-row-private-optional-array.xr", private),
                                                ("optional-class", fixtures / "root-row-private-optional-class.xr", private),
                                                ("map", fixtures / "root-row-private-map.xr", private)))


def run_json_generic_lexical_record_map(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    consumer = fixtures / "record-map-generic-consumer.xr"
    run_json_class_forwarder_case(args, work / "generic-record-map",
                                 fixtures / "record-map-generic-provider.xr", consumer,
                                 consumer.with_suffix(".out").read_bytes())


def run_json_generic_lexical_nullable_record_map(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    consumer = fixtures / "record-map-generic-nullable-consumer.xr"
    run_json_class_forwarder_case(args, work / "generic-nullable-record-map",
                                 fixtures / "record-map-generic-nullable-provider.xr", consumer,
                                 consumer.with_suffix(".out").read_bytes())


def run_json_nested_lexical_record_map(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    consumer = fixtures / "record-map-nested-lexical-consumer.xr"
    run_json_class_forwarder_case(args, work / "nested-lexical-record-map",
                                 fixtures / "record-map-nested-lexical-provider.xr", consumer,
                                 consumer.with_suffix(".out").read_bytes())
    optional = fixtures / "record-map-optional-field-consumer.xr"
    run_json_class_forwarder_case(args, work / "optional-lexical-record-map-field",
                                 fixtures / "record-map-optional-field-provider.xr", optional,
                                 optional.with_suffix(".out").read_bytes())


def run_json_read_controls(args, work):
    run_cold_json_dynamic_document(args, work)


def run_json_read_require(args, work):
    run_cold_json_require_path(args, work, (
        ("public_require_path", "public-json-require-path-cold"),
        ("public_record_path_require", "public-json-require-record-cold"),
        ("public_typed_array_decode", "public-json-typed-array-decode-cold"),
        ("public_float_array_decode", "public-json-float-array-decode-cold"),
        ("public_bool_array_decode", "public-json-bool-array-decode-cold"),
        ("public_i64_map_decode", "public-json-i64-map-decode-cold"),
        ("public_string_map_decode", "public-json-string-map-decode-cold"),
        ("public_nullable_path_targets", "public-json-nullable-targets-cold"),
        ("public_nullable_record_decode", "public-json-nullable-record-cold"),
        ("public_inline_json_record", "public-json-inline-field-cold"),
        ("public_value_array_record_decode", "public-json-value-array-record-decode-cold"),
        ("public_record_defaults_decode", "public-json-record-defaults-cold"),
        ("invoke_live_json_object", "public-json-live-object-cold"),
    ))


def run_json_f64_matrix_path(args, work):
    fixture = "public_f64_matrix_path"
    run_public_json_document(args, work / "warm-f64-matrix-path", fixture)
    run_cold_json_require_path(args, work, ((fixture, "cold-f64-matrix-path"),))


def run_json_bool_matrix_path(args, work):
    fixture = "public_bool_matrix_path"
    run_public_json_document(args, work / "warm-bool-matrix-path", fixture)
    run_cold_json_require_path(args, work, ((fixture, "cold-bool-matrix-path"),))


def run_json_string_matrix(args, work):
    lexical = "public_string_matrix_parse"
    materialized = "public_string_matrix_decode"
    run_public_json_document(args, work / "warm-string-matrix-parse", lexical)
    run_public_json_document(args, work / "warm-string-matrix-decode", materialized)
    run_cold_json_parse_cases(args, work, ((lexical, "cold-string-matrix-parse"),))
    run_cold_json_require_path(args, work, ((materialized, "cold-string-matrix-decode"),))
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    run_json_generic_value_fixtures(args, work, fixtures, (("-string-matrix", "public_string_matrix_encode"),))


def run_json_read_required_classes(args, work):
    run_cold_json_require_path(args, work, (
        ("public_nested_class_decode", "public-json-nested-class-decode-cold"),
        ("public_nullable_class_decode", "public-json-nullable-class-decode-cold"),
        ("public_nullable_class_default_decode", "public-json-nullable-class-default-decode-cold"),
        ("public_readonly_f64_map_class", "public-json-readonly-f64-map-class-cold"),
    ))


def run_json_class_forwarder_case(args, work, provider_source, consumer_source, expected, *,
                                  unowned=None, denial=b"type argument does not prove the declared constraint",
                                  reader="class-forwarder", extra_provider=None, extra_denials=(),
                                  catalog_sources=(), catalog_entry="generic-forward.xr"):
    warm = work / "warm"
    warm.mkdir(parents=True)
    shutil.copyfile(provider_source, warm / "generic-forward.xr")
    for source in catalog_sources:
        shutil.copyfile(source, warm / source.name)
    consumer = warm / "consumer.xr"
    shutil.copyfile(consumer_source, consumer)
    binary = warm / ("forwarder.exe" if os.name == "nt" else "forwarder")
    vm = invoke(warm, "vm", [args.binary, "run", consumer])
    require(vm == (0, expected, b""), (vm, warm))
    build_public_json_document(args, warm, consumer, binary)
    require(invoke(warm, "native", [binary]) == vm, (vm, warm))

    cold = work / "cold"
    root = cold / "stdlib"
    owners = ("json", "prelude")
    for name in owners:
        shutil.copytree(args.source_root / "stdlib" / name, root / name)
    if extra_provider:
        logical, source = extra_provider
        with (root / logical).open("ab") as stream:
            stream.write(b"\n" + source.read_bytes())
    provider_directory = root / "json"
    shutil.copyfile(provider_source, provider_directory / "generic-forward.xr")
    for source in catalog_sources:
        shutil.copyfile(source, provider_directory / source.name)
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, cold, root, provider_directory / catalog_entry,
                                         mode=f"cold-produce-{reader}", env=env)
    for name in owners:
        (root / name).rename(cold / f"removed-{name}")
    namespace = root / "json"
    namespace.mkdir()
    consumer = namespace / "consumer.xr"
    shutil.copyfile(consumer_source, consumer)
    require(set(root.rglob("*.xr")) == {consumer}, root)
    run_cold_pair(args, cold / "read", f"cold-{reader}", root, packet, digest, consumer,
                  expected, env=env)

    denials = (("unowned", unowned, denial),) if unowned is not None else ()
    for name, source, message in (*denials, *extra_denials):
        denied_source = namespace / f"{name}.xr"
        shutil.copyfile(source, denied_source)
        generated = cold / f"{name}.c"
        denied = invoke(cold, name, [args.driver, f"cold-{reader}", root, packet, digest,
                        namespace, denied_source, generated, "both"], env=env)
        require(denied[:2] == (1, b"") and
                denied[2].rstrip().endswith(message) and
                not generated.exists(), (denied, cold))


def run_ordinary_scalar_map(args, work, family):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root" / f"cold_{family}_map"
    expected = (fixtures / "consumer.out").read_bytes()
    warm = work / "warm"
    root = warm / "stdlib"
    provider = root / "time/plain_map.xr"
    provider.parent.mkdir(parents=True)
    shutil.copyfile(fixtures / "provider.xr", provider)
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    consumer = warm / "consumer.xr"
    shutil.copyfile(fixtures / "consumer.xr", consumer)
    binary = warm / (f"{family}-map.exe" if os.name == "nt" else f"{family}-map")
    vm = invoke(warm, "vm", [args.binary, "run", consumer], env=env)
    require(vm == (0, expected, b""), (vm, warm))
    build_public_json_document(args, warm, consumer, binary, env=env)
    require(invoke(warm, "native", [binary]) == vm, (vm, warm))

    cold = work / "cold"
    root = cold / "stdlib"
    provider = root / "time/plain_map.xr"
    provider.parent.mkdir(parents=True)
    shutil.copyfile(fixtures / "provider.xr", provider)
    packet, digest = produce_cold_packet(args, cold, root, provider)
    provider.rename(cold / "removed-provider.xr")
    consumer = root / "time/consumer.xr"
    shutil.copyfile(fixtures / "consumer.xr", consumer)
    require(set(root.rglob("*.xr")) == {consumer}, root)
    run_cold_pair(args, cold / "read", "cold-map", root, packet, digest, consumer, expected)


def run_json_class_forwarder(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    expected = "雪 from class\n3\nParseError.TypeMismatch\n".encode("utf-8")
    run_json_class_forwarder_case(args, work / "ordinary", fixtures / "provider.xr",
                                 fixtures / "consumer.xr", expected, unowned=fixtures / "unowned.xr")
    run_json_class_forwarder_case(args, work / "required-children", fixtures / "nested-provider.xr",
                                 fixtures / "nested-consumer.xr", (fixtures / "nested-consumer.out").read_bytes())
    nullable_output = (b"true\ntrue\nr!\ntplrz\ntrue\ntrue\n5\ntplrztplabRz\n"
                       b"ParseError.TypeMismatch\ntplrztplabRztpl\nParseError.UnknownField\ntplrztplabRztpltl\n")
    run_json_class_forwarder_case(args, work / "nullable-children", fixtures / "nullable-provider.xr",
                                 fixtures / "nullable-consumer.xr", nullable_output)
    composed_output = (b"true\ntplz\ntrue\ntplztplmz\ntrue\ntplztplmztplmz\na!\ntplztplmztplmztplamz\n"
                       b"ParseError.TypeMismatch\ntplztplmztplmztplamztpl\n"
                       b"ParseError.UnknownField\ntplztplmztplmztplamztpltl\n")
    run_json_class_forwarder_case(args, work / "nested-nullable-children", fixtures / "composed-provider.xr",
                                 fixtures / "composed-consumer.xr", composed_output)


def run_json_lexical_reader_authority(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    expected = (b"7\npql\ntrue\npqltpqlz\na!\npqltpqlztqlamz\n"
                b"ParseError.TypeMismatch\npqltpqlztqlamztpql\n")
    run_json_class_forwarder_case(args, work / "multi-binder", fixtures / "multi-binder-provider.xr",
                                 fixtures / "multi-binder-consumer.xr", expected)
    initializer_output = "雪\npld\ntrue\n7\npldl\n湖\nd\npldlpl\n".encode("utf-8")
    run_json_class_forwarder_case(args, work / "initializer", fixtures / "initializer-provider.xr",
                                 fixtures / "initializer-consumer.xr", initializer_output,
                                 unowned=fixtures / "initializer-private.xr")
    optional_output = ("true\n1\n0\n雪!\n10\n1\nabsent\nParseError.InvalidSyntax\nParseError.TypeMismatch\n"
                       "ParseError.UnknownField\nParseError.DuplicateField\nParseError.MissingField\n1\n"
                       "true\n0\ntrue\n湖\n1\nParseError.OutOfRange\n1\n"
                       "ParseError.TypeMismatch\nParseError.MissingField\n湾!\n树\n2\n1\n").encode("utf-8")
    run_json_class_forwarder_case(args, work / "optional-root", fixtures / "optional-root-provider.xr",
                                 fixtures / "optional-root-consumer.xr", optional_output,
                                 unowned=fixtures / "optional-root-private.xr",
                                 denial=b"JSON class decoding requires an accessible public explicit constructor")


def run_json_named_struct_array(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    run_json_class_forwarder_case(args, work / "struct-array", fixtures / "optional-root-provider.xr",
                                 fixtures / "struct-array-consumer.xr", (fixtures / "struct-array-consumer.out").read_bytes())


def run_json_generic_nullable_lexical(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    run_json_class_forwarder_case(args, work / "optional-lexical", fixtures / "optional-generic-provider.xr",
                                 fixtures / "optional-generic-consumer.xr",
                                 (fixtures / "optional-generic-consumer.out").read_bytes(),
                                 unowned=fixtures / "optional-generic-private.xr")


def run_json_generic_record_array(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    run_json_class_forwarder_case(args, work / "array-lexical", fixtures / "array-generic-provider.xr",
                                 fixtures / "array-generic-consumer.xr",
                                 (fixtures / "array-generic-consumer.out").read_bytes(),
                                 unowned=fixtures / "array-generic-private.xr")


def run_json_generic_class_array(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    consumer = fixtures / "class-array-generic-consumer.xr"
    run_json_class_forwarder_case(args, work / "class-array", fixtures / "class-array-generic-provider.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(),
                                 unowned=fixtures / "class-array-generic-underived-lookalike.xr",
                                 extra_denials=(
                                     ("private-constructor", fixtures / "class-array-generic-private-constructor.xr",
                                      b"JSON class decoding requires an accessible public explicit constructor"),
                                     ("unrelated-constraint", fixtures / "class-array-generic-unrelated.xr",
                                      b"constructed XIR failed checking at function 0 block 0 instruction 1 (status 11)"),
                                 ))


def run_json_generic_lexical_class_array_fields(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    consumer = fixtures / "lexical-class-array-fields-consumer.xr"
    private = fixtures / "lexical-class-array-fields-private.xr"
    denial = b"JSON class decoding requires an accessible public explicit constructor"
    run_json_class_forwarder_case(args, work / "class-array-fields", fixtures / "lexical-class-array-fields-provider.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(), unowned=private, denial=denial)
    warm = work / "class-array-fields" / "warm"
    denied = warm / "inaccessible.xr"
    shutil.copyfile(private, denied)
    result = invoke(warm, "inaccessible", [args.binary, "run", denied])
    require(result[:2] == (1, b"") and result[2].rstrip().endswith(denial), result)


def run_json_generic_class_array_third_module(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    consumer = fixtures / "class-array-third-module-consumer.xr"
    models = fixtures / "class-array-models.xr"
    package = fixtures / "class-array-package.xr"
    run_json_class_forwarder_case(args, work / "three-modules", fixtures / "class-array-generic-provider.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(),
                                 reader="class-model-forwarder", catalog_sources=(models, package),
                                 catalog_entry=package.name,
                                 unowned=fixtures / "class-array-third-module-inaccessible.xr",
                                 denial=b"JSON class decoding requires an accessible public explicit constructor")


def run_json_generic_class_array_materialized(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    consumer = fixtures / "materialized-class-array-consumer.xr"
    private = fixtures / "materialized-class-array-inaccessible.xr"
    denial = b"JSON class decoding requires an accessible public explicit constructor"
    run_json_class_forwarder_case(args, work / "class-array", fixtures / "materialized-class-array-provider.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(), unowned=private, denial=denial)
    warm = work / "class-array" / "warm"
    rejected_source = warm / "inaccessible.xr"
    shutil.copyfile(private, rejected_source)
    result = invoke(warm, "inaccessible", [args.binary, "run", rejected_source])
    require(result[:2] == (1, b"") and result[2].rstrip().endswith(denial), result)


def run_json_generic_class_array_materialized_third_module(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    consumer = fixtures / "materialized-class-array-third-module-consumer.xr"
    private = fixtures / "materialized-class-array-third-module-inaccessible.xr"
    models = fixtures / "class-array-models.xr"
    package = fixtures / "class-array-package.xr"
    denial = b"JSON class decoding requires an accessible public explicit constructor"
    run_json_class_forwarder_case(args, work / "three-modules", fixtures / "materialized-class-array-provider.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(),
                                 reader="class-model-forwarder", catalog_sources=(models, package),
                                 catalog_entry=package.name, unowned=private, denial=denial)
    warm = work / "three-modules" / "warm"
    denied = warm / "inaccessible.xr"
    shutil.copyfile(private, denied)
    result = invoke(warm, "inaccessible", [args.binary, "run", denied])
    require(result[:2] == (1, b"") and result[2].rstrip().endswith(denial), result)


def run_json_lexical_nested_record_array(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    run_json_class_forwarder_case(args, work / "nested-matrix-array", fixtures / "nested-matrix-array-provider.xr",
                                 fixtures / "nested-matrix-array-consumer.xr",
                                 (fixtures / "nested-matrix-array-consumer.out").read_bytes())


def run_json_lexical_scalar_matrix_fields(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    case = "lexical-scalar-matrix-fields"
    consumer = fixtures / f"{case}-consumer.xr"
    run_json_class_forwarder_case(args, work / case, fixtures / f"{case}-provider.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(),
                                 unowned=fixtures / f"{case}-private.xr",
                                 extra_denials=(
                                     ("private-collection", fixtures / f"{case}-private-collection.xr",
                                      b"type argument does not prove the declared constraint"),
                                 ))


def run_json_lexical_record_third_module(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    case = "lexical-record-third-module"
    consumer = fixtures / f"{case}-consumer.xr"
    models = fixtures / "class-array-models.xr"
    package = fixtures / "class-array-package.xr"
    denied = b"type argument does not prove the declared constraint"
    private = fixtures / f"{case}-private.xr"
    lookalike = fixtures / f"{case}-lookalike.xr"
    shadow = fixtures / f"{case}-shadow.xr"
    shadow_denial = b"integer member has no admitted value-operation contract"
    run_json_class_forwarder_case(args, work / case, fixtures / "lexical-record-model-forwarder.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(),
                                 reader="class-model-forwarder", catalog_sources=(models, package),
                                 catalog_entry=package.name, unowned=private, denial=denied,
                                 extra_denials=(("lookalike", lookalike, denied), ("shadow", shadow, shadow_denial)))
    warm = work / case / "warm"
    for source, expected in ((private, denied), (lookalike, denied), (shadow, shadow_denial)):
        target = warm / source.name
        shutil.copyfile(source, target)
        rejected = invoke(warm, source.stem, [args.binary, "run", target])
        require(rejected[:2] == (1, b"") and rejected[2].rstrip().endswith(expected), rejected)


def run_json_generic_nested_integer_array(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    provider = fixtures / "nested-integer-generic-provider.xr"
    consumer = fixtures / "nested-integer-generic-consumer.xr"
    expected = consumer.with_suffix(".out").read_bytes()
    run_json_class_forwarder_case(args, work / "uninstantiated-provider", provider, consumer, expected,
                                 unowned=fixtures / "nested-integer-generic-wrong-kind.xr")

    archived = work / "closed-provider.xr"
    archived.write_bytes(provider.read_bytes() + b"""
export fn rows(text: string) throws(JSON.ParseError) -> Array<Array<i64>> {
    return read<Array<Array<i64>>>(text)
}
export fn deepRows(text: string) throws(JSON.ParseError) -> Array<Array<Array<i64>>> {
    return read<Array<Array<Array<i64>>>>(text)
}
""")
    run_json_class_forwarder_case(args, work / "closed-provider-reader", archived, consumer, expected)


def run_json_generic_nested_scalar_array(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    consumer = fixtures / "nested-scalar-generic-consumer.xr"
    run_json_class_forwarder_case(args, work / "ordinary-provider", fixtures / "nested-integer-generic-provider.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes())


def run_json_generic_nullable_nested_integer_array(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    provider = fixtures / "nested-integer-generic-provider.xr"
    consumer = fixtures / "nested-integer-optional-consumer.xr"
    expected = consumer.with_suffix(".out").read_bytes()
    run_json_class_forwarder_case(args, work / "uninstantiated-provider", provider, consumer, expected)

    archived = work / "closed-provider.xr"
    archived.write_bytes(provider.read_bytes() + b"""
export fn rows(text: string) throws(JSON.ParseError) -> Array<Array<i64>>? {
    return read<Array<Array<i64>>?>(text)
}
export fn deepRows(text: string) throws(JSON.ParseError) -> Array<Array<Array<i64>>>? {
    return relay<bool, Array<Array<Array<i64>>>?>(false, text)
}
""")
    run_json_class_forwarder_case(args, work / "closed-provider-reader", archived, consumer, expected)


def run_json_generic_materialized_nested_scalar_array(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    provider = fixtures / "nested-integer-materialized-provider.xr"
    consumer = fixtures / "nested-scalar-materialized-consumer.xr"
    run_json_class_forwarder_case(args, work / "first-use", provider, consumer,
                                 consumer.with_suffix(".out").read_bytes(), reader="path-forwarder")


def run_json_generic_materialized_nested_integer_array(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    provider = fixtures / "nested-integer-materialized-provider.xr"
    consumer = fixtures / "nested-integer-materialized-consumer.xr"
    expected = consumer.with_suffix(".out").read_bytes()
    run_json_class_forwarder_case(args, work / "uninstantiated-provider", provider, consumer, expected,
                                 unowned=fixtures / "nested-integer-materialized-wrong-kind.xr", reader="path-forwarder")

    archived = work / "closed-provider.xr"
    archived.write_bytes(provider.read_bytes() + b"""
export fn rows(input: JSON.Value) -> Array<Array<i64>>? {
    return read<bool, Array<Array<i64>>>(false, input)
}
export fn optionalRows(input: JSON.Value) -> Array<Array<i64>>?? {
    return read<bool, Array<Array<i64>>?>(false, input)
}
export fn objectRows(input: JSON.Object) -> Array<Array<i64>>?? {
    return readObject<Array<Array<i64>>?>(input, JSON.UnknownFields.Ignore)
}
""")
    run_json_class_forwarder_case(args, work / "closed-provider-reader", archived, consumer, expected, reader="path-forwarder")


def run_json_generic_rest(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    provider = fixtures / "rest-generic-provider.xr"
    expected = (fixtures / "rest-generic-consumer.out").read_bytes()
    run_json_class_forwarder_case(args, work / "rest", provider, fixtures / "rest-generic-consumer.xr",
                                 expected, unowned=fixtures / "rest-generic-unowned.xr", reader="rest-forwarder")
    instrumented = provider.read_text(encoding="utf-8")
    for indent, field in (("    ", "defaults"), ("        ", "constructors")):
        increment = f"{indent}{field} += 1"
        require(instrumented.count(increment) == 1, (field, provider))
        instrumented = instrumented.replace(increment, f'{increment}\n{indent}print("{field}")')
    for shape in ("record", "class"):
        case = work / f"late-{shape}"
        case.mkdir()
        (case / "generic-forward.xr").write_text(instrumented, encoding="utf-8")
        consumer = case / "consumer.xr"
        shutil.copyfile(fixtures / f"rest-generic-late-{shape}.xr", consumer)
        binary = case / ("rest.exe" if os.name == "nt" else "rest")
        vm = invoke(case, "vm", [args.binary, "run", consumer])
        build_public_json_document(args, case, consumer, binary)
        native = invoke(case, "native", [binary])
        require(vm == native and vm[:2] == (1, b"") and
                vm[2].splitlines()[0] == b"[Uncaught Panic] E0446: try! failed: ParseError.OutOfRange",
                (vm, native, case))


def run_json_generic_readonly_f64_map_class_rest(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_readonly_f64_map_class_generic_rest.xr"
    mutable = fixtures / "mutable_f64_map_class_generic_rest_reject.xr"
    denial = b"constructed XIR failed checking without a recorded position (status 3)"
    warm = invoke(work, "mutable-map-class", [args.binary, "run", mutable])
    require(warm[:2] == (1, b"") and warm[2].rstrip().endswith(denial), warm)
    run_json_class_forwarder_case(args, work / "readonly-f64-map-class",
                                 fixtures / "readonly_f64_map_class_generic_rest_reader.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(),
                                 unowned=mutable, denial=denial,
                                 reader="rest-forwarder")
    run_json_public_panic(args, work / "late-map-member", "readonly_f64_map_class_generic_rest_range_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.OutOfRange")


def run_json_generic_readonly_bool_map_class_rest(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_readonly_bool_map_class_generic_rest.xr"
    run_json_class_forwarder_case(args, work / "readonly-bool-map-class",
                                 fixtures / "readonly_bool_map_class_generic_rest_reader.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(), reader="rest-forwarder")
    run_json_public_panic(args, work / "late-map-member", "readonly_bool_map_class_generic_rest_type_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.TypeMismatch")


def run_cold_json_derived_class(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class"
    case = work / "cold-json-derived-class"
    root = case / "stdlib"
    for owner in ("json", "prelude"):
        shutil.copytree(args.source_root / "stdlib" / owner, root / owner)
    provider = root / "time/plain_scalar_format.xr"
    provider.parent.mkdir()
    shutil.copyfile(fixtures / "provider.xr", provider)
    consumers = fixtures / "consumer"
    cases = (
        ("main", "猫\n25\ntrue\ntrue\n1\n猫\n7\n2\n"),
        ("lexical", "湖\n30\n1\n"),
        ("with_rest", '雪\n19\n{"extra": 4}\n1\n'),
        ("nullable", "0\n猫\n25\n1\n"),
        ("nullable_default", "0\n缺\n8\n1\n猫\n25\n2\n"),
    )
    for name, expected in cases:
        run_warm_ctfe_pair(args, case / f"warm-{name}", root, provider,
                           consumers / f"{name}.xr", expected.encode("utf-8"),
                           document_reader=name == "with_rest")
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, case, root, provider, env=env)
    provider.rename(case / "removed-provider.xr")
    require(not provider.exists(), provider)
    for name, expected in cases:
        run_cold_pair(args, case / f"cold-{name}", "cold-format", root, packet, digest,
                      consumers / f"{name}.xr", expected.encode("utf-8"), env=env,
                      document_reader=name == "with_rest")
    private = consumers / "private.xr"
    generated = case / "private.c"
    denied = invoke(case, "private-cold", [args.driver, "cold-format", root, packet, digest,
                    private.parent, private, generated, "both"], env=env)
    message = b"JSON class decoding requires an accessible public explicit constructor"
    require(denied[:2] == (1, b"") and denied[2].rstrip().endswith(message) and not generated.exists(), (denied, case))


def run_json_parse_controls(args, work):
    run_cold_json_objects(args, work)
    run_cold_json_record_parse(args, work)


def run_json_nested_array_parse(args, work):
    integer = "public_nested_i64_array_parse"
    floating = "public_nested_f64_array_parse"
    boolean = "public_nested_bool_array_parse"
    deep = "public_deep_scalar_array"
    nullable = "public_lexical_nullable_array_elements"
    run_public_json_document(args, work / "warm-nested-array", integer)
    run_public_json_document(args, work / "warm-nested-f64-array", floating)
    run_public_json_document(args, work / "warm-nested-bool-array", boolean)
    run_cold_json_parse_cases(args, work, ((integer, "cold-nested-array"),
                                          (floating, "cold-nested-f64-array"),
                                          (boolean, "cold-nested-bool-array"),
                                          (nullable, "cold-nullable-array-elements")))
    run_public_json_document(args, work / "warm-deep-array", deep)
    run_public_json_document(args, work / "warm-nullable-array-elements", nullable)
    run_cold_json_parse_cases(args, work / "deep-array", ((deep, "cold-deep-array"),), require_path=True)


def run_json_lexical_nested_array_field(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_lexical_nested_array_field.xr"
    run_json_class_forwarder_case(args, work / "nested-array-field",
                                 fixtures / "lexical_nested_array_field_reader.xr", consumer,
                                 consumer.with_suffix(".out").read_bytes())
    records = fixtures / "public_lexical_record_array_field.xr"
    run_json_class_forwarder_case(args, work / "record-array-field",
                                 fixtures / "lexical_record_array_field_reader.xr", records,
                                 records.with_suffix(".out").read_bytes())
    run_public_json_document(args, work / "record-array-constructors", "public_lexical_row_constructors")


def run_json_indexed_nested_array_field(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    records = fixtures / "public_indexed_record_array_field.xr"
    run_json_class_forwarder_case(args, work / "record-array-field",
                                 fixtures / "indexed_record_array_field_reader.xr", records,
                                 records.with_suffix(".out").read_bytes(), reader="rest-forwarder")
    run_public_json_document(args, work / "record-array-constructors", "public_indexed_row_constructors")
    run_json_public_panic(args, work / "late-record-array", "indexed_record_array_late_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.TypeMismatch")
    consumer = fixtures / "public_indexed_nested_array_field.xr"
    run_json_class_forwarder_case(args, work / "nested-array-field",
                                 fixtures / "indexed_nested_array_field_reader.xr", consumer,
                                 consumer.with_suffix(".out").read_bytes(), reader="rest-forwarder")
    for case, error in (
        ("type", "TypeMismatch"), ("arm", "TypeMismatch"), ("range", "OutOfRange"),
        ("syntax", "InvalidSyntax"), ("duplicate", "DuplicateField"), ("unknown", "UnknownField"),
    ):
        run_json_public_panic(args, work / case, f"indexed_nested_array_field_{case}_reject",
                              f"[Uncaught Panic] E0446: try! failed: ParseError.{error}".encode())


def run_json_indexed_record_map_field(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_indexed_record_map_field.xr"
    run_json_class_forwarder_case(args, work / "record-map-field",
                                 fixtures / "indexed_record_map_field_reader.xr", consumer,
                                 consumer.with_suffix(".out").read_bytes(), reader="rest-forwarder")
    run_json_public_panic(args, work / "late-field", "indexed_record_map_field_late_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.TypeMismatch")
    nested = fixtures / "public_indexed_nested_record_map_field.xr"
    run_json_class_forwarder_case(args, work / "nested-record-map-field",
                                 fixtures / "indexed_nested_record_map_field_reader.xr", nested,
                                 nested.with_suffix(".out").read_bytes(), reader="rest-forwarder")
    run_json_public_panic(args, work / "late-nested-field", "indexed_nested_record_map_field_late_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.TypeMismatch")
    boolean = fixtures / "public_indexed_bool_map_field.xr"
    run_json_class_forwarder_case(args, work / "bool-map-field", fixtures / "indexed_bool_map_field_reader.xr",
                                 boolean, boolean.with_suffix(".out").read_bytes(), reader="rest-forwarder")
    run_json_public_panic(args, work / "late-bool-member", "indexed_bool_map_field_late_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.TypeMismatch")

    matrix = fixtures / "public_indexed_record_map_matrix.xr"
    run_json_class_forwarder_case(args, work / "record-map-matrix",
                                 fixtures / "indexed_record_map_matrix_reader.xr", matrix,
                                 matrix.with_suffix(".out").read_bytes(), reader="rest-forwarder")


def run_json_indexed_scalar_matrix_field(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_indexed_scalar_matrix_field.xr"
    run_json_class_forwarder_case(args, work / "scalar-matrix-fields",
                                 fixtures / "indexed_scalar_matrix_field_reader.xr", consumer,
                                 consumer.with_suffix(".out").read_bytes(), reader="rest-forwarder")

    nullable_consumer = fixtures / "public_indexed_nullable_scalar_array_field.xr"
    run_json_class_forwarder_case(args, work / "nullable-scalar-array-fields",
                                 fixtures / "indexed_nullable_scalar_array_field_reader.xr", nullable_consumer,
                                 nullable_consumer.with_suffix(".out").read_bytes(), reader="rest-forwarder")

    class_consumer = fixtures / "public_indexed_scalar_matrix_class.xr"
    run_json_class_forwarder_case(args, work / "class-matrix-fields",
                                 fixtures / "indexed_scalar_matrix_class_reader.xr", class_consumer,
                                 class_consumer.with_suffix(".out").read_bytes(), reader="rest-forwarder")

    policy_consumer = fixtures / "public_indexed_class_rest_default_policy.xr"
    run_json_class_forwarder_case(args, work / "class-default-policy",
                                 fixtures / "indexed_class_rest_default_policy_reader.xr", policy_consumer,
                                 policy_consumer.with_suffix(".out").read_bytes(), reader="rest-forwarder")

    run_json_public_panic(args, work / "wrong-arm", "indexed_scalar_matrix_field_wrong_arm",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.TypeMismatch")
    run_json_public_panic(args, work / "nullable-wrong-arm", "indexed_nullable_scalar_array_field_wrong_arm",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.TypeMismatch")


def run_json_indexed_float_map_field(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_indexed_float_map_field.xr"
    run_json_class_forwarder_case(args, work / "float-map-field", fixtures / "indexed_float_map_field_reader.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(), reader="rest-forwarder")
    for case, error in (("range", "OutOfRange"), ("type", "TypeMismatch")):
        run_json_public_panic(args, work / case, f"indexed_float_map_field_{case}_reject",
                              f"[Uncaught Panic] E0446: try! failed: ParseError.{error}".encode())


def run_cold_generic_json(args, work, fixture, forwarder, *, path=False):
    root = work / "stdlib"
    owners = ("json", "prelude")
    for owner in owners:
        shutil.copytree(args.source_root / "stdlib" / owner, root / owner)
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    provider = root / "json/scalar-document-decoding.xr"
    with provider.open("ab") as stream:
        stream.write(b"\n" + (fixtures / f"{forwarder}.xr").read_bytes())
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    modes = ("cold-produce-generic-path", "cold-generic-path") if path else ("cold-produce-parse", "cold-parse")
    packet, digest = produce_cold_packet(args, work, root, provider, mode=modes[0], env=env)
    for owner in owners:
        (root / owner).rename(work / f"removed-{owner}")

    source = fixtures / f"{fixture}.xr"
    consumer = root / "json" / source.name
    consumer.parent.mkdir()
    local_import = f'"./{forwarder}"'.encode()
    consumer.write_bytes(source.read_bytes().replace(local_import, b'"./scalar-document-decoding"', 1))
    run_cold_pair(args, work / "consumer", modes[1], root, packet, digest,
                  consumer, source.with_suffix(".out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == {consumer}, root)


def run_json_lexical_scalar_map_array(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_lexical_scalar_map_array.xr"
    run_json_class_forwarder_case(args, work, fixtures / "lexical_scalar_map_array_reader.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes())


def run_json_generic_decode_controls(args, work):
    fixture = "public_generic_scalar_decode"
    run_public_json_document(args, work / "public-json-generic-scalar-decode", fixture)
    run_cold_json_parse_cases(args, work, ((fixture, "public-json-generic-scalar-decode-cold"),))
    fixture = "public_generic_scalar_path"
    run_public_json_document(args, work / "public-json-generic-scalar-path", fixture)
    run_cold_json_parse_cases(args, work / "path", ((fixture, "public-json-generic-scalar-path-cold"),),
                              require_path=True)
    fixture = "public_generic_nominal_object_decode"
    run_public_json_document(args, work / "public-json-generic-nominal-object", fixture)
    run_cold_generic_json(args, work / "cold-json-generic-nominal-object", fixture, "generic_nominal_object_reader")
    fixture = "public_generic_nominal_path"
    run_public_json_document(args, work / "public-json-generic-nominal-path", fixture)
    run_cold_generic_json(args, work / "cold-json-generic-nominal-path", fixture, "generic_nominal_path_reader", path=True)
    fixture = "public_generic_json_binder_uses"
    run_public_json_document(args, work / "public-json-generic-binder-uses", fixture)
    run_cold_generic_json(args, work / "cold-json-generic-binder-uses", fixture, "generic_json_binder_reader", path=True)


def run_json_generic_collection_controls(args, work):
    fixture = "public_generic_materialized_collections"
    run_public_json_document(args, work / "public-json-generic-materialized-collections", fixture)
    run_cold_generic_json(args, work / "cold-json-generic-materialized-collections", fixture,
                          "generic_collection_reader", path=True)
    boolean_map = "public_bool_map_parse"
    run_public_json_document(args, work / "warm-bool-map-parse", boolean_map)
    run_cold_json_parse_cases(args, work, ((boolean_map, "cold-bool-map-parse"),))


def run_json_class_array_parse(args, work):
    fixture = "public_class_array_parse"
    run_public_json_document(args, work / "warm-class-array-parse", fixture)
    run_cold_json_parse_cases(args, work, ((fixture, "cold-class-array-parse"),))


def run_json_class_array_decode(args, work):
    fixture = "public_class_array_decode"
    run_public_json_document(args, work / "warm-class-array-decode", fixture)
    root, packet, digest, env = prepare_cold_json_dynamic_document(args, work / "packet")
    source = args.source_root / "tests/fixtures/lir_cli/json_scalar" / f"{fixture}.xr"
    consumer = root / "json" / source.name
    consumer.parent.mkdir()
    shutil.copyfile(source, consumer)
    run_cold_pair(args, work / "cold-class-array-decode", "cold-dynamic", root, packet, digest,
                  consumer, source.with_suffix(".out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == {consumer}, root)


def run_json_class_array_path(args, work):
    fixture = "public_class_array_path"
    nullable = "public_nullable_class_array_decode"
    run_public_json_document(args, work / "warm-class-array-path", fixture)
    run_public_json_document(args, work / "warm-nullable-class-array", nullable)
    run_cold_json_require_path(args, work, ((fixture, "cold-class-array-path"),
                                           (nullable, "cold-nullable-class-array")))


def run_json_nullable_scalar_array_parse(args, work):
    fixture = "public_nullable_scalar_array_parse"
    run_public_json_document(args, work / "warm-nullable-scalar-array-parse", fixture)
    run_cold_json_parse_cases(args, work, ((fixture, "cold-nullable-scalar-array-parse"),))


def run_json_float_map_parse(args, work):
    fixture = "public_float_map_parse"
    run_public_json_document(args, work / "warm-float-map-parse", fixture)
    run_cold_json_parse_cases(args, work, ((fixture, "cold-float-map-parse"),))


def run_json_nullable_nominal_invoke_controls(args, work):
    fixture = "public_nullable_nominal_invoke"
    run_public_json_document(args, work / "public-json-nullable-nominal-invoke", fixture)
    run_cold_generic_json(args, work / "cold-json-nullable-nominal-invoke", fixture,
                          "nullable_nominal_invoke_provider", path=True)
    optional_class = "public_materialized_nullable_class"
    run_public_json_document(args, work / "public-json-materialized-nullable-class", optional_class)
    run_cold_generic_json(args, work / "cold-json-materialized-nullable-class", optional_class,
                          "nullable_nominal_invoke_provider", path=True)
    for name, carrier in (("integer-map", "Map<string, i64>"), ("string-map", "Map<string, string>"),
                          ("integer-set", "Set<i64>")):
        case = work / name
        root = case / "stdlib"
        provider = root / "time/plain_map.xr"
        provider.parent.mkdir(parents=True)
        provider.write_text(f"export fn count(values: {carrier}) -> i64 {{ return len(values) }}\n", encoding="utf-8")
        packet, digest = produce_cold_packet(args, case, root, provider)
        provider.rename(case / "removed-provider.xr")
        result = invoke(case, "checked-read-and-reject", [args.driver, "cold-reject-map", root, packet, digest])
        require(result == (0, b"", b"") and not provider.exists(), (result, case))


def run_json_materialized_record_array_controls(args, work):
    fixture = "public_materialized_record_array"
    run_public_json_document(args, work / "public-json-materialized-record-array", fixture)
    run_cold_generic_json(args, work / "cold-json-materialized-record-array", fixture,
                          "materialized_record_array_reader", path=True)
    field = "public_materialized_record_array_field"
    run_public_json_document(args, work / "public-json-materialized-record-array-field", field)
    run_cold_generic_json(args, work / "cold-json-materialized-record-array-field", field,
                          "materialized_record_array_field_reader", path=True)
    run_public_json_document(args, work / "public-json-materialized-row-constructors",
                             "public_materialized_row_constructors")


def run_json_materialized_nested_array_controls(args, work):
    fixture = "public_materialized_nested_array"
    run_public_json_document(args, work / "public-json-materialized-nested-array", fixture)
    run_cold_generic_json(args, work / "cold-json-materialized-nested-array", fixture,
                          "materialized_nested_array_reader", path=True)
    floating = "public_materialized_nested_f64_array"
    boolean = "public_materialized_nested_bool_array"
    run_public_json_document(args, work / "public-json-materialized-nested-f64-array", floating)
    run_public_json_document(args, work / "public-json-materialized-nested-bool-array", boolean)
    run_cold_json_parse_cases(args, work, ((floating, "cold-json-materialized-nested-f64-array"),
                                          (boolean, "cold-json-materialized-nested-bool-array")))
    nullable = "public_materialized_nullable_array_elements"
    run_public_json_document(args, work / "warm-nullable-array-elements", nullable)
    run_public_json_document(args, work / "warm-encode-nullable-array-elements", "public_encode_nullable_array_elements")
    run_cold_json_parse_cases(args, work / "nullable-array-elements", ((nullable, "cold-nullable-array-elements"),),
                             require_path=True)


def run_json_materialized_scalar_map_array(args, work):
    fixture = "public_materialized_scalar_map_array"
    run_public_json_document(args, work / "decode", fixture)
    run_public_json_document(args, work / "encode", "public_encode_scalar_map_array")
    run_cold_generic_json(args, work / "cold-decode", fixture, "materialized_scalar_map_array_reader", path=True)


def run_json_materialized_nested_array_field_controls(args, work):
    fixture = "public_materialized_nested_array_field"
    run_public_json_document(args, work / "public-json-materialized-nested-array-field", fixture)
    run_cold_generic_json(args, work / "cold-json-materialized-nested-array-field", fixture,
                          "materialized_nested_array_field_reader", path=True)


def run_json_materialized_record_map(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_materialized_record_map.xr"
    run_json_class_forwarder_case(args, work / "record-map", fixtures / "materialized_record_map_reader.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(), reader="path-forwarder")
    field = fixtures / "public_materialized_record_map_field.xr"
    run_json_class_forwarder_case(args, work / "record-map-field", fixtures / "materialized_record_map_field_reader.xr",
                                 field, field.with_suffix(".out").read_bytes(), reader="path-forwarder")
    optional = fixtures / "public_materialized_optional_record_map_field.xr"
    run_json_class_forwarder_case(args, work / "optional-record-map-field",
                                 fixtures / "materialized_optional_record_map_field_reader.xr",
                                 optional, optional.with_suffix(".out").read_bytes(), reader="path-forwarder")
    nested = fixtures / "public_materialized_nested_record_map_field.xr"
    run_json_class_forwarder_case(args, work / "nested-record-map-field",
                                 fixtures / "materialized_nested_record_map_field_reader.xr",
                                 nested, nested.with_suffix(".out").read_bytes(), reader="path-forwarder")


def run_json_materialized_bool_map(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_materialized_bool_map.xr"
    run_json_class_forwarder_case(args, work / "bool-map", fixtures / "materialized_bool_map_reader.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(), reader="path-forwarder")
    generic = fixtures / "public_generic_bool_map_decode.xr"
    run_json_class_forwarder_case(args, work / "generic-bool-map", fixtures / "generic_bool_map_reader.xr",
                                 generic, generic.with_suffix(".out").read_bytes(), reader="path-forwarder")
    field = fixtures / "public_materialized_bool_map_field.xr"
    run_json_class_forwarder_case(args, work / "bool-map-field", fixtures / "materialized_bool_map_field_reader.xr",
                                 field, field.with_suffix(".out").read_bytes(), reader="path-forwarder")


def run_json_materialized_f64_map(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_materialized_f64_map.xr"
    run_json_class_forwarder_case(args, work / "f64-map", fixtures / "materialized_f64_map_reader.xr",
                                 consumer, consumer.with_suffix(".out").read_bytes(), reader="path-forwarder")
    generic = fixtures / "public_generic_f64_map_decode.xr"
    run_json_class_forwarder_case(args, work / "generic-f64-map", fixtures / "generic_bool_map_reader.xr",
                                 generic, generic.with_suffix(".out").read_bytes(), reader="path-forwarder")


def run_json_generic_materialized_record_map(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    consumer = fixtures / "public_generic_materialized_record_map.xr"
    run_json_class_forwarder_case(args, work / "generic-record-map",
                                 fixtures / "generic_materialized_record_map_reader.xr", consumer,
                                 consumer.with_suffix(".out").read_bytes(), reader="path-forwarder",
                                 unowned=fixtures / "generic_materialized_record_map_wrong_key.xr")
    optional = fixtures / "public_generic_materialized_optional_record_map.xr"
    run_json_class_forwarder_case(args, work / "generic-optional-record-map",
                                 fixtures / "generic_materialized_record_map_reader.xr", optional,
                                 optional.with_suffix(".out").read_bytes(), reader="path-forwarder")


def run_json_generic_nullable_materialized_controls(args, work):
    fixture = "public_generic_nullable_materialized"
    run_public_json_document(args, work / "public-json-generic-nullable-materialized", fixture)
    run_cold_generic_json(args, work / "cold-json-generic-nullable-materialized", fixture,
                          "generic_nullable_materialized_reader", path=True)


def run_json_generic_optional_record_materialized(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    expected = (fixtures / "materialized-optional-consumer.out").read_bytes()
    run_json_class_forwarder_case(args, work / "optional-record", fixtures / "materialized-optional-provider.xr",
                                 fixtures / "materialized-optional-consumer.xr", expected,
                                 unowned=fixtures / "materialized-optional-private.xr", reader="path-forwarder")


def run_json_generic_imported_record_materialized(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root/derived_class_forwarder"
    run_json_class_forwarder_case(args, work / "imported-record", fixtures / "materialized-imported-provider.xr",
                                 fixtures / "materialized-imported-consumer.xr",
                                 (fixtures / "materialized-imported-consumer.out").read_bytes(),
                                 unowned=fixtures / "materialized-imported-wrong-owner.xr",
                                 denial=b"constructed XIR failed checking without a recorded position (status 11)",
                                 extra_provider=("json/number-decoding.xr", fixtures / "materialized-imported-other-owner.xr"))


def run_json_generic_object_target_controls(args, work):
    fixture = "public_generic_decode_object_targets"
    run_public_json_document(args, work / "public-json-generic-object-targets", fixture)
    run_cold_generic_json(args, work / "cold-json-generic-object-targets", fixture, "generic_object_target_reader")


def run_json_throwing_callback_controls(args, work):
    fixture = "public_throwing_json_callback"
    run_public_json_document(args, work / "public-json-throwing-callback", fixture)
    run_cold_json_parse_cases(args, work, ((fixture, "public-json-throwing-callback-cold"),))


def run_json_write_controls(args, work):
    run_cold_json_edit_path(args, work)


def run_json_encode_controls(args, work):
    run_cold_json_encoding(args, work)


def run_json_generic_value_fixtures(args, work, fixtures, cases):
    for suffix, name in cases:
        run_public_json_document(args, work / f"warm{suffix}", name)

    provider = "public_generic_encode_provider.xr"
    mode = "cold-generic-encode"
    root, packet, digest, env = stage_json_encoding_providers(
        args, work, fixtures, (provider,), "cold-produce-generic-encode")
    directory = root / "json"
    directory.mkdir()
    for suffix, name in cases:
        source = fixtures / f"{name}.xr"
        consumer = directory / source.name
        shutil.copyfile(source, consumer)
        run_cold_pair(args, work / f"cold{suffix}", mode, root, packet, digest, consumer,
                      source.with_suffix(".out").read_bytes(), env=env)
        require(set(root.rglob("*.xr")) == {consumer}, root)
        consumer.rename(work / consumer.name)
    return root, packet, digest, env


def run_json_generic_encode_controls(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    cases = (
        ("", "public_generic_encode"),
        ("-scalar-arrays", "public_generic_array_encode"),
        ("-scalar-maps", "public_generic_scalar_map_encode"),
        ("-nested-i64-arrays", "public_generic_nested_i64_array_encode"),
    )
    root, packet, digest, env = run_json_generic_value_fixtures(args, work, fixtures, cases)
    run_public_json_document(args, work / "warm-array-value", "public_generic_array_value")
    value_only = work / "value-only.xr"
    value_only.write_bytes(
        b"fn box<T: JSON.Encodable>(value: T) -> JSON.Value { return JSON.value<T>(value) }\n"
        b"fn inspect() -> bool {\n"
        b"    const value = JSON.value(21); const received = box<JSON.Value>(value)\n"
        b"    return JSON.isInt(value) && JSON.isInt(received)\n"
        b"}\nprint(comptime inspect())\n")
    inspected = invoke(work, "value-only", [args.binary, "run", value_only])
    require(inspected == (0, b"true\n", b""), inspected)

    consumer_directory = root / "json"
    sources = {
        "unbounded": (b"fn invalid<T>(value: T) -> JSON.Value { return JSON.value<T>(value) }\n"
                      b"print(invalid(21))\n", b"type argument does not prove the declared constraint: "
                      b"the type parameter needs the bound JSON.Encodable"),
        "implicit": (b"fn invalid<T: JSON.Encodable>(value: T) -> JSON.Value { return value }\n"
                     b"print(invalid(21))\n", b"JSON composite conversion requires explicit JSON.value"),
        "shadow": (b"fn invalid<T: JSON.Encodable>(value: T) -> JSON.Value {\n"
                   b"    const JSON = 0; return JSON.value<T>(value)\n"
                   b"}\nprint(invalid(21))\n", b"integer member has no admitted value-operation contract"),
        "union-decode-mark": (b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
                              b'print(decoded<string | i64>("typed"))\n',
                              b"type argument does not prove the declared constraint"),
        "nested-array-union-decode-mark": (b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
                                           b'print(decoded<string | Array<Array<i64>>>("typed"))\n',
                                           b"type argument does not prove the declared constraint"),
        "numeric-array-union-decode-mark": (b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
                                            b"print(decoded<i64 | Array<f64>>(3))\n",
                                            b"type argument does not prove the declared constraint"),
        "object-union-decode-mark": (b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
                                     b'print(decoded<string | JSON.Object>("typed"))\n',
                                     b"type argument does not prove the declared constraint"),
        "named-record-union-decode-mark": (
            b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
            b"struct Report { label: string; rate: f64 }\n"
            b'print(decoded<string | Report>("typed"))\n',
            b"type argument does not prove the declared constraint"),
        "mixed-record-union-decode-mark": (
            b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
            b"struct Report { label: string }\n"
            b"print(decoded<bool | Report | Array<i64>>(false))\n",
            b"type argument does not prove the declared constraint"),
        "named-record-union-private": (
            b"fn encodable<T: JSON.Encodable>(value: T) -> JSON.Value { return JSON.value<T>(value) }\n"
            b"struct Hidden { private label: string }\n"
            b'print(encodable<string | Hidden>("typed"))\n',
            b"type argument does not prove the declared constraint: JSON encoding of private fields requires @derive(JSON)"),
        "named-map-union-decode-mark": (b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
                                       b"struct Report { label: string; rate: f64 }\n"
                                       b'print(decoded<string | Map<string, Report>>("typed"))\n',
                                       b"type argument does not prove the declared constraint"),
        "i64-map-union-decode-mark": (b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
                                      b'print(decoded<string | Map<string, i64>>("typed"))\n',
                                      b"type argument does not prove the declared constraint"),
        "string-map-union-decode-mark": (b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
                                         b'print(decoded<string | Map<string, string>>("typed"))\n',
                                         b"type argument does not prove the declared constraint"),
        "float-map-union-decode-mark": (b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
                                        b'print(decoded<string | Map<string, f64>>("typed"))\n',
                                        b"type argument does not prove the declared constraint"),
        "bool-map-union-decode-mark": (b"fn decoded<T: JSON.Decodable>(value: T) -> T { return value }\n"
                                       b'print(decoded<string | Map<string, bool>>("typed"))\n',
                                       b"type argument does not prove the declared constraint"),
    }
    for name, (source, message) in sources.items():
        denied = consumer_directory / f"{name}.xr"
        denied.write_bytes(source)
        generated = work / f"{name}.c"
        cold = invoke(work, f"{name}-cold", [args.driver, "cold-generic-encode", root,
                      packet, digest, denied.parent, denied, generated, "both"], env=env)
        require(cold[:2] == (1, b"") and cold[2].rstrip().endswith(message) and not generated.exists(), cold)
        warm = invoke(work, f"{name}-warm", [args.binary, "check", denied])
        require(warm[:2] == (1, b"") and warm[2].rstrip().endswith(message), warm)


def run_json_generic_union_encode(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    cases = (
        ("-rune-tuples", "public_generic_rune_tuple_encode"),
        ("-scalar-unions", "public_generic_scalar_union_encode"),
        ("-rune-unions", "public_generic_rune_union_encode"),
        ("-json-array-union", "public_generic_json_array_union_encode"),
        ("-typed-array-unions", "public_generic_typed_array_union_encode"),
        ("-bool-map-union", "public_generic_bool_map_union_encode"),
    )
    run_json_generic_value_fixtures(args, work, fixtures, cases)


def run_json_generic_float_map_union_encode(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    run_json_generic_value_fixtures(args, work, fixtures, (("-float-map-union", "public_generic_float_map_union_encode"),))


def run_json_generic_text_integer_map_union_encode(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    cases = (("-text-integer-map-union", "public_generic_text_integer_map_union_encode"),)
    run_json_generic_value_fixtures(args, work, fixtures, cases)


def run_json_generic_named_record_map_union_encode(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    cases = (("-named-record-map-union", "public_generic_named_record_map_union_encode"),)
    run_json_generic_value_fixtures(args, work, fixtures, cases)


def run_json_generic_named_record_union_encode(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    cases = (("-named-record-union", "public_generic_named_record_union_encode"),)
    run_json_generic_value_fixtures(args, work, fixtures, cases)


def run_json_generic_object_union_encode(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    run_json_generic_value_fixtures(args, work, fixtures, (("-object-union", "public_generic_object_union_encode"),))


def run_json_generic_numeric_array_union_encode(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    cases = (("-numeric-array-union", "public_generic_numeric_array_union_encode"),)
    run_json_generic_value_fixtures(args, work, fixtures, cases)


def run_json_generic_nested_array_union_encode(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    cases = (
        ("-nested-i64-unions", "public_generic_nested_i64_union_encode"),
        ("-matrix-unions", "public_generic_matrix_union_encode"),
    )
    run_json_generic_value_fixtures(args, work, fixtures, cases)


def run_json_generic_nested_float_array_encode(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    cases = (("-nested-float-array", "public_generic_nested_float_array_encode"),)
    run_json_generic_value_fixtures(args, work, fixtures, cases)


def run_json_generic_nested_bool_array_encode(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    cases = (("-nested-bool-array", "public_generic_nested_bool_array_encode"),)
    run_json_generic_value_fixtures(args, work, fixtures, cases)


def stage_json_encoding_providers(args, work, fixtures, providers, mode):
    root = work / "stdlib"
    owners = ("json", "prelude")
    for owner in owners:
        shutil.copytree(args.source_root / "stdlib" / owner, root / owner)
    for provider in providers:
        shutil.copyfile(fixtures / provider, root / "json" / provider)
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, work, root, root / "json" / providers[-1],
                                         mode=mode, env=env)
    for owner in owners:
        (root / owner).rename(work / f"removed-{owner}")
    return root, packet, digest, env


def run_json_generic_record_encoding(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    name = "public_generic_record_encode"
    nullable = "public_generic_nullable_encode"
    array = "public_generic_record_array_encode"
    record_map = "public_record_map_encode"
    generic_map = "public_generic_record_map_encode"
    run_public_json_document(args, work / "warm", name)
    run_public_json_document(args, work / "warm-nullable", nullable)
    run_public_json_document(args, work / "warm-array", array)
    run_public_json_document(args, work / "warm-map", record_map)
    run_public_json_document(args, work / "warm-generic-map", generic_map)
    providers = ("public_generic_encode_provider.xr", "public_generic_record_encode_provider.xr")
    root, packet, digest, env = stage_json_encoding_providers(args, work, fixtures, providers,
                                                             "cold-produce-generic-record-encode")
    consumer = root / "json" / f"{name}.xr"
    consumer.parent.mkdir()
    shutil.copyfile(fixtures / consumer.name, consumer)
    run_cold_pair(args, work / "cold", "cold-generic-record-encode", root, packet, digest, consumer,
                  (fixtures / f"{name}.out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == {consumer}, root)
    consumer.rename(work / consumer.name)
    consumer = root / "json" / f"{nullable}.xr"
    shutil.copyfile(fixtures / consumer.name, consumer)
    run_cold_pair(args, work / "cold-nullable", "cold-generic-record-encode", root, packet, digest, consumer,
                  (fixtures / f"{nullable}.out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == {consumer}, root)
    consumer.rename(work / consumer.name)
    consumer = root / "json" / f"{array}.xr"
    shutil.copyfile(fixtures / consumer.name, consumer)
    run_cold_pair(args, work / "cold-array", "cold-generic-record-encode", root, packet, digest, consumer,
                  (fixtures / f"{array}.out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == {consumer}, root)
    consumer.rename(work / consumer.name)
    consumer = root / "json" / f"{record_map}.xr"
    shutil.copyfile(fixtures / consumer.name, consumer)
    run_cold_pair(args, work / "cold-map", "cold-generic-record-encode", root, packet, digest, consumer,
                  (fixtures / f"{record_map}.out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == {consumer}, root)
    consumer.rename(work / consumer.name)
    consumer = root / "json" / f"{generic_map}.xr"
    shutil.copyfile(fixtures / consumer.name, consumer)
    run_cold_pair(args, work / "cold-generic-map", "cold-generic-record-encode", root, packet, digest, consumer,
                  (fixtures / f"{generic_map}.out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == {consumer}, root)

    denied_cases = {
        "private-read": (
            b'import {makeReport} from "./public_generic_record_encode_provider"\n'
            b'const value = makeReport("label", 7, 0.0)\nprint(value.hidden)\n',
            b"field access is not permitted"),
        "underived-private": (
            b"struct Hidden { private value: i64; init(value: i64) { this.value = value } }\n"
            b"fn box<T: JSON.Encodable>(value: T) -> JSON.Value { return JSON.value<T>(value) }\n"
            b"print(box(Hidden(7)))\n", b"type argument does not prove the declared constraint: JSON encoding of private fields requires @derive(JSON)"),
        "underived-private-array": (
            b"struct Hidden { private value: string; init(value: string) { this.value = value } }\n"
            b"fn box<T: JSON.Encodable>(value: T) -> JSON.Value { return JSON.value<T>(value) }\n"
            b'const values: Array<Hidden> = [Hidden("private")]\nprint(box(values))\n',
            b"type argument does not prove the declared constraint: JSON encoding of private fields requires @derive(JSON)"),
        "underived-private-map": (
            b'import {box} from "./public_generic_encode_provider"\n'
            b'import {makeReport} from "./public_generic_record_encode_provider"\n'
            b"struct Hidden { private value: string; init(value: string) { this.value = value } }\n"
            b'fn verify() {\n    const reference = makeReport("visible", 1, 0.0)\n'
            b"    assert(reference.zeta.value == 1)\n"
            b'    const values: Map<string, Hidden> = {"a": Hidden("private")}\n'
            b"    print(box(values))\n}\nverify()\n",
            b"type argument does not prove the declared constraint: JSON encoding of private fields requires @derive(JSON)"),
    }
    for provider in providers:
        shutil.copyfile(fixtures / provider, work / provider)
    warm_env = dict(os.environ, XRAY_STDLIB_PATH=str(args.source_root / "stdlib"))
    for case, (source, diagnostic) in denied_cases.items():
        warm_source = work / f"{case}.xr"
        warm_source.write_bytes(source)
        warm = invoke(work, f"{case}-warm", [args.binary, "check", warm_source], env=warm_env)
        require(warm[:2] == (1, b"") and warm[2].rstrip().endswith(diagnostic), warm)
        cold_source = consumer.parent / warm_source.name
        shutil.copyfile(warm_source, cold_source)
        output = work / f"{case}.c"
        cold = invoke(work, f"{case}-cold", [args.driver, "cold-generic-record-encode", root,
                      packet, digest, cold_source.parent, cold_source, output, "both"], env=env)
        require(cold[:2] == (1, b"") and cold[2].rstrip().endswith(diagnostic) and not output.exists(), cold)


def run_json_generic_class_encoding(args, work):
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    name = "public_generic_class_encode"
    run_public_json_document(args, work / "warm", name)
    union = "public_generic_class_union_encode"
    run_public_json_document(args, work / "warm-union", union)
    providers = ("public_generic_encode_provider.xr", "public_generic_class_encode_provider.xr")
    root, packet, digest, env = stage_json_encoding_providers(args, work, fixtures, providers,
                                                             "cold-produce-generic-class-encode")
    consumer = root / "json" / f"{name}.xr"
    consumer.parent.mkdir()
    shutil.copyfile(fixtures / consumer.name, consumer)
    run_cold_pair(args, work / "cold", "cold-generic-class-encode", root, packet, digest, consumer,
                  (fixtures / f"{name}.out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == {consumer}, root)
    consumer.rename(work / consumer.name)
    consumer = root / "json" / f"{union}.xr"
    shutil.copyfile(fixtures / consumer.name, consumer)
    run_cold_pair(args, work / "cold-union", "cold-generic-class-encode", root, packet, digest, consumer,
                  (fixtures / f"{union}.out").read_bytes(), env=env)
    require(set(root.rglob("*.xr")) == {consumer}, root)

    denied_cases = {
        "private-read": (
            b'import {Display} from "./public_generic_class_encode_provider"\n'
            b'const value = Display("label", 0.0, 7)\nprint(value.hidden)\n',
            b"field access is not permitted"),
        "underived-class": (
            b"class Plain { value: i64; init(value: i64) { this.value = value } }\n"
            b"fn box<T: JSON.Encodable>(value: T) -> JSON.Value { return JSON.value<T>(value) }\n"
            b"print(box(Plain(7)))\n", b"type argument does not prove the declared constraint: JSON encoding of a class requires @derive(JSON)"),
        "underived-union-member": (
            b'import {box} from "./public_generic_encode_provider"\n'
            b'import {Display} from "./public_generic_class_encode_provider"\n'
            b"class Plain { value: i64; init(value: i64) { this.value = value } }\n"
            b"fn attempt(value: Display | Plain) { print(box(value)) }\n"
            b"attempt(Plain(7))\n", b"type argument does not prove the declared constraint: JSON encoding of a class requires @derive(JSON)"),
    }
    for provider in providers:
        shutil.copyfile(fixtures / provider, work / provider)
    warm_env = dict(os.environ, XRAY_STDLIB_PATH=str(args.source_root / "stdlib"))
    for case, (source, diagnostic) in denied_cases.items():
        warm_source = work / f"{case}.xr"
        warm_source.write_bytes(source)
        warm = invoke(work, f"{case}-warm", [args.binary, "check", warm_source], env=warm_env)
        require(warm[:2] == (1, b"") and warm[2].rstrip().endswith(diagnostic), warm)
        cold_source = consumer.parent / warm_source.name
        shutil.copyfile(warm_source, cold_source)
        output = work / f"{case}.c"
        cold = invoke(work, f"{case}-cold", [args.driver, "cold-generic-class-encode", root,
                      packet, digest, cold_source.parent, cold_source, output, "both"], env=env)
        require(cold[:2] == (1, b"") and cold[2].rstrip().endswith(diagnostic) and not output.exists(), cold)


def run_json_merge_controls(args, work):
    run_cold_json_merge_rest(args, work)


def run_json_generic_merge_controls(args, work):
    fixture = "public_generic_merge"
    run_public_json_document(args, work / "public-json-generic-merge", fixture)
    run_json_public_panic(args, work / "public-json-generic-merge-conflict", "generic_merge_conflict",
                          b"[Uncaught Panic] E0445: JSON.merge: rest conflicts with a declared top-level field")
    case = work / "cold-json-generic-merge"
    root = case / "stdlib"
    namespace = root / "json"
    namespace.mkdir(parents=True)
    fixtures = args.source_root / "tests/fixtures/lir_cli/json_scalar"
    provider = namespace / "generic_merge_reader.xr"
    shutil.copyfile(fixtures / provider.name, provider)
    sources = copy_json_merge_sources(args, namespace)
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, case, root, provider, mode="cold-produce-generic-merge", env=env)
    for removed in (provider, *sources):
        removed.rename(case / removed.name)
    consumer = namespace / (fixture + ".xr")
    shutil.copyfile(fixtures / consumer.name, consumer)
    expected = (fixtures / consumer.with_suffix(".out").name).read_bytes()
    run_cold_pair(args, case / "consumer", "cold-generic-merge", root, packet, digest, consumer, expected, env=env)

    # What is merged has to be an object when it runs, whatever its type is.
    controls = work / "object-targets"
    controls.mkdir()
    shutil.copyfile(fixtures / provider.name, controls / provider.name)
    refused = b"[Uncaught Panic] E0445: JSON.merge: the typed value is not an object"
    for name, carrier, value, merged in (
        ("scalar", "i64", "7", None), ("array", "Array<i64>", "[7]", None),
        ("nullable_record", "Item?", "null", None),
        ("typed_map", "Map<string,i64>", '{"a": 1}', b'{"a": 1}\n'),
        ("dynamic_value", "JSON.Value", 'JSON.value<JSON.Object>({"a": 1})', b'{"a": 1}\n'),
    ):
        source = controls / (name + ".xr")
        source.write_text('import {recompose} from "./generic_merge_reader"\n'
                          'struct Item { a: i64 }\nfn verify() {\n'
                          f'    const parts = JSON.WithRest<{carrier}>{{value: {value}, rest: {{}}}}\n'
                          '    print(JSON.value(recompose(parts)))\n}\nverify()\n', encoding="utf-8")
        cold = namespace / source.name
        shutil.copyfile(source, cold)
        binary = controls / (name + (".exe" if os.name == "nt" else ""))
        build_public_json_document(args, controls, source, binary)
        results = [invoke(controls, f"{name}-vm", [args.binary, "run", source]),
                   invoke(controls, f"{name}-native", [binary]),
                   invoke(controls, f"{name}-cold", [args.driver, "cold-generic-merge", root, packet, digest,
                          namespace, cold, controls / (name + ".c"), "vm"], env=env)]
        cold.unlink()
        for result in results:
            require(result == (0, merged, b"") if merged else
                    result[:2] == (1, b"") and result[2].splitlines()[0] == refused, (name, result))
    require(set(root.rglob("*.xr")) == {consumer}, root)


def run_json_warm_controls(args, work):
    run_public_json_document(args, work / "public-json", "public_dynamic_parse")
    run_public_json_document(args, work / "public-json-typed-array-decode", "public_typed_array_decode")
    run_public_json_document(args, work / "public-json-float-array-decode", "public_float_array_decode")
    run_public_json_document(args, work / "public-json-bool-array-decode", "public_bool_array_decode")
    run_public_json_document(args, work / "public-json-i64-map-decode", "public_i64_map_decode")
    run_public_json_document(args, work / "public-json-string-map-decode", "public_string_map_decode")
    run_public_json_document(args, work / "public-json-path", "public_contains_path")
    run_public_json_document(args, work / "public-json-get-path", "public_get_path")
    run_public_json_document(args, work / "public-json-require-path", "public_require_path")
    run_public_json_document(args, work / "public-json-nullable-targets", "public_nullable_path_targets")
    run_json_public_controls(args, work / "public-json-controls")
    run_public_json_document(args, work / "public-json-required-class-default", "public_required_class_default_decode")


def run_json_warm_parse_controls(args, work):
    run_public_json_document(args, work / "public-json-string-array", "public_string_array")
    run_public_json_document(args, work / "public-json-numeric-arrays", "public_numeric_arrays")
    run_public_json_document(args, work / "public-json-bool-array-parse", "public_bool_array_parse")
    run_public_json_document(args, work / "public-json-integer-map-parse", "public_integer_map_parse")
    run_public_json_document(args, work / "public-json-string-map-parse", "public_string_map_parse")
    run_public_json_document(args, work / "public-json-nullable-string-map-parse", "public_nullable_string_map_parse")
    run_public_json_document(args, work / "public-json-nullable-integer-map-parse", "public_nullable_integer_map_parse")
    run_public_json_document(args, work / "public-json-nullable-object-parse", "public_nullable_object_parse")
    run_public_json_document(args, work / "public-json-nullable-value-parse", "public_nullable_value_parse")
    run_public_json_document(args, work / "public-json-nullable-value-array-parse", "public_nullable_value_array_parse")
    run_public_json_document(args, work / "public-json-nullable-scalars-parse", "public_nullable_scalars_parse")
    run_public_json_document(args, work / "public-json-dynamic-generic-parse", "public_dynamic_generic_parse")
    run_public_json_document(args, work / "public-json-value-array-parse", "public_value_array_parse")
    run_public_json_document(args, work / "public-json-value-array-record", "public_value_array_record")
    run_public_json_document(args, work / "public-json-value-array-record-decode", "public_value_array_record_decode")
    run_public_json_document(args, work / "public-json-dynamic-record-parse", "public_dynamic_record_parse")


def run_json_warm_record_controls(args, work):
    run_public_json_document(args, work / "public-json-generic-record-parse", "public_generic_record_parse")
    run_public_json_document(args, work / "public-json-string-map-record", "public_string_map_record")
    run_public_json_document(args, work / "public-json-record-decode", "public_record_decode")
    run_public_json_document(args, work / "public-json-nullable-record", "public_nullable_record_decode")
    run_public_json_document(args, work / "public-json-inline-field", "public_inline_json_record")
    run_public_json_document(args, work / "public-json-record-defaults", "public_record_defaults_decode")
    run_public_json_document(args, work / "public-json-record-path", "public_record_path_get")
    run_public_json_document(args, work / "invoke-live-nullable-record", "invoke_live_nullable_record")
    run_public_json_document(args, work / "public-json-require-record", "public_record_path_require")
    run_public_json_document(args, work / "public-json-parse-with-rest", "public_parse_with_rest")
    run_public_json_document(args, work / "public-json-field-defaults", "public_json_field_defaults")
    run_json_public_panic(args, work / "public-json-parse-with-rest-reject", "parse_with_rest_nested_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.UnknownField")
    run_json_public_panic(args, work / "public-json-rest-duplicate", "parse_with_rest_duplicate_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.DuplicateField")
    run_json_public_panic(args, work / "public-json-rest-range", "parse_with_rest_range_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.OutOfRange")


def run_json_warm_class_controls(args, work):
    run_public_json_document(args, work / "public-json-generic-class-parse", "public_generic_class_parse")
    run_public_json_document(args, work / "public-json-generic-class-default", "public_generic_class_default_policy")
    run_public_json_document(args, work / "public-json-generic-class-multihop", "public_generic_class_multihop")
    run_public_json_document(args, work / "public-json-derived-class-decode", "public_derived_class_decode")
    run_public_json_document(args, work / "public-json-derived-class-parse", "public_derived_class_parse")
    run_public_json_document(args, work / "public-json-derived-class-rest", "public_derived_class_parse_rest")
    run_public_json_document(args, work / "public-json-nested-class-decode", "public_nested_class_decode")
    run_public_json_document(args, work / "public-json-nested-class-parse", "public_nested_class_parse")
    run_public_json_document(args, work / "public-json-nested-class-rest", "public_nested_class_parse_rest")
    run_public_json_document(args, work / "public-json-nullable-class-decode", "public_nullable_class_decode")
    run_public_json_document(args, work / "public-json-nullable-class-parse", "public_nullable_class_parse")
    run_public_json_document(args, work / "public-json-nullable-class-rest", "public_nullable_class_parse_rest")
    run_json_public_panic(args, work / "public-json-derived-class-rest-range", "parse_with_rest_derived_class_range_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.OutOfRange")
    run_json_public_panic(args, work / "public-json-nested-class-rest-range", "parse_with_rest_nested_class_range_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.OutOfRange")
    run_json_public_panic(args, work / "public-json-nullable-class-rest-range", "parse_with_rest_nullable_class_range_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.OutOfRange")


def run_json_warm_class_default_controls(args, work):
    run_public_json_document(args, work / "public-json-nullable-class-default-decode", "public_nullable_class_default_decode")
    run_public_json_document(args, work / "public-json-readonly-f64-map-class", "public_readonly_f64_map_class")
    run_public_json_document(args, work / "public-json-readonly-f64-map-class-rest", "public_readonly_f64_map_class_rest")
    run_public_json_document(args, work / "public-json-readonly-bool-map-class-rest", "public_readonly_bool_map_class_rest")
    run_json_public_panic(args, work / "public-json-readonly-f64-map-class-rest-range",
                          "readonly_f64_map_class_rest_range_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.OutOfRange")
    run_public_json_document(args, work / "public-json-nullable-class-default-parse", "public_nullable_class_default_parse")
    run_public_json_document(args, work / "public-json-nullable-class-default-rest", "public_nullable_class_default_rest")
    run_json_public_panic(args, work / "public-json-nullable-class-default-rest-range",
                          "parse_with_rest_nullable_class_default_range_reject",
                          b"[Uncaught Panic] E0446: try! failed: ParseError.OutOfRange")


def run_json_warm_encode_controls(args, work):
    run_public_json_document(args, work / "public-json-encode", "public_dynamic_stringify")
    run_public_json_document(args, work / "public-json-typed-array-encode", "public_typed_array_encode")
    run_public_json_document(args, work / "public-json-typed-integer-map-encode", "public_typed_integer_map_encode")
    run_public_json_document(args, work / "public-json-typed-string-map-encode", "public_typed_string_map_encode")
    run_public_json_document(args, work / "public-json-tuple-encode", "public_tuple_encode")
    run_public_json_document(args, work / "public-json-rune-encode", "public_rune_encode")
    run_public_json_document(args, work / "public-json-union-encode", "public_union_encode")
    run_json_rune_range(args, work / "public-json-rune-range")


def run_json_warm_aggregate_encode_controls(args, work):
    run_public_json_document(args, work / "public-json-record-encode", "public_record_stringify")
    run_public_json_document(args, work / "public-json-unwrapped-record-encode", "public_unwrapped_record_encode")
    run_public_json_document(args, work / "public-json-nullable-record-encode", "public_nullable_record_encode")
    run_public_json_document(args, work / "public-json-nullable-parse-merge", "public_nullable_parse_merge")
    run_public_json_document(args, work / "public-json-merge", "public_merge_rest")
    run_json_public_panic(args, work / "public-json-merge-conflict", "merge_rest_conflict",
                          b"[Uncaught Panic] E0445: JSON.merge: rest conflicts with a declared top-level field")


def run_json_warm_write_controls(args, work):
    run_public_json_document(args, work / "public-json-path-edit", "public_path_edit")
    run_public_json_document(args, work / "public-json-array-path-edit", "public_array_path_edit")
    run_public_json_document(args, work / "public-json-class-path-edit", "public_class_path_edit")
    run_public_json_document(args, work / "public-json-class-object-path-edit", "public_class_object_path_edit")
    run_public_json_document(args, work / "public-json-struct-path-edit", "public_struct_path_edit")


def main():
    groups = {
        "root": run_root_controls,
        "record_map_calls": run_cold_record_map_calls,
        "ordinary_bool_map": lambda args, work: run_ordinary_scalar_map(args, work, "bool"),
        "ordinary_f64_map": lambda args, work: run_ordinary_scalar_map(args, work, "f64"),
        "json_read": run_json_read_controls,
        "json_read_require": run_json_read_require,
        "json_f64_matrix_path": run_json_f64_matrix_path,
        "json_bool_matrix_path": run_json_bool_matrix_path,
        "json_string_matrix": run_json_string_matrix,
        "json_read_required_classes": run_json_read_required_classes,
        "json_lexical_record_map": run_json_lexical_record_map,
        "json_generic_lexical_record_map": run_json_generic_lexical_record_map,
        "json_generic_lexical_nullable_record_map": run_json_generic_lexical_nullable_record_map,
        "json_nested_lexical_record_map": run_json_nested_lexical_record_map,
        "json_parse": run_json_parse_controls,
        "json_parse_with_rest": run_cold_json_parse_with_rest,
        "json_nested_array_parse": run_json_nested_array_parse,
        "json_lexical_scalar_map_array": run_json_lexical_scalar_map_array,
        "json_lexical_nested_array_field": run_json_lexical_nested_array_field,
        "json_indexed_nested_array_field": run_json_indexed_nested_array_field,
        "json_indexed_record_map_field": run_json_indexed_record_map_field,
        "json_indexed_float_map_field": run_json_indexed_float_map_field,
        "json_indexed_scalar_matrix_field": run_json_indexed_scalar_matrix_field,
        "json_throwing_callbacks": run_json_throwing_callback_controls,
        "json_generic_decode": run_json_generic_decode_controls,
        "json_generic_collections": run_json_generic_collection_controls,
        "json_float_map_parse": run_json_float_map_parse,
        "json_nullable_scalar_array_parse": run_json_nullable_scalar_array_parse,
        "json_class_array_parse": run_json_class_array_parse,
        "json_class_array_decode": run_json_class_array_decode,
        "json_class_array_path": run_json_class_array_path,
        "json_generic_nullable_materialized": run_json_generic_nullable_materialized_controls,
        "json_generic_optional_record_materialized": run_json_generic_optional_record_materialized,
        "json_generic_imported_record_materialized": run_json_generic_imported_record_materialized,
        "json_nullable_nominal_invoke": run_json_nullable_nominal_invoke_controls,
        "json_materialized_record_array": run_json_materialized_record_array_controls,
        "json_materialized_record_map": run_json_materialized_record_map,
        "json_materialized_bool_map": run_json_materialized_bool_map,
        "json_materialized_f64_map": run_json_materialized_f64_map,
        "json_generic_materialized_record_map": run_json_generic_materialized_record_map,
        "json_materialized_nested_array": run_json_materialized_nested_array_controls,
        "json_materialized_scalar_map_array": run_json_materialized_scalar_map_array,
        "json_materialized_nested_array_field": run_json_materialized_nested_array_field_controls,
        "json_generic_object_targets": run_json_generic_object_target_controls,
        "json_write": run_json_write_controls,
        "json_encode": run_json_encode_controls,
        "json_generic_encode": run_json_generic_encode_controls,
        "json_generic_union_encode": run_json_generic_union_encode,
        "json_generic_float_map_union_encode": run_json_generic_float_map_union_encode,
        "json_generic_text_integer_map_union_encode": run_json_generic_text_integer_map_union_encode,
        "json_generic_named_record_map_union_encode": run_json_generic_named_record_map_union_encode,
        "json_generic_named_record_union_encode": run_json_generic_named_record_union_encode,
        "json_generic_object_union_encode": run_json_generic_object_union_encode,
        "json_generic_numeric_array_union_encode": run_json_generic_numeric_array_union_encode,
        "json_generic_nested_array_union_encode": run_json_generic_nested_array_union_encode,
        "json_generic_nested_float_array_encode": run_json_generic_nested_float_array_encode,
        "json_generic_nested_bool_array_encode": run_json_generic_nested_bool_array_encode,
        "json_generic_record_encode": run_json_generic_record_encoding,
        "json_generic_class_encode": run_json_generic_class_encoding,
        "json_merge": run_json_merge_controls,
        "json_generic_merge": run_json_generic_merge_controls,
        "json_class": run_cold_json_derived_class,
        "json_class_forwarder": run_json_class_forwarder,
        "json_lexical_reader_authority": run_json_lexical_reader_authority,
        "json_named_struct_array": run_json_named_struct_array,
        "json_generic_rest": run_json_generic_rest,
        "json_generic_readonly_f64_map_class_rest": run_json_generic_readonly_f64_map_class_rest,
        "json_generic_readonly_bool_map_class_rest": run_json_generic_readonly_bool_map_class_rest,
        "json_generic_nullable_lexical": run_json_generic_nullable_lexical,
        "json_generic_record_array": run_json_generic_record_array,
        "json_generic_class_array": run_json_generic_class_array,
        "json_generic_lexical_class_array_fields": run_json_generic_lexical_class_array_fields,
        "json_generic_class_array_third_module": run_json_generic_class_array_third_module,
        "json_generic_class_array_materialized": run_json_generic_class_array_materialized,
        "json_generic_class_array_materialized_third_module": run_json_generic_class_array_materialized_third_module,
        "json_lexical_nested_record_array": run_json_lexical_nested_record_array,
        "json_lexical_scalar_matrix_fields": run_json_lexical_scalar_matrix_fields,
        "json_lexical_record_third_module": run_json_lexical_record_third_module,
        "json_generic_nested_integer_array": run_json_generic_nested_integer_array,
        "json_generic_nested_scalar_array": run_json_generic_nested_scalar_array,
        "json_generic_nullable_nested_integer_array": run_json_generic_nullable_nested_integer_array,
        "json_generic_materialized_nested_integer_array": run_json_generic_materialized_nested_integer_array,
        "json_generic_materialized_nested_scalar_array": run_json_generic_materialized_nested_scalar_array,
        "json_public": run_json_warm_controls,
        "json_public_parse": run_json_warm_parse_controls,
        "json_public_records": run_json_warm_record_controls,
        "json_public_classes": run_json_warm_class_controls,
        "json_public_class_defaults": run_json_warm_class_default_controls,
        "json_public_encode": run_json_warm_encode_controls,
        "json_public_aggregate_encode": run_json_warm_aggregate_encode_controls,
        "json_public_write": run_json_warm_write_controls,
    }
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--kind", choices=("msvc", "gnu"), required=True)
    parser.add_argument("--include", type=Path, required=True)
    parser.add_argument("--library", type=Path, nargs="+", required=True)
    parser.add_argument("--msvc-runtime", default="MultiThreaded")
    parser.add_argument("--source-root", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    add_native_sanitizers(parser)
    parser.add_argument("--group", choices=("all", *groups), default="all")
    parser.add_argument("--host-c-compile-timeout", type=int)
    args = parser.parse_args()
    require(OPTIMIZED_GROUPS <= groups.keys(), sorted(OPTIMIZED_GROUPS - groups.keys()))
    args.work.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=f"catalog-root-{args.group}-", dir=args.work)).resolve()
    for name in groups if args.group == "all" else (args.group,):
        args.optimize = name in OPTIMIZED_GROUPS
        groups[name](args, work)
    print(f"Catalog root execution controls passed in {work}")


if __name__ == "__main__":
    main()
