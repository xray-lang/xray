/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_lower_array_cases.h - Authentic closed Array lowering and owner retirement
 */
#include "lir/xlir_array.h"
#include "lir/xlir_rebuild_internal.h"
#include "lir/xlir_ownership.h"

/* Operations of one kind in the function lowered from the source function
 * name, whatever its ordinal prefix. An Array intrinsic counts under its
 * catalog operation instead of its op. */
static uint32_t array_ops(const XrLirModule *m, const char *name, XrLirOp op, int operation) {
    uint32_t count = 0;
    size_t length = strlen(name);
    for (uint32_t f = 0; f < xr_lir_function_count(m); ++f) {
        XrLirFunction function = {0}; XrLirFunctionView view = {0};
        OK(xr_lir_function_at(m, f, &function)); OK(xr_lir_function_view(m, function, &view));
        if (!view.name || view.name_length <= length || view.name[view.name_length - length - 1] != '_' ||
            memcmp(view.name + view.name_length - length, name, length)) continue;
        for (uint32_t b = 0; b < view.block_count; ++b) {
            XrLirBlock block = {0}; XrLirBlockView body = {0};
            OK(xr_lir_block_at(m, function, b, &block)); OK(xr_lir_block_view(m, block, &body));
            for (uint32_t i = 0; i < body.instruction_count; ++i) {
                XrLirInstructionView v = {0}; OK(xr_lir_instruction_view(m, block, i, &v));
                XrLirArrayIntrinsic shape = {0};
                if (operation >= 0) count += v.op == XR_LIR_CALL_INTRINSIC &&
                    xr_lir_array_intrinsic_view(m, v.intrinsic, &shape) == XR_LIR_OK && (int)shape.operation == operation;
                else count += v.op == op;
            }
        }
    }
    return count;
}
/* The lowered program holds its local Array: element reads and pushes are
 * held operations and no intrinsic access remains. */
static void array_held_source(const char *text, const char *function, uint32_t pushes, uint32_t gets) {
    XrLirLowered output=lower_text(text);
    CHECK(array_ops(output.module, function, XR_LIR_ARRAY_HOLD, -1) == 1 &&
        array_ops(output.module, function, XR_LIR_ARRAY_UNHOLD, -1) == 1 &&
        array_ops(output.module, function, XR_LIR_ARRAY_HELD_PUSH, -1) == pushes &&
        array_ops(output.module, function, XR_LIR_ARRAY_HELD_GET, -1) == gets &&
        !array_ops(output.module, function, 0, XR_LIR_ARRAY_OP_PUSH) &&
        !array_ops(output.module, function, 0, XR_LIR_ARRAY_OP_GET));
    xr_lir_lowered_free(&output);
}

static void array_readonly_original_source(void) {
    /* Original complete push-plus-sum workload; only compilation is observed. */
    array_held_source("fn main() {\n"
        "    var a: Array<i64> = []\n    var i = 0\n    while (i < 5000000) {\n"
        "        a.push(i)\n        i = i + 1\n    }\n    var total = 0\n    i = 0\n"
        "    while (i < len(a)) {\n        total = total + a[i]\n        i = i + 1\n    }\n"
        "    print(total)\n}\nmain()\n", "main", 1, 1);
}

static void array_readonly_invariant_bound_source(void) {
    /* The ten-million-element workload compares against a formal bound. */
    array_held_source("fn push_sum(n: i64) -> i64 {\n"
        "    var values: Array<i64> = []\n"
        "    for (var i: i64 = 0; i < n; i++) {\n"
        "        values.push(i)\n"
        "    }\n"
        "    var sum: i64 = 0\n"
        "    for (var i: i64 = 0; i < n; i++) {\n"
        "        sum += values[i]\n"
        "    }\n"
        "    return sum\n"
        "}\n\n"
        "const n = 10000000\n"
        "print(push_sum(n))\n", "push_sum", 1, 1);
}

/* A display after the loop sees the unheld owner directly; the copy it used
 * to take stays elided, and the snapshot keeps its own retained owner. */
static void array_push_exit_retained_source(void) {
    static const char text[] =
        "fn show_window(end: i64, start: i64) {\n"
        "    var values: Array<i64> = [9]\n    var i = start\n    while (i < end) {\n"
        "        values.push(i)\n        i = i + 1\n    }\n    print(values)\n}\n\n"
        "fn show_snapshot(end: i64) {\n    var values: Array<i64> = [40, 50]\n"
        "    const snapshot = values\n    var i = 0\n    while (i < end) {\n"
        "        values.push(i)\n        i = i + 1\n    }\n    print(snapshot)\n    print(values)\n}\n\n"
        "show_window(0, 0)\nshow_window(3, 0)\nshow_window(9, -2)\nshow_window(7, 9)\n"
        "show_window(9223372036854775807, 9223372036854775802)\nshow_snapshot(7)\n";
    XrLirLowered output=lower_text(text);
    CHECK(array_ops(output.module, "show_window", XR_LIR_ARRAY_HELD_PUSH, -1) == 1 &&
        !array_ops(output.module, "show_window", XR_LIR_ARRAY_RETAIN, -1) &&
        array_ops(output.module, "show_window", 0, XR_LIR_ARRAY_OP_DISPLAY) == 1);
    CHECK(array_ops(output.module, "show_snapshot", XR_LIR_ARRAY_HELD_PUSH, -1) == 1 &&
        array_ops(output.module, "show_snapshot", XR_LIR_ARRAY_RETAIN, -1) == 1 &&
        array_ops(output.module, "show_snapshot", 0, XR_LIR_ARRAY_OP_DISPLAY) == 2);
    xr_lir_lowered_free(&output);
}

static void array_reference_mutator_transport(void) {
    XrLirLowered output = lower_text("fn update(values:ref Array<u64>,value:u64){values[0]=value\n"
        "values.push(value)}\nvar values:Array<u64>=[0]\nupdate(ref values,18446744073709551615)\n");
    uint32_t mutators = 0;
    for (uint32_t f = 0; f < xr_lir_function_count(output.module); ++f) {
        XrLirFunction function = {0};
        XrLirFunctionView view = {0};
        OK(xr_lir_function_at(output.module, f, &function));
        OK(xr_lir_function_view(output.module, function, &view));
        if (!view.parameter_count || view.parameter_types[0] != XR_LIR_ARRAY_REF) continue;
        for (uint32_t b = 0; b < view.block_count; ++b) {
            XrLirBlock block = {0};
            XrLirBlockView body = {0};
            OK(xr_lir_block_at(output.module, function, b, &block));
            OK(xr_lir_block_view(output.module, block, &body));
            for (uint32_t i = 0; i < body.instruction_count; ++i) {
                XrLirInstructionView op = {0};
                OK(xr_lir_instruction_view(output.module, block, i, &op));
                CHECK(op.op != XR_LIR_ARRAY_REF_READ && op.op != XR_LIR_ARRAY_REF_WRITE && op.op != XR_LIR_CELL_NEW);
                if (op.op != XR_LIR_CALL_INTRINSIC) continue;
                XrLirArrayIntrinsic shape = {0};
                OK(xr_lir_array_intrinsic_view(output.module, op.intrinsic, &shape));
                CHECK(shape.id && (shape.operation == XR_LIR_ARRAY_OP_SET || shape.operation == XR_LIR_ARRAY_OP_PUSH));
                XrLirType receiver = XR_LIR_TYPE_INVALID;
                OK(xr_lir_value_type(output.module, (XrLirValue){output.module, function.id, op.operands[0]}, &receiver));
                CHECK(receiver == XR_LIR_ARRAY_REF);
                ++mutators;
            }
        }
    }
    CHECK(mutators == 2);
    xr_lir_lowered_free(&output);
}

static void array_sources(void) {
    array_reference_mutator_transport();
    array_readonly_original_source();
    array_readonly_invariant_bound_source();
    array_push_exit_retained_source();
    static const char *cases[] = {
        "fn count(xs:Array<i64>)->i64{return len(xs)}\nprint(count([]))\n",
        "fn choose(flag:bool,a:Array<i64>,b:Array<i64>)->Array<i64>{return flag?copy a:copy b}\n"
        "const xs=choose(true,[11],[22])\nprint(xs[0])\n",
        "fn local()->i64{var xs=[1,2]\nconst saved=xs\nxs.push(3)\nxs[0]=9\n"
        "return saved[0]*100+xs[0]*10+len(xs)}\nprint(local())\n",
        "var xs=[1,2]\nfn update(n:i64){if(n>0){xs.push(n)\nxs[0]=7}}\n"
        "update(3)\nprint(xs[0])\nprint(len(xs))\n",
        "fn text(xs:Array<string>)->Array<string>{var result=copy xs\nresult.push(\"tail\")\n"
        "result[0]=\"head\"\nreturn result}\nconst original=[\"old\"]\n"
        "const changed=text(original)\nprint(original[0])\nprint(changed[0])\n",
        "var words:Array<string>=[]\nfn add(n:i64){var i=0\nwhile(i<n){words.push(\"x\")\ni=i+1}}\n"
        "add(3)\nprint(len(words))\n",
        "fn loop(n:i64)->i64{const xs=[7,8]\nvar sum=0\nvar i=0\n"
        "while(i<n){sum=sum+xs[i%2]\ni=i+1}\nreturn sum}\nprint(loop(4))\n",
        "fn loop(n:i64)->i64{var sum=0\nvar i=0\nwhile(i<n){var xs=[i]\n"
        "xs.push(i+1)\nsum=sum+xs[0]+xs[1]\ni=i+1}\nreturn sum}\nprint(loop(3))\n",
        "fn fill(n:i64,value:i64)->Array<i64>{return Array<i64>(n,value)}\nprint(len(fill(16,7)))\n",
        "fn fill(n:i64,value:string)->Array<string>{return Array<string>(n,value)}\nprint(len(fill(3,\"seed\")))\n",
        "fn narrow(n:i64)->u8{return n as u8}\nconst bytes:Array<u8>=[narrow(257),255]\n"
        "print(bytes[0] as i64)\n",
        "fn words(value:u64)->Array<u64>{return [value,value]}\n"
        "const values=words(18446744073709551615)\nprint(values[1] as i64)\n",
        "fn append(values:ref Array<u8>,value:u8){values.push(value)}\n"
        "var values:Array<u8>=[1]\nappend(ref values,2)\n"
        "fn local(){var values:Array<u8>=[3]\nappend(ref values,4)}\nlocal()\n",
        "var values:Array<u64>=[18446744073709551615]\n"
        "fn inspect(){values=[9223372036854775808]}\n"
        "fn update(other:ref Array<u64>){other.push(7)\ninspect()\nother.push(9)}\n"
        "update(ref values)\nprint(values[1] as i64)\n",
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        if (i + 1 == sizeof(cases) / sizeof(cases[0])) {
            source_fixture_rejected(cases[i],
                "E0382: the ref to the module variable `values` conflicts with the call of `update`, which uses it in `inspect`");
            continue;
        }
        XrLirLowered output = lower_text(cases[i]);
        /* Five byte-only rows: string copy, then one repeat and one append per receiver. */
        CHECK(xr_lir_intrinsic_count(output.module) == 5 * (XR_LIR_ARRAY_OP_RESERVE + 3) + 5);
        XrLirModule *copy = NULL;
        OK(xr_lir_internal_copy(output.module, &copy, NULL));
        xr_lir_lowered_free(&output);
        OK(xr_lir_verify(copy, NULL));
        xr_lir_module_destroy(copy);
    }
    XrLirLowered flow = lower_text("fn nested(a:bool,b:bool)->i64{if(a){var xs=[7,8]\n"
        "const saved=xs\nif(b){xs.push(9)}else{xs[0]=2}\nreturn saved[0]*10+xs[0]}\nreturn 0}\nprint(nested(true,false))\n");
    XrLirIntrinsic signature = {0};
    XrLirArrayIntrinsic array = {0};
    static const XrLirType receivers[] = {XR_LIR_ARRAY_CELL, XR_LIR_ARRAY_REF};
    for (uint32_t i = 0; i < 2; ++i) {
        uint32_t append = 0;
        OK(xr_lir_array_mutator(flow.module, XR_LIR_U8, receivers[i], XR_LIR_ARRAY_OP_APPEND_BYTES, &append));
        OK(xr_lir_intrinsic_view(flow.module, append, &signature));
        OK(xr_lir_array_intrinsic_view(flow.module, append, &array));
        CHECK(signature.parameter_count == 2 && signature.parameters[0] == receivers[i] &&
              signature.parameters[1] == XR_LIR_ARRAY && signature.result == XR_LIR_UNIT);
        CHECK(array.operation == XR_LIR_ARRAY_OP_APPEND_BYTES && array.parameter_elements[0] == XR_LIR_U8 &&
              array.parameter_elements[1] == XR_LIR_U8);
        CHECK(xr_lir_array_mutator(flow.module, XR_LIR_I64, receivers[i],
                                  XR_LIR_ARRAY_OP_APPEND_BYTES, &append) == XR_LIR_UNSUPPORTED && !append);
        uint32_t repeat = 0;
        OK(xr_lir_array_mutator(flow.module, XR_LIR_U8, receivers[i], XR_LIR_ARRAY_OP_REPEAT_BYTES, &repeat));
        OK(xr_lir_intrinsic_view(flow.module, repeat, &signature));
        CHECK(signature.parameter_count == 3 && signature.parameters[0] == receivers[i] &&
              signature.parameters[1] == XR_LIR_I64 && signature.parameters[2] == XR_LIR_I64 &&
              signature.result == XR_LIR_UNIT);
    }
    xr_lir_lowered_free(&flow);
    /* Only a program that takes a part of an element apart has the row that
     * leaves the element empty, one for each such element type. */
    flow = lower_text("struct Row{names:Array<string>;id:i64}\nfn add(names:ref Array<string>){names.push(\"a\")}\n"
        "fn both(){var rows=[Row{names:[],id:1}]\nrows[0].names.push(\"b\")\nadd(ref rows[0].names)\n"
        "rows[0].id=2\nprint(len(rows[0].names))}\nboth()\n");
    XrLirModule *again = NULL;
    OK(xr_lir_internal_copy(flow.module, &again, NULL));
    xr_lir_lowered_free(&flow);
    OK(xr_lir_verify(again, NULL));
    uint32_t vacates = 0;
    for (uint32_t id = 1; id <= xr_lir_intrinsic_count(again); ++id) {
        if (xr_lir_array_intrinsic_view(again, id, &array) != XR_LIR_OK || array.operation != XR_LIR_ARRAY_OP_VACATE)
            continue;
        OK(xr_lir_intrinsic_view(again, id, &signature));
        CHECK(signature.parameter_count == 2 && signature.parameters[0] == XR_LIR_ARRAY_CELL &&
              signature.parameters[1] == XR_LIR_I64 && signature.result == XR_LIR_UNIT);
        ++vacates;
    }
    CHECK(vacates == 1);
    xr_lir_module_destroy(again);
    char large[8192];
    size_t used = (size_t)snprintf(large, sizeof(large), "const xs=[");
    for (unsigned i = 0; i < 300; ++i) {
        int count = snprintf(large + used, sizeof(large) - used, "%s%u", i ? "," : "", i);
        CHECK(count > 0 && (size_t)count < sizeof(large) - used);
        used += (size_t)count;
    }
    CHECK(snprintf(large + used, sizeof(large) - used, "]\nprint(xs[299])\n") > 0);
    XrLirLowered output = lower_text(large);
    xr_lir_lowered_free(&output);
    XrLirLowered flags = lower_text("const xs:Array<bool>=[true]\nfn size()->i64{return len(xs)}\nprint(size())\n");
    XrLirStateLayout slots = {0};
    OK(xr_lir_state_layout_view(flags.module, &slots));
    CHECK(slots.slot_count == 1 && slots.slots[0].payload == XR_LIR_ARRAY &&
        slots.slots[0].array_element == XR_LIR_I1 && !slots.slots[0].mutable);
    xr_lir_lowered_free(&flags);
    XrLirLowered letters = lower_text("var letters:Array<rune>=['a']\n"
        "fn append(){letters.push('b')}\nappend()\nprint(len(letters))\n");
    XrLirModule *rebuilt = NULL;
    OK(xr_lir_internal_copy(letters.module, &rebuilt, NULL));
    xr_lir_lowered_free(&letters);
    OK(xr_lir_verify(rebuilt, NULL));
    OK(xr_lir_state_layout_view(rebuilt, &slots));
    CHECK(slots.slot_count == 1 && slots.slots[0].payload == XR_LIR_ARRAY &&
        slots.slots[0].array_element == XR_LIR_RUNE && slots.slots[0].mutable);
    xr_lir_module_destroy(rebuilt);
    source_fixture_rejected("const flags:Array<bool>=[true]\n"
        "fn write(flags:ref Array<bool>){flags[0]=false}\nwrite(ref flags)\n",
        "E0356: a ref argument must be a `var`, or a field or element of one");
    source_fixture_rejected("var letters:Array<rune>=['A']\n"
        "fn write(values:ref Array<u32>){values[0]=65}\nwrite(ref letters)\n",
        "E0352: this value has another type than this place needs");
    XrLirLowered nested = lower_text("const xs:Array<Array<i64>>=[[1]]\nprint(xs[0][0])\n");
    xr_lir_lowered_free(&nested);
}
