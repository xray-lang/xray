/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_array_unsigned_frontier_cases.h - Exact shapes cannot fall into an implemented family
 */
#include "lir_module_fixture.h"
static void array_unsigned_frontier(void) {
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        XrLirType element = scenario & 1 ? XR_LIR_U64 : XR_LIR_U8;
        bool stateful = scenario >= 2;
        XrLirModule *m = NULL;
        OK(lir_array_module(&m));
        XrLirStateModule state_module = {0};
        XrLirStateSlot slot = {.payload=XR_LIR_ARRAY, .mutable=true, .size=8, .alignment=8,
            .array_element=element};
        XrLirStateLayout layout = {.modules=&state_module, .module_count=1,
            .slots=&slot, .slot_count=1, .payload_size=8, .payload_alignment=8};
        if (stateful) OK(xr_lir_set_state_layout(m, &layout));
        XrLirType state_type = XR_LIR_STATE;
        XrLirFunction f = {0};
        XrLirFunctionSpec spec = {.name="unsigned_frontier", .name_length=17, .result=XR_LIR_I64,
            .parameters=stateful ? &state_type : NULL, .parameter_count=stateful ? 1u : 0u};
        OK(xr_lir_declare_function(m, &spec, &f));
        if (stateful) OK(xr_lir_set_state_entry(m, f));
        OK(xr_lir_define_function(m, f));
        XrLirBlock block = {0};
        OK(xr_lir_add_block(m, f, NULL, 0, &block));
        OK(xr_lir_set_entry(m, f, block));
        XrLirValue value = {0};
        if (stateful) {
            XrLirValue state = {0};
            OK(xr_lir_function_parameter(m, f, 0, &state));
            XrLirInstruction reference = {.op=XR_LIR_STATE_REFERENCE, .type=XR_LIR_STATE_REF,
                .operands=&state, .operand_count=1};
            OK(xr_lir_emit_value(m, block, &reference, &value));
        } else {
            uint32_t id = 0;
            OK(xr_lir_array_operation(m, element, XR_LIR_ARRAY_OP_NEW, &id));
            XrLirInstruction create = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_ARRAY, .intrinsic=id};
            OK(xr_lir_emit_value(m, block, &create, &value));
            XrLirInstruction drop = {.op=XR_LIR_ARRAY_DROP, .type=XR_LIR_UNIT,
                .operands=&value, .operand_count=1};
            OK(xr_lir_emit_effect(m, block, &drop));
        }
        XrLirInstruction zero = {.op=XR_LIR_CONST, .type=XR_LIR_I64};
        OK(xr_lir_emit_value(m, block, &zero, &value));
        XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&value, .operand_count=1};
        OK(xr_lir_set_terminator(m, block, &ret));
        OK(xr_lir_module_finish(m, NULL));
        XrRbcProgram *program = NULL;
        CHECK(xr_rbc_compile(m, f, &program, NULL) == XR_RBC_COMPILE_OK && program);
        XrRbcExecution *execution = NULL;
        CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
        XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
        uint64_t result = 91;
        CHECK(xr_rbc_outcome_bits(outcome, &result) && result == 0);
        xr_rbc_outcome_free(&outcome); xr_rbc_execution_free(&execution); xr_rbc_program_destroy(program);
        XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
        XrCompileResources *resources = NULL;
        CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
        XrLirCRequest request = {.module=m, .entry=f, .resources=resources,
            .translation_unit="unsigned-frontier.c"};
        XrLirCOutput output = {0};
        CHECK(xr_lir_emit_c(&request, &output, NULL) == XR_LIR_C_OK && output.bytes && output.length);
        if (stateful) CHECK(strstr(output.bytes, "static const XrtValueImage xrl_value_image"));
        else {
            CHECK(strstr(output.bytes, element == XR_LIR_U8 ? "XRT_BACKING_ARRAY_U8" : "XRT_BACKING_ARRAY_U64"));
            CHECK(strstr(output.bytes, "xrt_native_array_create("));
        }
        xr_lir_c_output_free(&output);
        xr_compile_resources_release(resources);
        xr_lir_module_destroy(m);
    }
}

static void array_unsigned_spans(void) {
    for (unsigned family = 0; family < 2; ++family) {
        XrLirType element = family ? XR_LIR_U64 : XR_LIR_U8;
        XrLirModule *m = NULL;
        OK(lir_array_module(&m));
        XrLirFunction f = {0};
        XrLirFunctionSpec spec = {.name="unsigned_span", .name_length=13, .result=XR_LIR_ARRAY};
        OK(xr_lir_declare_function(m, &spec, &f));
        XrLirArrayShape shape = {element};
        OK(xr_lir_set_array_result(m, f, &shape));
        OK(xr_lir_define_function(m, f));
        XrLirBlock block = {0};
        OK(xr_lir_add_block(m, f, NULL, 0, &block));
        OK(xr_lir_set_entry(m, f, block));
        XrLirValue values[300], array = {0};
        for (uint32_t i = 0; i < 300; ++i) {
            uint64_t bits = family ? UINT64_MAX - i : i & 255u;
            if (!i) bits = 0;
            XrLirInstruction value = {.op=XR_LIR_CONST, .type=element, .bits=bits};
            OK(xr_lir_emit_value(m, block, &value, &values[i]));
        }
        uint32_t id = 0;
        OK(xr_lir_array_operation(m, element, XR_LIR_ARRAY_OP_NEW, &id));
        XrLirInstruction create = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_ARRAY,
            .intrinsic=id, .operands=values, .operand_count=300};
        OK(xr_lir_emit_value(m, block, &create, &array));
        XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&array, .operand_count=1};
        OK(xr_lir_set_terminator(m, block, &ret));
        OK(xr_lir_module_finish(m, NULL));
        XrLirModule *copy = NULL;
        OK(xr_lir_internal_copy(m, &copy, NULL));
        xr_lir_module_destroy(m);
        XrLirInstructionView value = {0}, constructor = {0};
        XrLirBlock received = {copy, f.id, block.id};
        OK(xr_lir_instruction_view(copy, received, family ? 1 : 255, &value));
        CHECK(value.type == element && value.bits == (family ? UINT64_MAX - 1 : 255));
        OK(xr_lir_instruction_view(copy, received, 300, &constructor));
        CHECK(constructor.operand_count == 300 && constructor.intrinsic == id);
        XrLirType other = family ? XR_LIR_U8 : XR_LIR_U64;
        copy->functions[f.id - 1].values[values[0].id - 1].type = other;
        copy->functions[f.id - 1].blocks[block.id - 1].instructions[0].view.type = other;
        CHECK(xr_lir_verify(copy, NULL) == XR_LIR_VERIFY_ERROR);
        xr_lir_module_destroy(copy);
    }
}

static void array_unsigned_scalar_boundaries(void) {
    const XrLirType parameters[] = {XR_LIR_U8, XR_LIR_U64, XR_LIR_I64};
    for (uint32_t scenario = 0; scenario < 3; ++scenario) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction f = {0}; XrLirValue parameter = {0}, result = {0}; XrLirBlock block = {0};
        XrLirFunctionSpec spec = {.name="typed_identity", .name_length=14, .parameters=&parameters[scenario],
            .parameter_count=1, .result=scenario == 2 ? XR_LIR_U8 : parameters[scenario]};
        OK(xr_lir_declare_function(m, &spec, &f)); OK(xr_lir_define_function(m, f));
        OK(xr_lir_function_parameter(m, f, 0, &parameter));
        OK(xr_lir_add_block(m, f, NULL, 0, &block)); OK(xr_lir_set_entry(m, f, block));
        result = parameter;
        if (scenario == 2) {
            XrLirInstruction cast = {.op=XR_LIR_INTCAST, .type=XR_LIR_U8, .operands=&parameter, .operand_count=1};
            OK(xr_lir_emit_value(m, block, &cast, &result));
        }
        XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&result, .operand_count=1};
        OK(xr_lir_set_terminator(m, block, &ret)); OK(xr_lir_module_finish(m, NULL));
        XrRbcProgram *program = NULL;
        CHECK(xr_rbc_compile(m, f, &program, NULL) == XR_RBC_COMPILE_OK && program);
        xr_lir_module_destroy(m);
        const uint64_t inputs[] = {0, 255, 256, 257, UINT64_C(0x8000000000000000), UINT64_MAX};
        for (uint32_t p = 0; p < sizeof(inputs) / sizeof(*inputs); ++p) {
            XrRbcExecution *execution = NULL;
            XrRbcStatus status = xr_rbc_program_prepare(program, &inputs[p], 1, &execution);
            if (!scenario && inputs[p] > UINT8_MAX) CHECK(status == XR_RBC_INVALID && !execution);
            else {
                CHECK(status == XR_RBC_OK && execution);
                XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
                uint64_t bits = 0;
                CHECK(xr_rbc_outcome_bits(outcome, &bits) && bits == (scenario == 2 ? inputs[p] & 255 : inputs[p]));
                xr_rbc_outcome_free(&outcome); xr_rbc_execution_free(&execution);
            }
        }
        xr_rbc_program_destroy(program);
    }
    for (uint32_t scenario = 0; scenario < 2; ++scenario) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType types[] = {XR_LIR_U64, XR_LIR_U64};
        XrLirFunction f = {0}; XrLirBlock block = {0}; XrLirValue operands[2], result = {0};
        XrLirFunctionSpec spec = {.name="unsupported_unsigned", .name_length=20, .parameters=types,
            .parameter_count=2, .result=XR_LIR_U64};
        OK(xr_lir_declare_function(m, &spec, &f)); OK(xr_lir_define_function(m, f));
        for (uint32_t p = 0; p < 2; ++p) OK(xr_lir_function_parameter(m, f, p, &operands[p]));
        OK(xr_lir_add_block(m, f, NULL, 0, &block)); OK(xr_lir_set_entry(m, f, block));
        XrLirInstruction operation = {.op=scenario ? XR_LIR_REM : XR_LIR_DIV, .type=XR_LIR_U64,
            .operands=operands, .operand_count=2};
        OK(xr_lir_emit_value(m, block, &operation, &result));
        XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&result, .operand_count=1};
        OK(xr_lir_set_terminator(m, block, &ret)); OK(xr_lir_module_finish(m, NULL));
        XrRbcProgram *program = NULL;
        CHECK(xr_rbc_compile(m, f, &program, NULL) == XR_RBC_COMPILE_UNSUPPORTED && !program);
        xr_lir_module_destroy(m);
    }
    /* Ordered unsigned comparison is part of the implemented family: the same
     * bits must order as unsigned values, so the high half is not "negative". */
    {
        const uint64_t pairs[][2] = {{0, 1}, {1, 0}, {UINT64_C(0x8000000000000000), 1},
            {1, UINT64_C(0x8000000000000000)}, {UINT64_MAX, UINT64_C(0x8000000000000000)}};
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType types[] = {XR_LIR_U64, XR_LIR_U64};
        XrLirFunction f = {0}; XrLirBlock block = {0}; XrLirValue operands[2], result = {0};
        XrLirFunctionSpec spec = {.name="unsigned_less", .name_length=13, .parameters=types,
            .parameter_count=2, .result=XR_LIR_I1};
        OK(xr_lir_declare_function(m, &spec, &f)); OK(xr_lir_define_function(m, f));
        for (uint32_t p = 0; p < 2; ++p) OK(xr_lir_function_parameter(m, f, p, &operands[p]));
        OK(xr_lir_add_block(m, f, NULL, 0, &block)); OK(xr_lir_set_entry(m, f, block));
        XrLirInstruction compare = {.op=XR_LIR_ICMP, .type=XR_LIR_I1,
            .operands=operands, .operand_count=2, .predicate=XR_LIR_LT};
        OK(xr_lir_emit_value(m, block, &compare, &result));
        XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&result, .operand_count=1};
        OK(xr_lir_set_terminator(m, block, &ret)); OK(xr_lir_module_finish(m, NULL));
        XrRbcProgram *program = NULL;
        CHECK(xr_rbc_compile(m, f, &program, NULL) == XR_RBC_COMPILE_OK && program);
        xr_lir_module_destroy(m);
        for (uint32_t p = 0; p < sizeof(pairs) / sizeof(*pairs); ++p) {
            XrRbcExecution *execution = NULL;
            CHECK(xr_rbc_program_prepare(program, pairs[p], 2, &execution) == XR_RBC_OK && execution);
            XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
            uint64_t bits = 91;
            CHECK(xr_rbc_outcome_bits(outcome, &bits) && bits == (pairs[p][0] < pairs[p][1]));
            xr_rbc_outcome_free(&outcome); xr_rbc_execution_free(&execution);
        }
        xr_rbc_program_destroy(program);
    }
}
