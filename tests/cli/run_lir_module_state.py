"""Check execution-owned module values through the public VM and native CLI."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.lir_refusal import lowering_exit, require_refusal
from xraytest.artifacts import complete_native_artifacts


# A read of a module value whose initializer has not run is a panic (spec 11.6).
UNINITIALIZED = b"[Uncaught Panic] E0505: module value read before its initializer ran\n"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    binary, root = args.binary.resolve(), args.root.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="module-state-", dir=args.output.resolve()))
    fixtures = root / "tests/fixtures/lir_cli"
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    records = []

    def run(name: str, argv: list[str], expected_exit: int) -> subprocess.CompletedProcess:
        result = subprocess.run(argv, env=environment, cwd=work, capture_output=True, timeout=30)
        record = {"name": name, "argv": argv, "exit": result.returncode}
        for key in ("stdout", "stderr"):
            data = getattr(result, key)
            path = work / (name + "." + key)
            path.write_bytes(data)
            record[key] = {"path": str(path), "sha256": hashlib.sha256(data).hexdigest()}
        records.append(record)
        (work / "result.json").write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
        assert result.returncode == expected_exit, (name, result.returncode, result.stdout, result.stderr)
        return result

    for name in ("module_state_mixed", "module_state_branch", "module_state_initializers", "module_state_array_borrow",
                 "module_state_acyclic_class", "module_state_class_array", "module_state_inherited_class",
                 "module_state_class_nested_owners", "module_state_unit_enum", "module_state_enum_array",
                 "module_state_scalar_enum", "module_state_scalar_union", "module_state_scalar_reload",
                 "module_state_channel_pair", "module_state_optional_group", "module_state_rune", "module_state_unit",
                 "module_state_json_nested_arrays", "module_state_nullable_array_elements",
                 "module_state_byte_sender_array", "module_state_unrelated_main_slot", "module_state_restricted_main_slot",
                 "module_state_string_sender_array_push", "module_state_string_map",
                 "module_state_unpublished", "module_state_unpublished_cycle",
                 "module_state_unpublished_const", "module_state_unpublished_array"):
        source = fixtures / (name + ".xr")
        negative = name.startswith("module_state_unpublished") or name == "module_state_restricted_main_slot"
        expected_exit = 1 if negative else 0
        expected = b"" if negative else source.with_suffix(".out").read_bytes()
        executable = work / (name + (".exe" if os.name == "nt" else ""))
        for repeat in range(2):
            vm = run(f"{name}-vm-{repeat}", [str(binary), "run", str(source)], expected_exit)
            assert vm.stdout == expected, (name, vm.stdout, expected)
            if negative:
                assert vm.stderr == UNINITIALIZED, (name, vm.stderr)
            else:
                assert not vm.stderr, (name, vm.stderr)
        run(name + "-build", [str(binary), "build", str(source), "-o", str(executable)], 0)
        for repeat in range(2):
            native = run(f"{name}-native-{repeat}", [str(executable)], expected_exit)
            assert native.stdout == expected, (name, native.stdout, expected)
            if negative:
                assert native.stderr == UNINITIALIZED, (name, native.stderr)
            else:
                assert not native.stderr, (name, native.stderr)

    source = fixtures / "module_initializer_enum_error.xr"
    executable = work / ("enum_error.exe" if os.name == "nt" else "enum_error")
    vm = run("module_enum_error_vm", [str(binary), "run", str(source)], 1)
    run("module_enum_error_build", [str(binary), "build", "--native", str(source), "-o", str(executable)], 0)
    native = run("module_enum_error_native", [str(executable)], 1)
    assert vm.stdout == native.stdout == b"42\n"
    assert vm.stderr == native.stderr == b'[Uncaught Error] Failure.Unsupported(WireVersion.Http2, "request")\n'

    missing_key = fixtures / "module_state_string_map_missing.xr"
    missing_output = work / ("missing_key.exe" if os.name == "nt" else "missing_key")
    vm = run("map_missing_key_vm", [str(binary), "run", str(missing_key)], 1)
    run("map_missing_key_build", [str(binary), "build", "--native", str(missing_key), "-o", str(missing_output)], 0)
    native = run("map_missing_key_native", [str(missing_output)], 1)
    assert vm.stdout == native.stdout == b"" and vm.stderr == native.stderr
    assert b"E0431: uncaught panic" in vm.stderr, vm.stderr

    wrong_type = fixtures / "module_state_unit_enum_wrong_type.xr"
    wrong_output = work / ("wrong_enum.exe" if os.name == "nt" else "wrong_enum")
    vm = run("module_enum_wrong_type_vm", [str(binary), "run", str(wrong_type)], 1)
    native = run("module_enum_wrong_type_build",
                 [str(binary), "build", "--native", str(wrong_type), "-o", str(wrong_output)], 1)
    assert vm.stdout == native.stdout == b"" and vm.stderr == native.stderr
    assert b"expression cannot satisfy its declared type" in vm.stderr, vm.stderr
    assert not wrong_output.exists()

    for name, diagnostic in (
        ("module_state_scalar_enum_wrong_type", b"expression cannot satisfy its declared type"),
        ("module_initializer_enum_error_wrong_type", b"expression cannot satisfy its declared type"),
        ("module_state_byte_sender_worker", b"GO target requires the current instance root execution"),
        ("module_state_byte_sender_borrow", b"mutable borrow of module byte-sender array"),
    ):
        source = fixtures / (name + ".xr")
        executable = work / (name + (".exe" if os.name == "nt" else ""))
        lowering = name == "module_state_byte_sender_borrow"
        status = lowering_exit(binary) if lowering else 1
        vm = run(name + "-vm", [str(binary), "run", str(source)], status)
        native = run(name + "-build", [str(binary), "build", "--native", str(source), "-o", str(executable)], status)
        if lowering:
            require_refusal(binary, "test_lir_cli_module_state/byte-sender", source, diagnostic,
                            (vm, native), (executable,))
        assert vm.stdout == native.stdout == b"" and vm.stderr == native.stderr and diagnostic in vm.stderr
        assert not executable.exists()

    for path, expected in (
        ("match/adt_enum_nonpayload_variant.xr", b"circle:3\nsquare:4\npoint\nunknown\n9\n-1\n-2\n-2\ntrue\n"),
        ("semantics/oop/enum_namespace_ctor_with_nullable.xr", b"true\n5\n7\n7\n-1\n"),
    ):
        original = root / "tests/diff/cases" / path
        name = original.stem
        output = work / (name + (".exe" if os.name == "nt" else ""))
        vm = run(name + "_vm", [str(binary), "run", str(original)], 0)
        run(name + "_build", [str(binary), "build", "--native", str(original), "-o", str(output)], 0)
        native = run(name + "_native", [str(output)], 0)
        assert vm.stdout == native.stdout == expected, (name, vm.stdout, native.stdout)
        assert vm.stderr == native.stderr == b"", (name, vm.stderr, native.stderr)

    oracle_path = root / "tests/unit/xir/legacy_consumers/product_driver_cases.json"
    oracle_rows = json.loads(oracle_path.read_text(encoding="utf-8"))["cases"]
    oracle = next(row for row in oracle_rows if row["id"] == "complete_original_text_range_interpolation_display_shapes")
    original = root / oracle["source"]
    source_bytes = original.read_bytes().replace(b"\r\n", b"\n")
    assert hashlib.sha256(source_bytes).hexdigest() == oracle["source_lf_sha256"]
    frozen_output = work / ("enum_interpolation.exe" if os.name == "nt" else "enum_interpolation")
    vm = run("module_enum_original_vm", [str(binary), "run", str(original)], oracle["expected_exit_code"])
    run("module_enum_original_build", [str(binary), "build", "--native", str(original), "-o", str(frozen_output)], 0)
    native = run("module_enum_original_native", [str(frozen_output)], oracle["expected_exit_code"])
    assert vm.stdout == native.stdout == oracle["stdout_utf8"].encode("utf-8"), (vm.stdout, native.stdout)
    assert vm.stderr == native.stderr == oracle["stderr_utf8"].encode("utf-8"), (vm.stderr, native.stderr)

    order_fixtures = fixtures / "module_init_order"
    source = order_fixtures / "positive" / "main.xr"
    expected = source.with_suffix(".out").read_text(encoding="ascii").encode("ascii")
    executable = work / ("module_order.exe" if os.name == "nt" else "module_order")
    for mode, argv in (
        ("vm", [str(binary), "run", str(source)]),
        ("build", [str(binary), "build", str(source), "-o", str(executable)]),
        ("native", [str(executable)]),
    ):
        result = run("module_order-" + mode, argv, 0)
        assert not result.stderr, (mode, result.stderr)
        if mode != "build":
            assert result.stdout == expected, (mode, result.stdout, expected)

    source = order_fixtures / "cycle" / "main.xr"
    executable = work / ("module_cycle.exe" if os.name == "nt" else "module_cycle")
    for mode in ("check", "run", "build"):
        argv = [str(binary), mode, str(source)]
        if mode == "build":
            argv += ["-o", str(executable)]
        refused = run("module_cycle-" + mode, argv, 1)
        assert refused.stdout == b"" and b"module graph ordering failed" in refused.stderr, (
            mode, refused.stdout, refused.stderr
        )
        assert not executable.exists()

    complete_native_artifacts(work)
    print(f"{len(records)} module-state commands passed")


if __name__ == "__main__":
    main()
