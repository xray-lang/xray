"""Exercise public LIR execution, ordinary native output and runtime relocation."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.lir_refusal import lowering_exit, require_refusal
from xraytest.artifacts import complete_native_artifacts
from xraytest.toolchain import install_native_runtime


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--runtime-library", type=Path, action="append")
    groups = parser.add_mutually_exclusive_group()
    groups.add_argument("--effects-only", action="store_true")
    groups.add_argument("--json-scalar-only", action="store_true")
    args = parser.parse_args()
    if not (args.effects_only or args.json_scalar_only or args.runtime_library):
        parser.error("--runtime-library is required for native command checks")
    binary, root = args.binary.resolve(), args.root.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="lir-cli-", dir=args.output.resolve()))
    fixtures = root / "tests/fixtures/lir_cli"
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    environment["PATH"] = str(binary.parent) + os.pathsep + environment.get("PATH", "")
    records = []
    sentinel = b"previous output\n"

    def run(name, command, expected):
        argv = list(map(str, command))
        started = time.perf_counter()
        child = subprocess.run(argv, cwd=work, env=environment, capture_output=True, timeout=30)
        record = {"name": name, "command": argv, "exit": child.returncode,
                  "seconds": time.perf_counter() - started}
        for stream, data in (("stdout", child.stdout), ("stderr", child.stderr)):
            path = work / (name + "." + stream)
            path.write_bytes(data)
            record[stream] = {"path": str(path), "sha256": hashlib.sha256(data).hexdigest()}
        records.append(record)
        (work / "result.json").write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
        assert child.returncode == expected, (name, child.returncode, child.stdout, child.stderr)
        return child

    def verify_nonescape():
        source_root = fixtures / "nonescape"
        accepted = ("local_alias", "conditional_alias", "local_capture", "forward",
                    "escaping_storage", "escaping_compose", "escaping_compose_import", "ref_replacement", "contextual_keyword",
                    "borrow_slice", "borrow_ref", "stored_collection_values", "method_values", "requirement_value",
                    "local_snapshot", "local_overwrite", "generic_function_tuple", "loop_capture_instance",
                    "local_nested_callback", "nested_cell_overwrite", "local_capture_write", "owned_scalar_capture",
                    "cfn_generic_collection", "cfn_view_lifetime", "ref_forward", "escaping_ref_write", "generator_owned_cell",
                    "generator_storable_cell", "hidden_fn_value_chain", "latent_capture_creation", "opaque_callback_pure",
                    "callback_entry_pure_chain", "callback_entry_scalar_cell", "late_cell_calls", "module_stored_callbacks",
                    "returned_environment_contract", "opaque_factory_contract",
                    "cleanup_const_pure", "cleanup_task_late",
                    # Fatal assertions have no continuation into older cleanups.
                    "cleanup_first_panic_branch", "cleanup_nested_first_panic",
                    "cleanup_lifo_real_panic_before_restore", "cleanup_registered_handler",
                    "cleanup_cell_unchanged",
                    "cleanup_cell_write_before_registration",
                    "cleanup_explicit_snapshot_before_change",
                    "cleanup_lifo_restore_then_read",
                    "cleanup_lifo_read_then_suspend",
                    "cleanup_snapshot_task_late", "cleanup_nested_restore", "cleanup_diamond_helper")
        for name in accepted:
            checked = run("nonescape-" + name, [binary, "check", source_root / (name + ".xr")], 0)
            assert not checked.stdout and not checked.stderr, name
        # These cleanup ports have independent VM/native stdout oracles in
        # their cases.json. Exercise Source admission before exit lowering.
        defer_root = fixtures / "invoke_defer" / "suspending"
        for name in ("suspend", "suspend_indirect", "dynamic_call", "indirect_callable",
                     "task_spawn", "task_spawn_indirect", "thread_spawn"):
            checked = run("suspending-defer-" + name, [binary, "check", defer_root / (name + ".xr")], 0)
            assert not checked.stdout and not checked.stderr, name
        checked = run("nonescape-functional-demo", [binary, "check", root / "demos/04-functional/functional.xr"], 0)
        assert not checked.stdout and not checked.stderr
        formatted = work / "nonescape-formatter-types.xr"
        shutil.copyfile(source_root / "formatter_nested_types.xr", formatted)
        run("nonescape-format-types", [binary, "fmt", formatted], 0)
        expected_format = source_root / "formatter_nested_types.fmt"
        assert formatted.read_text(encoding="utf-8") == expected_format.read_text(encoding="utf-8")
        checked = run("nonescape-check-formatted-types", [binary, "check", formatted], 0)
        assert not checked.stdout and not checked.stderr
        run("nonescape-format-types-idempotent", [binary, "fmt", "--check", formatted], 0)
        for golden in sorted(source_root.glob("*.expect.json")):
            expected = json.loads(golden.read_text(encoding="utf-8"))
            name = golden.name.removesuffix(".expect.json")
            source = source_root / (name + ".xr")
            destination = work / ("nonescape-" + name + ".c")
            destination.write_bytes(sentinel)
            for command in ("check", "run", "build"):
                options = ["--c-only", "-o", destination] if command == "build" else []
                rejected = run("nonescape-" + name + "-" + command,
                               [binary, command, source, *options], 1)
                first = rejected.stderr.decode("utf-8").splitlines()[0]
                pattern = re.escape(str(source)) + rf":{expected['line']}:[0-9]+: error: " + re.escape(expected["message"])
                assert not rejected.stdout and re.fullmatch(pattern, first), (name, command, first, expected)
            assert destination.read_bytes() == sentinel, name

    def verify_effects():
        source = fixtures / "suspend_report" / "instances.xr"
        executable = work / ("suspend-report.exe" if os.name == "nt" else "suspend-report")
        report = run("suspend-report-build",
                     [binary, "build", "--native", "-v", source, "-o", executable], 0)
        counts = re.search(rb"potentially_suspending=(\d+)/(\d+) synchronous=(\d+) "
                           rb"may_suspend=(\d+) unresolved=(\d+) unavailable=(\d+)\n", report.stderr)
        assert counts, report.stderr
        potential, total, synchronous, may, unresolved, missing = map(int, counts.groups())
        # Both concrete instances call a stored function parameter. The unused
        # await is a known suspension point in the pre-reachability report.
        assert (potential, may, unresolved, missing) == (3, 1, 2, 0), counts.groups()
        assert total == synchronous + potential and synchronous > 0, counts.groups()
        vm = run("suspend-report-vm", [binary, "run", source], 0)
        native = run("suspend-report-native", [executable], 0)
        assert vm.stdout == native.stdout == b"42\ntrue\n"
        assert not vm.stderr and not native.stderr

        verify_nonescape()
        effects = fixtures / "effects"
        for name in ("pure_recursive_import", "pure_import_go", "pure_scoped_go", "generic_stringable", "nosuspend_literal",
                     "root_const", "signature_throws", "signature_generic_try",
                     "closed_dispatch_pure", "closed_dispatch_reference",
                     "root_parameter_forward", "root_parameter_capture", "root_parameter_recursive",
                     "root_array_literal", "root_tuple_literal", "root_tuple_selected",
                     "cfn_signature", "cfn_reference", "cfn_indirect", "cfn_storable",
                     "root_generic_identity_pure", "root_generic_forward_pure", "root_open_callback_pure",
                     "root_generic_array_pure", "root_generic_tuple_pure",
                     "root_generic_scalar", "root_generic_generator", "defer_helper_pure", "defer_helper_suspend", "generator_defer_pure",
                     "nosuspend_helper_pure", "cfn_helper_pure", "compress_bound_receivers",
                     "tuple_call_result", "tuple_module_binding",
                     "class_field_named_function", "class_field_escaping_parameter"):
            checked = run(name + "-check", [binary, "check", effects / (name + ".xr")], 0)
            assert not checked.stdout and not checked.stderr, name

        access = fixtures / "access"
        # Objects whose member types cannot reach the borrowed element storage share a
        # call with a live view whatever their provenance.
        accepted_access = ("default_class_positive.xr", "imported_default/root.xr",
                           "imported_generic/root.xr", "imported_callable/root.xr",
                           "pure_recursive.xr", "primitive_equality.xr",
                           "latent_reference.xr", "immutable_scalar.xr", "bound_method_receiver.xr",
                           "default_class_borrowed_input.xr", "default_class_unknown.xr",
                           "default_class_opaque.xr", "default_class_native.xr",
                           "imported_ordinary/root.xr", "imported_receiver/root.xr",
                           "nominal_equality.xr", "string_equality.xr")
        for name in accepted_access:
            checked = run("access-" + name.replace("/", "-") + "-check",
                          [binary, "check", access / name], 0)
            assert not checked.stdout and not checked.stderr, name
        rejected_access = (
            ("bound_method_owner_conflict.xr", b"constructed XIR failed checking during view lifetime normalization "
             b"at function 1 block 0 instruction 1 (CALL_INDIRECT)"),
            ("default_class_existing_alias.xr", b"(ARRAY_SET)"),
            ("default_class_existing_alias_read.xr", b"(CALL_DEFAULT)"),
            ("default_class_wrong_type.xr", b"expression cannot satisfy its declared type"),
            ("imported_slot/root.xr", b"(CALL_DEFAULT)"),
            ("imported_receiver_slot/root.xr", b"(CALL)"),
            ("cleanup_hidden.xr", b"(CALL_DEFAULT)"),
            ("mutable_scalar.xr", b"(CALL_DEFAULT)"),
            ("immutable_reference.xr", b"(CALL_DEFAULT)"),
            ("aggregate_equality.xr", b"(CALL_DEFAULT)"),
            ("generic_equality.xr", b"(CALL_DEFAULT)"),
            ("access_before_nosuspend.xr", b"(ARRAY_SET)"),
            ("access_before_root.xr", b"(ARRAY_SET)"),
        )
        for name, diagnostic in rejected_access:
            for command in ("check", "run", "build"):
                destination = work / "access-refused.c"
                destination.write_bytes(sentinel)
                options = ["--c-only", "-o", destination] if command == "build" else []
                refused = run("access-" + name.replace("/", "-") + "-" + command,
                              [binary, command, access / name, *options], 1)
                assert not refused.stdout and diagnostic in refused.stderr, (name, command)
                assert destination.read_bytes() == sentinel, name

        stringable = (
            ("generic_stringable", b"42\nhello\n"),
            ("nominal_stringable", b"make\ndisplay\nPATCH\nmake\ndisplay\nbefore X-VENDOR after\nchild\n<child>\nresumed\n"),
        )
        for name, expected in stringable:
            source = effects / (name + ".xr")
            vm = run(name + "-vm", [binary, "run", source], 0)
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            run(name + "-build", [binary, "build", source, "-o", executable], 0)
            native = run(name + "-native", [executable], 0)
            assert vm.stdout == expected and not vm.stderr
            assert (native.stdout, native.stderr) == (vm.stdout, vm.stderr)

        checked = run("root-rest-captures-check",
                      [binary, "check", root / "tests/unit/xir/rest_values/values.xr"], 0)
        assert not checked.stdout and not checked.stderr, "root-rest-captures"

        rejected_effects = (
            ("nominal_stringable_requires_witness", b"value has no admitted builtin display"),
            ("nominal_stringable_no_suspend", b"declared no_suspend function may suspend"),
            ("cfn_reject_argument", b"CFn requires one function type"),
            ("cfn_reject_rest", b"variadic C callback type"),
            ("cfn_reject_throwing_type", b"CFn callbacks must not throw business errors"),
            ("cfn_reject_throwing_reference", b"CFn requires an exact nonthrowing function signature"),
            ("cfn_reject_anonymous", b"CFn requires a module-level noncapturing function declaration"),
            ("cfn_reject_nested", b"callable conversion may only weaken its outer execution contract"),
            ("cfn_reject_captured", b"callable conversion may only weaken its outer execution contract"),
            ("cfn_reject_fn_alias", b"callable conversion may only weaken its outer execution contract"),
            ("cfn_reject_signature", b"CFn requires an exact nonthrowing function signature"),
            ("cfn_reject_ordinary", b"callback argument requires exact shape and an admitted advertised bound"),
            ("cfn_reject_ordinary_assignment", b"callable conversion may only weaken its outer execution contract"),
            ("cfn_reject_suspend", b"declared no_suspend function may suspend"),
            ("nosuspend_helper_suspend", b"via invoke parameter `callback`"),
            ("cfn_helper_suspend", b"via invoke parameter `callback`"),
            ("nosuspend_await", b"declared no_suspend function may suspend"),
            ("nosuspend_iterator_parameter_nth", b"Reason nth (suspending operation)"),
            ("nosuspend_generator_nth", b"Reason nth (suspending operation)"),
            ("nosuspend_string_runes_timer", b"nth -> sleep (suspending operation)"),
            ("nosuspend_fixed_callable", b"declared no_suspend function may suspend"),
            ("nosuspend_chain", b"entry -> bridge -> leaf (suspending operation)"),
            ("nosuspend_callable_chain", b"forward (unqualified callable)"),
            ("nosuspend_chain_truncated", b"intermediate_function_with_a_long_name -> ..."),
            ("nosuspend_strengthen", b"qualified reference requires an explicit target promise"),
            ("closed_dispatch_suspend", b"declared no_suspend function may suspend"),
            ("closed_dispatch_erased", b"declared no_suspend function may suspend"),
            ("closed_dispatch_late_erased", b"declared no_suspend function may suspend"),
            ("root_mutable", b"GO target requires the current instance root execution"),
            ("root_cleanup", b"GO target requires the current instance root execution"),
            ("root_default", b"GO target requires the current instance root execution"),
            ("root_import", b"GO target requires the current instance root execution"),
            ("root_parameter_escape", b"GO target lacks proof for worker execution"),
            ("root_factory_alias", b"GO target lacks proof for worker execution"),
            ("root_factory_parameter", b"GO target lacks proof for worker execution"),
            ("root_factory_chain", b"GO target lacks proof for worker execution"),
            ("root_array_mutated", b"GO target lacks proof for worker execution"),
            ("root_tuple_rooted", b"GO target requires the current instance root execution"),
            ("root_callable_main_worker_rejected", b"GO target requires the current instance root execution"),
            ("root_callable_main_parameter_rejected", b"GO target requires the current instance root execution"),
            ("root_callable_main_erasure_rejected", b"a main function value requires a main function type"),
            ("root_callable_sendable_root_rejected", b"root execution effect exceeds its declared callable bound"),
            ("root_callable_sendable_array_rejected", b"root execution effect exceeds its declared callable bound"),
            ("root_callable_explicit_nosuspend_suspend_rejected", b"declared no_suspend function may suspend"),
            ("root_generic_identity", b"GO target requires the current instance root execution"),
            ("root_generic_forward", b"GO target requires the current instance root execution"),
            ("root_open_callback", b"GO target requires the current instance root execution"),
            ("root_generic_array", b"GO target requires the current instance root execution"),
            ("root_generic_tuple", b"GO target requires the current instance root execution"),
            ("redundant_root_apply", b"E0336: try body has no business-error source"),
            ("redundant_root_fixed", b"E0336: try body has no business-error source"),
            ("redundant_root_root", b"E0336: try body has no business-error source"),
            ("redundant_root_forward", b"E0336: try body has no business-error source"),
            ("redundant_root_capture_pure", b"E0336: try body has no business-error source"),
            ("redundant_root_capture_root", b"E0336: try body has no business-error source"),
            ("redundant_root_capture_fixed", b"E0336: try body has no business-error source"),
            ("signature_missing_try", b"E0331: escaping error exceeds the declared throws type"),
            ("signature_redundant_try", b"E0336: try expression has no business-error source"),
        )
        for name, diagnostic in rejected_effects:
            source = effects / (name + ".xr")
            destination = work / (name + ".c")
            destination.write_bytes(sentinel)
            for command in ("check", "run", "build"):
                options = ["--c-only", "-o", destination] if command == "build" else []
                refused = run(name + "-" + command, [binary, command, source, *options], 1)
                assert not refused.stdout and diagnostic in refused.stderr, (name, command)
            assert destination.read_bytes() == sentinel, name

        verify_nosuspend_declarations(effects)

        handlers = effects / "stdlib_connection_callbacks.xr"
        checked = run("stdlib-connection-callbacks-check", [binary, "check", handlers], 0)
        assert not checked.stdout and not checked.stderr

        source = effects / "root_callable_domains.xr"
        checked = run("root-callable-domains-check", [binary, "check", source], 0)
        assert not checked.stdout and not checked.stderr
        formatted = work / source.name
        shutil.copyfile(source, formatted)
        run("root-callable-domains-format", [binary, "fmt", formatted], 0)
        text = formatted.read_bytes()
        assert b"main nosuspend fn()" in text and b"sendable fn()" in text
        assert b"escaping main fn()" in text
        vm = run("root-callable-domains-vm", [binary, "run", formatted], 0)
        output = work / ("root-callable-domains.exe" if os.name == "nt" else "root-callable-domains")
        run("root-callable-domains-build", [binary, "build", formatted, "-o", output], 0)
        native = run("root-callable-domains-native", [output], 0)
        assert vm.stdout == native.stdout == b"42\n42\n3\n"
        assert not vm.stderr and not native.stderr

    def verify_nosuspend_declarations(effects):
        def require(entry, result, status, output):
            if result.returncode != status or result.stdout != output:
                raise AssertionError((entry, result.returncode, result.stdout, result.stderr))

        for name in ("nosuspend_decl_fixed_bounds", "nosuspend_decl_default_values",
                     "nosuspend_decl_cfn_explicit", "nosuspend_decl_requirement_pure",
                     "nosuspend_string_runes_nth"):
            source = effects / (name + ".xr")
            checked = run(name + "-check", [binary, "check", source], 0)
            require(name, checked, 0, b"")
            if checked.stderr:
                raise AssertionError((name, checked.stderr))

        for name, output in (("nosuspend_decl_fixed_bounds", b"7\n"),
                             ("nosuspend_decl_cfn_explicit", b"8\n"),
                             ("nosuspend_decl_requirement_pure", b"42\n43\n"),
                             ("nosuspend_string_runes_nth", "雪\n😀\n".encode("utf-8"))):
            source = effects / (name + ".xr")
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            interpreted = run(name + "-vm", [binary, "run", source], 0)
            run(name + "-build-native", [binary, "build", "--native", source, "-o", executable], 0)
            compiled = run(name + "-native", [executable], 0)
            for result in (interpreted, compiled):
                require(name, result, 0, output)
                if result.stderr:
                    raise AssertionError((name, result.stderr))

        promise_failure = b"declared no_suspend function may suspend"
        rejected = (
            ("nosuspend_decl_unused_await", 2, promise_failure, b"unused (suspending operation)"),
            ("nosuspend_decl_requirement_suspends", 6, promise_failure, b"sample (suspending operation)"),
            ("nosuspend_decl_requirement_unpromised", 8, promise_failure, b"read (unqualified callable)"),
            ("nosuspend_decl_unqualified_callback", 1, promise_failure, b"parameter `f` (unqualified callable)"),
            ("nosuspend_decl_erased_alias", 8, b"callable conversion may only weaken its outer execution contract"),
            ("nosuspend_decl_default_unqualified", 2, b"qualified reference requires an explicit target promise"),
            ("nosuspend_decl_cfn_before_bound", 4, b"qualified reference requires an explicit target promise"),
            ("nosuspend_decl_bound_before_cfn", 3, b"qualified reference requires an explicit target promise"),
            ("nosuspend_decl_default_suspends", 2, promise_failure, b"(suspending operation)"),
            ("nosuspend_decl_default_evaluation", 10, promise_failure, b"$argument_default", b"defaultCondition"),
        )
        for name, line, *diagnostics in rejected:
            source = effects / (name + ".xr")
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            for command, options in (("check", ()), ("run", ()),
                                     ("build", ("--native", "-o", executable))):
                denied = run(name + "-" + command, [binary, command, source, *options], 1)
                require(name, denied, 1, b"")
                first = denied.stderr.splitlines()[:1]
                prefix = f"{source}:{line}:".encode()
                if not first or not first[0].startswith(prefix) or any(
                    diagnostic not in first[0] for diagnostic in diagnostics
                ):
                    raise AssertionError((name, command, first, diagnostics))
            if executable.exists():
                raise AssertionError((name, "rejected source published native output"))

    def verify_json_scalar():
        json_fixtures = fixtures / "json_scalar"
        original = root / "tests/diff/cases/semantics/json/json_namespace_value_scalar_target.xr"
        optional = json_fixtures / "checked_optional_layers.xr"
        checked = run("json-checked_optional_layers-check", [binary, "check", optional], 0)
        assert checked.stdout == checked.stderr == b"", (checked.stdout, checked.stderr)
        json_cases = [(original, original.with_suffix(".xr.expected")), (optional, None)]
        for name in ("scalar_contract", "joins", "standalone_null", "shadow_class",
                     "public_inspection", "number_fits", "number_projection", "scalar_projection", "partial_global", "partial_string",
                     "comptime_inspection", "nullable_layers",
                     "scalar_array", "scalar_callable", "class_field", "class_field_inherited",
                     "owned_string_aggregate", "record_i64_array", "record_string_array",
                     "recursive_container", "class_field_recursive", "recursive_array_append", "recursive_map_local",
                     "object_iteration_snapshot",
                     "map_reads", "map_state_and_call", "map_state_edits", "map_snapshots", "map_records",
                     "invoke_owned_record", "invoke_dynamic_result", "decode_exact", "null_comparison", "enum_decode",
                     "enum_array_decode", "enum_encode", "invoke_owned_input",
                     "borrow_register_pressure", "optional_business_error", "invoke_borrowed_array",
                     "json_path_carrier", "public_record_parse", "invoke_live_record", "public_nested_record_parse",
                     "invoke_live_json_object", "public_loop_path_edit"):
            source = json_fixtures / (name + ".xr")
            json_cases.append((source, source.with_suffix(".out")))
        state = fixtures / "json_state" / "module_state.xr"
        json_cases.append((state, state.with_suffix(".out")))
        for source, oracle in json_cases:
            name = "json-" + source.stem
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            vm = run(name + "-vm", [binary, "run", source], 0)
            run(name + "-build", [binary, "build", "--native", source, "-o", executable], 0)
            native = run(name + "-native", [executable], 0)
            expected = oracle.read_bytes() if oracle is not None else b""
            assert vm.stdout == native.stdout == expected, (name, vm.stdout, native.stdout)
            assert vm.stderr == native.stderr == b"", (name, vm.stderr, native.stderr)

        missing = json_fixtures / "nullable_missing_unwrap.xr"
        image = work / ("json-nullable-missing" + (".exe" if os.name == "nt" else ""))
        vm = run("json-nullable-missing-vm", [binary, "run", missing], 1)
        run("json-nullable-missing-build", [binary, "build", "--native", missing, "-o", image], 0)
        native = run("json-nullable-missing-native", [image], 1)
        assert vm.stdout == native.stdout == b"", (vm.stdout, native.stdout)
        assert vm.stderr == native.stderr, (vm.stderr, native.stderr)
        assert vm.stderr.startswith(b"[Uncaught Panic] E0413: null value unwrapped at "), vm.stderr

        name = "json-scalar_array_bounds"
        source = json_fixtures / "scalar_array_bounds.xr"
        executable = work / (name + (".exe" if os.name == "nt" else ""))
        vm = run(name + "-vm", [binary, "run", source], 1)
        run(name + "-build", [binary, "build", "--native", source, "-o", executable], 0)
        native = run(name + "-native", [executable], 1)
        assert vm.stdout == native.stdout == b"", (name, vm.stdout, native.stdout)
        assert vm.stderr == native.stderr, (name, vm.stderr, native.stderr)
        assert vm.stderr == b"[Uncaught Panic] E0430: array index out of range: -1 (length 0)\n", (name, vm.stderr)

        for stem, expected, diagnostic in (
            ("map_missing_index", b"true\n", b"[Uncaught Panic] E0431:"),
            ("map_duplicate", b"", b'[Uncaught Panic] E0434: duplicate key "port" in Map literal'),
        ):
            name = "json-" + stem
            source = json_fixtures / (stem + ".xr")
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            vm = run(name + "-vm", [binary, "run", source], 1)
            run(name + "-build", [binary, "build", "--native", source, "-o", executable], 0)
            native = run(name + "-native", [executable], 1)
            assert vm.stdout == native.stdout == expected, (name, vm.stdout, native.stdout)
            assert vm.stderr == native.stderr and vm.stderr.startswith(diagnostic), (name, vm.stderr, native.stderr)

        exported = work / "comptime_json_value_export.xr"
        exported.write_text("const value = comptime JSON.value(1)\nprint(JSON.kindOf(value))\n", encoding="utf-8")
        for source, diagnostic in (
            (json_fixtures / "comptime_inspection_effect_reject.xr",
             b"comptime requires an admitted deterministic closed-value call closure"),
            (exported, b"comptime result must belong to an admitted closed value family"),
            (json_fixtures / "bad_mode_ref.xr", b"JSON.value requires one READ value and at most one type argument"),
            (json_fixtures / "public_inspection_ref_reject.xr", b"direct call arguments must use the declared READ contract"),
            (json_fixtures / "number_projection_static_reject.xr", b"numeric cast requires a concrete nonnullable numeric target"),
            (json_fixtures / "number_projection_type_reject.xr", b"expression cannot satisfy its declared type"),
            (json_fixtures / "scalar_projection_static_reject.xr", b"numeric cast requires a concrete nonnullable numeric target"),
            (json_fixtures / "class_field_immutable.xr", b"field access is not permitted"),
            (json_fixtures / "class_object_path_readonly.xr", b"field access is not permitted"),
            (json_fixtures / "nested_class_record_path_edit_reject.xr",
             b"nested JSON record edits require struct fields"),
            (json_fixtures / "class_object_path_private.xr", b"field access is not permitted"),
            (json_fixtures / "map_state_immutable.xr", b"value mutation requires a mutable named root"),
            (json_fixtures / "map_record_type_reject.xr", b"expression cannot satisfy its declared type"),
            (json_fixtures / "null_comparison_nonnullable_reject.xr",
             b"comparison with null requires a nullable operand"),
            (json_fixtures / "enum_decode_payload_reject.xr", b"JSON decoding target has no admitted decoder"),
            (json_fixtures / "enum_decode_private_reject.xr", b"import requires an exported declaration"),
            (json_fixtures / "enum_array_decode_payload_reject.xr", b"JSON decoding target has no admitted decoder"),
            (json_fixtures / "enum_encode_payload_reject.xr",
             b"JSON.value encoding for this argument type is not implemented"),
            (json_fixtures / "enum_encode_private_reject.xr",
             b"JSON enum conversion requires a visible declaration"),
            (json_fixtures / "invoke_record_type_reject.xr", b"expression cannot satisfy its declared type"),
            (json_fixtures / "invoke_move_array_reject.xr", b"INVOKE is not supported by LIR lowering yet"),
            (json_fixtures / "encode_unmarked_class_reject.xr", b"JSON encoding of a class requires @derive(JSON)"),
            (json_fixtures / "encode_derived_private_read_reject.xr", b"field access is not permitted"),
            (json_fixtures / "json_path_other_union_reject.xr", b"ARRAY_NEW is not supported by LIR lowering yet"),
            (json_fixtures / "contains_path_wrong_root.xr", b"JSON path requires a JSON.Value or JSON.Object root"),
            (json_fixtures / "get_path_type_reject.xr", b"JSON path target has no admitted decoder"),
            (json_fixtures / "loop_path_edit_active_cleanup_reject.xr",
             b":6:13: INVOKE is not supported by LIR lowering yet"),
            (fixtures / "json_state" / "immutable_rejected.xr", b"assignment requires a mutable binding"),
        ):
            name = "json-" + source.stem
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            lowering = source.stem in ("invoke_move_array_reject", "json_path_other_union_reject",
                                        "loop_path_edit_active_cleanup_reject")
            status = lowering_exit(binary) if lowering else 1
            vm = run(name + "-vm", [binary, "run", source], status)
            refused = run(name + "-build", [binary, "build", "--native", source, "-o", executable], status)
            if source.stem == "loop_path_edit_active_cleanup_reject":
                # The scoped JSON call still needs an unsupported Invoke
                # contract. Frontend admission and the exact site matter.
                checked = run(name + "-check", [binary, "check", source], 0)
                assert checked.stdout == checked.stderr == b"", checked
            if lowering:
                require_refusal(binary, "test_lir_cli_json_scalar/" + source.stem, source, diagnostic,
                                (vm, refused), (executable,))
                continue
            assert vm.stdout == refused.stdout == b"", (name, vm.stdout, refused.stdout)
            assert vm.stderr == refused.stderr, (name, vm.stderr, refused.stderr)
            diagnostics = vm.stderr.splitlines()
            assert diagnostics and diagnostics[0].endswith(diagnostic), (name, vm.stderr)
            assert not executable.exists(), executable

    if args.json_scalar_only:
        verify_json_scalar()
        complete_native_artifacts(work)
        print(f"{len(records)} JSON scalar checks passed")
        return

    if args.effects_only:
        verify_effects()
        print(f"{len(records)} public effect checks passed")
        return

    expected = {"hello": b"42\n", "call": b"42\n", "unicode": "你好\n".encode(),
                "f64": b"3.75\n", "instance_growth": b"1\n" * 8,
                "module_scalar_constants": b"1\n"}
    generated = {}
    scalar_types = ("i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64")
    capacity_cases = (
        ("many_generic_instances",
         "".join(f"fn genericFn{i}<T>()->i64{{return {i}}}\n" for i in range(16))
         + "".join(f"print(genericFn{i}<{kind}>())\n" for i in range(16) for kind in scalar_types),
         b"".join(f"{i}\n".encode() for i in range(16) for _ in scalar_types)),
        ("many_functions",
         "".join(f"fn capacityFn{i}()->i64{{return {i}}}\n" for i in range(1100))
         + "print(capacityFn1099())\n", b"1099\n"),
        ("many_blocks", "fn choose(value:i64)->i64{\n"
         + "".join(f"if(value=={i}){{return {i}}}\n" for i in range(2100))
         + "return -1\n}\nprint(choose(2099))\n", b"2099\n"),
    )
    for name, text, stdout in capacity_cases:
        source = work / (name + ".xr")
        source.write_text(text, encoding="utf-8", newline="\n")
        generated[name] = source
        expected[name] = stdout
    modules = work / "modules"
    modules.mkdir()
    for index in range(1025):
        (modules / f"module{index}.xr").write_text("\n", encoding="utf-8")
    entry = modules / "entry.xr"
    entry.write_text("".join(f'import "./module{i}" as capacityMod{i}\n' for i in range(1025))
                     + "print(1)\n", encoding="utf-8", newline="\n")
    generated["many_modules"] = entry
    expected["many_modules"] = b"1\n"
    for name, stdout in expected.items():
        source = generated.get(name, fixtures / (name + ".xr"))
        vm = run(name + "-vm", [binary, "run", source], 0)
        assert vm.stdout == stdout and not vm.stderr, name
        executable = work / (name + (".exe" if os.name == "nt" else ""))
        run(name + "-build", [binary, "build", source, "-o", executable], 0)
        native = run(name + "-native", [executable], 0)
        assert (native.stdout, native.stderr) == (vm.stdout, vm.stderr), name

    source = fixtures / "panic.xr"
    vm = run("panic-vm", [binary, "run", source], 1)
    executable = work / ("panic.exe" if os.name == "nt" else "panic")
    run("panic-build", [binary, "build", source, "-o", executable], 0)
    native = run("panic-native", [executable], 1)
    assert vm.stderr and (native.stdout, native.stderr) == (vm.stdout, vm.stderr)

    generated = work / "hello.c"
    run("c-only", [binary, "build", fixtures / "hello.xr", "--c-only", "-o", generated], 0)
    assert "int main(int argc, char **argv)" in generated.read_text(encoding="utf-8")
    for flag, path in (([], work / "protected.exe"), (["--c-only"], generated)):
        path.write_bytes(sentinel)
        run("invalid-" + path.suffix[1:],
            [binary, "build", fixtures / "invalid.xr", *flag, "-o", path], 1)
        assert path.read_bytes() == sentinel

    source = fixtures / "constant_div_zero.xr"
    executable = work / ("constant_div_zero.exe" if os.name == "nt" else "constant_div_zero")
    executable.write_bytes(sentinel)
    for command in ("check", "run", "build"):
        options = ["-o", executable] if command == "build" else []
        rejected = run("constant-div-zero-" + command, [binary, command, source, *options], 1)
        expected_error = f"{source}:1:24: error: division by zero in constant initializer"
        assert not rejected.stdout and rejected.stderr.decode("utf-8").splitlines() == [expected_error]
    assert executable.read_bytes() == sentinel

    source = fixtures / "constant_conversion_range.xr"
    vm = run("constant-conversion-vm", [binary, "run", source], 1)
    assert not vm.stdout and vm.stderr == b"[Uncaught Panic] E0422: numeric conversion is out of range\n"
    executable = work / ("constant_conversion_range.exe" if os.name == "nt" else "constant_conversion_range")
    run("constant-conversion-build", [binary, "build", source, "-o", executable], 0)
    native = run("constant-conversion-native", [executable], 1)
    assert (native.stdout, native.stderr) == (vm.stdout, vm.stderr)

    verify_effects()

    for command in ("repl", "dap"):
        refused = run("unavailable-" + command, [binary, command], 1)
        assert not refused.stdout and b"temporarily unavailable" in refused.stderr
    refused = run("test-usage", [binary, "test"], 2)
    assert not refused.stdout and b"requires at least one file or directory" in refused.stderr
    refused = run("unavailable-sandbox", [binary, "run", "--sandbox", fixtures / "hello.xr"], 1)
    assert not refused.stdout and b"temporarily unavailable" in refused.stderr
    probe = run("probe", [binary, "toolchain", "probe", "--json"], 0)
    assert json.loads(probe.stdout)["ready"] is True and not probe.stderr
    refused = run("unavailable-zig", [binary, "toolchain", "probe", "--provider", "zig", "--json"], 3)
    assert json.loads(refused.stdout)["ready"] is False
    assert b"temporarily unavailable" in refused.stderr

    prefix = work / "relocated with 空格"
    (prefix / "bin").mkdir(parents=True)
    relocated = prefix / "bin" / binary.name
    shutil.copy2(binary, relocated)
    for runtime in binary.parent.glob("clang_rt.*.dll"):
        shutil.copy2(runtime, relocated.parent / runtime.name)
    absent = run("relocated-missing-runtime",
                 [relocated, "build", fixtures / "hello.xr", "-o", work / "absent.exe"], 1)
    assert b"native runtime" in absent.stderr and not (work / "absent.exe").exists()
    assert len(args.runtime_library) == 1 and args.runtime_library[0].is_file(), args.runtime_library
    runtime = install_native_runtime(binary.parent, prefix, work)
    installed = runtime / args.runtime_library[0].name
    assert installed.is_file() and hashlib.sha256(installed.read_bytes()).digest() == hashlib.sha256(
        args.runtime_library[0].read_bytes()).digest(), (installed, args.runtime_library)
    array_header = runtime / "include/xray_native_array.h"
    hidden_header = array_header.with_suffix(".hidden")
    array_header.rename(hidden_header)
    try:
        absent = run("relocated-missing-array-header",
                     [relocated, "build", fixtures / "hello.xr", "-o", work / "absent-array.exe"], 1)
        assert b"native runtime inputs are unavailable" in absent.stderr
        assert not (work / "absent-array.exe").exists()
    finally:
        hidden_header.rename(array_header)
    executable = work / ("relocated.exe" if os.name == "nt" else "relocated")
    run("relocated-build", [relocated, "build", fixtures / "hello.xr", "-o", executable], 0)
    native = run("relocated-run", [executable], 0)
    assert native.stdout == b"42\n" and not native.stderr

    for name, header in (("set_values", "xray_native_set.h"),
                         ("push_capacity", "xray_native_array.h")):
        source = fixtures / "array_lower" / (name + ".xr")
        generated = work / ("relocated-" + name + ".c")
        run("relocated-" + name + "-emit", [relocated, "build", "-c", source, "-o", generated], 0)
        assert ('#include "' + header + '"').encode("ascii") in generated.read_bytes(), name
        product = work / ("relocated-" + name + executable.suffix)
        run("relocated-" + name + "-build", [relocated, "build", source, "-o", product], 0)
        executed = run("relocated-" + name + "-run", [product], 0)
        vm = run("relocated-" + name + "-vm", [relocated, "run", source], 0)
        assert executed.stdout == vm.stdout == source.with_suffix(".out").read_bytes(), name
        assert not executed.stderr and not vm.stderr, name

    complete_native_artifacts(work)
    print(f"{len(records)} public LIR command checks passed")


if __name__ == "__main__":
    main()
