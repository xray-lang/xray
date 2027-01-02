"""Run programs whose library comes from a checked package.

A package replaces the sources of the library: the driver reads it, compiles a program
against it, runs the bytecode and writes the C. The C of all programs is one executable,
which has to print what the bytecode did.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import Image, add_arguments, execute, own_main, shown, work_folder

# The generated C of each program, and what its bytecode ended with.
NATIVE: dict[str, tuple[str, tuple]] = {}


def require(condition, evidence):
    if not condition:
        raise RuntimeError(evidence)


def invoke(work, name, command, *, env=None):
    result = shown(execute(command, work, timeout=90, env=env))
    (work / f"{name}.txt").write_text(repr(result), encoding="utf-8")
    return result


def check_native_pair(args, work, generated, vm, expected):
    """The bytecode printed EXPECTED. The native program has to do the same after all are built."""
    require(vm == (0, expected, b"") and generated.is_file(), (vm, work))
    add_native(args, work, generated, vm)


def add_native(args, work, generated, vm):
    name = work.relative_to(args.run).as_posix().replace("/", "-")
    require(name not in NATIVE, name)
    NATIVE[name] = own_main(generated.read_text(encoding="ascii")), vm


def run_native(args):
    """Two routes to the same C are one program."""
    image, programs = Image(args, args.run, "programs"), {}
    for name, (text, _) in NATIVE.items():
        if text not in programs:
            programs[text] = name
            image.add(name, text, "")
    image.build(optimize=False)
    for name, (text, vm) in NATIVE.items():
        native = shown(image.run(programs[text], env=dict(os.environ, XRAY_BACKTRACE="0")))
        require(native == vm, (name, vm, native, args.run))


def run_case(args, work, fixtures, binding, root, expected, *, closure=None):
    work.mkdir()
    generated = work / "consumer.c"
    provider = fixtures / "provider"
    consumer = fixtures / "consumer"
    guest = [
        binding, provider, provider / "time/catalog_count.xr", consumer,
        consumer / "main.xr", root, generated, fixtures / "provider-input.xr",
    ]
    if closure:
        guest.append(closure)
    if expected is None:
        mismatch = (1, b"", b"Source status 1 at 1:1: E0502: module 'std/time/catalog_count' cannot be imported from here\n")
        for mode in ("vm", "native"):
            result = invoke(work, mode, [args.driver, mode, *guest])
            require(result == mismatch and not generated.exists(), (mode, result, work))
        return

    # The same lowered entry is emitted and run in the register VM.
    vm = invoke(work, "vm-and-emit", [args.driver, "both", *guest])
    check_native_pair(args, work, generated, vm, expected)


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
        require(not source.exists(), source)
        command = [args.driver, "cold-execute", root, packet, digest, consumer, consumer / f"{name}.xr"]
        vm = invoke(case, "vm-and-emit", [*command, generated, source, name],
                    env=dict(os.environ, XRAY_BACKTRACE="0"))
        require(vm == expected and generated.is_file(), (vm, case))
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
        add_native(args, case, generated, vm)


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
    require(not source.exists(), source)
    vm = invoke(work, "vm-and-emit", [*prefix, consumer / "success.xr", generated, "both"])
    expected = b"-9223372036854775808\n18446744073709551615\n-0.0\n1.25\ntrue\n12\n"
    check_native_pair(args, work, generated, vm, expected)

    rejected = work / "rejected.c"
    results = [invoke(work, f"reject-{mode}", [*prefix, consumer / "wrong-type.xr", rejected, mode])
               for mode in ("vm", "native")]
    mismatch = b"Source status 3 at 3:21: E0352: this value has another type than this place needs: `string` instead of `i64`\n"
    require(results == [(1, b"", mismatch)] * 2, (results, work))
    require(not rejected.exists() and not source.exists(), work)


def produce_cold_packet(args, work, root, provider, *, mode="cold-produce", env=None):
    packet, digest = work / "provider.checked", work / "provider.sha256"
    result = invoke(work, "produce", [args.driver, mode, root, provider, packet], env=env)
    require(result == (0, b"", b"") and packet.is_file(), (result, work))
    digest.write_bytes(hashlib.sha256(packet.read_bytes()).digest())
    return packet, digest


def run_cold_pair(args, work, mode, root, packet, digest, consumer, expected, *, env=None):
    work.mkdir()
    generated = work / "consumer.c"
    vm = invoke(work, "vm-and-emit", [args.driver, mode, root, packet, digest, consumer.parent,
                consumer, generated, "both"], env=env)
    check_native_pair(args, work, generated, vm, expected)


def run_warm_ctfe_pair(args, warm, root, provider, consumer, expected):
    warm.mkdir()
    generated = warm / "consumer.c"
    vm = invoke(warm, "vm-and-emit", [args.driver, "both", "disk", root, provider,
                consumer.parent, consumer, root, generated, provider])
    check_native_pair(args, warm, generated, vm, expected)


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
        ("reached_effect", b"Source status 3 at 6:15: `comptime` cannot run this: it only computes from values known while compiling\n"),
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
        ("division", b"Source status 3 at 3:39: comptime division by zero\n"),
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
    for name, consumer, expected in (
        ("provider", "consumer", b"42\n-1\nalpha\nmissing\ntrue\nfalse\n"),
        ("carriers-provider", "carriers-consumer", b"false\ntrue\n2\n1\ntrue\n3\ntrue\n"),
    ):
        case = work / f"cold-map-{name}"
        root = case / "stdlib"
        provider = root / "time/plain_map.xr"
        provider.parent.mkdir(parents=True)
        shutil.copyfile(fixtures / f"{name}.xr", provider)
        packet, digest = produce_cold_packet(args, case, root, provider)
        provider.rename(case / "removed-provider.xr")
        require(not provider.exists(), provider)
        run_cold_pair(args, case / "execute", "cold-map", root, packet, digest,
                      fixtures / f"{consumer}.xr", expected)
        require(not provider.exists(), provider)


def run_cold_arithmetic(args, work, fixtures):
    fixtures /= "cold_arithmetic"
    case = work / "cold-arithmetic"
    root = case / "stdlib"
    provider = root / "time/plain_map.xr"
    provider.parent.mkdir(parents=True)
    shutil.copyfile(fixtures / "provider.xr", provider)
    consumer = fixtures / "consumer.xr"
    expected = b"-7 5\n21 22 14\n8\n"
    run_warm_ctfe_pair(args, case / "warm", root, provider, consumer, expected)
    packet, digest = produce_cold_packet(args, case, root, provider)
    provider.rename(case / "removed-provider.xr")
    run_cold_pair(args, case / "cold", "cold-map", root, packet, digest, consumer, expected)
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


def stage_json_package(args, case, sources=()):
    """Check the JSON library and SOURCES, a sequence of (path, name), into one
    package. Only that package can then provide the library's declarations."""
    root = case / "stdlib"
    owners = ("json", "prelude")
    for owner in owners:
        shutil.copytree(args.source_root / "stdlib" / owner, root / owner)
    namespace = root / "json"
    for source, name in sources:
        shutil.copyfile(source, namespace / name)
    imports = []
    for module in sorted(namespace.glob("*.xr")):
        text = module.read_bytes()
        exported = re.findall(rb"^export (?:\w+ )*?(?:fn|enum|struct|class|const) (\w+)", text, re.M)
        names = [b"%s as M%dN%d" % (name, len(imports), index) for index, name in enumerate(dict.fromkeys(exported))]
        imports.append(b'import %s"./%s"\n' % (b"{%s} from " % b", ".join(names) if names else b"", module.stem.encode()))
    entry = namespace / "whole-package.xr"
    entry.write_bytes(b"".join(imports))
    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, case, root, entry, mode="cold-produce-json", env=env)
    for owner in owners:
        (root / owner).rename(case / f"removed-{owner}")
    namespace.mkdir()
    return root, packet, digest, env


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
    expected = b"make\nchild\nmake\n<child>\nrecord\nchild child\nchild\nlocal local\nlocal\n"
    run_warm_ctfe_pair(args, case / "warm", root, provider, consumer, expected)

    env = dict(os.environ, XRAY_STDLIB_PATH=str(root))
    packet, digest = produce_cold_packet(args, case, root, provider, env=env)
    namespace.rename(case / "removed-time")
    namespace.mkdir()
    require(not list(root.rglob("*.xr")) and not (root / "prelude").exists(), root)
    cold_consumer = namespace / consumer.name
    shutil.copyfile(consumer, cold_consumer)
    run_cold_pair(args, case / "cold", "cold-stringable", root, packet, digest, cold_consumer, expected, env=env)

    for name, message in (
        ("consumer_no_witness", b"a value of this type cannot be shown as text"),
        ("consumer_nonsuspending", b"`narrow` -> `slowly` -> `sleep` -> `__sleep`, which may suspend"),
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
    run_cold_arithmetic(args, work, fixtures)
    run_cold_record_map_calls(args, work)
    for family in ("bool", "f64"):
        run_cold_scalar_map(args, work / f"{family}-map", family)


def run_cold_scalar_map(args, work, family):
    fixtures = args.source_root / "tests/fixtures/lir_catalog_root" / f"cold_{family}_map"
    expected = (fixtures / "consumer.out").read_bytes()
    cold = work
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


# The programs that read, write and edit JSON are ordinary cases of json_scalar and
# json_forwarder. These run once more with a library that exists only as a package.
PACKAGED = {
    "json_scalar": ("public_dynamic_parse", "public_class_path_edit", "public_record_path_require",
                    "public_parse_with_rest", "public_deep_scalar_array", "public_merge_rest", "public_union_encode",
                    "public_generic_class_encode", "public_indexed_record_map_field",
                    "refuse_generic_unbounded", "refuse_record_private_read"),
    "json_forwarder": ("derived_class_main", "derived_class_nullable_default", "derived_class_with_rest",
                       "class_array_third_module_consumer", "class_array_generic_consumer"),
}
PACKAGED_NATIVE = {"public_parse_with_rest", "public_generic_class_encode", "derived_class_main"}


def run_json_package(args, work):
    """Programs find the JSON library, and the generic readers that use it, in one package."""
    folders = args.source_root / "tests/fixtures/lir_cli"
    programs, providers = {}, {}
    for folder, names in PACKAGED.items():
        stated = json.loads((folders / folder / "cases.json").read_text(encoding="utf-8"))
        for name in names:
            source = folders / folder / f"{name}.xr"
            programs[source] = stated[name]
            waiting = [source]
            while waiting:
                for module in re.findall(r'^import .*"\./(\w+)"', waiting.pop().read_text(encoding="utf-8"), re.M):
                    path = folders / folder / f"{module}.xr"
                    if path not in providers:
                        providers[path] = path.name
                        waiting.append(path)
    root, packet, digest, env = stage_json_package(args, work, providers.items())
    for source, stated in programs.items():
        consumer = root / "json" / source.name
        shutil.copyfile(source, consumer)
        require(set(root.rglob("*.xr")) == {consumer}, root)
        case = work / source.stem
        case.mkdir()
        generated = case / "consumer.c"
        result = invoke(case, "vm-and-emit", [args.driver, "cold-json", root, packet, digest,
                        root / "json", consumer, generated, "both"], env=env)
        if "source_error" in stated:
            message = stated["source_error"].partition(": error: ")[2].encode("utf-8")
            require(result[:2] == (1, b"") and result[2].rstrip().endswith(message) and not generated.exists(),
                    (result, case))
        elif source.stem in PACKAGED_NATIVE:
            check_native_pair(args, case, generated, result, stated["stdout"].encode("utf-8"))
        else:
            require(result == (0, stated["stdout"].encode("utf-8"), b"") and generated.is_file(), (result, case))
        consumer.unlink()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    args.run = work_folder(args).resolve()
    groups = {"root": run_root_controls, "json": run_json_package}

    def run_group(name):
        (args.run / name).mkdir()
        groups[name](args, args.run / name)

    with ThreadPoolExecutor(2) as pool:
        list(pool.map(run_group, groups))
    run_native(args)
    print(f"{len(NATIVE)} programs run with a library that is a package")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
