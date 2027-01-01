/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_c.c - Independent scalar C fixtures and owned publication checks
 */
#include "lir/xlir_builder.h"
#include "lir/xlir_c.h"
#include "lir/xlir_verify.h"
#include "native_entry_lookup.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XR_LIR_OK)

#include "lir_string_map_lookup_fixture.h"

static XrLirModule *module;
static XrLirFunction root;

static XrLirFunction function(const char *name, const XrLirType *parameters, uint32_t count,
                              XrLirType result) {
    XrLirFunction f;
    XrLirFunctionSpec spec = {.name = name, .name_length = strlen(name), .parameters = parameters,
        .parameter_count = count, .result = result};
    OK(xr_lir_declare_function(module, &spec, &f));
    OK(xr_lir_define_function(module, f));
    return f;
}
static XrLirBlock block(XrLirFunction f, const XrLirType *parameters, uint32_t count) {
    XrLirBlock b;
    OK(xr_lir_add_block(module, f, parameters, count, &b));
    return b;
}
static XrLirValue constant(XrLirBlock b, XrLirType type, uint64_t bits) {
    XrLirValue result;
    XrLirInstruction v = {.op = XR_LIR_CONST, .type = type, .bits = bits};
    OK(xr_lir_emit_value(module, b, &v, &result));
    return result;
}
static XrLirValue operation(XrLirBlock b, XrLirOp op, XrLirType type, XrLirValue a,
                            XrLirValue other) {
    XrLirValue operands[] = {a, other}, result;
    XrLirInstruction v = {.op = op, .type = type, .operands = operands,
        .operand_count = other.id ? 2 : 1};
    OK(xr_lir_emit_value(module, b, &v, &result));
    return result;
}
static XrLirValue compare(XrLirBlock b, XrLirPredicate predicate, XrLirValue a, XrLirValue other) {
    XrLirValue operands[] = {a, other}, result;
    XrLirInstruction v = {.op = XR_LIR_ICMP, .type = XR_LIR_I1, .operands = operands,
        .operand_count = 2, .predicate = predicate};
    OK(xr_lir_emit_value(module, b, &v, &result));
    return result;
}
static XrLirValue call(XrLirBlock b, XrLirFunction f, const XrLirValue *args, uint32_t count) {
    XrLirValue result;
    XrLirInstruction v = {.op = XR_LIR_CALL, .type = XR_LIR_I64, .callee = f,
        .operands = args, .operand_count = count};
    OK(xr_lir_emit_value(module, b, &v, &result));
    return result;
}
static void ret(XrLirBlock b, XrLirValue value) {
    XrLirInstruction v = {.op = XR_LIR_RET, .type = XR_LIR_UNIT,
        .operands = value.id ? &value : NULL, .operand_count = value.id ? 1 : 0};
    OK(xr_lir_set_terminator(module, b, &v));
}
static void branch(XrLirBlock from, XrLirBlock to, const XrLirValue *values, uint32_t count) {
    XrLirInstruction v = {.op = XR_LIR_BR, .type = XR_LIR_UNIT, .edge_count = 1,
        .edges = {{to, values, count}}};
    OK(xr_lir_set_terminator(module, from, &v));
}
static void conditional(XrLirBlock from, XrLirValue condition, XrLirEdge a, XrLirEdge b) {
    XrLirInstruction v = {.op = XR_LIR_CONDBR, .type = XR_LIR_UNIT,
        .operands = &condition, .operand_count = 1, .edge_count = 2, .edges = {a, b}};
    OK(xr_lir_set_terminator(module, from, &v));
}
#include "lir_c_state_cases.h"

static XrLirBlock root_block(void) {
    root = function("explicit root", NULL, 0, XR_LIR_I64);
    XrLirBlock b = block(root, NULL, 0);
    OK(xr_lir_set_entry(module, root, b));
    return b;
}
static void arithmetic(void) {
    XrLirBlock b = root_block();
    XrLirValue total = constant(b, XR_LIR_I64, 0);
    for (XrLirType type = XR_LIR_I8; type <= XR_LIR_U64; ++type) {
        unsigned ordinal = type <= XR_LIR_I64 ? (unsigned) (type - XR_LIR_I8)
            : (unsigned) (type - XR_LIR_U8);
        unsigned width = 8u << ordinal;
        uint64_t mask = width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1;
        XrLirValue one = constant(b, type, 1);
        XrLirValue maximum = constant(b, type, mask);
        XrLirValue zero = operation(b, XR_LIR_ADD, type, maximum, one);
        XrLirValue minus_one = operation(b, XR_LIR_SUB, type, zero, one);
        XrLirValue neg = operation(b, XR_LIR_NEG, type, minus_one, (XrLirValue) {0});
        XrLirValue product = operation(b, XR_LIR_MUL, type, maximum, maximum);
        XrLirValue sum = operation(b, XR_LIR_ADD, type, product, neg);
        XrLirValue widened = operation(b, XR_LIR_INTCAST, XR_LIR_I64, sum, (XrLirValue) {0});
        total = operation(b, XR_LIR_ADD, XR_LIR_I64, total, widened);
    }
    /* uint16 multiplication must not first overflow the promoted signed int. */
    XrLirValue u16 = constant(b, XR_LIR_U16, UINT16_MAX);
    XrLirValue product = operation(b, XR_LIR_MUL, XR_LIR_U16, u16, u16);
    XrLirValue wide = operation(b, XR_LIR_INTCAST, XR_LIR_I64, product, (XrLirValue) {0});
    ret(b, operation(b, XR_LIR_ADD, XR_LIR_I64, total, wide));
}
static void extremes(void) {
    XrLirBlock b = root_block();
    XrLirValue minimum = constant(b, XR_LIR_I64, UINT64_C(0x8000000000000000));
    XrLirValue neg = operation(b, XR_LIR_NEG, XR_LIR_I64, minimum, (XrLirValue) {0});
    XrLirValue diff = operation(b, XR_LIR_SUB, XR_LIR_I64, neg, minimum);
    XrLirValue negative = constant(b, XR_LIR_I8, 255);
    XrLirValue extended = operation(b, XR_LIR_INTCAST, XR_LIR_I64, negative, (XrLirValue) {0});
    XrLirValue narrow = operation(b, XR_LIR_INTCAST, XR_LIR_U8, minimum, (XrLirValue) {0});
    XrLirValue z = operation(b, XR_LIR_INTCAST, XR_LIR_I64, narrow, (XrLirValue) {0});
    diff = operation(b, XR_LIR_ADD, XR_LIR_I64, diff, extended);
    ret(b, operation(b, XR_LIR_ADD, XR_LIR_I64, diff, z));
}
static void overflow(void) {
    XrLirBlock b = root_block();
    XrLirValue maximum = constant(b, XR_LIR_I64, INT64_MAX);
    XrLirValue one = constant(b, XR_LIR_I64, 1), two = constant(b, XR_LIR_I64, 2);
    XrLirValue minimum = operation(b, XR_LIR_ADD, XR_LIR_I64, maximum, one);
    XrLirValue minus_two = operation(b, XR_LIR_MUL, XR_LIR_I64, maximum, two);
    ret(b, operation(b, XR_LIR_SUB, XR_LIR_I64, minus_two, minimum));
}
static void fib(void) {
    XrLirType i64 = XR_LIR_I64;
    XrLirFunction f = function("fib", &i64, 1, i64);
    XrLirBlock entry = block(f, NULL, 0), base = block(f, NULL, 0), recursive = block(f, NULL, 0);
    OK(xr_lir_set_entry(module, f, entry));
    XrLirValue n;
    OK(xr_lir_function_parameter(module, f, 0, &n));
    XrLirValue two = constant(entry, i64, 2);
    XrLirValue condition = compare(entry, XR_LIR_LT, n, two);
    conditional(entry, condition, (XrLirEdge) {base, NULL, 0}, (XrLirEdge) {recursive, NULL, 0});
    ret(base, n);
    XrLirValue one = constant(recursive, i64, 1);
    XrLirValue nm1 = operation(recursive, XR_LIR_SUB, i64, n, one);
    XrLirValue nm2 = operation(recursive, XR_LIR_SUB, i64, n, two);
    XrLirValue a = call(recursive, f, &nm1, 1), b = call(recursive, f, &nm2, 1);
    ret(recursive, operation(recursive, XR_LIR_ADD, i64, a, b));
    XrLirBlock r = root_block();
    XrLirValue argument = constant(r, i64, 32);
    ret(r, call(r, f, &argument, 1));
}
static void parallel(bool same_target, bool selected) {
    XrLirBlock entry = root_block();
    XrLirType types[] = {XR_LIR_I64, XR_LIR_I64, XR_LIR_I64};
    XrLirBlock loop = block(root, types, 3), exit_block = block(root, NULL, 0);
    XrLirValue x, y, iteration;
    OK(xr_lir_block_parameter(module, loop, 0, &x));
    OK(xr_lir_block_parameter(module, loop, 1, &y));
    OK(xr_lir_block_parameter(module, loop, 2, &iteration));
    XrLirValue a = constant(entry, XR_LIR_I64, 12), b = constant(entry, XR_LIR_I64, 34);
    XrLirValue zero = constant(entry, XR_LIR_I64, 0);
    XrLirValue initial[] = {a, b, zero};
    if (same_target) {
        XrLirValue other[] = {b, a, zero};
        XrLirValue cond = constant(entry, XR_LIR_I1, selected ? 1 : 0);
        conditional(entry, cond, (XrLirEdge) {loop, initial, 3}, (XrLirEdge) {loop, other, 3});
        branch(loop, exit_block, NULL, 0);
    } else {
        branch(entry, loop, initial, 3);
        XrLirValue one = constant(loop, XR_LIR_I64, 1), three = constant(loop, XR_LIR_I64, 3);
        XrLirValue next = operation(loop, XR_LIR_ADD, XR_LIR_I64, iteration, one);
        XrLirValue cond = compare(loop, XR_LIR_LT, next, three);
        XrLirValue swapped[] = {selected ? x : y, x, next};
        conditional(loop, cond, (XrLirEdge) {loop, swapped, 3}, (XrLirEdge) {exit_block, NULL, 0});
    }
    XrLirValue hundred = constant(exit_block, XR_LIR_I64, 100);
    XrLirValue high = operation(exit_block, XR_LIR_MUL, XR_LIR_I64, x, hundred);
    ret(exit_block, operation(exit_block, XR_LIR_ADD, XR_LIR_I64, high, y));
}
static void unused_float(void) {
    XrLirFunction unused = function("main", NULL, 0, XR_LIR_F64);
    XrLirBlock b = block(unused, NULL, 0);
    OK(xr_lir_set_entry(module, unused, b));
    ret(b, constant(b, XR_LIR_F64, UINT64_C(0x3ff0000000000000)));
    b = root_block();
    ret(b, constant(b, XR_LIR_I64, 42));
}
static void small_result(bool unit) {
    root = function("selected", NULL, 0, unit ? XR_LIR_UNIT : XR_LIR_I1);
    XrLirBlock b = block(root, NULL, 0);
    OK(xr_lir_set_entry(module, root, b));
    ret(b, unit ? (XrLirValue) {0} : constant(b, XR_LIR_I1, 1));
}
static void output_call(const char *kind) {
    XrLirBlock b = root_block();
    XrLirValue value = constant(b, XR_LIR_I64, 5);
    XrLirInstruction call = {.op = XR_LIR_PRINT, .type = XR_LIR_UNIT,
        .operands = &value, .operand_count = 1};
    if (strcmp(kind, "output-unknown")) {
        static const char path[] = "odd\"\\\303\251\n.xr";
        call.source = (XrLirSource) {path, sizeof(path) - 1, 4, 3, 4, 3};
        if (!strcmp(kind, "output-range")) {
            call.source.end_line = 5;
            call.source.end_column = 8;
        }
    }
    OK(xr_lir_emit_effect(module, b, &call));
    ret(b, constant(b, XR_LIR_I64, 0));
}
static void clock_output(void) {
    XrLirBlock b = root_block();
    XrLirFunction clock;
    XrLirFunctionSpec spec = {.name = "xrt_clock_monotonic_nanos", .name_length = 25,
        .result = XR_LIR_I64, .kind = XR_LIR_FUNCTION_EXTERNAL,
        .extern_kind = XR_LIR_EXTERN_NATIVE,
        .native_entry = native_entry_find("xrt_clock_monotonic_nanos")};
    OK(xr_lir_declare_function(module, &spec, &clock));
    XrLirInstruction call = {.op = XR_LIR_CALL, .type = XR_LIR_I64, .callee = clock};
    XrLirValue value;
    OK(xr_lir_emit_value(module, b, &call, &value));
    ret(b, value);
}
static XrLirType fixture_result(const char *name) {
    if (!strcmp(name, "unit") || !strcmp(name, "typed-unit")) return XR_LIR_UNIT;
    if (!strcmp(name, "bool") || !strcmp(name, "typed-bool")) return XR_LIR_I1;
    if (!strcmp(name, "typed-u64")) return XR_LIR_U64;
    return XR_LIR_I64;
}
static void typed_output(const char *name) {
    XrLirType result = fixture_result(name), i64 = XR_LIR_I64;
    root = function("typed root", NULL, 0, result);
    XrLirBlock entry = block(root, NULL, 0);
    OK(xr_lir_set_entry(module, root, entry));
    XrLirFunction initialize = function("initializer", NULL, 0, XR_LIR_UNIT);
    XrLirBlock init = block(initialize, NULL, 0);
    OK(xr_lir_set_entry(module, initialize, init));
    XrLirValue value = constant(init, i64, 5);
    static const char path[] = "typed-root.xr";
    XrLirInstruction output = {.op = XR_LIR_PRINT, .type = XR_LIR_UNIT,
        .operands = &value, .operand_count = 1,
        .source = {path, sizeof(path) - 1, 2, 1, 2, 1}};
    OK(xr_lir_emit_effect(module, init, &output));
    ret(init, (XrLirValue) {0});
    bool recursive = !strcmp(name, "typed-root-call");
    XrLirBlock body = entry;
    if (recursive) {
        XrLirBlock dead = block(root, NULL, 0);
        body = block(root, NULL, 0);
        XrLirValue condition = constant(entry, XR_LIR_I1, 0);
        conditional(entry, condition, (XrLirEdge) {dead, NULL, 0}, (XrLirEdge) {body, NULL, 0});
        ret(dead, call(dead, root, NULL, 0));
    }
    XrLirInstruction start = {.op = XR_LIR_CALL, .type = XR_LIR_UNIT, .callee = initialize};
    OK(xr_lir_emit_effect(module, body, &start));
    if (result == XR_LIR_UNIT) {
        /* The final scalar callee must not change the selected void ABI. */
        XrLirFunction scalar = function("last scalar", NULL, 0, i64);
        XrLirBlock scalar_body = block(scalar, NULL, 0);
        OK(xr_lir_set_entry(module, scalar, scalar_body));
        ret(scalar_body, constant(scalar_body, i64, 17));
        (void)call(body, scalar, NULL, 0);
        ret(body, (XrLirValue) {0});
    } else {
        uint64_t bits = result == XR_LIR_U64 ? UINT64_MAX : result == XR_LIR_I1 ? 1
            : recursive ? 9 : UINT64_C(0x8000000000000000);
        ret(body, constant(body, result, bits));
    }
}
static void fixed_division(void) {
    XrLirBlock entry = root_block();
    XrLirValue input = constant(entry, XR_LIR_I64, 7), result = input;
    const char *names[] = {"quotient3", "remainder3", "quotientNegative97", "remainderNegative97",
                           "quotientNegative1", "remainderNegative1"};
    for (unsigned i = 0; i < 6; ++i) {
        XrLirType type = XR_LIR_I64;
        XrLirFunction f = function(names[i], &type, 1, type);
        XrLirBlock b = block(f, NULL, 0);
        OK(xr_lir_set_entry(module, f, b));
        XrLirValue n;
        OK(xr_lir_function_parameter(module, f, 0, &n));
        XrLirValue rhs = constant(b, type, i < 2 ? 3 : i < 4 ? (uint64_t)-INT64_C(97) : UINT64_MAX);
        ret(b, operation(b, i % 2 ? XR_LIR_REM : XR_LIR_DIV, type, n, rhs));
        result = call(entry, f, &input, 1);
    }
    ret(entry, result);
}
#include "lir_fixed_c_cases.h"

static void nullable_float_metadata(void) {
    XrLirType nullable;
    OK(xr_lir_nullable_type(module, XR_LIR_F32, &nullable));
    XrLirFunction forward = function("nullable_float_forward", &nullable, 1, nullable);
    XrLirBlock body = block(forward, NULL, 0);
    OK(xr_lir_set_entry(module, forward, body));
    XrLirValue input;
    OK(xr_lir_function_parameter(module, forward, 0, &input));
    ret(body, input);
    root = function("nullable_float_metadata", NULL, 0, XR_LIR_I64);
    XrLirBlock entry = block(root, NULL, 0);
    OK(xr_lir_set_entry(module, root, entry));
    XrLirValue none = fixed_c_emit(entry, XR_LIR_NULLABLE_NONE, nullable, NULL, 0);
    none = fixed_c_call(entry, forward, nullable, none);
    XrLirValue present = fixed_c_emit(entry, XR_LIR_NULLABLE_IS_SOME, XR_LIR_I1, &none, 1);
    XrLirBlock some = block(root, NULL, 0), missing = block(root, NULL, 0);
    conditional(entry, present, (XrLirEdge){some, NULL, 0}, (XrLirEdge){missing, NULL, 0});
    ret(some, constant(some, XR_LIR_I64, 1));
    ret(missing, constant(missing, XR_LIR_I64, 0));
}

static void build(const char *name) {
    OK(xr_lir_module_create(NULL, &module));
    if (!strncmp(name, "fixed-", 6)) fixed_c_fixture(name);
    else if (!strcmp(name, "divrem")) fixed_division();
    else if (!strcmp(name, "nullable-f32-none")) nullable_float_metadata();
    else if (!strcmp(name, "arithmetic")) arithmetic();
    else if (!strcmp(name, "extremes")) extremes();
    else if (!strcmp(name, "overflow")) overflow();
    else if (!strcmp(name, "fib")) fib();
    else if (!strcmp(name, "swap")) parallel(false, false);
    else if (!strcmp(name, "self")) parallel(false, true);
    else if (!strcmp(name, "same-true")) parallel(true, true);
    else if (!strcmp(name, "same-false")) parallel(true, false);
    else if (!strcmp(name, "state-ref-even")) c_state_reference_cycle(4);
    else if (!strcmp(name, "state-ref-odd")) c_state_reference_cycle(5);
    else if (!strcmp(name, "unused")) unused_float();
    else if (!strcmp(name, "unit")) small_result(true);
    else if (!strcmp(name, "bool")) small_result(false);
    else if (!strcmp(name, "clock-output")) clock_output();
    else if (!strncmp(name, "output-", 7)) output_call(name);
    else if (!strncmp(name, "typed-", 6)) typed_output(name);
    else CHECK(false);
    OK(xr_lir_module_finish(module, NULL));
}
static XrCompileResources *resources(void) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *r = NULL;
    CHECK(xr_compile_resources_new(&limits, &r) == XR_COMPILE_RESOURCE_OK);
    return r;
}
/* An upper bound alone cannot force a continuation, even in a cycle.
 * A root-only adapter drives a waiting relay on the startup stack. */
static void ready_call_conventions(bool recursive, bool waits, bool adapter) {
    OK(xr_lir_module_create(NULL, &module));
    XrLirFunction functions[4];
    const char *names[] = {"leaf", "relay", "wait", "root"};
    XrLirBlock body[4];
    for (unsigned i = 0; i < 4; ++i) {
        XrLirFunctionSpec spec = {.name=names[i], .name_length=strlen(names[i]), .result=XR_LIR_I64,
            .may_suspend=true};
        OK(xr_lir_declare_function(module, &spec, &functions[i]));
        OK(xr_lir_define_function(module, functions[i]));
        body[i] = block(functions[i], NULL, 0);
        OK(xr_lir_set_entry(module, functions[i], body[i]));
    }
    if (waits)
        OK(xr_lir_emit_effect(module, body[0], &(XrLirInstruction){.op=XR_LIR_SLEEP, .bits=1, .type=XR_LIR_UNIT}));
    if (recursive) {
        XrLirBlock exit = block(functions[0], NULL, 0), again = block(functions[0], NULL, 0);
        conditional(body[0], constant(body[0], XR_LIR_I1, 1),
            (XrLirEdge){.target=exit}, (XrLirEdge){.target=again});
        ret(again, call(again, functions[1], NULL, 0));
        ret(exit, constant(exit, XR_LIR_I64, 7));
    } else ret(body[0], constant(body[0], XR_LIR_I64, 7));
    ret(body[1], call(body[1], functions[0], NULL, 0));
    if (!adapter)
        OK(xr_lir_emit_effect(module, body[2], &(XrLirInstruction){.op=XR_LIR_SLEEP, .bits=1, .type=XR_LIR_UNIT}));
    ret(body[2], call(body[2], functions[1], NULL, 0));
    ret(body[3], call(body[3], functions[2], NULL, 0));
    OK(xr_lir_module_finish(module, NULL));
    XrCompileResources *r = resources();
    XrLirCOutput output = {0};
    XrLirCRequest request = {.module=module, .entry=functions[3], .resources=r, .translation_unit="ready.c"};
    XrLirCDiagnostic diagnostic = {0};
    XrLirCStatus status = xr_lir_emit_c(&request, &output, &diagnostic);
    if (status != XR_LIR_C_OK) fprintf(stderr, "ready calls: %s\n", diagnostic.message);
    CHECK(status == XR_LIR_C_OK && output.bytes && output.length);
    /* The cancellation checks of an upper bound are independent of its ABI. */
    CHECK(strstr(output.bytes, adapter ? "int64_t xrl_f3(void)" : "XrtTaskStep xrl_f3("));
    CHECK(strstr(output.bytes, waits ? "XrtTaskStep xrl_f2(" : "int64_t xrl_f2(void)"));
    CHECK(strstr(output.bytes, waits ? "XrtTaskStep xrl_f1(" : "int64_t xrl_f1(void)"));
    xr_lir_c_output_free(&output);
    xr_lir_module_destroy(module);
    module = NULL;
    xr_compile_resources_release(r);
}
/* Both relays contain only a call and its return. The nullable result
 * needs a destination owned by each caller. Discovering the outer relay
 * first must not turn it into a transparent step forwarder. */
static void placed_tail_calls(void) {
    OK(xr_lir_module_create(NULL, &module));
    XrLirType nullable;
    OK(xr_lir_nullable_type(module, XR_LIR_F32, &nullable));
    XrLirFunction functions[4];
    const char *names[] = {"value", "inner", "outer", "root"};
    for (unsigned i = 0; i < 4; ++i) {
        XrLirFunctionSpec spec = {.name=names[i], .name_length=strlen(names[i]),
            .result=i == 3 ? XR_LIR_I64 : nullable, .may_suspend=true};
        OK(xr_lir_declare_function(module, &spec, &functions[i]));
        OK(xr_lir_define_function(module, functions[i]));
        XrLirBlock b = block(functions[i], NULL, 0);
        OK(xr_lir_set_entry(module, functions[i], b));
        if (i == 0) {
            OK(xr_lir_emit_effect(module, b, &(XrLirInstruction){.op=XR_LIR_SLEEP, .bits=1, .type=XR_LIR_UNIT}));
            ret(b, fixed_c_emit(b, XR_LIR_NULLABLE_NONE, nullable, NULL, 0));
        } else {
            XrLirInstruction child = {.op=XR_LIR_CALL, .type=nullable, .callee=functions[i - 1]};
            XrLirValue value = {0};
            OK(xr_lir_emit_value(module, b, &child, &value));
            ret(b, i == 3 ? constant(b, XR_LIR_I64, 0) : value);
        }
    }
    OK(xr_lir_module_finish(module, NULL));
    XrCompileResources *r = resources();
    XrLirCRequest request = {.module=module, .entry=functions[3], .resources=r, .translation_unit="tail.c"};
    XrLirCOutput output = {0};
    XrLirCDiagnostic diagnostic = {0};
    XrLirCStatus status = xr_lir_emit_c(&request, &output, &diagnostic);
    if (status != XR_LIR_C_OK) fprintf(stderr, "placed tail calls: %s\n", diagnostic.message);
    CHECK(status == XR_LIR_C_OK && output.bytes && output.length);
    CHECK(strstr(output.bytes, "XrtTaskStep xrl_restore2("));
    CHECK(strstr(output.bytes, "XrtTaskStep xrl_restore3("));
    xr_lir_c_output_free(&output);
    xr_lir_module_destroy(module);
    module = NULL;
    xr_compile_resources_release(r);
}

static void nullable_float_scalar_transport(void) {
    OK(xr_lir_module_create(NULL, &module));
    XrLirType nullable;
    OK(xr_lir_nullable_type(module, XR_LIR_F32, &nullable));
    XrLirBlock entry = root_block();
    XrLirValue scalar = constant(entry, XR_LIR_F32, 0);
    (void)fixed_c_emit(entry, XR_LIR_NULLABLE_SOME, nullable, &scalar, 1);
    ret(entry, constant(entry, XR_LIR_I64, 0));
    OK(xr_lir_module_finish(module, NULL));
    XrCompileResources *r = resources();
    XrLirCRequest request = {module, root, r, "nullable_float", NULL};
    XrLirCOutput output = {0};
    XrLirCDiagnostic diagnostic = {0};
    /* A Nullable transports an f32 exactly through its native float carrier. */
    CHECK(xr_lir_emit_c(&request, &output, &diagnostic) == XR_LIR_C_OK &&
        output.bytes && output.length);
    (void)diagnostic;
    xr_lir_c_output_free(&output);
    xr_lir_module_destroy(module);
    module = NULL;
    xr_compile_resources_release(r);
}
static void emit(const char *name, const char *path) {
    build(name);
    XrCompileResources *r = resources();
    XrLirCRequest request = {module, root, r, "scalar-test", NULL};
    XrLirCOutput output = {0};
    XrLirCDiagnostic diagnostic = {0};
    XrLirCStatus status = xr_lir_emit_c(&request, &output, &diagnostic);
    if (status != XR_LIR_C_OK)
        fprintf(stderr, "C status %u: %s\n", (unsigned) status, diagnostic.message);
    CHECK(status == XR_LIR_C_OK && output.bytes && output.length);
    bool fixed_result = !strcmp(name, "fixed-return") || !strcmp(name, "fixed-state-return");
    if (fixed_result) {
        CHECK(output.entry_shape.kind == XR_LIR_TYPE_FIXED_ARRAY &&
            output.entry_shape.element == XR_LIR_U8 && output.entry_shape.count == 17 &&
            output.entry_layout.size == 17 && output.entry_layout.alignment == 1 &&
            output.entry_layout.scalar_count == 17 && !output.entry_layout.managed);
    } else CHECK(output.entry_result == fixture_result(name));
    xr_lir_module_destroy(module);
    module = NULL;
    xr_compile_resources_release(r);
    /* The generated text is consumed only after both producers are gone. */
    CHECK(strstr(output.bytes, "xray_lir_entry(void)") && !strstr(output.bytes, "({"));
    const char *bounds = strstr(output.bytes, "xrt_fatal_index(");
    CHECK(!strstr(output.bytes, ".bytes[xrl_index]") || bounds);
    bool records = !strncmp(name, "fixed-record-", 13);
    if (records) CHECK(bounds && !strstr(output.bytes, ".bytes[xrl_index]"));
    if (!strncmp(name, "fixed-window-", 13)) {
        CHECK(bounds && strstr(output.bytes, "xrt_fixed_window_bind(") && strstr(output.bytes, "xrt_native_bound_plan("));
        if (!strncmp(name, "fixed-window-record", 19)) {
            /* The row is copied only after its index has been checked. */
            const char *read = strstr(bounds, "memcpy(&input, (");
            CHECK(read && strstr(output.bytes, "xrt_window_range_reborrow("));
        } else CHECK(strstr(output.bytes, "xrt_module_borrow(") && strstr(bounds, ").data + (size_t)"));
    } else if (bounds) {
        const char *branch = strstr(output.bytes, "if ((uint64_t)xrl_index >= UINT64_C(");
        const char *capture = strstr(output.bytes, "volatile int64_t xrl_guard = xrl_index;");
        const char *load = strstr(output.bytes, records ? "(size_t)xrl_index * sizeof(" : ".bytes[xrl_index]");
        CHECK(branch && capture && load && branch < capture && capture < bounds && bounds < load);
    }
    if (!strcmp(name, "extremes")) {
        CHECK(strstr(output.bytes, "v1 = (int64_t)(-INT64_C(1) - INT64_C(9223372036854775807));"));
        CHECK(strstr(output.bytes, "v4 = (int8_t)(-INT64_C(1) - INT64_C(0));"));
    }
    if (!strcmp(name, "arithmetic")) {
        CHECK(strstr(output.bytes, "v1 = (int64_t)UINT64_C(0);"));
        CHECK(strstr(output.bytes, "= (uint64_t)UINT64_C(18446744073709551615);"));
    }
    if (!strcmp(name, "clock-output"))
        CHECK(strstr(output.bytes, "v1 = xrt_clock_monotonic_nanos(UINT32_C(0));"));
    if (!strncmp(name, "output-", 7)) {
        CHECK(strstr(output.bytes, "{xrl_print_text0, xrt_print_text_i64(xrl_print_text0, (int64_t)v1)}"));
        if (!strcmp(name, "output-unknown"))
            CHECK(strstr(output.bytes, "xrt_standalone_source_map = { NULL, UINT32_C(0), xrl_functions, ") &&
                  strstr(output.bytes, "xrt_print_line(xrl_print_pieces, UINT32_C(1), UINT32_C(0));"));
        else
            CHECK(strstr(output.bytes, "\\303\\251\\012.xr") &&
                  strstr(output.bytes, "xrt_print_line(xrl_print_pieces, UINT32_C(1), UINT32_C(1));"));
    }
    if (path) {
        FILE *file = fopen(path, "wb");
        CHECK(file && fwrite(output.bytes, 1, output.length, file) == output.length);
        CHECK(fclose(file) == 0);
    }
    xr_lir_c_output_free(&output);
    CHECK(!output.bytes && !output.length && !output.entry_result);
}
static void division_admission(unsigned kind, XrLirOp op, const char *path) {
    OK(xr_lir_module_create(NULL, &module));
    XrLirBlock b = root_block();
    XrLirType type = kind == 5 ? XR_LIR_I32 : XR_LIR_I64;
    XrLirValue lhs = constant(b, type, 17), rhs;
    if (kind == 2) {
        /* A previous function's constant uses the SAME local id as this dynamic rhs. */
        XrLirFunction prior = function("prior", NULL, 0, type);
        XrLirBlock pb = block(prior, NULL, 0);
        OK(xr_lir_set_entry(module, prior, pb));
        XrLirValue safe = constant(pb, type, 97);
        ret(pb, operation(pb, op, type, safe, safe));
        (void)call(b, prior, NULL, 0);
        XrLirType params[] = {type, type};
        XrLirFunction dynamic = function("dynamic", params, 2, type);
        XrLirBlock db = block(dynamic, NULL, 0);
        OK(xr_lir_set_entry(module, dynamic, db));
        XrLirValue n, d;
        OK(xr_lir_function_parameter(module, dynamic, 0, &d));
        OK(xr_lir_function_parameter(module, dynamic, 1, &n));
        CHECK(d.id == safe.id);
        ret(db, operation(db, op, type, n, d));
        XrLirValue args[] = {lhs, lhs};
        ret(b, call(b, dynamic, args, 2));
    } else {
        rhs = constant(b, type, kind == 0 || kind == 7 ? 0 : kind == 1 ? UINT64_MAX : 3);
        if (kind == 3)
            rhs = operation(b, XR_LIR_ADD, type, rhs, rhs);
        /* Aliases keep the guarded path even when their current input is nonzero. */
        if (kind == 1 || kind == 6)
            rhs = operation(b, XR_LIR_INTCAST, type, rhs, (XrLirValue) {0});
        if (kind == 4) {
            XrLirBlock next = block(root, &type, 1);
            branch(b, next, &rhs, 1);
            b = next;
            OK(xr_lir_block_parameter(module, b, 0, &rhs));
        }
        XrLirValue operands[] = {lhs, rhs}, result;
        XrLirInstruction arithmetic = {.op = op, .type = type, .operands = operands, .operand_count = 2};
        if (kind == 7) {
            static const char source_path[] = "arithmetic-owned.xr";
            arithmetic.source = (XrLirSource) {source_path, sizeof(source_path) - 1, 7, 3, 8, 9};
        }
        OK(xr_lir_emit_value(module, b, &arithmetic, &result));
        if (type != XR_LIR_I64)
            result = operation(b, XR_LIR_INTCAST, XR_LIR_I64, result, (XrLirValue){0});
        ret(b, result);
    }
    OK(xr_lir_module_finish(module, NULL));
    XrCompileResources *r = resources();
    XrLirCRequest request = {module, root, r, "rejected", NULL};
    XrLirCOutput output = {0};
    XrLirCDiagnostic diagnostic;
    XrLirCStatus status = xr_lir_emit_c(&request, &output, &diagnostic);
    if (kind == 5) {
        CHECK(status == XR_LIR_C_UNSUPPORTED && diagnostic.message[0]);
        CHECK(!output.bytes && !output.length && !output.entry_result && !path);
    } else {
        CHECK(status == XR_LIR_C_OK && output.bytes && output.entry_result == XR_LIR_I64);
        /* These fixtures have no output call, so arithmetic alone must bind the root. */
        CHECK(strstr(output.bytes, "xrt_run_standalone(") &&
              strstr(output.bytes, "volatile int64_t xrl_guard") &&
              strstr(output.bytes, op == XR_LIR_DIV ? "UINT32_C(420)" : "UINT32_C(421)"));
        CHECK(strstr(output.bytes, kind == 7 ? "arithmetic-owned.xr" : "xrt_standalone_source_map = { NULL, UINT32_C(0), xrl_functions, "));
        xr_lir_module_destroy(module); module = NULL;
        xr_compile_resources_release(r); r = NULL;
        if (path) {
            FILE *file = fopen(path, "wb");
            CHECK(file && fwrite(output.bytes, 1, output.length, file) == output.length);
            CHECK(fclose(file) == 0);
        }
        xr_lir_c_output_free(&output);
        return;
    }
    request.entry = (XrLirFunction) {0};
    CHECK(xr_lir_emit_c(&request, &output, &diagnostic) == XR_LIR_C_BAD_ARGUMENT);
    CHECK(!output.bytes);
    xr_lir_module_destroy(module);
    module = NULL;
    xr_compile_resources_release(r);
}
static void scalar_export_publication(void) {
    OK(xr_lir_module_create(NULL, &module));
    XrLirType parameters[] = {XR_LIR_I64, XR_LIR_I64};
    XrLirFunction definition = function("linked scalar", parameters, 2, XR_LIR_I64);
    XrLirBlock b = block(definition, NULL, 0);
    OK(xr_lir_set_entry(module, definition, b));
    XrLirValue left = {0}, right = {0};
    OK(xr_lir_function_parameter(module, definition, 0, &left));
    OK(xr_lir_function_parameter(module, definition, 1, &right));
    ret(b, operation(b, XR_LIR_ADD, XR_LIR_I64, left, right));
    OK(xr_lir_module_finish(module, NULL));

    XrCompileResources *r = resources();
    XrLirCRequest request = {module, definition, r, "linked-scalar.xr", NULL};
    XrLirCOutput output = {0};
    XrLirCDiagnostic diagnostic = {0};
    CHECK(xr_lir_emit_c(&request, &output, &diagnostic) == XR_LIR_C_BAD_ARGUMENT);
    CHECK(!output.bytes && !output.length);
    const char *invalid[] = {NULL, "", "xray_stdlib_", "main", "xray_stdlib_f;void"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        CHECK(xr_lir_emit_c_scalar_export(&request, invalid[i], &output, &diagnostic) ==
              XR_LIR_C_BAD_ARGUMENT);
        CHECK(diagnostic.message[0] && !output.bytes && !output.length && !output.entry_result);
    }
    static const char symbol[] = "xray_stdlib_test_sum";
    CHECK(xr_lir_emit_c_scalar_export(&request, symbol, &output, &diagnostic) == XR_LIR_C_OK);
    CHECK(output.entry_result == XR_LIR_I64 && output.bytes && output.length);
    char *published = output.bytes;
    size_t published_length = output.length;
    CHECK(xr_lir_emit_c_scalar_export(&request, symbol, &output, &diagnostic) ==
          XR_LIR_C_BAD_ARGUMENT);
    CHECK(output.bytes == published && output.length == published_length);
    xr_lir_module_destroy(module);
    module = NULL;
    xr_compile_resources_release(r);
    CHECK(strstr(output.bytes, "int64_t xray_stdlib_test_sum(int64_t p0, int64_t p1)") &&
          !strstr(output.bytes, "xray_lir_entry") && !strstr(output.bytes, "xrt_"));
    xr_lir_c_output_free(&output);
}

static void string_map_lookup_result(void) {
    StringMapLookup test = string_map_lookup();
    XrLirFunctionData *f = &test.module->functions[test.root.id - 1];
    XrLirInstructionView *lookup = &f->blocks[0].instructions[2].view;
    CHECK(lookup->op == XR_LIR_CALL_INTRINSIC && lookup->result == test.result.id);
    XrLirValueData *destination = &f->values[lookup->result - 1];
    XrLirType wrong = f->values[test.array.id - 1].type;
    CHECK(destination->type == lookup->type && wrong != lookup->type);
    XrCompileResources *r = resources();
    XrLirCRequest request = {test.module, test.root, r, "map_lookup", NULL};
    XrLirCOutput output = {0};
    XrLirCDiagnostic diagnostic = {0};
    XrLirDiagnostic verify = {0};
    OK(xr_lir_verify(test.module, &verify));
    CHECK(xr_lir_emit_c(&request, &output, &diagnostic) == XR_LIR_C_OK);
    CHECK(output.bytes && strstr(output.bytes, "xrt_native_hash_find("));
    xr_lir_c_output_free(&output);
    destination->type = wrong;
    const char *reasons[] = {"instruction result definition is inconsistent",
                             "instruction type or signature mismatch"};
    for (unsigned i = 0; i < 2; ++i) {
        /* First change only the destination, then make the instruction
         * agree with it while still violating the lookup signature. */
        if (i) lookup->type = wrong;
        verify = (XrLirDiagnostic){0};
        CHECK(xr_lir_verify(test.module, &verify) == XR_LIR_VERIFY_ERROR);
        CHECK(verify.function == test.root.id && verify.block == 1 && verify.instruction == 3);
        CHECK(!strcmp(verify.message, reasons[i]));
        diagnostic = (XrLirCDiagnostic){0};
        CHECK(xr_lir_emit_c(&request, &output, &diagnostic) == XR_LIR_C_INVALID_LIR);
        CHECK(!output.bytes && !output.length);
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
        CHECK(!strcmp(diagnostic.message, reasons[i]));
#else
        CHECK(!strcmp(diagnostic.message, "a Map read lost the type of its value"));
#endif
    }
    xr_compile_resources_release(r);
    xr_lir_module_destroy(test.module);
}
int main(int argc, char **argv) {
    /* FOLDER NAME...: write the C of each case. */
    for (int i = 2; i < argc; ++i) {
        char path[4096];
        int length = snprintf(path, sizeof(path), "%s/%s.c", argv[1], argv[i]);
        CHECK(length > 0 && (size_t)length < sizeof(path));
        unsigned kind, opcode; char extra;
        if (sscanf(argv[i], "division-%u-%u%c", &kind, &opcode, &extra) == 2) {
            CHECK(kind < 8 && kind != 5 && opcode < 2);
            division_admission(kind, opcode ? XR_LIR_REM : XR_LIR_DIV, path);
        } else emit(argv[i], path);
    }
    if (argc > 2) return 0;
    CHECK(argc == 1);
    string_map_lookup_result();
    for (unsigned variant = 0; variant < 8; ++variant)
        ready_call_conventions((variant & 1) != 0, (variant & 2) != 0, (variant & 4) != 0);
    placed_tail_calls();
    nullable_float_scalar_transport();
    scalar_export_publication();
    const char *cases[] = {"divrem", "arithmetic", "extremes", "overflow", "fib", "swap", "self",
        "same-true", "same-false", "unused", "unit", "bool",
        "nullable-f32-none", "fixed-1", "fixed-11", "fixed-16", "fixed-17", "fixed-256", "fixed-return",
        "fixed-state", "fixed-state-return", "fixed-unpublished", "fixed-negative", "fixed-bounds",
        "fixed-record-values", "fixed-record-negative", "fixed-record-bounds",
        "fixed-window-state", "fixed-window-unpublished", "fixed-window-record", "fixed-window-record-bounds",
        "output-unknown", "output-point", "output-range", "typed-i64-min", "typed-u64",
        "clock-output",
        "typed-bool", "typed-unit", "typed-root-call", "state-ref-even", "state-ref-odd"};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
        emit(cases[i], NULL);
    for (unsigned kind = 0; kind < 8; ++kind) {
        division_admission(kind, XR_LIR_DIV, NULL);
        division_admission(kind, XR_LIR_REM, NULL);
    }
    puts("owned scalar C publication and rejection passed");
    return 0;
}
