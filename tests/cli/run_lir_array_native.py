"""Execute authentic Array sources through the VM and ordinary C projections."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time


sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import attempt_folder, run_attempt
from xraytest.lir_refusal import lowering_exit, require_refusal
from owned_case_workers import SpawnGate, run_ordered


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--compiler", action="append", default=[])
    parser.add_argument("--case", action="append", default=[], help="run only this fixture (repeatable)")
    args = parser.parse_args()
    cases = ("callable_values", "callable_contracts", "callable_frames", "callable_owned", "callable_compose", "callable_compose_weaken",
             "capture_forms", "callable_string_binding", "callable_string_pass", "callable_string_rebind", "callable_owner_rebind",
             "callable_tuple_before_array_transport", "callable_local_array_transport", "callable_local_byte_transport", "lent_captured_function",
             "function_written_by_forwarded_closure", "nosuspend_function_written_by_forwarded_closure",
             "merged_function_captured", "string_capture_write", "string_capture_forward",
             "callable_inline_array_parameter", "callable_inline_array_result", "inline_tuple_callable_roundtrip",
             "inline_aggregate_callable_roundtrip",
             "factory_bindings", "factory_loop", "factory_transfer_temporaries",
             "module_double", "module_snapshot", "module_counter", "module_nested_array", "counter_shared_binding",
             "tuple_values", "tuple_flow", "tuple_mixed_fields", "tuple_byte_enum", "tuple_mixed_owned", "tuple_array_state", "tuple_array_return",
             "scalar_ref_call", "scalar_ref_array_callable", "scalar_ref_indirect", "function_ref", "function_names_holder", "function_names_struct", "function_names_derived", "function_from_call_kept",
             "map_values", "map_bindings", "map_pod_calls", "map_fixed_operations", "record_values", "record_nullable", "record_lifetimes", "record_multileaf", "record_nullable_pod", "record_state_first_read", "record_generic_branch", "record_generic_owned_branch", "nullable_managed",
             "panic_map_index_missing", "panic_map_direct_missing", "panic_map_formal_missing", "panic_map_stationary_cleanup", "panic_nullable_managed", "callable_map_capture", "callable_map_value", "callable_unit_owned", "reject_owned_binding",
             "range_fill", "rune_sort", "panic_range_negative", "panic_range_reversed", "panic_range_end",
             "snapshots", "array_local_move_cow", "array_local_move_cfg", "panic_array_local_move_bounds",
             "array_move_parameter", "array_move_lengths",
             "array_move_return", "array_move_discard", "array_move_observed_target", "array_move_observed_source",
             "array_local_branches", "array_local_update", "array_local_return", "collection_local_return", "panic_array_move_parameter_bounds",
             "callable_local_class_ref", "scalar_ref_indirect_capture", "scalar_ref_indirect_suspend", "class_local_ref", "class_local_ref_yield", "class_local_ref_yield_helper", "class_local_ref_cancel",
             "panic_class_local_ref_yield", "class_state_ref", "class_state_ref_edited", "class_state_ref_caller_yield", "panic_class_state_ref_bounds",
             "values", "strings", "imports", "conditional", "class_constructor_array_field", "class_recursive_snapshot", "class_recursive_sum", "array_class_elements", "bool_values",
             "class_recursive_read", "class_recursive_store", "class_recursive_ref", "enum_dynamic_read_aggregate",
             "record_array_push", "record_array_last_read", "record_array_siblings", "reject_bool", "module_compact_arrays", "reject_bool_ref_replace", "array_record_owners", "array_recursive_sum_elements", "array_sum_elements", "array_sum_push",
             "array_enum_matrix", "array_enum_join", "array_mutual_sums",
             "byte_copy_before_write", "byte_bulk_append", "byte_append_in_place", "byte_repeat_from", "byte_repeat_field", "panic_byte_repeat_field_range",
             "class_byte_array_field", "record_byte_array_field", "class_readonly_scalar_array_field", "class_mutable_f64_array_field", "class_owned_class_field", "class_scalar_field", "class_i64_ref_call", "panic_class_i64_ref_call", "large", "large_string",
             "class_field_copy_ref_local", "class_unit_ref_call", "panic_class_unit_ref_call",
             "class_unit_ref_call_nested", "class_i64_ref_call_nested", "class_mutable_bool_array_field",
             "array_push", "byte_array_append_safe", "array_capacity_reserve", "panic_array_reserve_negative", "panic_array_with_capacity_negative", "array_borrowed_formal_binding", "buffered_writer_bytes",
             "string_copy_bytes", "buffered_writer_string", "nullable_class", "nullable_class_aggregate", "nullable_class_union", "panic_nullable_class",
             "nullable_array", "nullable_array_index_context", "nullable_inline_array", "nullable_inline_array_signature", "panic_nullable_array", "cfn_scalar_home_control",
             "local_loop", "loop_temporary", "nested_lifetimes", "loop_lifetimes", "loop_carry",
             "region_zero", "region_one", "region_set", "region_two", "region_scalar_phi", "push_capacity", "array_stationary_edges",
             "element_update", "element_update_carried", "held_bounds", "held_entry_unshare", "plain_bounds",
             "array_repeated_affine_fallback", "panic_array_repeated_affine_bounds",
             "panic_region_get", "panic_region_set",
             "ref_borrow", "ref_cfg", "ref_mixed", "ref_global_alias", "repeat_values", "repeat_strings", "panic_repeat_negative",
             "panic_repeat_string_negative", "unsigned_values", "unsigned_large_byte", "unsigned_large_word", "unsigned_u32_arithmetic",
             "panic_bounds", "panic_get_i64_negative", "panic_get_u8_length", "panic_get_u64_huge", "panic_get_inline_length",
             "panic_unpublished", "panic_len_unpublished_inline", "fixed_values", "fixed_flow", "fixed_length_effects", "fixed_repeat_count",
             "fixed_i64_original", "fixed_signed", "fixed_comptime", "fixed_export",
             "struct_fixed_array_fields", "fixed_field_order", "panic_fixed_field_bounds",
             "fixed_large", "fixed_unused", "panic_fixed_bounds", "panic_fixed_negative", "panic_fixed_unpublished_length",
             "nullable_scalar", "i64_try_parse", "nullable_nested", "nullable_fixed", "nullable_unit", "nullable_lazy",
             "nullable_inferred_conditional",
             "nullable_default", "nullable_imports", "panic_nullable_unwrap", "panic_nullable_inner", "panic_nullable_unit",
             "display_nullable", "display_nullable_values", "display_nullable_array", "display_values", "display_strings", "display_imports", "display_loop", "display_tuples", "panic_display_unpublished",
             "view_local", "view_display", "view_copy_wide", "check_view_state_indirect_callback_read",
             "mutable_i64_view", "mutable_byte_view", "mutable_byte_view_formal", "mutable_u32_view", "mutable_u64_view",
             "panic_mutable_byte_view_bounds",
             "view_late_callable", "view_scalar_callable_write", "view_scalar_branch_cells", "view_state_callback_read", "view_callback_relay", "view_callback_scalar_context", "view_call", "view_return", "view_loop", "view_copy", "view_module_alias",
             "view_module_const", "view_module_nullable_class", "view_conditional_cleanup", "view_phi", "view_phi_mixed", "view_copy_argument",
             "view_return_module_unrelated", "view_recursive_module_unrelated", "view_multiple_module_unrelated",
             "view_copy_unused_parameter", "view_call_module_write", "view_map_capture", "panic_nullable_view", "string_append_values", "string_append_ref",
             "string_join", "string_append_loop", "string_append_assignment", "string_append_grouping",
             "string_append_invariant", "string_append_carried_literal", "string_parameter_loop", "panic_nullable_string_append", "map_snapshots", "map_display",
             "map_stationary_reads", "map_mixed_scalar_cycle", "map_local_read", "map_local_forwarding", "map_edit_lifetime",
             "map_key_mutation", "map_borrowed_literal_key",
             "class_plain_payload", "set_values", "yaml_typed_values", "yaml_stringify_values", "yaml_parse_values", "xml_report_roundtrip")
    rejected_sources = {
        "reject_class_recursive_constructor": b"E0352: this value has another type than this place needs",
        "reject_record_push_read": b"E0353: only a `var`, or a field or element of one, can be changed here",
        "reject_record_push_const": b"E0377: field access is not permitted",
        "reject_record_push_type": b"E0352: this value has another type than this place needs",
        "reject_module_bool_write": b"E0353: only a `var`, or a field or element of one, can be changed here",
        "reject_module_bool_ref": b"E0356: a ref argument must be a `var`, or a field or element of one",
        "reject_module_rune_as_u32": b"E0352: this value has another type than this place needs",
        "reject_rune_sort_const": b"E0353: only a `var`, or a field or element of one, can be changed here",
        "reject_rune_order": b"E0324: this operator does not take values of these types",
        "reject_repeat_mutable": b"fixed array length must be a constant integer",
        "reject_repeat_zero": b"fixed array length must be a constant integer",
        "reject_repeat_limit": b"fixed array length must be a constant integer",
        "reject_repeat_mismatch": b"fixed array repeat length does not match",
        "reject_i64_try_parse_type": b"E0352: this value has another type than this place needs",
        "reject_i64_try_parse_shadow": b"'i64' is a keyword and cannot be used as an identifier",
        "reject_callable_inline_array_mismatch": b"E0352: a parameter of the function has another type than this place gives it",
        "reject_inline_tuple_callable_shape": b"E0352: this value has another type than this place needs",
        "reject_nullable_tuple_callable_shape": b"E0352: this value has another type than this place needs",
        "reject_callable_nominal_record_shape": b"E0352: this value has another type than this place needs",
        "ref_global_alias": b"E0382: the ref to the module variable `shared` conflicts with the call of `update`, which uses it in `inspect`",
        "string_append_ref": b"E0382: the ref to the module variable `published` conflicts with the call of `actual`, which uses it",
        "reject_display_nullable_fixed": b"a value of this type cannot be shown as text",
        "reject_join_payload_enum": b"join requires string, number, bool, rune or plain enum elements",
        "reject_join_generic_enum": b"join requires string, number, bool, rune or plain enum elements",
        "reject_join_record": b"join requires string, number, bool, rune or plain enum elements",
        "reject_fixed_empty": b"this fixed byte length",
        "reject_fixed_length_mismatch": b"E0352: this value has another type than this place needs",
        "reject_fixed_signed_lane": b"E0352: this value has another type than this place needs",
        "reject_fixed_comptime_read": b"comptime index out of bounds",
        "reject_fixed_comptime_write": b"comptime index out of bounds",
        "reject_fixed_export": b"E0352: this value has another type than this place needs",
        "reject_fixed_field_read": b"E0353: only a `var`, or a field or element of one, can be changed here",
        "reject_fixed_field_const": b"E0377: field access is not permitted",
        "reject_fixed_field_type": b"E0352: this value has another type than this place needs",
        "reject_fixed_field_temporary": b"E0353: nothing keeps this value, so a change to it is lost; give it a `var` name first",
        "reject_fixed_field_alias": b"E0382: the ref to the module variable `shared` conflicts with the call of `change`, which uses it",
        "reject_class_constructor_array_uninitialized": b"E0372: this variable may be read before it has a value",
        "reject_class_constructor_array_const": b"E0377: field access is not permitted",
        "reject_array_class_elements_type": b"E0352: this value has another type than this place needs",
        "reject_class_byte_array_field_type": b"E0352: this value has another type than this place needs",
        "reject_record_byte_array_field_type": b"E0352: this value has another type than this place needs",
        "reject_record_byte_array_nominal_type": b"E0352: this value has another type than this place needs",
        "reject_class_owned_class_field_type": b"E0352: this value has another type than this place needs",
        "reject_class_scalar_field_const": b"E0377: field access is not permitted",
        "reject_callable_class_ref_module": b"the ref to the module variable `sharedConnection` conflicts with the call of a function value",
        "reject_callable_class_ref_throws": b"the function may throw an error that this place does not accept",
        "reject_callable_class_ref_transfer": b"is a function value, which is not Sendable",
        "reject_class_state_ref_const": b"E0356: a ref argument must be a `var`, or a field or element of one",
        "reject_class_state_ref_type": b"E0352: this value has another type than this place needs",
        "reject_class_state_ref_suspend": b"borrow of shared storage may not cross a call or await that can suspend",
        "reject_array_borrowed_formal_type": b"E0352: this value has another type than this place needs",
        "reject_string_copy_bytes_type": b"E0352: this value has another type than this place needs",
        "reject_nullable_class_type": b"E0352: this value has another type than this place needs",
        "reject_nullable_array_type": b"E0352: this value has another type than this place needs",
        "reject_nullable_string_array_type": b"E0352: this value has another type than this place needs",
        "reject_nullable_inline_array_type": b"E0352: this value has another type than this place needs",
        "reject_repeat_string_default": b"E0352: a value of this type has no default: give the first value",
        "reject_unsigned_family": b"E0352: this value has another type than this place needs",
        "reject_unsigned_byte_literal": b"E0352: this number does not fit the type it must have here",
        "reject_ref_alias": b"E0382: ref arguments of one call must not alias",
        "reject_array_move_twice": b"E0396: 'source' used after move, on at least one path (moved at line 3)",
        "reject_array_move_uninitialized_join": b"E0396: 'source' used after move, on at least one path (moved at line 4)",
        "reject_array_move_live_slice": b":4:9: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_scalar_ref_callback_write": b"E0382: the ref to the module variable `shared` conflicts with",
        "reject_local_scalar_ref_callback_write": b":14:12: error: E0382: this ref argument conflicts with a closure that captures the same variable",
        "reject_view_live_write": b":4:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_display_live_write": b":5:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_copy_exclusive_range": b"copy range cannot yet reborrow an exclusive view",
        "reject_byte_slice_live_write": b":4:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_byte_bulk_append_type": b"this method needs an Array<u8> that can be written",
        "reject_readonly_byte_view_write": b"E0353: only a MutSlice can be written through an index",
        "reject_mutable_byte_view_owner_read": b":4:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_mutable_byte_view_formal_alias": b":7:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_mutable_byte_view_formal_return": b"this view type is not supported here yet",
        "mutslice_parameter": b"2:4: error: this view type is not supported here yet",
        "reject_view_copy_live_write": b":5:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_module_alias": b":5:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_module_write": b"E0382: the Slice of the module variable `values` conflicts with the call of `first`, which changes it in `grow`",
        "reject_view_capture_module_write": b":8:5: error: E0382: the Slice of the module variable `values` conflicts with the call of the closure at line 4, which changes it",
        "reject_view_map_capture_write": b":6:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_map_capture_creator": b":5:11: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_map_capture_frame": b":4:11: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_map_capture_alias": b":6:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_map_capture_forward": b":7:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_map_capture_source": b":6:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_map_capture_nested": b":6:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_map_capture_phi": b":6:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_map_capture_multiple": b":5:11: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_map_capture_type": b":6:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "reject_view_map_capture_escape": b"E0383: this function value uses `part`, which is only borrowed here, so it cannot escape through a return",
        "reject_view_map_capture_owner": b":6:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        # These are capability boundaries, not proof of captured local Array
        # write conflict checking. Their original inputs remain unchanged.
        "reject_view_indirect_callback_write": b"borrowing the elements of a captured array is not supported yet",
        "reject_view_local_byte_capture": b"borrowing the elements of a captured array is not supported yet",
        "reject_view_state_indirect_callback_write": b"E0382: the Slice of the module variable `values` conflicts with",
        "reject_view_callback_relay_write": b"E0382: the Slice of the module variable `values` conflicts with",
        "reject_view_callback_opaque": b"a callback that takes a Slice must be known to only read it",
        "reject_view_local_return": b":3:5: error: E0383: this view borrows from a value that ends with the function",
    }

    lower_refusals = {
        "reject_function_alias": b"captured variable that a function value in it could keep alive",
        "reject_function_written_by_forwarded_closure": b"captured variable that holds a function of a caller",
        "reject_function_owns_its_class": b"class without a proven acyclic allocation layout",
        "reject_returned_function_owns_its_class": b"class without a proven acyclic allocation layout",
        "reject_tuple_unit": b"Tuple field has no canonical inline value carrier",
        "reject_nullable_array_cfn": b"nullable Array callable requires the Xray ABI",
        "reject_nullable_unit_elements": b"an Array element of this type",
    }
    callback_names = ("check_view_callback_declaration", "check_view_callback_derived")
    cases = ([("ordinary", name, None) for name in cases if name not in rejected_sources]
             + [("lower", name, diagnostic) for name, diagnostic in lower_refusals.items()]
             + [("callback", name, None) for name in callback_names]
             + [("rejected", name, diagnostic) for name, diagnostic in rejected_sources.items()])
    names = {name for _, name, _ in cases}
    assert len(names) == len(cases), "Each fixture must have one classification"
    selected = set(args.case)
    unknown = sorted(selected - names)
    if unknown:
        parser.error("unknown cases: " + ", ".join(unknown))
    if selected:
        cases = [case for case in cases if case[1] in selected]

    root, binary = args.root.resolve(), args.binary.resolve()
    sys.path.insert(0, str(root / "scripts"))
    from xray_process import RecoveryRequired, run_child

    args.output.mkdir(parents=True, exist_ok=True)
    attempt = attempt_folder("array-native-", args.output.resolve())
    fixtures = root / "tests/fixtures/lir_cli/array_lower"
    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    if os.name == "nt":
        environment["PATH"] = str(binary.parent) + os.pathsep + environment.get("PATH", "")
    gate = SpawnGate()

    def local_retirement(body):
        # A fatal instruction cannot jump to cleanup. Every owner must
        # still be moved or dropped along the ordinary control flow.
        assert "xrl_pending" not in body
        owners = re.findall(r"XrtManagedHeader \*(xrl_owner\d+) = NULL;", body)
        moves = re.findall(r"xrt_managed_home_take\(&(xrl_owner\d+)\)", body)
        clears = re.findall(r"xrt_managed_home_clear\(&(xrl_owner\d+)\)", body)
        assert owners and set(moves + clears) == set(owners)
        return owners, moves, clears

    def run_ordinary(name, work, run, failures):
        if name == "class_field_copy_ref_local":
            source = root / "tests/diff/cases/semantics/oop/class_field_copy_ref_local.xr"
            oracle = source.with_suffix(".xr.expected")
        elif name == "enum_dynamic_read_aggregate":
            source = root / "tests/diff/cases/semantics/oop" / (name + ".xr")
            oracle = fixtures / (name + ".out")
        elif name in ("struct_fixed_array_fields", "array_push", "byte_array_append_safe"):
            source = root / "tests/aot/basic" / (name + ".xr")
            oracle = fixtures / (name + ".out")
        elif name == "capture_forms":
            source = root / "tests/diff/cases/semantics/closure/capture_forms.xr"
            oracle = source.with_suffix(".xr.expected")
        else:
            source = fixtures / (name + ".xr")
            oracle = source.with_suffix(".out")
        panic = name.startswith("panic_")
        panic_location = source.name.encode()
        bounds = {
            "panic_array_local_move_bounds": (50, 3, "5:5 8:1"),
            "panic_array_move_parameter_bounds": (3, 2, "2:5 8:11 11:1"),
            "panic_array_repeated_affine_bounds": (2, 2, "7:13 14:1"),
            "panic_bounds": (2, 1, "2:1"),
            "panic_class_state_ref_bounds": (3, 1, "12:5 18:7"),
            "panic_get_i64_negative": (-1, 2, "3:1"),
            "panic_get_inline_length": (1, 1, "3:7"),
            "panic_get_u64_huge": (9223372036854775807, 2, "3:1"),
            "panic_get_u8_length": (2, 2, "3:1"),
            "panic_region_get": (1, 1, "5:9 10:1"),
            "panic_region_set": (1, 1, "5:9 10:1"),
            "panic_fixed_bounds": (3, 3, "2:1"),
            "panic_fixed_field_bounds": (2, 2, "4:5 7:1"),
            "panic_fixed_negative": (-1, 3, "2:1"),
            "panic_mutable_byte_view_bounds": (1, 1, "4:5 6:1"),
        }.get(name)
        # The first frame of these is in the library, so only the report is compared.
        range_panic = {
            "panic_range_end": "E0430: array index out of range: 4 (length 3)",
            "panic_range_negative": "E0430: array index out of range: -1 (length 3)",
            "panic_range_reversed": "E0430: array range ends before it starts",
        }.get(name)
        if name in ("panic_array_reserve_negative", "panic_array_with_capacity_negative",
                    "panic_repeat_negative", "panic_repeat_string_negative"):
            range_panic = "E0422: numeric conversion is out of range"
        if bounds is not None:
            index, length, frames = bounds
            diagnostic = f"[Uncaught Panic] E0430: array index out of range: {index} (length {length})\n".encode()
        elif range_panic:
            diagnostic = f"[Uncaught Panic] {range_panic}\n".encode()
            panic_location = b""
        elif name in ("panic_class_local_ref_yield", "panic_class_i64_ref_call", "panic_class_unit_ref_call"):
            diagnostic = b"[Uncaught Panic] E0420: division by zero"
            panic_location = b""
        elif name.startswith("panic_map_"):
            diagnostic = b"[Uncaught Panic] E0431:"
            panic_location = b""
        elif name == "panic_byte_repeat_field_range":
            diagnostic = b"[Uncaught Panic] E0430: Array<u8>.repeatFrom range/grow failed\n"
            panic_location = b""
        elif name.startswith("panic_nullable_"):
            diagnostic = b"[Uncaught Panic] E0413:"
        elif "unpublished" in name:
            diagnostic = b"[Uncaught Panic] E0505: module value read before its initializer ran\n"
            panic_location = b""
        else:
            diagnostic = b"XR_RUN_6002: value operation rejected"

        def matches_diagnostic(err):
            if range_panic or bounds is not None:
                return err == diagnostic
            return diagnostic in err and panic_location in err

        status, out, err = run(name + "-check", [binary, "check", source], 0)
        if name == "check_view_state_indirect_callback_read" and (out or err):
            failures.append((name, "Source callback borrowing control", out, err))
        if status:
            return
        reference = None
        for repeat in range(2):
            result = run(name + f"-vm-{repeat}", [binary, "run", source], 1 if panic else 0)
            _, out, err = result
            if panic:
                if out or not matches_diagnostic(err):
                    failures.append((name, "VM runtime diagnostic", out, err))
            elif out != oracle.read_bytes() or err:
                failures.append((name, "VM output", out, err))
            if reference is not None and reference != result:
                failures.append((name, "VM repeat", reference, result))
            reference = result
        if bounds is not None:
            trace = "".join(f"    at {source}:{point}\n" for point in frames.split())
            expected = diagnostic + b"Stack trace:\n" + trace.encode("utf-8")
            _, out, err = run(name + "-trace", [binary, "run", source], 1, backtrace=True)
            if out or err != expected:
                failures.append((name, "VM bounds trace", out, err, expected))
        generated = work / (name + ".c")
        status, _, _ = run(name + "-c", [binary, "build", "-c", source, "-o", generated], 0)
        if status:
            return
        generated_text = generated.read_text(encoding="utf-8")
        assert "({" not in generated_text
        if name == "callable_string_binding":
            # Every call names the capturing function and returns its String directly.
            target, = re.findall(r"static XrtManagedHeader \* (xrl_f\d+)\(XrtPlace p0\);", generated_text)
            assert len(re.findall(r"xrt_managed_home_store\([^\n]*, " + target + r"\(v\d+\)\);", generated_text)) == 3
            assert "XrlEnv" not in generated_text and "xrt_native_environment" not in generated_text
        if name in ("array_move_parameter", "panic_array_move_parameter_bounds"):
            transfers = 2 if name == "array_move_parameter" else 1
            # Each moved Array leaves its caller home once and enters the callee as an argument.
            moved = re.findall(r"XrtManagedHeader \*(xrl_moved\d+) = xrt_managed_home_take\(", generated_text)
            assert len(moved) == transfers, name
            assert all(re.search(r"xrl_f\d+(?:_s)?\([^;]*\b" + owner + r"\b", generated_text) for owner in moved), name
        if name == "array_local_branches":
            bodies = re.findall(r"^static int64_t xrl_f\d+(?:_s)?\([^\n]*\bp0[^\n]*\) \{\n(.*?)^}",
                                generated_text, re.MULTILINE | re.DOTALL)
            assert len(bodies) == 2
            for body in bodies:
                assert not any(token in body for token in ("xrl_frame", "xrl_payload", "xrl_root", "xrl_edge_"))
                owners, moves, clears = local_retirement(body)
                if "xrl_old" in body:
                    assert len(clears) == len(set(clears)) == 3 and set(moves).isdisjoint(clears)
                else:
                    assert not moves and len(owners) == 2 and sorted(clears) == sorted(owners * 2)
            selected, = (body for body in bodies if "xrl_old" in body)
            # A multi-owner edge snapshots both sources before the first publication.
            assert re.search(r"(?:XrtManagedHeader \* v\d+ = xrt_managed_home_take\(&xrl_owner\d+\);\s+){2}"
                             r"XrtManagedHeader \*xrl_old0 = xrl_owner\d+;", selected)
            count, = (body for body in bodies if "xrt_managed_home_take(&p0)" in body)
            assert "xrt_fatal_index(" in count and "xrl_hn" in count
        if name == "collection_local_return":
            # Exact direct returns of a String, a Map and a Set. Their caller
            # keeps all three alive while computing the sum of the lengths.
            functions = re.findall(r"^static (?:XrtManagedHeader \*|XrlValue_\d+) (xrl_f\d+)\([^\n]*\) \{\n(.*?)^}",
                                   generated_text, re.MULTILINE | re.DOTALL)
            assert len(functions) == 3 and "XrlLanding_" not in generated_text
            caller, = re.findall(r"^static int64_t xrl_f\d+\(XrlValue_\d+ p0, int64_t p1\) \{\n(.*?)^}",
                                 generated_text, re.MULTILINE | re.DOTALL)
            assert all(not any(token in body for token in ("xrl_frame", "xrl_payload", "xrl_root"))
                       for body in [caller] + [body for _, body in functions])
            for fn, body in functions:
                assert re.search(r"xrl_returned = xrt_managed_home_take\(&xrl_owner\d+\);", body)
                assert body.count("return xrl_returned;") == 1 and "return NULL;" not in body
                owners, moves, clears = local_retirement(body)
                assert len(moves) == 1 and sorted(moves + clears) == sorted(owners)
                assert re.search(r"xrt_managed_home_store\(&xrl_owner\d+, " + fn + r"\(", caller)
            owners, moves, clears = local_retirement(caller)
            assert len(owners) == 3 and not moves and clears == owners
        if name == "array_local_return":
            # Both callers consume one returned owner. The saved array
            # must remain live while the other caller builds its own result.
            (fn, body), = re.findall(r"^static XrtManagedHeader \* (xrl_f\d+)\(int64_t p0\) \{\n(.*?)^}",
                                     generated_text, re.MULTILINE | re.DOTALL)
            assert not re.search(r"xrl_f\d+_s\b|XrlLanding_|xrl_return_", generated_text)
            assert not any(token in body for token in ("xrl_frame", "xrl_root", "xrl_payload"))
            assert re.search(r"xrl_returned = xrt_managed_home_take\(&xrl_owner\d+\);", body)
            assert body.count("return xrl_returned;") == 1
            assert len(re.findall(r"xrt_managed_home_store\(&xrl_owner\d+, " + fn + r"\(", generated_text)) == 2
            caller, = re.findall(r"^static void xrl_f\d+\(int64_t p0\) \{\n(.*?)^}", generated_text,
                                 re.MULTILINE | re.DOTALL)
            saved, = re.findall(r"xrt_managed_home_store\(&(xrl_owner\d+), " + fn + r"\(", caller)
            call, = re.finditer(r" = xrl_f\d+\(p0\);", caller)
            assert caller.index(fn + "(") < call.start() < caller.index("xrt_managed_home_clear(&" + saved + ")")
            assert re.search(r"xrl_he\d+\[\(size_t\)v\d+\]", caller[call.end():])
        if name == "array_local_update":
            body, = re.findall(r"^static int64_t xrl_f\d+(?:_s)?\([^\n]*\bp0,[^\n]*\bp1\) \{\n(.*?)^}",
                               generated_text, re.MULTILINE | re.DOTALL)
            assert re.findall(r"xrt_managed_home_take\(&p(\d+)\)", body) == ["0", "1"]
            assert not any(token in body for token in ("xrl_frame", "xrl_payload", "xrl_root", "(XrtPlace)"))
            assert re.findall(r"xrt_native_array_held_update_owner\(&xrl_owner\d+, [^\n]+?XRT_ARRAY_UPDATE_(\w+)",
                              body) == ["SET", "PUSH"]
            owners, moves, clears = local_retirement(body)
            assert len(owners) == 2 and not moves and clears == owners
        if name == "array_move_lengths":
            bodies = re.findall(r"^static int64_t xrl_f\d+(?:_s)?\([^\n]*\bp0,[^\n]*\bp1\) \{\n(.*?)^}", generated_text,
                                re.MULTILINE | re.DOTALL)
            assert len(bodies) == 2
            for body in bodies:
                assert re.findall(r"xrt_managed_home_take\(&p(\d+)\)", body) == ["0", "1"]
            read, = (body for body in bodies if "xrl_owner" in body)
            assert not any(token in read for token in ("xrl_frame", "xrl_payload", "xrl_root", "xrl_pending"))
            assert sorted(re.findall(r"xrt_managed_home_clear\(&xrl_owner(\d+)\)", read)) == ["0", "1"]
            change, = (body for body in bodies if "xrt_native_array_held_update_owner(" in body)
            assert "xrl_pending" not in change and change.count("if (!xrl_frame)") == 1
            entered, = re.finditer(r"xrl_enter_(?:payload|locations)\(", change)
            assert entered.start() < change.index("xrt_managed_home_take(&p0)")
            assert "xrt_managed_drop(p" not in change and "xrt_managed_home_clear(&p" not in change
            assert change.count("xrt_managed_frame_leave(") == 1
            assert change.index("xrt_managed_home_take(&p1)") < change.index("xrt_managed_frame_leave(")
            assert "xrt_fatal_index(" in change and "xrt_fatal_managed(" in change
        if name == "class_local_ref_yield":
            assert "xrt_managed_frame_park(" in generated_text and "xrt_managed_frame_resume(" in generated_text
            assert "xrt_managed_frame_discard(&frame->owned)" in generated_text
            # The callback gets the address of the object's place in this frame.
            assert re.search(r"->s\d+\(\w+\.environment, \(\(void \*\)\(\(unsigned char \*\)xrl_payload \+ \d+\)\)\)",
                             generated_text)
            frames = re.findall(r"typedef struct \{ uint32_t pc;([^{}]*)\} XrlTaskFrame\d+;", generated_text)
            assert frames and all("XrtPlace" not in fields for fields in frames)
        if name in ("class_state_ref", "class_state_ref_caller_yield", "panic_class_state_ref_bounds"):
            # The callee gets the address of the object's place in the module.
            assert re.search(r"\bvoid \* p\d+\b", generated_text), name
            assert "XrtPlace p" not in generated_text and "xrl_array_binding" not in generated_text, name
        if name == "module_compact_arrays":
            assert ".external=&xrl_array_binding" in generated_text
            for kind in ("BOOL", "RUNE"):
                for operation in ("SET", "PUSH"):
                    assert re.search(r"xrt_native_array_update_place\(\w+, XRT_BACKING_ARRAY_" + kind +
                                     r", [^\n]*XRT_ARRAY_UPDATE_" + operation, generated_text), (kind, operation)
        if name in ("byte_repeat_field", "panic_byte_repeat_field_range"):
            assert "XRT_ARRAY_UPDATE_REPEAT_BYTES" in generated_text
        if name.startswith(("push_capacity", "array_stationary_edges", "region_", "panic_region_",
                            "array_repeated_affine", "panic_array_repeated_affine", "element_update")):
            # Local i64 Arrays are held: element access goes through C locals,
            # with no region window, capacity window, pointwise local update
            # or composed kernel beside it.
            assert "xrl_he" in generated_text, name
            for retired in ("xrl_ar_spec_", "xrl_ap_spec_", "xrt_array_i64_try_update_local(",
                            "xrt_native_array_push_local_i64(", "xrt_array_i64_region_repeat_affine(",
                            "XRT_ARRAY_I64_REGION_RECONSTRUCT(", "xrt_array_i64_pair_store("):
                assert retired not in generated_text, (name, retired)
        if name == "held_bounds":
            # forward and shared check no index; growing checks only the read
            # after its loop; unproven checks its six other accesses.
            checks = [body.count("xrt_fatal_index(") for body in re.findall(
                r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", generated_text, re.MULTILINE | re.DOTALL)
                if "xrl_he" in body]
            assert sorted(checks) == [0, 0, 1, 6], checks
            # Every held chain here stays in one owner home, so its views share
            # one set of locals and no edge copies a view.
            assert "xrl_te" not in generated_text
        if name == "plain_bounds":
            # scan, indexed and reread read their Array parameter with no
            # check, scan and reread with a call between its length and a
            # read; unproven keeps the check on both of its reads.
            checks = [body.count("xrt_native_array_get(") for body in re.findall(
                r"^(?:static|XRL_STEP_BODY) [^\n]* xrl_\w+\([^\n]*\) \{\n(.*?)^}", generated_text,
                re.MULTILINE | re.DOTALL) if "const XrtArrayBacking *array" in body]
            assert sorted(checks) == [0, 0, 0, 2], checks
            # Each loop's test, a length read and a comparison, is repeated
            # at its back edge, so the loop tests at its bottom instead of
            # jumping back to a test at its top.
            tests = [re.findall(r"^    if \((v\d+ <=? v\d+)\) \{$", body, re.MULTILINE) for body in re.findall(
                r"^static [^\n]* xrl_f\d+\([^\n]*\) \{\n(.*?)^}", generated_text, re.MULTILINE | re.DOTALL)]
            loops = [test for found in tests for test in found]
            assert len(loops) == 10 and all(found.count(test) == 2 for found in tests for test in found), tests
        if name == "held_entry_unshare":
            # Per function: entry checks, writes that keep a runtime update,
            # and the branches the entry check evaluates. The loops that write
            # on every iteration, the zero-trip one included, make the owner
            # unshared on entry and store without a test; the conditional
            # write and the loop with a break keep the test at their write.
            # The two-level nest decides its check on entry to the outer loop
            # and the three-level nest on entry to the outermost, while the
            # bound that grows with the outer loop keeps it on the inner loop.
            def entry_branches(body):
                checks = [path for path in re.findall(r"^xrl_cold\d+: ;\n(.*?)^    goto ", body, re.MULTILINE | re.DOTALL)
                          if "XRT_ARRAY_UPDATE_UNSHARE" in path]
                return max((len(re.findall(r"^    if \((?!!xrl_hu)[^\n]*\) \{$", path, re.MULTILINE)) for path in checks),
                           default=0)
            held_bodies = [body for body in re.findall(r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", generated_text,
                                                      re.MULTILINE | re.DOTALL) if "xrl_he" in body]
            shapes = sorted((body.count("XRT_ARRAY_UPDATE_UNSHARE"), body.count("XRT_ARRAY_UPDATE_SET"), entry_branches(body))
                            for body in held_bodies)
            assert shapes == [(0, 1, 0), (0, 1, 0), (1, 0, 1), (1, 0, 1), (1, 0, 1), (1, 0, 2), (1, 0, 3)], shapes
            # The shapes C compilers need to interchange a nest: each check
            # rejoins its entering edge, which then starts the counter of the
            # entered loop from the literal itself; that loop's latch adds to
            # the counter directly, as no edge copies it on the way; and every
            # branch tests its comparison rather than a stored bool.
            for body in held_bodies:
                assert not re.search(r"^    if \(!?v\d+\) \{$", body, re.MULTILINE), body
                if "XRT_ARRAY_UPDATE_UNSHARE" not in body:
                    continue
                rejoin = re.search(r"^xrl_warm(\d+): ;\n    v(\d+) = \(int64_t\)UINT64_C\(0\);\n        goto bb\d+;$",
                                   body, re.MULTILINE)
                assert rejoin, body
                check = re.search(r"^xrl_cold" + rejoin.group(1) + r": ;\n(.*?)^    goto xrl_warm" + rejoin.group(1) + ";$",
                                  body, re.MULTILINE | re.DOTALL)
                assert check and "XRT_ARRAY_UPDATE_UNSHARE" in check.group(1), body
                assert "(uint64_t)v" + rejoin.group(2) + " + " in body, body
            # No runtime path sits inside a loop's hot path: each is reached
            # by a jump to the code after the function's blocks.
            for body in re.findall(r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", generated_text,
                                   re.MULTILINE | re.DOTALL):
                hot = body.split("\nxrl_cold", 1)[0]
                assert "xrt_native_array_held_update_owner(" not in hot, hot
        # The held receiver is already a unique owner field. Only an
        # actual dynamic binding still goes through the Place write guard.
        if name.startswith("string_append_"):
            assert "xrt_native_string_append_window(" not in generated_text, name
            held, dynamic = {
                "string_append_assignment": (4, 0), "string_append_grouping": (6, 0),
                "string_append_invariant": (12, 0), "string_append_carried_literal": (7, 0),
                "string_append_loop": (3, 0), "string_append_values": (6, 1),
            }[name]
            assert generated_text.count("xrt_native_string_append_place(") == dynamic
            if dynamic:
                assert generated_text.count("xrt_native_string_append_place((XrtPlace){.external=") == dynamic
            if name in ("string_append_carried_literal", "string_append_grouping",
                        "string_append_invariant", "string_append_loop"):
                assert "xrl_frame" not in generated_text and "xrl_payload" not in generated_text
                assert generated_text.count("XrtManagedHeader **xrl_left = &xrl_owner") == held
            assert generated_text.count("xrt_native_string_append_owned(") == held
            assert generated_text.count("xrt_managed_home_store(xrl_left, xrt_native_string_append_owned(") == held
            for body in re.findall(r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", generated_text,
                                   re.MULTILINE | re.DOTALL):
                assert "xrt_native_string_append_owned(" not in body.split("\nxrl_cold", 1)[0]
        if name == "string_append_assignment":
            assert generated_text.count("xrt_native_string_concat_create(") == 1
        if name == "string_append_grouping":
            assert "xrt_native_string_concat_create(" not in generated_text
        if name == "string_append_carried_literal":
            # The two-byte literals passed to the calls expanded into main's
            # loop append their constant bytes. A suffix that is a parameter,
            # chosen between literals or computed is read once per entry into
            # the loop of grow, either and joined; main's calls outside its
            # loop stay calls.
            literals = dict(re.findall(r"static const unsigned char xrl_literal(\d+)\[\] = \{([^}]*)\};",
                                       generated_text))
            constant = re.findall(r"memcpy\(xrl_he\d+ \+ xrl_hn\d+, xrl_literal(\d+), 2\);", generated_text)
            assert sorted(literals[ordinal] for ordinal in constant) == ["0x61,0x62,0", "0x61,0x62,0", "0xcf,0x80,0"]
            assert generated_text.count("xrt_string_bytes_put(") == 3
        if name in ("map_local_forwarding", "panic_map_stationary_cleanup", "map_edit_lifetime"):
            assert "xrt_managed_frame_try_forward(" not in generated_text
            assert "xrt_place_copy_replace(" in generated_text
            # The stationary Map keeps one home: no edge moves or copies an owner.
            assert not re.search(r"xrl_(?:move|copy)_\d+ = ", generated_text)
            updates = re.findall(r"xrt_native_map_update_place\(\(XrtPlace\)\{\.frame=xrl_frame, \.slot=(\d+),",
                                 generated_text)
            assert len(updates) == (2 if name == "map_edit_lifetime" else 1) and len(set(updates)) == 1
        if name == "map_stationary_reads":
            readers = [body for body in re.findall(
                r"^static int64_t xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", generated_text, re.MULTILINE | re.DOTALL
            ) if "xrt_map_lookup_i64(" in body]
            # The selection between simultaneously live Maps still moves.
            # All other readers stay in the same local across the backedge.
            assert len(readers) == 4 and "xrl_edge_" not in generated_text
            assert sum("xrt_managed_home_take(&xrl_owner" in body for body in readers) == 1
            for body in readers:
                assert "xrl_frame" not in body and "xrl_payload" not in body
                assert body.count("xrt_map_lookup_i64(") == 1
                assert body.index("431, UINT32_C(") < body.index("xrl_mm0 = true;")
        if name == "map_display":
            assert "xrt_managed_home_store(&xrl_owner0, xrt_native_map_project(p0, XRT_MAP_DISPLAY," in generated_text
            assert "xrl_returned = xrt_managed_home_take(&xrl_owner0);" in generated_text
        if name == "map_local_read":
            bodies = re.findall(r"^static [^\n]* xrl_f\d+(?:_s)?\([^\n]*\) \{\n(.*?)^}", generated_text,
                                re.MULTILINE | re.DOTALL)
            readers = [body for body in bodies if "xrt_native_hash_index(" in body]
            scalar, = [body for body in readers if "xrt_map_lookup_i64(" not in body]
            indexed, = [body for body in readers if "xrt_map_lookup_i64(" in body]
            # A Map of another value kind is read through its row and names
            # the read that a missing key stops.
            assert len(re.findall(r"xrt_native_hash_index\(xrl_owner\d+, [^\n]*, UINT32_C\(\d+\)\);", scalar)) == 2
            found = [re.search(r"^    (\w+) " + value + ";$", scalar, re.MULTILINE).group(1)
                     for value in re.findall(r"memcpy\(&(v\d+), xrl_found,", scalar)]
            assert found == ["_Bool", "double"], found
            assert indexed.count("xrt_native_hash_index(") == 1
            assert indexed.count("xrt_map_lookup_i64(") == 2 and "431, UINT32_C(" in indexed
            assert re.findall(r"xrt_native_map_project\(xrl_owner\d+, XRT_MAP_(\w+),", indexed) == ["KEYS", "VALUES"]
            for body in (scalar, indexed):
                assert not any(token in body for token in ("xrl_frame", "xrl_payload", "xrl_root"))
                owners, moves, clears = local_retirement(body)
                assert not moves and len(clears) == len(owners) + (body == scalar)
        # The original large-case oracles check both length and element 299.
        # Keep that executed span check independent of C literal spelling.
        for ordinal, compiler in enumerate(args.compiler or [None]):
            executable = work / (name + f"-{ordinal}" + (".exe" if os.name == "nt" else ""))
            command = [binary, "build", source, "-o", executable]
            if compiler:
                command += ["--cc", compiler]
            # The XML round trip emits a larger translation unit. Give its
            # Windows compiler the same build budget as the XML product gate.
            build_timeout = 120 if os.name == "nt" and name == "xml_report_roundtrip" else 30
            status, _, _ = run(name + f"-build-{ordinal}", command, 0, timeout=build_timeout)
            if status:
                continue
            for repeat in range(2):
                result = run(name + f"-native-{ordinal}-{repeat}", [executable], 1 if panic else 0)
                _, out, err = result
                if panic:
                    if out or not matches_diagnostic(err):
                        failures.append((name, "runtime diagnostic", out, err))
                elif out != oracle.read_bytes() or err:
                    failures.append((name, "output", out, err))
                if result != reference:
                    failures.append((name, "VM/native byte comparison", reference, result))

    reports = []

    def run_lower_refusal(name, diagnostic, work, run, failures):
        source = (root / "tests/unit/xir/p11_ctfe_reference/fixtures/nullable_unit.xr"
                  if name == "reject_nullable_unit_elements" else fixtures / (name + ".xr"))
        run(name + "-check", [binary, "check", source], 0)
        generated = work / (name + ".c")
        status = lowering_exit(binary)
        emitted = run(name + "-c", [binary, "build", "-c", source, "-o", generated], status)
        vm = run(name + "-vm", [binary, "run", source], status)
        try:
            require_refusal(binary, "test_lir_cli_array_native/" + name, source, diagnostic,
                            (emitted, vm), (generated,), report=reports.append)
        except AssertionError as error:
            failures.append((name, "VM/native refusal byte comparison", str(error)))

    def run_callback_check(name, run, failures):
        status, out, err = run(name + "-check", [binary, "check", fixtures / (name + ".xr")], 0)
        if status or out or err:
            failures.append((name, "Source callback borrowing control", out, err))

    def run_source_refusal(name, diagnostic, work, run, failures):
        directory = root / "tests/fixtures/ref_overlap" if name == "mutslice_parameter" else fixtures
        source = directory / (name + ".xr")
        _, out, err = run(name + "-check", [binary, "check", source], 1)
        if out or diagnostic not in err:
            failures.append((name, "Source diagnostic", out, err))
        for stage, command in (
            ("run", [binary, "run", source]),
            ("build-c", [binary, "build", "-c", source, "-o", work / (name + ".c")]),
            ("build", [binary, "build", source, "-o", work / name]),
        ):
            _, actual_out, actual_err = run(name + "-" + stage, command, 1)
            if actual_out != out or actual_err != err:
                failures.append((name, "Source refusal byte comparison", stage, (out, err), (actual_out, actual_err)))

    def execute(index, case):
        kind, name, diagnostic = case
        work = attempt / f"{index:03d}"
        work.mkdir()
        temporary = work / "t"
        temporary.mkdir()
        case_environment = environment | dict.fromkeys(("TEMP", "TMP", "TMPDIR"), str(temporary))
        records = []
        failures = []
        journal = work / "result.jsonl"

        def run(name, command, expected_exit, *, timeout=30, backtrace=False):
            command = list(map(str, command))
            paths = {stream: work / (name + "." + stream) for stream in ("stdout", "stderr")}
            started = time.monotonic()
            deadline_error = None
            try:
                with paths["stdout"].open("xb") as out, paths["stderr"].open("xb") as err:
                    env = dict(case_environment, XRAY_BACKTRACE="1") if backtrace else case_environment
                    status = run_child(command, cwd=work, env=env, stdin=subprocess.DEVNULL,
                                       stdout=out, stderr=err, timeout=timeout, spawn_guard=gate.launch)
            except subprocess.TimeoutExpired as error:
                # run_child propagates this only after draining the process tree.
                status = None
                deadline_error = error
            row = {"name": name, "argv": command, "exit": status, "expected_exit": expected_exit,
                   "state": "TERMINAL_DRAINED", "timed_out": deadline_error is not None,
                   "timeout_seconds": timeout, "elapsed_seconds": time.monotonic() - started}
            for stream, path in paths.items():
                row[stream] = {"path": str(path), "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}
            # Keep the completed command available even if the suite times out.
            with journal.open("a", encoding="utf-8", newline="\n") as output:
                output.write(json.dumps(row, separators=(",", ":")) + "\n")
            if deadline_error is not None:
                raise deadline_error
            records.append(row)
            if status != expected_exit:
                failures.append((name, status, paths["stderr"].read_bytes().decode("utf-8", errors="replace")))
            return status, paths["stdout"].read_bytes(), paths["stderr"].read_bytes()

        if kind == "ordinary":
            run_ordinary(name, work, run, failures)
        elif kind == "lower":
            run_lower_refusal(name, diagnostic, work, run, failures)
        elif kind == "callback":
            run_callback_check(name, run, failures)
        elif kind == "rejected":
            run_source_refusal(name, diagnostic, work, run, failures)
        else:
            raise AssertionError(f"invalid case class: {kind}")
        return records, failures

    outputs = run_ordered(cases, execute, 2, gate, RecoveryRequired)
    for report in sorted(reports):
        print(report)
    records = [record for case_records, _ in outputs for record in case_records]
    failures = [failure for _, case_failures in outputs for failure in case_failures]
    report = attempt / "result.json.tmp"
    report.write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
    report.replace(attempt / "result.json")
    assert not failures, failures
    print(f"{len(records)} Array Source/VM/native commands passed")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
