/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_view_cases.h - Independent natural loan receivers and retired carrier rejection
 */
#include "lir_view_fixture.h"
static void view_lir_rejections(XrLirModule *module) {
    XrLirBlockData *block = &module->functions[0].blocks[0];
    XrLirInstructionView saved = block->instructions[0].view;
    block->instructions[0].view.op = XR_LIR_VIEW_FRAME_ENTER;
    CHECK(xr_lir_verify(module, NULL) == XR_LIR_VERIFY_ERROR);
    block->instructions[0].view = saved;
    uint32_t id = 0; OK(xr_lir_slice_operation(module, XR_LIR_SLICE_OP_NEW, XR_LIR_I64, XR_LIR_ARRAY_CELL, &id));
    for (uint32_t n = 0; n < module->intrinsic_count; ++n) {
        XrLirIntrinsic *entry = &module->intrinsics[n];
        if (entry->id != id) continue;
        uint32_t operation = entry->operation; entry->operation = 0;
        CHECK(xr_lir_verify(module, NULL) == XR_LIR_VERIFY_ERROR); entry->operation = operation;
    }
    for (uint32_t n = 0; n < block->instruction_count; ++n) {
        XrLirInstructionView *v = &block->instructions[n].view;
        if (v->op != XR_LIR_CALL_INTRINSIC || v->intrinsic != id) continue;
        XrLirType type = v->type; v->type = XR_LIR_SLICE_I64;
        CHECK(xr_lir_verify(module, NULL) == XR_LIR_VERIFY_ERROR); v->type = type;
    }
    OK(xr_lir_verify(module, NULL));
}
static void view_receiving_owners(void) {
    XrLirModule *source = NULL, *copy = NULL; OK(view_fixture_create(&source)); view_lir_rejections(source);
    OK(xr_lir_rebuild(source, &copy)); XrLirIntrinsic before, after; uint32_t id = 0;
    OK(xr_lir_slice_operation(source, XR_LIR_SLICE_OP_NEW, XR_LIR_I64, XR_LIR_ARRAY_CELL, &id));
    OK(xr_lir_intrinsic_view(source, id, &before)); OK(xr_lir_intrinsic_view(copy, id, &after));
    CHECK(before.parameters != after.parameters && before.operation == after.operation);
    xr_lir_module_destroy(source); OK(xr_lir_verify(copy, NULL));
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(copy, (XrLirFunction){copy,1}, &program, NULL) == XR_RBC_COMPILE_OK && program);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY,0,false}; XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    XrLirCRequest request = {.module=copy,.entry={copy,1},.resources=resources,.translation_unit="readonly-slice.c"};
    XrLirCOutput output = {0}; CHECK(xr_lir_emit_c(&request, &output, NULL) == XR_LIR_C_OK && output.bytes && output.length);
    xr_lir_c_output_free(&output); xr_compile_resources_release(resources); xr_lir_module_destroy(copy);
    XrRbcExecution *execution = NULL; CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    xr_rbc_program_destroy(program); XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    xr_rbc_execution_free(&execution); uint64_t answer = 0; CHECK(xr_rbc_outcome_bits(outcome, &answer) && answer == 42);
    xr_rbc_outcome_free(&outcome);
}
static void view_reject_exclusive_owner_access(void) {
    XrLirModule *module = NULL;
    OK(xr_lir_module_create(NULL, &module));
    XrLirType type;
    OK(xr_lir_mutable_window_type(module, XR_LIR_U8, &type));
    OK(xr_lir_slice_catalog_install(module));
    XrLirFunction function;
    XrLirBlock block;
    XrLirFunctionSpec signature = {.name="exclusive", .name_length=9, .result=XR_LIR_UNIT};
    OK(xr_lir_declare_function(module, &signature, &function));
    OK(xr_lir_define_function(module, function));
    OK(xr_lir_add_block(module, function, NULL, 0, &block));
    OK(xr_lir_set_entry(module, function, block));

    XrLirValue zero, array, cell, window, snapshot;
    XrLirInstruction op = {.op=XR_LIR_CONST, .type=XR_LIR_I64};
    OK(xr_lir_emit_value(module, block, &op, &zero));
    uint32_t construct, begin, end;
    OK(xr_lir_array_operation(module, XR_LIR_U8, XR_LIR_ARRAY_OP_NEW, &construct));
    OK(xr_lir_slice_operation(module, XR_LIR_SLICE_OP_MUT_NEW, XR_LIR_U8, XR_LIR_ARRAY_CELL, &begin));
    OK(xr_lir_slice_operation(module, XR_LIR_SLICE_OP_MUT_END, XR_LIR_U8, XR_LIR_TYPE_INVALID, &end));
    op = (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_ARRAY, .intrinsic=construct};
    OK(xr_lir_emit_value(module, block, &op, &array));
    op = (XrLirInstruction){.op=XR_LIR_CELL_NEW, .type=XR_LIR_ARRAY_CELL, .operands=&array, .operand_count=1};
    OK(xr_lir_emit_value(module, block, &op, &cell));
    op = (XrLirInstruction){.op=XR_LIR_ARRAY_DROP, .type=XR_LIR_UNIT, .operands=&array, .operand_count=1};
    OK(xr_lir_emit_effect(module, block, &op));

    XrLirValue range[] = {cell, zero, zero};
    op = (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC, .type=type, .intrinsic=begin, .operands=range, .operand_count=3};
    OK(xr_lir_emit_value(module, block, &op, &window));
    op = (XrLirInstruction){.op=XR_LIR_CELL_READ, .type=XR_LIR_ARRAY, .operands=&cell, .operand_count=1};
    OK(xr_lir_emit_value(module, block, &op, &snapshot));
    op = (XrLirInstruction){.op=XR_LIR_ARRAY_DROP, .type=XR_LIR_UNIT, .operands=&snapshot, .operand_count=1};
    OK(xr_lir_emit_effect(module, block, &op));
    op = (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_UNIT, .intrinsic=end, .operands=&window, .operand_count=1};
    OK(xr_lir_emit_effect(module, block, &op));
    op = (XrLirInstruction){.op=XR_LIR_ARRAY_CELL_DROP, .type=XR_LIR_UNIT, .operands=&cell, .operand_count=1};
    OK(xr_lir_emit_effect(module, block, &op));
    op = (XrLirInstruction){.op=XR_LIR_RET, .type=XR_LIR_UNIT};
    OK(xr_lir_set_terminator(module, block, &op));

    XrLirDiagnostic diagnostic = {0};
    CHECK(xr_lir_module_finish(module, &diagnostic) == XR_LIR_VERIFY_ERROR);
    CHECK(strstr(diagnostic.message, "owner access conflicts with a live exclusive view"));
    xr_lir_module_destroy(module);
}
