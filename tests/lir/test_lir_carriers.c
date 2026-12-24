/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_carriers.c - Typed call and parallel edge fixtures for real C
 */
#include "../vm/vm_death.h"
#include "lir/xlir_builder.h"
#include "lir/xlir_c.h"
#include "lir/xlir_sccp.h"
#include "lir/xlir_verify.h"
#include "lir/xlir_internal.h"
#include "vm/register/xrbc_lir.h"
#include "base/xmalloc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XR_LIR_OK)

static XrLirFunction function(XrLirModule *m, const char *name, const XrLirType *parameters,
    uint32_t count, XrLirType result) {
    XrLirFunction f;
    XrLirFunctionSpec spec = {.name = name, .name_length = strlen(name), .parameters = parameters,
        .parameter_count = count, .result = result};
    OK(xr_lir_declare_function(m, &spec, &f)); OK(xr_lir_define_function(m, f)); return f;
}
static XrLirBlock block(XrLirModule *m, XrLirFunction f, const XrLirType *types, uint32_t count) {
    XrLirBlock b; OK(xr_lir_add_block(m, f, types, count, &b)); return b;
}
static XrLirValue constant(XrLirModule *m, XrLirBlock b, XrLirType type, uint64_t bits) {
    XrLirValue value; XrLirInstruction v = {.op = XR_LIR_CONST, .type = type, .bits = bits};
    OK(xr_lir_emit_value(m, b, &v, &value)); return value;
}
static void ret(XrLirModule *m, XrLirBlock b, XrLirValue value) {
    XrLirInstruction v = {.op = XR_LIR_RET, .type = XR_LIR_UNIT, .operands = &value, .operand_count = 1};
    OK(xr_lir_set_terminator(m, b, &v));
}
static void branch(XrLirModule *m, XrLirBlock from, XrLirBlock to, const XrLirValue *args) {
    XrLirInstruction v = {.op = XR_LIR_BR, .type = XR_LIR_UNIT,
        .edges = {{to, args, 3}}, .edge_count = 1};
    OK(xr_lir_set_terminator(m, from, &v));
}
static void build_helper(XrLirModule *m, XrLirFunction f, XrLirType type) {
    XrLirType types[] = {type, type, XR_LIR_I64};
    XrLirBlock entry = block(m, f, NULL, 0), loop = block(m, f, types, 3);
    XrLirBlock body = block(m, f, NULL, 0), done = block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, entry)); XrLirValue n, p[3];
    OK(xr_lir_function_parameter(m, f, 0, &n));
    for (uint32_t i = 0; i < 3; ++i) OK(xr_lir_block_parameter(m, loop, i, &p[i]));
    XrLirValue sentinel = constant(m, entry, type, type == XR_LIR_F64
        ? UINT64_C(0x3ff2000000000000) : type == XR_LIR_U16 ? 1 : 0);
    XrLirValue zero = constant(m, entry, XR_LIR_I64, 0), one = constant(m, entry, XR_LIR_I64, 1);
    XrLirValue initial[] = {n, sentinel, zero}; branch(m, entry, loop, initial);
    XrLirValue compare[] = {p[2], one}, condition;
    XrLirInstruction v = {.op = XR_LIR_ICMP, .type = XR_LIR_I1, .predicate = XR_LIR_LT,
        .operands = compare, .operand_count = 2};
    OK(xr_lir_emit_value(m, loop, &v, &condition));
    v = (XrLirInstruction){.op = XR_LIR_CONDBR, .type = XR_LIR_UNIT, .operands = &condition,
        .operand_count = 1, .edges = {{body, NULL, 0}, {done, NULL, 0}}, .edge_count = 2};
    OK(xr_lir_set_terminator(m, loop, &v));
    XrLirValue increment[] = {p[2], one}, next;
    v = (XrLirInstruction){.op = XR_LIR_ADD, .type = XR_LIR_I64, .operands = increment, .operand_count = 2};
    OK(xr_lir_emit_value(m, body, &v, &next));
    XrLirValue swapped[] = {p[1], p[0], next}; branch(m, body, loop, swapped);
    ret(m, done, p[1]);
}
static XrLirFunction comparator(XrLirModule *m, bool equal) {
    XrLirType types[] = {XR_LIR_PTR, XR_LIR_PTR};
    XrLirFunction f = function(m, equal ? "equal" : "different", types, 2, XR_LIR_I1);
    XrLirBlock b = block(m, f, NULL, 0); OK(xr_lir_set_entry(m, f, b));
    XrLirValue args[2], result;
    for (uint32_t i = 0; i < 2; ++i) OK(xr_lir_function_parameter(m, f, i, &args[i]));
    XrLirInstruction v = {.op = XR_LIR_ICMP, .type = XR_LIR_I1,
        .predicate = equal ? XR_LIR_EQ : XR_LIR_NE, .operands = args, .operand_count = 2};
    OK(xr_lir_emit_value(m, b, &v, &result)); ret(m, b, result); return f;
}
static void output_value(XrLirModule *m, XrLirBlock b) {
    XrLirValue value = constant(m, b, XR_LIR_I64, 42);
    XrLirInstruction v = {.op = XR_LIR_PRINT, .type = XR_LIR_UNIT,
        .operands = &value, .operand_count = 1, .source = {"pointer.xr", 10, 5, 1, 5, 9}};
    OK(xr_lir_emit_effect(m, b, &v));
}
static XrLirModule *make_carrier(XrLirType type, bool output, uint64_t root_bits) {
    XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
    XrLirType result = type == XR_LIR_U64 || type == XR_LIR_PTR || type == XR_LIR_F64 ? type : XR_LIR_I64;
    XrLirFunction root = function(m, "root", NULL, 0, result), helper = {0};
    if (type != XR_LIR_U64) helper = function(m, "helper", &type, 1, type);
    XrLirBlock entry = block(m, root, NULL, 0); OK(xr_lir_set_entry(m, root, entry));
    if (type == XR_LIR_U64) ret(m, entry, constant(m, entry, type, UINT64_MAX));
    else {
        build_helper(m, helper, type);
        uint64_t bits = type == XR_LIR_F64 ? root_bits : type == XR_LIR_I8 ? 128 : type == XR_LIR_U16 ? 65535 : 0;
        XrLirValue argument = constant(m, entry, type, bits), called, widened;
        XrLirInstruction v = {.op = XR_LIR_CALL, .type = type, .callee = helper,
            .operands = &argument, .operand_count = 1};
        OK(xr_lir_emit_value(m, entry, &v, &called));
        if (type == XR_LIR_PTR) {
            XrLirValue args[] = {called, argument}, unused;
            for (unsigned i = 0; i < 2; ++i) {
                XrLirFunction compare = comparator(m, i == 0);
                v = (XrLirInstruction){.op = XR_LIR_CALL, .type = XR_LIR_I1, .callee = compare,
                    .operands = args, .operand_count = 2};
                OK(xr_lir_emit_value(m, entry, &v, &unused));
            }
            if (output) output_value(m, entry);
            ret(m, entry, called);
        } else if (type == XR_LIR_F64) {
            if (output) output_value(m, entry);
            ret(m, entry, called);
        } else {
            CHECK(!output);
            v = (XrLirInstruction){.op = XR_LIR_INTCAST, .type = XR_LIR_I64, .operands = &called, .operand_count = 1};
            OK(xr_lir_emit_value(m, entry, &v, &widened)); ret(m, entry, widened);
        }
    }
    CHECK(m->function_names.count == m->function_count);
    OK(xr_lir_module_finish(m, NULL));
    CHECK(!m->function_names.slots && !m->function_names.count && !m->function_names.capacity);
    OK(xr_lir_verify(m, NULL));
    return m;
}
static XrLirModule *sccp_and_retire(XrLirModule *m) {
    XrLirModule *out = NULL; OK(xr_lir_sccp(m, &out)); CHECK(out && out != m);
    xr_lir_module_destroy(m); OK(xr_lir_verify(out, NULL)); return out;
}
/* Record the actual receiver's permutation, not construction-time handles.
 * Returning the second parameter after one swap detects omitted and sequential copies. */
static void observe(XrLirModule *m, XrLirType type, bool report) {
    XrLirFunction root; XrLirFunctionView fv;
    OK(xr_lir_function_at(m, 0, &root)); OK(xr_lir_function_view(m, root, &fv));
    XrLirType result = type == XR_LIR_U64 || type == XR_LIR_PTR || type == XR_LIR_F64 ? type : XR_LIR_I64;
    CHECK(fv.parameter_count == 0 && fv.result == result);
    if (type == XR_LIR_U64) {
        CHECK(xr_lir_function_count(m) == 1);
        if (report) puts("{\"carrier\":\"u64\",\"root\":\"u64(void)\"}");
        return;
    }
    XrLirFunction helper; OK(xr_lir_function_at(m, 1, &helper));
    OK(xr_lir_function_view(m, helper, &fv));
    CHECK(helper.id == 2 && fv.parameter_count == 1 && fv.parameter_types[0] == type && fv.result == type);
    if (type == XR_LIR_PTR) {
        for (uint32_t i = 2; i < 4; ++i) {
            XrLirFunction compare; XrLirFunctionView signature;
            OK(xr_lir_function_at(m, i, &compare)); OK(xr_lir_function_view(m, compare, &signature));
            CHECK(compare.id == i + 1 && signature.result == XR_LIR_I1 && signature.parameter_count == 2 &&
                signature.parameter_types[0] == type && signature.parameter_types[1] == type);
        }
    }
    XrLirBlock loop = {0}; XrLirBlockView phi = {0};
    for (uint32_t i = 0; i < fv.block_count; ++i) {
        XrLirBlock b; XrLirBlockView bv; OK(xr_lir_block_at(m, helper, i, &b));
        OK(xr_lir_block_view(m, b, &bv));
        if (bv.parameter_count == 3) { CHECK(!loop.id); loop = b; phi = bv; }
    }
    CHECK(loop.id); unsigned backedges = 0, returns = 0, calls = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        XrLirType actual; XrLirValue value = {m, helper.id, phi.parameters[i]};
        OK(xr_lir_value_type(m, value, &actual)); CHECK(actual == (i == 2 ? XR_LIR_I64 : type));
    }
    XrLirInstructionView comparison; OK(xr_lir_instruction_view(m, loop, 0, &comparison));
    CHECK(comparison.op == XR_LIR_ICMP && comparison.predicate == XR_LIR_LT &&
        comparison.operands[0] == phi.parameters[2]);
    uint32_t one = comparison.operands[1]; unsigned limits = 0, increments = 0, initial = 0;
    XrLirFunctionView root_view; OK(xr_lir_function_view(m, root, &root_view));
    for (uint32_t i = 0; i < root_view.block_count; ++i) {
        XrLirBlock b; XrLirBlockView bv; OK(xr_lir_block_at(m, root, i, &b)); OK(xr_lir_block_view(m, b, &bv));
        for (uint32_t j = 0; j < bv.instruction_count; ++j) {
            XrLirInstructionView v; OK(xr_lir_instruction_view(m, b, j, &v));
            calls += v.op == XR_LIR_CALL && v.callee == helper.id;
        }
    }
    CHECK(calls == 1);
    for (uint32_t i = 0; i < fv.block_count; ++i) {
        XrLirBlock b; XrLirBlockView bv; OK(xr_lir_block_at(m, helper, i, &b)); OK(xr_lir_block_view(m, b, &bv));
        for (uint32_t j = 0; j < bv.instruction_count; ++j) {
            XrLirInstructionView instruction; OK(xr_lir_instruction_view(m, b, j, &instruction));
            if (instruction.result == one) {
                CHECK(instruction.op == XR_LIR_CONST && instruction.type == XR_LIR_I64 && instruction.bits == 1);
                ++limits;
            }
            if (instruction.op == XR_LIR_ADD) {
                CHECK(instruction.type == XR_LIR_I64 && instruction.operands[0] == phi.parameters[2] &&
                    instruction.operands[1] == one); ++increments;
            }
        }
        XrLirInstructionView v; OK(xr_lir_instruction_view(m, b, bv.instruction_count - 1, &v));
        if (v.op == XR_LIR_RET) { CHECK(v.operands[0] == phi.parameters[1]); ++returns; }
        if (v.op != XR_LIR_BR || v.edges[0].target != loop.id) continue;
        if (b.id == fv.entry) { CHECK(v.edges[0].arguments[0] == fv.parameters[0]); ++initial; continue; }
        CHECK(v.edges[0].argument_count == 3 && v.edges[0].arguments[0] == phi.parameters[1] &&
            v.edges[0].arguments[1] == phi.parameters[0]); ++backedges;
        if (report) printf("{\"carrier\":\"%s\",\"loop\":%u,\"parameters\":[%u,%u,%u],"
            "\"backedgeArguments\":[%u,%u,%u],\"returned\":%u,\"iterations\":1}\n",
            xr_lir_type_name(type), loop.id, phi.parameters[0], phi.parameters[1], phi.parameters[2],
            v.edges[0].arguments[0], v.edges[0].arguments[1], v.edges[0].arguments[2], phi.parameters[1]);
    }
    CHECK(backedges == 1 && returns == 1 && limits == 1 && increments == 1 && initial == 1);
}
static XrCompileResources *resources_new(void) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false}; XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK); return resources;
}
static XrRbcProgram *program_new(XrLirModule *m, uint32_t ordinal) {
    XrLirFunction entry; XrRbcProgram *program = NULL;
    OK(xr_lir_function_at(m, ordinal, &entry));
    XrRbcCompileDiagnostic diagnostic = {0};
    XrRbcCompileStatus status = xr_rbc_compile(m, entry, &program, &diagnostic);
    if (status != XR_RBC_COMPILE_OK) fprintf(stderr, "function %u: %s\n", ordinal, diagnostic.message);
    CHECK(status == XR_RBC_COMPILE_OK && program);
    return program;
}
static void check_vm(XrRbcProgram *program, const uint64_t *args, size_t count, uint64_t expected) {
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, args, count, &execution) == XR_RBC_OK);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution); uint64_t bits = ~expected;
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    CHECK(xr_rbc_outcome_bits(outcome, &bits) && bits == expected);
    xr_rbc_execution_free(&execution); xr_rbc_outcome_free(&outcome);
}
static void dynamic_vm(XrRbcProgram *program) {
    const uint64_t inputs[] = {0, UINT64_C(0x8000000000000000),
        UINT64_C(0x3ff0000000000000), UINT64_C(0xbff0000000000000), 1,
        UINT64_C(0x8000000000000001), UINT64_C(0x000fffffffffffff), UINT64_C(0x0010000000000000),
        UINT64_C(0x7fefffffffffffff), UINT64_C(0x7ff0000000000000), UINT64_C(0xfff0000000000000),
        UINT64_C(0x7ff8000000000000), UINT64_C(0x7ff8000000001234), UINT64_C(0xfff8000000001234),
        UINT64_C(0x7ff0000000000001), UINT64_C(0xfff0000000001234)};
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i)
        check_vm(program, &inputs[i], 1, inputs[i]);
}
static const struct { const char *name; uint64_t bits; } f64_roots[] = {
    {"f64", UINT64_C(0x8000000000000000)}, {"f64-zero", 0},
    {"f64-finite", UINT64_C(0x3ff0000000000000)}, {"f64-subnormal", 1},
    {"f64-inf", UINT64_C(0x7ff0000000000000)}, {"f64-nan", UINT64_C(0x7ff8000000000000)}
};
static void f64_owned_programs(void) {
    for (size_t i = 0; i < sizeof(f64_roots) / sizeof(*f64_roots); ++i) {
        for (unsigned mode = 0; mode < 2; ++mode) {
            for (unsigned output = 0; output < 2; ++output) {
                XrLirModule *m = make_carrier(XR_LIR_F64, output != 0, f64_roots[i].bits);
                if (mode) m = sccp_and_retire(m);
                observe(m, XR_LIR_F64, false);
                XrRbcProgram *helper = program_new(m, 1), *root = output ? NULL : program_new(m, 0);
                xr_lir_module_destroy(m);
                dynamic_vm(helper);
                if (root) check_vm(root, NULL, 0, f64_roots[i].bits);
                xr_rbc_program_destroy(helper); xr_rbc_program_destroy(root);
            }
        }
    }
}
static void reject_float_operations(void) {
    const struct { XrLirOp op; XrLirType input, result; uint32_t arity; } cases[] = {
        {XR_LIR_FCAST, XR_LIR_F64, XR_LIR_F64, 1},
        {XR_LIR_FCAST, XR_LIR_F32, XR_LIR_F32, 1}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
        XrLirType root_type = cases[i].input == XR_LIR_F32 || cases[i].result == XR_LIR_F32 ?
            XR_LIR_UNIT : cases[i].result;
        XrLirFunction f = function(m, "refused", NULL, 0, root_type);
        XrLirBlock b = block(m, f, NULL, 0); OK(xr_lir_set_entry(m, f, b));
        XrLirValue a, value;
        XrLirInstruction initial = {.op = XR_LIR_CONST, .type = cases[i].input,
            .source = {"unsupported.xr", 14, 3, 7, 3, 9}};
        OK(xr_lir_emit_value(m, b, &initial, &a)); XrLirValue args[] = {a, a};
        XrLirInstruction v = {.op = cases[i].op, .type = cases[i].result,
            .operands = args, .operand_count = cases[i].arity,
            .predicate = XR_LIR_PREDICATE_NONE,
            .source = {"unsupported.xr", 14, 3, 7, 3, 9}};
        OK(xr_lir_emit_value(m, b, &v, &value));
        if (root_type == XR_LIR_UNIT) {
            XrLirInstruction term = {.op = XR_LIR_RET, .type = XR_LIR_UNIT};
            OK(xr_lir_set_terminator(m, b, &term));
        } else ret(m, b, value);
        OK(xr_lir_module_finish(m, NULL)); OK(xr_lir_verify(m, NULL));
        XrCompileResources *r = resources_new(); XrLirCOutput out = {0}; XrLirCDiagnostic diagnostic;
        XrLirCRequest request = {.module = m, .entry = f, .resources = r, .translation_unit = "float-frontier.c", .control = NULL};
        CHECK(xr_lir_emit_c(&request, &out, &diagnostic) == XR_LIR_C_UNSUPPORTED);
        CHECK(!out.bytes && !out.length && diagnostic.source.line == 3);
        xr_lir_module_destroy(m); xr_compile_resources_release(r);
    }
}
static XrLirModule *make_float_cast(bool narrow) {
    XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
    XrLirType source = narrow ? XR_LIR_F64 : XR_LIR_F32;
    XrLirType target = narrow ? XR_LIR_F32 : XR_LIR_F64;
    XrLirFunction root = function(m, "root", NULL, 0, target);
    XrLirFunction helper = function(m, narrow ? "narrow" : "widen", &source, 1, target);
    XrLirBlock b = block(m, helper, NULL, 0); OK(xr_lir_set_entry(m, helper, b));
    XrLirValue input, result; OK(xr_lir_function_parameter(m, helper, 0, &input));
    XrLirInstruction cast = {.op=XR_LIR_FCAST, .type=target, .operands=&input, .operand_count=1};
    OK(xr_lir_emit_value(m, b, &cast, &result)); ret(m, b, result);
    b = block(m, root, NULL, 0); OK(xr_lir_set_entry(m, root, b));
    input = constant(m, b, source, narrow ? UINT64_C(0x8000000000000000) : UINT32_C(0x80000000));
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=target, .callee=helper, .operands=&input, .operand_count=1};
    OK(xr_lir_emit_value(m, b, &call, &result)); ret(m, b, result);
    OK(xr_lir_module_finish(m, NULL)); return m;
}
static void check_widening(XrRbcProgram *program) {
    static const uint64_t vectors[][2] = {
#define XR_WIDEN(input, expected) {UINT64_C(0x##input),UINT64_C(0x##expected)},
#include "../vm/f32_widen_vectors.def"
#undef XR_WIDEN
    };
    for (size_t i = 0; i < sizeof(vectors) / sizeof(*vectors); ++i)
        check_vm(program, &vectors[i][0], 1, vectors[i][1]);
    const uint64_t invalid[] = {UINT64_C(0x100000000), UINT64_C(0x7f800001),
        UINT64_C(0xffc00000), UINT64_C(0x7fc00001)};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        XrRbcExecution *execution = NULL;
        CHECK(xr_rbc_program_prepare(program, &invalid[i], 1, &execution) == XR_RBC_INVALID && !execution);
    }
}
static void check_narrowing(XrRbcProgram *program) {
    static const struct { unsigned from, to; uint64_t input, expected; } vectors[] = {
#define XIR_F2F(source, target, input, output) {source, target, input, output},
#define XIR_F2I(source, width, sign, input, status, output)
#define XIR_I2F(width, sign, target, input, output)
#include "../unit/xir/xir_float_vectors.def"
#undef XIR_F2F
#undef XIR_F2I
#undef XIR_I2F
    };
    size_t count = 0;
    for (size_t i = 0; i < sizeof(vectors) / sizeof(*vectors); ++i) {
        if (vectors[i].from != 64 || vectors[i].to != 32) continue;
        check_vm(program, &vectors[i].input, 1, vectors[i].expected);
        ++count;
    }
    CHECK(count == 102);
}
static void emit_c(XrLirModule *m, const char *path) {
    XrLirFunction root; OK(xr_lir_function_at(m, 0, &root)); XrCompileResources *resources = resources_new();
    XrLirCRequest request = {.module = m, .entry = root, .resources = resources, .translation_unit = path, .control = NULL};
    XrLirFunctionView view; OK(xr_lir_function_view(m, root, &view));
    XrRbcProgram *helper = view.result == XR_LIR_F64 || view.result == XR_LIR_F32 ? program_new(m, 1) : NULL;
    bool widen = false;
    if (helper) {
        XrLirFunction f; XrLirFunctionView signature;
        OK(xr_lir_function_at(m, 1, &f)); OK(xr_lir_function_view(m, f, &signature));
        CHECK(signature.parameter_count == 1);
        widen = signature.parameter_types[0] == XR_LIR_F32;
    }
    XrLirCOutput out = {0}; CHECK(xr_lir_emit_c(&request, &out, NULL) == XR_LIR_C_OK);
    CHECK(out.entry_result == view.result);
    xr_lir_module_destroy(m); xr_compile_resources_release(resources);
    if (helper) {
        if (view.result == XR_LIR_F32) check_narrowing(helper);
        else if (widen) check_widening(helper);
        else dynamic_vm(helper);
        xr_rbc_program_destroy(helper);
    }
    FILE *file = fopen(path, "wb"); CHECK(file && out.bytes && out.length);
    CHECK(fwrite(out.bytes, 1, out.length, file) == out.length && fclose(file) == 0);
    xr_lir_c_output_free(&out);
}
static void f32_arithmetic(bool after, const char *path) {
    static const struct { XrLirOp op; const char *name; } operations[] = {
        {XR_LIR_FNEG, "neg"}, {XR_LIR_FADD, "add"}, {XR_LIR_FSUB, "sub"},
        {XR_LIR_FMUL, "mul"}, {XR_LIR_FDIV, "div"}
    };
    static const struct { XrLirOp op; uint64_t args[2], expected; } vectors[] = {
#define XR_F32(op, a, b, result) {XR_LIR_F##op, {UINT64_C(0x##a), UINT64_C(0x##b)}, UINT64_C(0x##result)},
#include "../vm/f32_arithmetic_vectors.def"
#undef XR_F32
    };
    XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
    XrLirFunction root = function(m, "root", NULL, 0, XR_LIR_UNIT);
    XrLirBlock entry = block(m, root, NULL, 0); OK(xr_lir_set_entry(m, root, entry));
    XrLirType types[] = {XR_LIR_F32, XR_LIR_F32};
    XrLirValue args[] = {constant(m, entry, XR_LIR_F32, UINT32_C(0x3f800000)),
        constant(m, entry, XR_LIR_F32, UINT32_C(0xbf800000))};
    enum { count = sizeof(operations) / sizeof(*operations) };
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t arity = operations[i].op == XR_LIR_FNEG ? 1u : 2u;
        XrLirFunction f = function(m, operations[i].name, types, arity, XR_LIR_F32);
        XrLirBlock b = block(m, f, NULL, 0); OK(xr_lir_set_entry(m, f, b));
        XrLirValue parameters[2], result;
        for (uint32_t p = 0; p < arity; ++p) OK(xr_lir_function_parameter(m, f, p, &parameters[p]));
        XrLirInstruction op = {.op=operations[i].op, .type=XR_LIR_F32, .operands=parameters, .operand_count=arity};
        OK(xr_lir_emit_value(m, b, &op, &result)); ret(m, b, result);
        XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_F32, .callee=f, .operands=args, .operand_count=arity};
        OK(xr_lir_emit_value(m, entry, &call, &result)); args[0] = result;
    }
    XrLirInstruction done = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};
    OK(xr_lir_set_terminator(m, entry, &done));
    OK(xr_lir_module_finish(m, NULL));
    if (after) m = sccp_and_retire(m);
    XrRbcProgram *helpers[count];
    for (uint32_t i = 0; i < count; ++i) helpers[i] = program_new(m, i + 1);
    if (path) emit_c(m, path);
    else xr_lir_module_destroy(m);
    for (size_t n = 0; n < sizeof(vectors) / sizeof(*vectors); ++n) {
        uint32_t i = 0;
        while (i < count && operations[i].op != vectors[n].op) ++i;
        CHECK(i < count);
        check_vm(helpers[i], vectors[n].args, vectors[n].op == XR_LIR_FNEG ? 1 : 2, vectors[n].expected);
    }
    for (uint32_t i = 0; i < count; ++i) xr_rbc_program_destroy(helpers[i]);
}
static void integer_float_conversions(bool after, const char *path) {
    static const struct { XrLirType from, to; uint64_t input, expected; } vectors[] = {
#define XIR_F2F(source, target, input, output)
#define XIR_F2I(source, width, sign, input, status, output)
#define XIR_I2F(width, sign, target, input, output) \
        {sign ? XR_LIR_I##width : XR_LIR_U##width, XR_LIR_F##target, input, output},
#include "../unit/xir/xir_float_vectors.def"
#undef XIR_F2F
#undef XIR_F2I
#undef XIR_I2F
    };
    XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
    XrLirFunction root = function(m, "root", NULL, 0, XR_LIR_UNIT);
    XrLirBlock entry = block(m, root, NULL, 0); OK(xr_lir_set_entry(m, root, entry));
    for (XrLirType from = XR_LIR_I8; from <= XR_LIR_U64; ++from) {
        /* Raw U32 host parameters are outside the register entry ABI.
         * Construct the tested U32 inside its helper from a U64 argument. */
        XrLirType parameter = from == XR_LIR_U32 ? XR_LIR_U64 : from;
        XrLirValue zero = constant(m, entry, parameter, 0);
        for (XrLirType to = XR_LIR_F32; to <= XR_LIR_F64; ++to) {
            char name[32];
            snprintf(name, sizeof(name), "%s_to_%s", xr_lir_type_name(from), xr_lir_type_name(to));
            XrLirFunction f = function(m, name, &parameter, 1, to);
            XrLirBlock b = block(m, f, NULL, 0); OK(xr_lir_set_entry(m, f, b));
            XrLirValue arg, result;
            OK(xr_lir_function_parameter(m, f, 0, &arg));
            if (from != parameter) {
                XrLirInstruction narrow = {.op=XR_LIR_INTCAST, .type=from, .operands=&arg, .operand_count=1};
                OK(xr_lir_emit_value(m, b, &narrow, &result)); arg = result;
            }
            XrLirInstruction op = {.op=XR_LIR_ITOF, .type=to, .operands=&arg, .operand_count=1};
            OK(xr_lir_emit_value(m, b, &op, &result)); ret(m, b, result);
            XrLirInstruction call = {.op=XR_LIR_CALL, .type=to, .callee=f, .operands=&zero, .operand_count=1};
            OK(xr_lir_emit_value(m, entry, &call, &result));
        }
    }
    XrLirInstruction done = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};
    OK(xr_lir_set_terminator(m, entry, &done));
    OK(xr_lir_module_finish(m, NULL));
    if (after) m = sccp_and_retire(m);
    XrRbcProgram *helpers[16];
    for (uint32_t i = 0; i < 16; ++i) helpers[i] = program_new(m, i + 1);
    if (path) emit_c(m, path);
    else xr_lir_module_destroy(m);
    for (size_t n = 0; n < sizeof(vectors) / sizeof(*vectors); ++n) {
        size_t index = (vectors[n].from - XR_LIR_I8) * 2u + (vectors[n].to - XR_LIR_F32);
        CHECK(index < 16);
        check_vm(helpers[index], &vectors[n].input, 1, vectors[n].expected);
    }
    for (uint32_t i = 0; i < 16; ++i) xr_rbc_program_destroy(helpers[i]);
}
static XrLirFunction negation_function(XrLirModule *m) {
    XrLirType type = XR_LIR_F64;
    XrLirFunction f = function(m, "negation", &type, 1, type);
    XrLirBlock b = block(m, f, NULL, 0); OK(xr_lir_set_entry(m, f, b));
    XrLirValue input, result; OK(xr_lir_function_parameter(m, f, 0, &input));
    XrLirInstruction v = {.op = XR_LIR_FNEG, .type = type, .operands = &input,
        .operand_count = 1, .source = {"negation.xr", 11, 7, 5, 7, 7}};
    OK(xr_lir_emit_value(m, b, &v, &result)); ret(m, b, result); return f;
}
static XrLirModule *make_negation(bool output, uint64_t bits) {
    XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
    XrLirFunction root = function(m, "root", NULL, 0, XR_LIR_F64);
    XrLirFunction helper = negation_function(m);
    XrLirBlock b = block(m, root, NULL, 0); OK(xr_lir_set_entry(m, root, b));
    XrLirValue argument = constant(m, b, XR_LIR_F64, bits), result;
    XrLirInstruction call = {.op = XR_LIR_CALL, .type = XR_LIR_F64,
        .callee = helper, .operands = &argument, .operand_count = 1};
    OK(xr_lir_emit_value(m, b, &call, &result));
    if (output) output_value(m, b);
    ret(m, b, result); OK(xr_lir_module_finish(m, NULL)); return m;
}
static void observe_negation(XrLirModule *m, bool report) {
    XrLirFunction helper; XrLirFunctionView fv;
    OK(xr_lir_function_at(m, 1, &helper)); OK(xr_lir_function_view(m, helper, &fv));
    CHECK(helper.id == 2 && fv.parameter_count == 1 && fv.parameter_types[0] == XR_LIR_F64 &&
        fv.result == XR_LIR_F64 && fv.block_count == 1);
    XrLirBlock b; XrLirInstructionView v, term;
    OK(xr_lir_block_at(m, helper, 0, &b)); OK(xr_lir_instruction_view(m, b, 0, &v));
    OK(xr_lir_instruction_view(m, b, 1, &term));
    CHECK(v.op == XR_LIR_FNEG && v.type == XR_LIR_F64 && v.operands[0] == fv.parameters[0]);
    CHECK(v.source.path_length == 11 && !memcmp(v.source.path, "negation.xr", 11) &&
        v.source.line == 7 && v.source.column == 5 && v.source.end_line == 7 && v.source.end_column == 7);
    CHECK(term.op == XR_LIR_RET && term.operands[0] == v.result);
    if (report) printf("{\"carrier\":\"f64-negation\",\"helper\":2,\"parameter\":%u,"
        "\"operand\":%u,\"returned\":%u,\"line\":7,\"column\":5}\n",
        fv.parameters[0], v.operands[0], v.result);
}
static void check_negation_vm(XrRbcProgram *program, uint64_t input, uint64_t expected) {
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, &input, 1, &execution) == XR_RBC_OK);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution); uint64_t bits = 0;
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK && xr_rbc_outcome_bits(outcome, &bits));
    const uint64_t magnitude = UINT64_C(0x7fffffffffffffff), infinity = UINT64_C(0x7ff0000000000000);
    CHECK((expected & magnitude) > infinity ? (bits & magnitude) > infinity : bits == expected);
    xr_rbc_execution_free(&execution); xr_rbc_outcome_free(&outcome);
}
// Both backends consume the dynamic operand after the input module retires.
static void emit_negation(XrLirModule *m, const char *path, bool output) {
    observe_negation(m, path != NULL);
    XrLirFunction root; OK(xr_lir_function_at(m, 0, &root));
    XrRbcProgram *programs[2] = {NULL,NULL};
    for (uint32_t i = 0; i < 2; ++i) {
        XrLirFunction f; OK(xr_lir_function_at(m, i, &f));
        CHECK(xr_rbc_compile(m, f, &programs[i], NULL) == XR_RBC_COMPILE_OK && programs[i]);
    }
    XrCompileResources *resources = resources_new(); XrLirCOutput out = {0};
    XrLirCRequest request = {.module = m, .entry = root, .resources = resources,
        .translation_unit = path ? path : "native-negation.c", .control = NULL};
    CHECK(xr_lir_emit_c(&request, &out, NULL) == XR_LIR_C_OK && out.entry_result == XR_LIR_F64);
    xr_lir_module_destroy(m); xr_compile_resources_release(resources);
    static const uint64_t vectors[][2] = {
#define XR_FNEG(input, expected) {UINT64_C(0x##input),UINT64_C(0x##expected)},
#include "../vm/f64_negate_vectors.def"
#undef XR_FNEG
    };
    for (unsigned n=0;n<sizeof(vectors)/sizeof(*vectors);++n)
        check_negation_vm(programs[1],vectors[n][0],vectors[n][1]);
    xr_rbc_program_destroy(programs[0]); xr_rbc_program_destroy(programs[1]);
    const char *definitions = strstr(out.bytes, "double ");
    CHECK(definitions && strstr(out.bytes, " = -") && !strstr(out.bytes, "FENV_ACCESS") &&
        !strstr(out.bytes, "fenv_access"));
    const char *header = strstr(out.bytes, "#include \"xray_native_runtime.h\"");
    CHECK(output ? header && header < definitions : !header);
    CHECK(!strstr(definitions, "#include "));
    if (path) {
        FILE *file = fopen(path, "wb"); CHECK(file);
        CHECK(fwrite(out.bytes, 1, out.length, file) == out.length && fclose(file) == 0);
    }
    xr_lir_c_output_free(&out);
}
static void unselected_negation(bool integer_root) {
    XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m)); (void)negation_function(m);
    XrLirType type = integer_root ? XR_LIR_I64 : XR_LIR_F64;
    XrLirFunction root = function(m, "selected", NULL, 0, type);
    XrLirBlock b = block(m, root, NULL, 0); OK(xr_lir_set_entry(m, root, b));
    ret(m, b, constant(m, b, type, 0)); OK(xr_lir_module_finish(m, NULL));
    XrCompileResources *resources = resources_new(); XrLirCOutput out = {0};
    XrLirCRequest request = {.module = m, .entry = root, .resources = resources,
        .translation_unit = "unselected-negation.c", .control = NULL};
    CHECK(xr_lir_emit_c(&request, &out, NULL) == XR_LIR_C_OK);
    CHECK(!strstr(out.bytes, "FENV_ACCESS") && !strstr(out.bytes, "fenv_access"));
    CHECK(integer_root ? !strstr(out.bytes, "double") : strstr(out.bytes, "double") != NULL);
    xr_lir_module_destroy(m); xr_compile_resources_release(resources); xr_lir_c_output_free(&out);
}
static void native_negation(void) {
    for (unsigned nan = 0; nan < 2; ++nan)
        for (unsigned output = 0; output < 2; ++output)
            for (unsigned after = 0; after < 2; ++after) {
                XrLirModule *m = make_negation(output != 0, nan ? UINT64_C(0x7ff8000000000000) : 0);
                if (after) m = sccp_and_retire(m);
                emit_negation(m, NULL, output != 0);
            }
    unselected_negation(true); unselected_negation(false);
}
static XrLirModule *transport(XrLirType type, uint64_t bits) {
    XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
    XrLirFunction f = function(m, "transport", NULL, 0, type); XrLirBlock b = block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, b));
    ret(m, b, constant(m, b, type, bits));
    OK(xr_lir_module_finish(m, NULL)); OK(xr_lir_verify(m, NULL)); return m;
}
static void record_metadata(void) {
    XrLirModule *source = NULL, *target = NULL;
    OK(xr_lir_module_create(NULL, &source)); OK(xr_lir_module_create(NULL, &target));
    XrLirRecordIdentity leaf = {.module="test", .module_length=4, .name="Leaf", .name_length=4};
    XrLirRecordArgument argument = {0};
    XrLirRecordIdentity chain = {.module="test", .module_length=4, .name="Chain", .name_length=5, .arguments=&argument, .argument_count=1};
    char name[] = "name";
    XrLirRecordField field = {name, 4, XR_LIR_STRING, 0, 0};
    XrLirType type, unused, received;
    OK(xr_lir_record_type(source, &leaf, &field, 1, &type));
    memset(name, 'x', sizeof(name));
    for (unsigned n = 0; n < 512; ++n) {
        field = (XrLirRecordField){"child", 5, type, 0, 0};
        argument.type = type;
        OK(xr_lir_record_type(source, &chain, &field, 1, &type));
    }
    OK(xr_lir_nullable_type(source, type, &type));
    OK(xr_lir_fixed_array_type(target, XR_LIR_U8, 3, &unused));
    OK(xr_lir_import_type(target, source, type, &received));
    CHECK(type != received && xr_lir_boxed_type(target, received));
    xr_lir_module_destroy(source);
    XrLirTypeView view;
    OK(xr_lir_type_view(target, received, &view));
    CHECK(view.kind == XR_LIR_TYPE_NULLABLE);
    type = view.element;
    for (unsigned n = 0; n < 513; ++n) {
        const XrLirRecordField *fields = NULL;
        uint32_t count = 0;
        OK(xr_lir_aggregate_fields(target, type, &fields, &count));
        CHECK(count == 1 && fields[0].name_length == (n == 512 ? 4u : 5u));
        CHECK(!memcmp(fields[0].name, n == 512 ? "name" : "child", fields[0].name_length));
        type = fields[0].type;
    }
    CHECK(type == XR_LIR_STRING);
    xr_lir_module_destroy(target);
}
static void boxed_entry_frontier(void) {
    XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
    XrLirRecordField field = {"score", 5, XR_LIR_I64, 0, 0};
    XrLirType type; OK(xr_lir_record_type(m, &(XrLirRecordIdentity){.module="test", .module_length=4, .name="Score", .name_length=5}, &field, 1, &type));
    XrLirFunction root = function(m, "boxed", NULL, 0, type);
    XrLirBlock b = block(m, root, NULL, 0); OK(xr_lir_set_entry(m, root, b));
    XrLirValue input = constant(m, b, XR_LIR_I64, 7), result;
    XrLirInstruction value = {.op=XR_LIR_RECORD_NEW, .type=type, .operands=&input, .operand_count=1};
    OK(xr_lir_emit_value(m, b, &value, &result)); ret(m, b, result);
    OK(xr_lir_module_finish(m, NULL)); OK(xr_lir_verify(m, NULL));
    XrCompileResources *resources = resources_new(); XrLirCOutput out = {0}; XrLirCDiagnostic diagnostic;
    XrLirCRequest request = {.module=m, .entry=root, .resources=resources, .translation_unit="boxed-entry.c"};
    CHECK(xr_lir_emit_c(&request, &out, &diagnostic) == XR_LIR_C_UNSUPPORTED && !out.bytes);
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic unsupported = {0};
    CHECK(xr_rbc_compile(m, root, &program, &unsupported) == XR_RBC_COMPILE_UNSUPPORTED && !program);
    CHECK(!strcmp(unsupported.message,"inline value results require an internal typed caller"));
    xr_lir_module_destroy(m);
    xr_compile_resources_release(resources);
}
static void scalar_field_widths(void) {
    const XrLirType widths[] = {XR_LIR_I1, XR_LIR_I8, XR_LIR_I16, XR_LIR_I32, XR_LIR_I64, XR_LIR_U8, XR_LIR_U16,
        XR_LIR_U32, XR_LIR_U64, XR_LIR_F32, XR_LIR_F64, XR_LIR_RUNE};
    enum { COUNT = sizeof(widths) / sizeof(*widths) };
    static const char names[COUNT + 1] = "abcdefghijkl";
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirRecordField members[COUNT] = {0};
    for (uint32_t n = 0; n < COUNT; ++n) members[n].type = widths[n];
    XrLirType aggregates[2];
    OK(xr_lir_tuple_type(m, members, COUNT, &aggregates[0]));
    for (uint32_t n = 0; n < COUNT; ++n) {
        members[n].name = &names[n];
        members[n].name_length = 1;
    }
    XrLirRecordIdentity identity = {.module="test", .module_length=4, .name="Widths", .name_length=6};
    OK(xr_lir_record_type(m, &identity, members, COUNT, &aggregates[1]));
    for (uint32_t a = 0; a < 2; ++a) {
        const XrLirRecordField *fields = NULL;
        uint32_t count = 0;
        OK(xr_lir_aggregate_fields(m, aggregates[a], &fields, &count));
        CHECK(count == COUNT);
        for (uint32_t n = 0; n < COUNT; ++n) CHECK(fields[n].type == widths[n]);
    }
    xr_lir_module_destroy(m);
}
static void record_field_frontier(void) {
    const XrLirType rejected[] = {XR_LIR_ARRAY, XR_LIR_MAP_STRING_I64_REF, XR_LIR_PTR,
        XR_LIR_STATE, XR_LIR_STRING_CELL, XR_LIR_UNIT};
    for (size_t n = 0; n < sizeof(rejected) / sizeof(*rejected) + 2; ++n) {
        XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
        XrLirType field = XR_LIR_TYPE_INVALID, output = XR_LIR_I64;
        if (n < sizeof(rejected) / sizeof(*rejected)) field = rejected[n];
        else if (n == sizeof(rejected) / sizeof(*rejected)) {
            XrLirCallableType signature = {.result=XR_LIR_I64, .flags=XR_LIR_CALLABLE_C_ABI | XR_LIR_CALLABLE_NO_SUSPEND};
            OK(xr_lir_callable_type(m, &signature, &field));
        } else
            OK(xr_lir_cell_type(m, (XrLirCellType){XR_LIR_I64,0}, &field));
        XrLirRecordField member = {"value",5,field,0, 0};
        CHECK(xr_lir_record_type(m, &(XrLirRecordIdentity){.module="test", .module_length=4, .name="Value", .name_length=5}, &member, 1, &output) == XR_LIR_INVALID_ARGUMENT && output == XR_LIR_I64);
        xr_lir_module_destroy(m);
    }
    {
        /* A function value owns its captures, which a C function has none of. */
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType function, optional, record;
        XrLirCallableType signature = {.result=XR_LIR_I64};
        OK(xr_lir_callable_type(m, &signature, &function));
        OK(xr_lir_nullable_type(m, function, &optional));
        const XrLirRecordField members[] = {{"run", 3, function, 0, 0}, {"next", 4, optional, 0, 0}};
        OK(xr_lir_record_type(m, &(XrLirRecordIdentity){.module="test", .module_length=4, .name="Step", .name_length=4},
            members, 2, &record));
        const XrLirRecordField *fields = NULL;
        uint32_t count = 0;
        OK(xr_lir_aggregate_fields(m, record, &fields, &count));
        CHECK(count == 2 && fields[0].type == function && fields[1].type == optional);
        xr_lir_module_destroy(m);
    }
    {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType nullable, record;
        OK(xr_lir_nullable_type(m, XR_LIR_I64, &nullable));
        XrLirRecordField field = {"value", 5, nullable, 0, 0};
        XrLirRecordIdentity identity = {.module="test", .module_length=4, .name="Value", .name_length=5};
        OK(xr_lir_record_type(m, &identity, &field, 1, &record));
        const XrLirRecordField *fields = NULL;
        uint32_t count = 0;
        OK(xr_lir_aggregate_fields(m, record, &fields, &count));
        CHECK(count == 1 && fields[0].type == nullable);
        xr_lir_module_destroy(m);
    }
    for (unsigned n = 0; n < 4; ++n) {
        XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
        XrLirRecordField member = {"value",5,XR_LIR_I64,0, 0};
        XrLirType type; OK(xr_lir_record_type(m, &(XrLirRecordIdentity){.module="test", .module_length=4, .name="Value", .name_length=5}, &member, 1, &type));
        XrLirFunction root = function(m, "empty", NULL, 0, XR_LIR_UNIT);
        XrLirBlock b = block(m, root, NULL, 0); OK(xr_lir_set_entry(m, root, b));
        XrLirInstruction finish = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};
        OK(xr_lir_set_terminator(m, b, &finish)); OK(xr_lir_module_finish(m, NULL));
        XrLirTypeData *data = &m->types[type - XR_LIR_TYPE_COUNT];
        XrLirRecordField *fields = (XrLirRecordField *)data->fields;
        XrLirRecordField saved = fields[0];
        if (n == 0) data->fields = NULL;
        if (n == 1) fields[0].name = NULL;
        if (n == 2) fields[0].type = type;
        if (n == 3) fields[0].type = XR_LIR_ARRAY;
        CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
        data->fields = fields; fields[0] = saved;
        xr_lir_module_destroy(m);
    }
}
static void test_frontier(void) {
    /* A tagged sum or a Nullable uses the native float carrier. */
    {
        XrLirModule *m = transport(XR_LIR_F32, 0); XrLirFunction root; OK(xr_lir_function_at(m, 0, &root));
        XrCompileResources *resources = resources_new(); XrLirCOutput out = {0}; XrLirCDiagnostic diagnostic = {0};
        XrLirCRequest request = {.module = m, .entry = root, .resources = resources, .translation_unit = "frontier.c", .control = NULL};
        CHECK(xr_lir_emit_c(&request, &out, &diagnostic) == XR_LIR_C_OK && out.bytes && out.length);
        xr_lir_c_output_free(&out);
        xr_lir_module_destroy(m); xr_compile_resources_release(resources);
    }
    const XrLirType vm_types[] = {XR_LIR_I8, XR_LIR_U16, XR_LIR_U64, XR_LIR_F32, XR_LIR_PTR, XR_LIR_F64};
    const uint64_t values[] = {0, UINT64_C(0x8000000000000000), UINT64_MAX};
    for (size_t i = 0; i < sizeof(vm_types) / sizeof(*vm_types); ++i) {
        size_t count = vm_types[i] == XR_LIR_U64 ? sizeof(values) / sizeof(*values) : 1;
        for (size_t n = 0; n < count; ++n) {
            XrLirModule *m = transport(vm_types[i], values[n]);
            XrLirFunction root; OK(xr_lir_function_at(m, 0, &root));
            XrRbcProgram *program = NULL;
            XrRbcCompileStatus status = xr_rbc_compile(m, root, &program, NULL);
            bool transported = vm_types[i] == XR_LIR_F64 || vm_types[i] == XR_LIR_U64 ||
                vm_types[i] == XR_LIR_I8 || vm_types[i] == XR_LIR_U16 || vm_types[i] == XR_LIR_F32;
            if (transported) {
                CHECK(status == XR_RBC_COMPILE_OK && program);
                xr_lir_module_destroy(m);
                XrRbcExecution *execution = NULL;
                CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
                XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
                xr_rbc_execution_free(&execution);
                xr_rbc_program_destroy(program);
                uint64_t bits = 91;
                CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK &&
                    xr_rbc_outcome_bits(outcome, &bits) && bits == values[n]);
                xr_rbc_outcome_free(&outcome);
            } else {
                CHECK(status == XR_RBC_COMPILE_UNSUPPORTED && !program);
                xr_lir_module_destroy(m);
            }
        }
    }
}
#include "lir_record_identity_cases.h"
#include "lir_map_literal_cases.h"
int main(int argc, char **argv) {
    if (vm_death_child(argc, argv)) {
        VM_REPLAY(map_literal_products((unsigned)(vm_death_argument[0]-'0'), vm_death_argument[1]=='1', NULL));
        return 2;
    }
    const XrLirType types[] = {XR_LIR_I8, XR_LIR_U16, XR_LIR_U64, XR_LIR_PTR};
    if (argc == 1) {
        test_frontier(); record_metadata(); record_identity_cases(); boxed_entry_frontier(); record_field_frontier();
        scalar_field_widths();
        map_literal_metadata();
        map_literal_operand_boundaries();
        for(unsigned mode=0;mode<4;++mode)for(unsigned rewrite=0;rewrite<2;++rewrite)map_literal_products(mode,rewrite!=0,NULL);
        map_vector_products(false,false,NULL); map_vector_products(false,true,NULL);
        map_vector_products(true,false,NULL); map_vector_products(true,true,NULL);
        f64_owned_programs(); reject_float_operations(); native_negation();
        f32_arithmetic(false, NULL); f32_arithmetic(true, NULL);
        integer_float_conversions(false, NULL); integer_float_conversions(true, NULL);
        for (size_t i = 0; i < 4; ++i) {
            for (unsigned output = 0; output <= (types[i] == XR_LIR_PTR ? 1u : 0u); ++output) {
                XrLirModule *m = make_carrier(types[i], output != 0, 0); observe(m, types[i], false);
                m = sccp_and_retire(m); observe(m, types[i], false); xr_lir_module_destroy(m);
            }
        }
        puts("Typed carriers, parallel edges and explicit backend frontiers passed"); return 0;
    }
    CHECK(argc == 4); XrLirType type = XR_LIR_TYPE_INVALID;
    if (!strcmp(argv[1], "int-to-float")) {
        CHECK(!strcmp(argv[2], "before") || !strcmp(argv[2], "after"));
        integer_float_conversions(!strcmp(argv[2], "after"), argv[3]); return 0;
    }
    if (!strcmp(argv[1], "f32-arithmetic")) {
        CHECK(!strcmp(argv[2], "before") || !strcmp(argv[2], "after"));
        f32_arithmetic(!strcmp(argv[2], "after"), argv[3]); return 0;
    }
    if (!strcmp(argv[1], "f32-widen") || !strcmp(argv[1], "f64-narrow")) {
        CHECK(!strcmp(argv[2], "before") || !strcmp(argv[2], "after"));
        XrLirModule *m = make_float_cast(!strcmp(argv[1], "f64-narrow"));
        if (!strcmp(argv[2], "after")) m = sccp_and_retire(m);
        emit_c(m, argv[3]); return 0;
    }
    if (!strcmp(argv[1],"map-bool-vectors") || !strcmp(argv[1],"map-f64-vectors")) {
        CHECK(!strcmp(argv[2],"before") || !strcmp(argv[2],"after"));
        map_vector_products(!strcmp(argv[1],"map-f64-vectors"),!strcmp(argv[2],"after"),argv[3]); return 0;
    }
    if(!strcmp(argv[1],"map-literal") || !strcmp(argv[1],"map-literal-duplicate") || !strcmp(argv[1],"map-literal-empty")) {
        CHECK(!strcmp(argv[2],"before") || !strcmp(argv[2],"after"));
        map_literal_products(!strcmp(argv[1],"map-literal")?0u:!strcmp(argv[1],"map-literal-duplicate")?1u:2u,
            !strcmp(argv[2],"after"),argv[3]);return 0;
    }
    if (!strcmp(argv[1], "fneg-zero") || !strcmp(argv[1], "fneg-zero-output") ||
        !strcmp(argv[1], "fneg-nan") || !strcmp(argv[1], "fneg-nan-output")) {
        CHECK(!strcmp(argv[2], "before") || !strcmp(argv[2], "after"));
        bool effect = strstr(argv[1], "-output") != NULL;
        XrLirModule *m = make_negation(effect, strstr(argv[1], "-nan") ? UINT64_C(0x7ff8000000000000) : 0);
        if (!strcmp(argv[2], "after")) m = sccp_and_retire(m);
        emit_negation(m, argv[3], effect); return 0;
    }
    bool output = !strcmp(argv[1], "ptr-output");
    for (size_t i = 0; i < 4; ++i) if (!strcmp(argv[1], xr_lir_type_name(types[i]))) type = types[i];
    if (output) type = XR_LIR_PTR;
    CHECK(!strcmp(argv[2], "before") || !strcmp(argv[2], "after"));
    uint64_t root_bits = 0;
    for (size_t i = 0; i < sizeof(f64_roots) / sizeof(*f64_roots); ++i) {
        char name[40]; snprintf(name, sizeof(name), "%s-output", f64_roots[i].name);
        if (!strcmp(argv[1], f64_roots[i].name) || !strcmp(argv[1], name)) {
            type = XR_LIR_F64; root_bits = f64_roots[i].bits; output = !strcmp(argv[1], name);
        }
    }
    CHECK(type != XR_LIR_TYPE_INVALID);
    XrLirModule *m = make_carrier(type, output, root_bits);
    if (!strcmp(argv[2], "after")) m = sccp_and_retire(m);
    observe(m, type, true); emit_c(m, argv[3]); return 0;
}
