"""Check String byte views and the cached-length path in both products."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    root, binary = args.root.resolve(), args.binary.resolve()
    sys.path.insert(0, str(root / "scripts"))
    from xray_process import run_child

    environment = dict(os.environ, XRAY_STDLIB_PATH=str(root / "stdlib"), NO_COLOR="1")
    fixtures = root / "tests/fixtures/lir_cli/string_byte_length"
    args.output.mkdir(parents=True, exist_ok=True)
    positives = {
        "byte_length": b"0\n9\n4\n9\n8\n5\n",
        "byte_view_generic_inference": b"ok\n",
        "other_method": b"9\n2\n",
        "array_view": b"10\n",
        "byte_view_encoding": b"true\nfalse\ntrue\nfalse\nfalse\n",
        "byte_view_module_origin": b"true\n",
        "byte_view_lifetime": b"65\n3\n0\n195\n169\n66\n0\n8\n",
        "byte_view_after_array_owner": "é!\nshort\n".encode("utf-8"),
        "class_array_push_after_view": b"false\ntrue\nokay\n",
        "class_array_new_live_view": b"3\n9\n5\n9\n",
        "class_array_new_after_view": b"5\n1\n",
        "byte_view_utf8": "é\ntrue\n".encode("utf-8"),
        "byte_view_nul_local_and_inline": b"true\ntrue\n",
        "byte_view_copy": b"3\n90\n169\n0\n195\n195\n0\n255\n30\n77\n",
    }
    negatives = {
        "active_view_write": b":4:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "array_push_borrowed_receiver": b":4:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "class_array_push_unproven_alias": b":8:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "class_array_new_unproven_alias": b":6:11: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "class_array_new_mixed_alias": b":6:11: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "class_array_new_loan_payload": b"E0326: Array literal elements have different types: Entry and Slice<i64>",
        "invalid_arity": b"`bytes` takes no arguments",
        "byte_view_module_slot_escape": b":3:16: error: E0383: cannot store Slice view in module-level binding",
        "byte_view_ref_conflict": b":6:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "byte_view_copy_live_write": b":5:5: error: E0382: this use conflicts with a view, a reference or a capture that is still in use",
        "byte_view_temporary_call": b"E0384: store the string in a variable before borrowing its bytes",
        "byte_view_temporary_literal": b"E0384: store the string in a variable before borrowing its bytes",
        "byte_view_temporary_nested_len": b"E0384: store the string in a variable before borrowing its bytes",
        "byte_view_write": b"E0353: only a MutSlice can be written through an index",
        "byte_view_wrong_element": b"E0352: this value has another type than this place needs",
        "byte_view_generic_overflow": b"E0352: this number does not fit the type it must have here",
    }
    runtime_failures = {
        "byte_view_bounds": b"[Uncaught Panic] E0430: array index out of range: 2 (length 2)\n",
        "byte_view_after_array_owner_bounds": b"[Uncaught Panic] E0430: array index out of range: 3 (length 3)\n",
    }

    def run(command, cwd, stage):
        output, errors = cwd / (stage + ".stdout"), cwd / (stage + ".stderr")
        with output.open("xb") as stdout, errors.open("xb") as stderr:
            status = run_child(list(map(str, command)), cwd=cwd, env=environment,
                               stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr, timeout=30)
        return status, output.read_bytes(), errors.read_bytes()

    with tempfile.TemporaryDirectory(prefix="string-byte-length-", dir=args.output.resolve()) as directory:
        for name in (*positives, *negatives, *runtime_failures):
            cwd = Path(directory) / name
            cwd.mkdir()
            source = fixtures / (name + ".xr")
            binary_output = cwd / ("program.exe" if os.name == "nt" else "program")
            vm = run([binary, "run", source], cwd, "vm")
            built = run([binary, "build", source, "-o", binary_output], cwd, "build")
            if name in negatives:
                assert vm == built and vm[0] == 1 and not vm[1] and not binary_output.exists(), (name, vm, built)
                assert negatives[name] in vm[2], (name, vm)
            else:
                assert built[0] == 0 and not built[2] and binary_output.is_file(), (name, built)
                native = run([binary_output], cwd, "native")
                if name in runtime_failures:
                    assert vm == native == (1, b"", runtime_failures[name]), (name, vm, native)
                else:
                    assert vm == native == (0, positives[name], b""), (name, vm, native)
                if name in ("byte_length", "byte_view_encoding"):
                    c_source = cwd / "program.c"
                    generated = run([binary, "build", "--c-only", source, "-o", c_source], cwd, "cgen")
                    assert generated[0] == 0 and not generated[2], (name, generated)
                    c = c_source.read_bytes()
                    if name == "byte_length":
                        assert b"(int64_t)value->length" in c and b"xrt_array_slice_" not in c
                        assert b"xrt_window_" not in c and b"xrt_string_bytes_bind" not in c
                    else:
                        assert b"xrt_string_bytes_bind(" in c and b"xrt_window_range_bind(" in c
            print(f"{name}: VM and native agree on output and exit")


if __name__ == "__main__":
    main()
