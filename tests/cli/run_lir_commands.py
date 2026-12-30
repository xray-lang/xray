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
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest.proc import scaled_timeout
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
    work = attempt_folder("lir-cli-", args.output.resolve())
    fixtures = root / "tests/fixtures/lir_cli"
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    environment["PATH"] = str(binary.parent) + os.pathsep + environment.get("PATH", "")
    records = []
    sentinel = b"previous output\n"

    def run(name, command, expected):
        argv = list(map(str, command))
        started = time.perf_counter()
        child = subprocess.run(argv, cwd=work, env=environment, capture_output=True,
                               timeout=scaled_timeout(30))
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
                    "escaping_storage", "escaping_compose", "escaping_compose_import", "ref_replacement", "ref_written_nosuspend",
                    "contextual_keyword",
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
                     "root_array_literal", "root_tuple_literal",
                     "cfn_signature", "cfn_reference", "cfn_indirect", "cfn_storable",
                     "root_generic_identity_pure", "root_generic_forward_pure", "root_open_callback_pure",
                     "root_default_callback", "root_default_callback_identity", "root_default_callback_invoke",
                     "root_default_callback_nested", "root_default_callback_throws",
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
                           "nominal_equality.xr", "string_equality.xr",
                           # Only a caller can lend a view of the object that it also passes.
                           "bound_method_owner_parameter.xr", "imported_receiver_slot/root.xr")
        for name in accepted_access:
            checked = run("access-" + name.replace("/", "-") + "-check",
                          [binary, "check", access / name], 0)
            assert not checked.stdout and not checked.stderr, name
        rejected_access = (
            ("default_class_existing_alias.xr", b":5:48: error: E0382: this use conflicts with a view, a reference or a capture that is still in use"),
            ("default_class_existing_alias_read.xr", b":5:48: error: E0382: this use conflicts with a view, a reference or a capture that is still in use"),
            ("default_class_wrong_type.xr", b"E0352: this value has another type than this place needs"),
            ("imported_slot/root.xr", b":2:82: error: E0382: this use conflicts with a view, a reference or a capture that is still in use"),
            ("cleanup_hidden.xr", b":5:82: error: E0382: this use conflicts with a view, a reference or a capture that is still in use"),
            ("mutable_scalar.xr", b":4:82: error: E0382: this use conflicts with a view, a reference or a capture that is still in use"),
            ("immutable_reference.xr", b":4:82: error: E0382: this use conflicts with a view, a reference or a capture that is still in use"),
            ("aggregate_equality.xr", b":4:82: error: E0382: this use conflicts with a view, a reference or a capture that is still in use"),
            ("generic_equality.xr", b":5:82: error: E0382: this use conflicts with a view, a reference or a capture that is still in use"),
            ("access_before_nosuspend.xr", b":5:48: error: E0382: this use conflicts with a view, a reference or a capture that is still in use"),
            ("access_before_root.xr", b":5:48: error: E0382: this use conflicts with a view, a reference or a capture that is still in use"),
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

        executed_effects = (
            ("root_default_callback", b"42\n"),
            ("root_default_callback_identity", b"42\n"),
            ("root_default_callback_invoke", b"126\n"),
            ("root_default_callback_nested", b"84\n"),
            ("root_default_callback_throws", b"107\n17\n31\n"),
            ("generic_stringable", b"42\nhello\n"),
            ("nominal_stringable", b"make\ndisplay\nPATCH\nmake\ndisplay\nbefore X-VENDOR after\nchild\n<child>\nresumed\n"),
        )
        for name, expected in executed_effects:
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
            ("nominal_stringable_requires_witness", b"a value of this type cannot be shown as text"),
            ("nominal_stringable_no_suspend", b":11:36: error: a nosuspend function must not suspend: `convert` -> `toString` -> `sleep` -> `__sleep`, which may suspend"),
            ("native_declaration_rejected", b"@native declares only functions of the standard library"),
            ("cfn_reject_argument", b"CFn requires one function type"),
            ("cfn_reject_rest", b"variadic C callback type"),
            ("cfn_reject_throwing_type", b"CFn callbacks must not throw business errors"),
            ("cfn_reject_throwing_reference", b"a CFn needs a function with its signature that cannot throw"),
            ("cfn_reject_anonymous", b"a CFn value is a function that a module declares, so it captures nothing"),
            ("cfn_reject_nested", b"a CFn and a function are different types"),
            ("cfn_reject_captured", b"a CFn and a function are different types"),
            ("cfn_reject_fn_alias", b"a CFn and a function are different types"),
            ("cfn_reject_signature", b"a CFn needs a function with its signature that cannot throw"),
            ("cfn_reject_ordinary", b"a CFn and a function are different types"),
            ("cfn_reject_ordinary_assignment", b"a CFn and a function are different types"),
            ("cfn_reject_suspend", b":2:24: error: a nosuspend function must not suspend: `callback`, which may suspend"),
            ("nosuspend_helper_suspend", b":4:54: error: a nosuspend function must not suspend: the closure at line 4 -> parameter `callback` of `invoke` -> `suspending`, which may suspend"),
            ("cfn_helper_suspend", b":4:24: error: a nosuspend function must not suspend: `callback` -> parameter `callback` of `invoke` -> `suspending`, which may suspend"),
            ("nosuspend_await", b":3:30: error: a nosuspend function must not suspend: the closure at line 3, which may suspend"),
            ("nosuspend_iterator_parameter_nth", b"`nth`, which may suspend"),
            ("nosuspend_generator_nth", b"`nth`, which may suspend"),
            ("nosuspend_cursor_rebound_generator", b"`rebound`, which may suspend"),
            ("nosuspend_cursor_captured_write", b"`captured`, which may suspend"),
            ("nosuspend_cursor_ref_write", b"`lent`, which may suspend"),
            ("nosuspend_cursor_module_slot", b"`stored`, which may suspend"),
            ("nosuspend_string_runes_timer", b"`nth` -> `sleep` -> `__sleep`, which may suspend"),
            ("nosuspend_fixed_callable", b":2:39: error: a nosuspend function must not suspend: the closure at line 2 -> parameter `callback` of the closure at line 2, which calls a function value that may suspend"),
            ("nosuspend_chain", b"`entry` -> `bridge` -> `leaf`, which may suspend"),
            ("nosuspend_callable_chain", b"`forward`, which calls a function value that may suspend"),
            ("nosuspend_chain_truncated", b"`third_function_with_a_long_name_that_fills_the_report` -> ..."),
            ("nosuspend_strengthen", b"this function does not declare the promise its use here needs"),
            ("closed_dispatch_suspend", b":15:9: error: a nosuspend function must not suspend: the closure at line 14 -> `value`, which may suspend"),
            ("closed_dispatch_erased", b":14:9: error: a nosuspend function must not suspend: the closure at line 12, which calls a function value that may suspend"),
            ("closed_dispatch_late_erased", b":15:9: error: a nosuspend function must not suspend: the closure at line 12, which calls a function value that may suspend"),
            ("root_mutable", ":4:12: error: E0363: a task cannot capture the `var` `state` (relay → leaf → state); pass its value as an argument".encode()),
            ("root_cleanup", b":3:12: error: E0363: a task cannot capture the `var` `state`; pass its value as an argument"),
            ("root_default", ":4:12: error: E0363: a task cannot capture the `var` `state` (worker → helper → state); pass its value as an argument".encode()),
            ("root_default_named", ":5:14: error: E0363: a task cannot capture the `var` `state` (worker → add → read → state); pass its value as an argument".encode()),
            ("root_default_early", ":2:17: error: E0372: this uses `state` before it has a value (read → state); line 3 gives it one".encode()),
            ("root_default_callback_capture", ":5:14: error: E0363: a task cannot capture the `var` `state` (worker → apply → a closure → read → state); pass its value as an argument".encode()),
            ("root_default_callback_fixed", b":4:7: error: `go` cannot start this function: what it runs is not known, and it may use variables of the main program"),
            ("root_default_callback_fixed_local", b":6:7: error: `go` cannot start this function: what it runs is not known, and it may use variables of the main program"),
            ("root_default_callback_nested_annotation", b":9:7: error: `go` cannot start this function: what it runs is not known, and it may use variables of the main program"),
            ("root_default_callback_nested_fixed", b":10:7: error: `go` cannot start this function: what it runs is not known, and it may use variables of the main program"),
            ("root_default_callback_nested_capture", ":12:14: error: E0363: a task cannot capture the `var` `state` (worker → apply → a closure → a closure → rooted → state); pass its value as an argument".encode()),
            ("root_default_callback_escaping", b":3:7: error: `go` cannot start this function: what it runs is not known, and it may use variables of the main program"),
            ("root_default_callback_throws_fixed", b":10:7: error: `go` cannot start this function: what it runs is not known, and it may use variables of the main program"),
            ("root_default_callback_throws_escaping", b":9:7: error: `go` cannot start this function: what it runs is not known, and it may use variables of the main program"),
            ("root_default_callback_throws_capture", ":11:14: error: E0363: a task cannot capture the `var` `state` (worker → apply → read → state); pass its value as an argument".encode()),
            ("root_default_callback_throws_invalid", b":5:58: error: the function may throw an error that this place does not accept"),
            ("root_default_callback_throws_suspend", b":11:11: error: a nosuspend function must not suspend: `worker` -> parameter `cb` of `apply` -> `wait`, which may suspend"),
            ("root_default_callback_throws_stored", b":9:11: error: a nosuspend function must not suspend: `worker` -> parameter `cb` of `apply` -> `worker`, which calls a function value that may suspend"),
            ("root_import", b"`go` cannot start a function that uses module variables only the main program may use"),
            ("root_parameter_escape", b"`go` cannot start this function: what it runs is not known, and it may use variables of the main program"),
            ("root_factory_alias", ":9:14: error: E0363: a task cannot capture the `var` `state` (worker → mk → leaf → state); pass its value as an argument".encode()),
            ("root_factory_parameter", ":9:14: error: E0363: a task cannot capture the `var` `state` (worker → mk → leaf → state); pass its value as an argument".encode()),
            ("root_factory_chain", ":6:14: error: E0363: a task cannot capture the `var` `state` (start → mk → leaf → state); pass its value as an argument".encode()),
            ("root_array_mutated", ":9:14: error: E0363: a task cannot capture the `var` `state` (worker → rooted → state); pass its value as an argument".encode()),
            ("root_tuple_rooted", ":7:14: error: E0363: a task cannot capture the `var` `state` (worker → rooted → state); pass its value as an argument".encode()),
            ("root_tuple_keeps_rooted", ":8:14: error: E0363: a task cannot capture the `var` `state` (worker → rooted → state); pass its value as an argument".encode()),
            ("root_callable_main_worker_rejected", b":5:12: error: E0338: this function runs only on the main thread, and the code here can run on any thread; declare `execute` as 'main fn'"),
            ("root_callable_main_parameter_rejected", b":2:54: error: E0338: this function runs only on the main thread, and the code here can run on any thread; declare `relay` as 'main fn'"),
            ("root_callable_main_erasure_rejected", b"a main function value requires a main function type"),
            ("root_callable_sendable_root_rejected", b":3:40: error: E0363: a `sendable fn` cannot capture the `var` `counter`; pass its value as an argument"),
            ("root_callable_sendable_array_rejected", b":3:49: error: E0363: a `sendable fn` cannot capture the `var` `counter`; pass its value as an argument"),
            ("root_callable_explicit_nosuspend_suspend_rejected", b":3:5: error: a nosuspend function must not suspend: the closure at line 1, which may suspend"),
            ("root_generic_identity", ":5:14: error: E0363: a task cannot capture the `var` `state` (worker → leaf → state); pass its value as an argument".encode()),
            ("root_generic_forward", ":6:14: error: E0363: a task cannot capture the `var` `state` (worker → leaf → state); pass its value as an argument".encode()),
            ("root_open_callback", ":5:12: error: E0363: a task cannot capture the `var` `count` (worker → update → count); pass its value as an argument".encode()),
            ("root_generic_array", ":5:12: error: E0363: a task cannot capture the `var` `state` (worker → leaf → state); pass its value as an argument".encode()),
            ("root_generic_tuple", ":5:12: error: E0363: a task cannot capture the `var` `state` (worker → leaf → state); pass its value as an argument".encode()),
            ("redundant_root_apply", b":1:35: error: E0336: nothing in this try body can throw, so its catch never runs; remove it or move its code"),
            ("redundant_root_fixed", b":1:35: error: E0336: nothing in this try body can throw, so its catch never runs; remove it or move its code"),
            ("redundant_root_root", b":2:35: error: E0336: nothing in this try body can throw, so its catch never runs; remove it or move its code"),
            ("redundant_root_forward", b":1:35: error: E0336: nothing in this try body can throw, so its catch never runs; remove it or move its code"),
            ("redundant_root_capture_pure", b":1:35: error: E0336: nothing in this try body can throw, so its catch never runs; remove it or move its code"),
            ("redundant_root_capture_root", b":2:35: error: E0336: nothing in this try body can throw, so its catch never runs; remove it or move its code"),
            ("redundant_root_capture_fixed", b":1:35: error: E0336: nothing in this try body can throw, so its catch never runs; remove it or move its code"),
            ("signature_missing_try", b"E0331: escaping error exceeds the declared throws type"),
            ("signature_redundant_try", b":2:13: error: E0336: this expression cannot throw; remove the `try`"),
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
                     "nosuspend_string_runes_nth", "nosuspend_string_cursor"):
            source = effects / (name + ".xr")
            checked = run(name + "-check", [binary, "check", source], 0)
            require(name, checked, 0, b"")
            if checked.stderr:
                raise AssertionError((name, checked.stderr))

        for name, output in (("nosuspend_decl_fixed_bounds", b"7\n"),
                             ("nosuspend_decl_cfn_explicit", b"8\n"),
                             ("nosuspend_decl_requirement_pure", b"42\n43\n"),
                             ("nosuspend_string_runes_nth", "雪\n😀\n".encode("utf-8")),
                             ("nosuspend_string_cursor", "3 0\né 雪\na b\n😀\n".encode("utf-8"))):
            source = effects / (name + ".xr")
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            interpreted = run(name + "-vm", [binary, "run", source], 0)
            run(name + "-build-native", [binary, "build", "--native", source, "-o", executable], 0)
            compiled = run(name + "-native", [executable], 0)
            for result in (interpreted, compiled):
                require(name, result, 0, output)
                if result.stderr:
                    raise AssertionError((name, result.stderr))

        promise_failure = b"a nosuspend function must not suspend: "
        rejected = (
            ("nosuspend_decl_unused_await", 2, promise_failure, b"`unused`, which may suspend"),
            ("nosuspend_decl_requirement_suspends", 8, promise_failure, b"`sample`, which may suspend"),
            ("nosuspend_decl_requirement_unpromised", 8, promise_failure, b"`read`, which calls a function value that may suspend"),
            ("nosuspend_decl_unqualified_callback", 1, promise_failure, b"parameter `f` of `dynamic`, which calls a function value that may suspend"),
            ("nosuspend_decl_erased_alias", 8, b"the function may suspend, but this place needs a nosuspend function"),
            ("nosuspend_decl_default_unqualified", 2, b"this function does not declare the promise its use here needs"),
            ("nosuspend_decl_cfn_before_bound", 4, b"this function does not declare the promise its use here needs"),
            ("nosuspend_decl_bound_before_cfn", 3, b"this function does not declare the promise its use here needs"),
            ("nosuspend_decl_default_suspends", 3, promise_failure, b", which may suspend"),
            ("nosuspend_decl_default_evaluation", 10, promise_failure, b"`effectDefault` -> `defaultCondition`, which may suspend"),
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
        for name in ("scalar_contract", "joins", "standalone_null",
                     "public_inspection", "number_fits", "number_projection", "scalar_projection", "partial_global", "partial_string",
                     "comptime_inspection", "nullable_layers",
                     "scalar_array", "scalar_callable", "class_field", "class_field_inherited",
                     "owned_string_aggregate", "record_i64_array", "record_string_array",
                     "recursive_container", "class_field_recursive", "recursive_array_append", "recursive_map_local",
                     "object_iteration_snapshot",
                     "map_reads", "map_state_and_call", "map_state_edits", "map_snapshots", "map_records",
                     "invoke_owned_record", "invoke_dynamic_result", "decode_exact", "null_comparison", "enum_decode",
                     "enum_array_decode", "enum_encode", "invoke_owned_input",
                     "borrow_register_pressure", "optional_business_error", "invoke_borrowed_array", "invoke_move_array",
                     "json_path_carrier", "array_of_other_union", "public_record_parse", "invoke_live_record", "public_nested_record_parse",
                     "invoke_live_json_object", "public_loop_path_edit",
                     "loop_path_edit_active_cleanup"):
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
             b"`comptime` cannot run this: it only computes from values known while compiling"),
            (exported, b"`comptime` cannot give a value of this type"),
            (json_fixtures / "bad_mode_ref.xr", b"E0356: a member of JSON takes its arguments without `ref`"),
            (json_fixtures / "public_inspection_ref_reject.xr", b"E0356: a member of JSON takes its arguments without `ref`"),
            (json_fixtures / "number_projection_static_reject.xr", b"E0352: `as` converts only to a number type that is not nullable, or to string"),
            (json_fixtures / "number_projection_type_reject.xr", b"E0352: this value has another type than this place needs: `u32?` instead of `u16?`"),
            (json_fixtures / "scalar_projection_static_reject.xr", b"E0352: `as` converts only to a number type that is not nullable, or to string"),
            (json_fixtures / "class_field_immutable.xr", b"E0377: field access is not permitted"),
            (json_fixtures / "class_object_path_readonly.xr", b"E0377: field access is not permitted"),
            (json_fixtures / "class_object_path_private.xr", b"E0377: field 'payload' is private: only 'Box' itself can use it"),
            (json_fixtures / "map_state_immutable.xr", b"E0353: only a `var`, or a field or element of one, can be changed here"),
            (json_fixtures / "map_record_type_reject.xr", b"E0352: this value has another type than this place needs: `Map<string, i64>` instead of `Map<string, JSON.Value>`"),
            (json_fixtures / "null_comparison_nonnullable_reject.xr",
             b"E0352: only a nullable value can be compared with null"),
            (json_fixtures / "enum_decode_payload_reject.xr",
             b"E0358: this type argument does not satisfy the constraint of its parameter: an enum with payloads has no JSON form"),
            (json_fixtures / "enum_decode_private_reject.xr", b"E0503: the module exports nothing with the name `Hidden`"),
            (json_fixtures / "enum_array_decode_payload_reject.xr",
             b"E0358: this type argument does not satisfy the constraint of its parameter: an enum with payloads has no JSON form"),
            (json_fixtures / "enum_encode_payload_reject.xr",
             b"E0358: this type argument does not satisfy the constraint of its parameter: an enum with payloads has no JSON form"),
            (json_fixtures / "enum_encode_private_reject.xr",
             b"E0358: this type argument does not satisfy the constraint of its parameter: another module declares the type and does not export it"),
            (json_fixtures / "invoke_record_type_reject.xr", b"E0352: this value has another type than this place needs: `A` instead of `B`"),
            (json_fixtures / "encode_unmarked_class_reject.xr", b"JSON encoding of a class requires @derive(JSON)"),
            (json_fixtures / "encode_derived_private_read_reject.xr", b"E0377: field 'secret' is private: only 'Account' itself can use it"),
            (json_fixtures / "contains_path_wrong_root.xr", b"a JSON path starts at a JSON.Value or a JSON.Object"),
            (json_fixtures / "get_path_type_reject.xr",
             b"E0358: this type argument does not satisfy the constraint of its parameter: a rune is written as a string and is read as one"),
            (fixtures / "json_state" / "immutable_rejected.xr", b"E0353: only a `var` can be assigned to"),
        ):
            name = "json-" + source.stem
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            vm = run(name + "-vm", [binary, "run", source], 1)
            refused = run(name + "-build", [binary, "build", "--native", source, "-o", executable], 1)
            assert vm.stdout == refused.stdout == b"", (name, vm.stdout, refused.stdout)
            assert vm.stderr == refused.stderr, (name, vm.stderr, refused.stderr)
            diagnostics = vm.stderr.splitlines()
            assert diagnostics and diagnostics[0].endswith(diagnostic), (name, vm.stderr)
            assert not executable.exists(), executable

    if args.json_scalar_only:
        verify_json_scalar()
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
    assert "int main(void)" in generated.read_text(encoding="utf-8")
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

    for name, header in (("set_values", "xray_native_map.h"),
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

    print(f"{len(records)} public LIR command checks passed")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
