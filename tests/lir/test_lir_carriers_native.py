"""Pass values of every scalar carrier through generated C, bit by bit.

The C comes from the typed LIR of test_lir_carriers, before and after constant
propagation, and from two Xray functions over f64. A client calls each function
through a volatile pointer, so the arguments and the results take the way of an
ordinary call and the C compiler knows neither.
"""

import argparse
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib"))
from xraytest.artifacts import run_attempt
from xraytest.generated_c import PRINT, Image, add_arguments, execute, fast_math_refusal, work_folder

TESTS = Path(__file__).resolve().parents[1]
FAST_MATH = "F64_TRANSPORT_REQUIRES_NONFAST_FLOATING_POINT_MODE"
F64_ROOTS = {"f64": "8000000000000000", "f64-zero": "0000000000000000", "f64-finite": "3ff0000000000000",
             "f64-subnormal": "0000000000000001", "f64-inf": "7ff0000000000000", "f64-nan": "7ff8000000000000"}
NEGATIONS = {"fneg-zero": "8000000000000000", "fneg-nan": "7ff8000000000000"}

# The rows of the vector files are calls of a macro.
SHARED = r"""
#include <fenv.h>
static uint64_t double_bits(double value) { uint64_t bits; memcpy(&bits, &value, sizeof(bits)); return bits; }
static double bits_double(uint64_t bits) { double value; memcpy(&value, &bits, sizeof(value)); return value; }
static uint32_t float_bits(float value) { uint32_t bits; memcpy(&bits, &value, sizeof(bits)); return bits; }
static float bits_float(uint32_t bits) { float value; memcpy(&value, &bits, sizeof(value)); return value; }
/* Arithmetic may change the payload of a NaN. */
static int same_number(uint64_t actual, uint64_t expected) {
    const uint64_t magnitude = UINT64_C(0x7fffffffffffffff), infinity = UINT64_C(0x7ff0000000000000);
    return (expected & magnitude) > infinity ? (actual & magnitude) > infinity : actual == expected;
}
/* A raised flag must not change a result, and nothing changes the rounding. */
static int set_environment(int inexact) {
    return fesetround(FE_TONEAREST) || feclearexcept(FE_ALL_EXCEPT) || (inexact && feraiseexcept(FE_INEXACT));
}
static const uint64_t transported[] = {
    UINT64_C(0x0000000000000000), UINT64_C(0x8000000000000000), UINT64_C(0x3ff0000000000000), UINT64_C(0xbff0000000000000),
    UINT64_C(0x0000000000000001), UINT64_C(0x8000000000000001), UINT64_C(0x000fffffffffffff), UINT64_C(0x0010000000000000),
    UINT64_C(0x7fefffffffffffff), UINT64_C(0x7ff0000000000000), UINT64_C(0xfff0000000000000), UINT64_C(0x7ff8000000000000),
    UINT64_C(0x7ff8000000001234), UINT64_C(0xfff8000000001234), UINT64_C(0x7ff0000000000001), UINT64_C(0xfff0000000001234)};
static const struct { uint64_t input, expected; } negated[] = {
#define XR_FNEG(input, expected) {UINT64_C(0x##input), UINT64_C(0x##expected)},
@NEGATE@
};
static const struct { uint32_t input; uint64_t expected; } widened[] = {
#define XR_WIDEN(input, expected) {UINT32_C(0x##input), UINT64_C(0x##expected)},
@WIDEN@
};
static const struct { uint64_t input; uint32_t expected; } narrowed[] = {
#define XIR_F2F(from, to, input, expected) {input, (uint32_t)expected},
@NARROW@
};
static const struct { unsigned kind; uint64_t input, expected; } from_integers[] = {
#define XIR_I2F(w, sign, target, input, output) \
    {(sign ? 0 : 8) + (w == 8 ? 0 : w == 16 ? 2 : w == 32 ? 4 : 6) + (target == 64), input, output},
@INTEGERS@
};
enum { NEG, ADD, SUB, MUL, DIV, XR_XIR_FLOAT_ADD = ADD, XR_XIR_FLOAT_SUBTRACT = SUB,
       XR_XIR_FLOAT_MULTIPLY = MUL, XR_XIR_FLOAT_DIVIDE = DIV };
#define XIR_FLOAT_ARITHMETIC(width, op, left, right, result) {op, left, right, result},
static const struct { int op; uint64_t left, right, expected; } arithmetic32[] = {
#define XR_F32(op, a, b, result) {op, UINT32_C(0x##a), UINT32_C(0x##b), UINT32_C(0x##result)},
@ARITHMETIC32@
};
static const struct { int op; uint64_t left, right, expected; } arithmetic64[] = {
@ARITHMETIC64@
};
static const struct { uint64_t bits; int rank; } ordered[] = {
#define XR_F64_VALUE(bits, rank) {UINT64_C(0x##bits), rank},
@ORDER@
};
#define COUNT(rows) (sizeof(rows) / sizeof(*(rows)))
"""

MAIN = "int main(int argc, char **argv) {\n    (void)argc;\n    (void)argv;\n"

INTEGER = MAIN + r"""
    %s (*volatile call)(%s) = xrl_f2;
    static const %s inputs[] = {%s};
    for (size_t i = 0; i < COUNT(inputs); ++i)
        if (call(inputs[i]) != inputs[i]) return 2;
    int64_t (*volatile root)(void) = xray_lir_entry;
    return root() == %s ? 0 : 3;
}
"""

UNSIGNED_ROOT = MAIN + r"""
    uint64_t (*volatile root)(void) = xray_lir_entry;
    return root() == UINT64_MAX ? 0 : 3;
}
"""

POINTER = MAIN + r"""
    unsigned char left = 0, right = 0;
    void *objects[] = {NULL, &left, &right};
    void *(*volatile call)(void *) = xrl_f2;
    _Bool (*volatile equal)(void *, void *) = xrl_f3, (*volatile different)(void *, void *) = xrl_f4;
    for (size_t a = 0; a < 3; ++a) {
        if (call(objects[a]) != objects[a]) return 2;
        for (size_t b = 0; b < 3; ++b)
            if (equal(objects[a], objects[b]) != (a == b) || different(objects[a], objects[b]) != (a != b)) return 3;
    }
    void *(*volatile root)(void) = xray_lir_entry;
    return root() ? 4 : 0;
}
"""

F64 = MAIN + r"""
    double (*volatile call)(double) = xrl_f2, (*volatile root)(void) = xray_lir_entry;
    for (int inexact = 0; inexact < 2; ++inexact)
        for (size_t i = 0; i < COUNT(transported); ++i) {
            if (set_environment(inexact)) return 2;
            if (double_bits(call(bits_double(transported[i]))) != transported[i]) return 3;
            if (fegetround() != FE_TONEAREST) return 4;
        }
    return double_bits(root()) == UINT64_C(0x%s) ? 0 : 5;
}
"""

NEGATE = MAIN + r"""
    double (*volatile call)(double) = xrl_f2, (*volatile root)(void) = xray_lir_entry;
    for (int inexact = 0; inexact < 2; ++inexact)
        for (size_t i = 0; i < COUNT(negated); ++i) {
            if (set_environment(inexact)) return 2;
            if (!same_number(double_bits(call(bits_double(negated[i].input))), negated[i].expected)) return 3;
            if (fegetround() != FE_TONEAREST) return 4;
        }
    return same_number(double_bits(root()), UINT64_C(0x%s)) ? 0 : 5;
}
"""

WIDEN = MAIN + r"""
    double (*volatile call)(float) = xrl_f2;
    for (size_t i = 0; i < COUNT(widened); ++i)
        if (double_bits(call(bits_float(widened[i].input))) != widened[i].expected) return 2;
    return 0;
}
"""

NARROW = MAIN + r"""
    float (*volatile call)(double) = xrl_f2;
    for (size_t i = 0; i < COUNT(narrowed); ++i)
        if (float_bits(call(bits_double(narrowed[i].input))) != narrowed[i].expected) return 2;
    return 0;
}
"""

ARITHMETIC32 = MAIN + r"""
    float (*volatile negate)(float) = xrl_f2;
    float (*volatile binary[])(float, float) = {xrl_f3, xrl_f4, xrl_f5, xrl_f6};
    if (set_environment(1)) return 2;
    for (size_t i = 0; i < COUNT(arithmetic32); ++i) {
        float left = bits_float((uint32_t)arithmetic32[i].left), right = bits_float((uint32_t)arithmetic32[i].right);
        float result = arithmetic32[i].op == NEG ? negate(left) : binary[arithmetic32[i].op - ADD](left, right);
        if (float_bits(result) != arithmetic32[i].expected) return 3;
    }
    return fegetround() == FE_TONEAREST ? 0 : 4;
}
"""

# The function takes the operation as a number from zero. Its last one subtracts 1.0 from
# a product, which a fused multiplication would round once instead of twice.
ARITHMETIC64 = MAIN + r"""
    double (*volatile call)(int64_t, double, double) = xrl_f%d;
    if (set_environment(1)) return 2;
    for (size_t i = 0; i < COUNT(arithmetic64); ++i) {
        double result = call(arithmetic64[i].op - ADD, bits_double(arithmetic64[i].left), bits_double(arithmetic64[i].right));
        if (!same_number(double_bits(result), arithmetic64[i].expected)) return 3;
    }
    if (call(4, bits_double(UINT64_C(0x3ff0000000000001)), bits_double(UINT64_C(0x3feffffffffffffe))) != 0) return 4;
    return fegetround() == FE_TONEAREST && xray_lir_entry() == 0 ? 0 : 5;
}
"""

# One bit for each of the relations == != < <= > >= that holds.
RELATIONS = MAIN + r"""
    int64_t (*volatile call)(double, double) = xrl_f%d;
    if (set_environment(1)) return 2;
    for (size_t a = 0; a < COUNT(ordered); ++a)
        for (size_t b = 0; b < COUNT(ordered); ++b) {
            int x = ordered[a].rank, y = ordered[b].rank;
            int64_t expected = x < 0 || y < 0 ? 2 : x == y ? 41 : x < y ? 14 : 50;
            if (call(bits_double(ordered[a].bits), bits_double(ordered[b].bits)) != expected) return 3;
        }
    return fegetround() == FE_TONEAREST && xray_lir_entry() == 0 ? 0 : 4;
}
"""


def vector_table() -> str:
    casts = (TESTS / "unit/xir/xir_float_vectors.def").read_text(encoding="ascii")
    arithmetic = (TESTS / "unit/xir/xir_float_arithmetic_vectors.def").read_text(encoding="ascii")

    def rows(text: str, start: str, count: int) -> str:
        found = [line for line in text.splitlines() if line.startswith(start)]
        assert len(found) == count, (start, len(found))
        return "\n".join(found)

    def file(name: str) -> str:
        return (TESTS / "vm" / name).read_text(encoding="ascii")

    tables = {
        "NEGATE": file("f64_negate_vectors.def"), "WIDEN": file("f32_widen_vectors.def"),
        "NARROW": rows(casts, "XIR_F2F(64, 32,", 102), "INTEGERS": rows(casts, "XIR_I2F(", 284),
        "ARITHMETIC32": file("f32_arithmetic_vectors.def") + rows(arithmetic, "XIR_FLOAT_ARITHMETIC(32,", 3216),
        "ARITHMETIC64": rows(arithmetic, "XIR_FLOAT_ARITHMETIC(64,", 3216), "ORDER": file("f64_compare_values.def"),
    }
    return re.sub(r"@(\w+)@", lambda match: tables[match.group(1)], SHARED)


def integer_conversions() -> str:
    """Convert each integer width and sign to each float width."""
    text = [MAIN, "    for (size_t i = 0; i < COUNT(from_integers); ++i) {",
            "        uint64_t raw = from_integers[i].input, result;", "        switch (from_integers[i].kind) {"]
    for index, width in enumerate((8, 16, 32, 64, 8, 16, 32, 64)):
        # A u32 is no parameter of a host call: its function makes one of a u64.
        kind = f"{'' if index < 4 else 'u'}int{64 if index == 6 else width}_t"
        for wide, (result, bits) in enumerate((("float", "float_bits"), ("double", "double_bits"))):
            number = 2 * index + wide
            text.append(f"        case {number}: {{ {result} (*volatile call)({kind}) = xrl_f{number + 2}; "
                        f"result = {bits}(call(({kind})raw)); break; }}")
    return "\n".join([*text, "        default: return 2;", "        }",
                      "        if (result != from_integers[i].expected) return 3;", "    }", "    return 0;", "}", ""])


def cases() -> dict:
    """The client of each fixture, and what it prints."""
    clients = {
        "i8": (INTEGER % ("int8_t", "int8_t", "int8_t", "INT8_MIN, -1, INT8_MAX", "INT8_MIN"), ""),
        "u16": (INTEGER % ("uint16_t", "uint16_t", "uint16_t", "32768, UINT16_MAX, 0", "UINT16_MAX"), ""),
        "u64": (UNSIGNED_ROOT, ""), "ptr": (POINTER, ""), "ptr-output": (POINTER, "42\n"),
        "f32-widen": (WIDEN, ""), "f64-narrow": (NARROW, ""), "f32-arithmetic": (ARITHMETIC32, ""),
        "int-to-float": (integer_conversions(), ""),
        "map-literal": (PRINT, "42\n"), "map-literal-empty": (PRINT, "0\n"), "map-literal-duplicate": (PRINT, None),
        "map-bool-values": (PRINT, "2\n"), "map-f64-values": (PRINT, "2\n"),
    }
    for client, roots in ((F64, F64_ROOTS), (NEGATE, NEGATIONS)):
        for name, root in roots.items():
            clients[name] = client % root, ""
            clients[name + "-output"] = client % root, "42\n"
    return clients


def check_text(name: str, text: str) -> None:
    assert "({" not in text and "xrt_map_string_i64_literal(" not in text, name
    if name.startswith("map-"):
        create = "xrt_native_hash_literal_create(" if "-values" in name else "xrt_native_map_literal_create("
        assert create in text, name
        return
    if "-output" in name:
        assert "xrt_run_standalone(" in text, name
    elif name != "f32-arithmetic":
        assert "xrt_" not in text and "xray_native_runtime.h" not in text, name
    if name.startswith(("f64-narrow", "f32", "int-to-float")):
        assert "binary32 precision" in text, name
    for start, operators in {"f64-narrow": (" = xrl_narrow_f32(",), "f32-widen": (" = (double)",),
                             "int-to-float": (" = (float)", " = (double)"), "fneg-": (" = -",)}.items():
        if name.startswith(start):
            assert all(operator in text for operator in operators), name
    if name.startswith(("f", "int-to-float")):
        assert "binary64 precision" in text and FAST_MATH in text and "FENV_ACCESS" not in text, name
    if name.startswith("f64") and "-output" in name:
        assert ("double xrl_result = xrl_f1();\n    if (xrt_exec_current()->status == XRT_STATUS_OK) "
                "*(double *)context = xrl_result;") in text, name


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    parser.add_argument("--source-driver", type=Path, required=True)
    add_arguments(parser)
    args = parser.parse_args()
    work = work_folder(args)
    clients = cases()
    written = execute([args.driver, work, *clients], work)
    assert (written.returncode, written.stdout, written.stderr) == (0, b"", b""), written
    image = Image(args, work, "carriers", shared=vector_table())
    expected = {}
    for name, (client, output) in clients.items():
        for order in ("before", "after"):
            text = (work / f"{name}-{order}.c").read_text(encoding="ascii")
            check_text(name, text)
            image.add(f"{name}-{order}", text, client)
            if output is not None:
                expected[f"{name}-{order}"] = output.encode("ascii")
    written = execute([args.source_driver, "--f64-family-c", work], work)
    assert written.returncode == 0 and not written.stderr, written
    callees = json.loads(written.stdout)
    arithmetic = (work / "arithmetic.c").read_text(encoding="ascii")
    for operator in "*-":
        assert re.search(rf"v[0-9]+ = [vp][0-9]+ \{operator} [vp][0-9]+;", arithmetic), operator
    assert "xrt_f64_multiply(" not in arithmetic and "xrt_f64_subtract(" not in arithmetic
    image.add("source-arithmetic", arithmetic, ARITHMETIC64 % callees["arithmeticCallee"])
    image.add("source-relations", (work / "relations.c").read_text(encoding="ascii"),
              RELATIONS % callees["relationsCallee"])
    expected.update({"source-arithmetic": b"", "source-relations": b"14\n"})
    image.build()
    image.run_all(expected)
    duplicate = ('[Uncaught Panic] E0434: duplicate key "x" in Map literal '
                 "(entries at map-é.xr:3:12 and map-é.xr:5:16)\n").encode("utf-8")
    for order in ("before", "after"):
        image.expect(f"map-literal-duplicate-{order}", status=1, stderr=duplicate)
    # Every text above has the same guard, so one of them is enough here.
    assert FAST_MATH in fast_math_refusal(args, work / "f64-before.c")
    print(f"{len(image.programs)} programs carry their values")


if __name__ == "__main__":
    raise SystemExit(run_attempt(main))
