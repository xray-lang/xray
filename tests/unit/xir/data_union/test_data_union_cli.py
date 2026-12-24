"""Exercise finite data-union semantics and the executable JSON Path shape.

Under the synthesized-enum decision a data union's members are ordered by type
identity, two members of one numeric family are legal, and auto-wrap only fires
when the value's static type is exactly a member. A numeric literal picks the
one member of its own family; several candidates are ambiguous, not guessed.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

CASES = [
    ("path_array", 'var values: Array<string | i64> = [1, "hello"]\n', True, ""),
    ("reordered", 'var values: Array<i64 | string> = [1, "hello"]\n', True, ""),
    ("duplicate", 'var values: Array<string | i64 | string> = [1, "hello"]\n', True, ""),
    ("duplicate_scalar", 'var value: i32 | i32 = 7\n', True, ""),
    ("empty", 'var values: Array<i64 | string> = []\n', True, ""),
    ("alias", 'type Value = i64 | string\nvar value: Value = "hello"\n', True, ""),
    ("parameter", 'fn use(value: i64 | string) {}\nuse(value: 7)\n', True, ""),
    ("return", 'fn value() -> i64 | string { return 7 }\nvar got = value()\n', True, ""),
    ("integer_context", 'var value: i32 | string = 7\n', True, ""),
    ("negative_context", 'var value: i8 | string = -128\n', True, ""),
    ("float_context", 'var value: f32 | string = 1.5\n', True, ""),
    ("integer_float_context", 'var value: f64 | string = 7\n', True, ""),
    # The numeric-family cap is gone: same-family members are legal. A bare
    # literal has no unique member there, so it must be typed explicitly.
    ("same_integer_family_literal", 'var value: i16 | i32 = 7\n', False, "ambiguous"),
    ("same_float_family_literal", 'var value: f32 | f64 = 1.5\n', False, "ambiguous"),
    ("same_integer_family", 'var small: i16 = 7\nvar value: i16 | i32 = small\n', True, ""),
    ("same_float_family", 'var small: f32 = 1.5\nvar value: f32 | f64 = small\n', True, ""),
    ("integer_family_cap_removed", 'var small: i8 = 7\nvar value: i8 | i64 = small\n', True, ""),
    ("whole_integer_family", 'var small: i64 = 7\nvar value: i16 | i32 | i64 = small\n', True, ""),
    # No implicit numeric conversion and no subclass upcast.
    ("integer_widen", 'var small: i8 = 7\nvar value: i32 | string = small\n', False,
     "E0352: the type of this value is not a member of the union"),
    ("array_store", 'var values: Array<i64 | string> = [1, "hello"]\nvalues[0] = "changed"\n', True, ""),
    ("wrong_member", 'var value: i64 | string = true\n', False, "E0352: the type of this value is not a member of the union"),
    ("integer_range", 'var value: i8 | string = 128\n', False, "E0352: this number does not fit the type it must have here"),
    ("float_exact", 'var value: f64 | string = 9007199254740993\n', False, "not exactly representable"),
    ("typed_no_float", 'var integer: i64 = 7\nvar value: f64 | string = integer\n', False,
     "E0352: the type of this value is not a member of the union"),
    ("signedness", 'var small: u8 = 7\nvar value: i32 | string = small\n', False,
     "E0352: the type of this value is not a member of the union"),
    ("error_member", 'var value: Error | i64 = 7\n', False, "E0352"),
    # Any stored value is a member: a struct is admitted, a view is not.
    ("nominal_member", 'struct Value { number: i64 }\nvar value: Value | i64 = 7\n', True, ""),
    ("view_member", 'fn use(value: Slice<i64> | i64) {}\n', False, "E0352"),
    ("type_parameter_member", 'fn wrap<T>(x: T | string) {}\n', False, "E0399"),
    ("union_conversion", 'var narrow: i64 | string = 1\nvar wide: i64 | string | bool = narrow\n', False, "E0329"),
    ("ambiguous_literal_code", 'var value: i16 | i32 = 5\n', False, "E0328"),
    ("implicit_heterogeneous", 'var values = [1, "hello"]\n', False, "E0326"),
    ("error_union_unchanged", 'enum Left { Fault }\nenum Right { Fault }\nfn fail() throws(Left | Right) { throw Left.Fault }\n', True, ""),
]

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--binary", type=Path, required=True)
    args = parser.parse_args()
    env = os.environ.copy()
    env["XRAY_STDLIB_PATH"] = str(args.root / "stdlib")
    with tempfile.TemporaryDirectory(prefix="xray-data-union-") as temporary:
        folder = Path(temporary)
        for name, source, accepted, message in CASES:
            path = folder / f"{name}.xr"
            path.write_text(source, encoding="utf-8")
            checked = subprocess.run([str(args.binary), "check", str(path)], cwd=args.root,
                                     env=env, capture_output=True, text=True, encoding="utf-8", timeout=30, errors="strict")
            assert (checked.returncode == 0) == accepted, (name, checked.returncode, checked.stdout, checked.stderr)
            assert not message or message in checked.stderr, (name, message, checked.stderr)
        path = folder / "path_array.xr"
        image = folder / "union.exe"
        vm = subprocess.run([str(args.binary), "run", str(path)], cwd=args.root, env=env,
                            capture_output=True, timeout=30)
        assert (vm.returncode, vm.stdout, vm.stderr) == (0, b"", b""), vm
        build = subprocess.run([str(args.binary), "build", "--native", str(path), "-o", str(image)],
                               cwd=args.root, env=env, capture_output=True, timeout=30)
        assert build.returncode == 0 and image.is_file(), build
        native = subprocess.run([str(image)], cwd=args.root, env=env, capture_output=True, timeout=30)
        assert (native.returncode, native.stdout, native.stderr) == (0, b"", b""), native
    print(f"finite data union CLI: {len(CASES)} semantic cases plus JSON Path execution")

if __name__ == "__main__":
    main()
