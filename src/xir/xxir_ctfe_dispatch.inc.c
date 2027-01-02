/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_ctfe_dispatch.inc.c - Compiler step dispatch with explicit fault results
 *
 * KEY CONCEPT:
 *   A language fault reaches the same frame unwind path regardless of which
 *   value primitive produced it. Resource failures never become catchable.
 */
static XrXirCtfeStatus ctfe_call_step(CtfeCallExecution *execution,XirScalarCoreAction *action) {
    CtfeCallFrame *frame=execution->top;ScalarRun *run=&frame->run;
    const XrXirInstruction *op=&run->function->instructions[frame->state.instruction];
    if (op->op==XR_XIR_CALL || op->op==XR_XIR_CALL_INDIRECT || op->op==XR_XIR_INVOKE || op->op==XR_XIR_INVOKE_INDIRECT) {
        return ctfe_call_enter(execution,op);
    }
    if (ctfe_slot_opcode(run->function,op))
        return ctfe_slot_step(run,&frame->state.instruction,&execution->owned,execution->artifact);
    if (!ctfe_opcode_admitted(op->op)) return XR_XIR_CTFE_NOT_SUPPORTED;
    XrXirCtfeStatus flow=ctfe_tuple_flow_admit(run,op,&execution->owned);if (flow!=XR_XIR_CTFE_OK) return flow;
    if (ctfe_view_instruction(run->module->types,run->function,op)) return ctfe_view_step(execution);
    if (op->op==XR_XIR_INDEX_CHECK) {
        int64_t index=xr_xir_scalar_load(run->frame,run->layout->offsets[op->args[0]]);
        int64_t length=xr_xir_scalar_load(run->frame,run->layout->offsets[op->args[1]]);
        if (length<0) return XR_XIR_CTFE_BAD_ARTIFACT;
        if (index<0 || index>=length) return XR_XIR_CTFE_BOUNDS;
        ++frame->state.instruction;return XR_XIR_CTFE_OK;
    }
    if (op->op==XR_XIR_THROW) {
        XrXirValue error=ctfe_nominal_operand(run,op->args[0]);
        return ctfe_error_begin(execution,&error);
    }
    if (op->op==XR_XIR_ERROR_ERASE || op->op==XR_XIR_ERROR_IS || op->op==XR_XIR_ERROR_NARROW)
        return ctfe_error_value_step(run,&frame->state,&execution->owned);
    if (op->op==XR_XIR_PANIC_ERROR) {
        XrXirValue error=ctfe_nominal_operand(run,op->args[0]),concrete={0};
        XrXirCtfeStatus status=ctfe_error_concrete(run,&error,&concrete);
        if (status==XR_XIR_CTFE_OK) status=ctfe_value_held(run,&execution->owned,&concrete);
        return status==XR_XIR_CTFE_OK ? XR_XIR_CTFE_TRY_ASSERT_FAILURE : status;
    }
    if (op->op==XR_XIR_ASSERT_CONDITION) {
        if (!xr_xir_scalar_load(run->frame,run->layout->offsets[op->args[0]])) return XR_XIR_CTFE_ASSERTION_FAILURE;
        ++frame->state.instruction;return XR_XIR_CTFE_OK;
    }
    if (op->op==XR_XIR_MATCH_FAIL) return XR_XIR_CTFE_MATCH_FAILURE;
    /* Evaluation has no task, so nothing is cancelled and no unwind edge is taken. */
    if (op->op==XR_XIR_CLEANUP_ENTER || op->op==XR_XIR_CLEANUP_ENTER_ERROR || op->op==XR_XIR_CLEANUP_EXIT) {
        if (op->op!=XR_XIR_CLEANUP_EXIT)
            xr_xir_scalar_store(run->frame,run->layout->offsets[run->function->parameter_count+frame->state.instruction],0);
        ++frame->state.instruction;return XR_XIR_CTFE_OK;
    }
    if (op->op == XR_XIR_VALUE_TAKE) {
        XrXirValue value = ctfe_nominal_operand(run, op->args[0]);
        XrXirCtfeStatus status = ctfe_value_held(run, &execution->owned, &value);
        if (status != XR_XIR_CTFE_OK) return status;
        const uint32_t result = run->function->parameter_count + frame->state.instruction;
        /* The destination takes the source slot's reference, even in a loop. */
        xr_xir_scalar_store(run->frame, run->layout->offsets[op->args[0]], 0);
        xr_xir_owned_slot_move(run->frame, run->layout->offsets[result], &value);
        ++frame->state.instruction;
        return XR_XIR_CTFE_OK;
    }
    if (op->op==XR_XIR_RELEASE) {
        /* A Cell goes with its frame. Nothing here can tell when its content does. */
        XrXirType released=ctfe_operand_type(run,op->args[0]);
        if (xr_xir_type_is_owned(run->module->types,released) && !xr_xir_type_is_cell(run->module->types,released))
            xr_xir_owned_slot_clear(run->frame,run->layout->offsets[op->args[0]]);
        ++frame->state.instruction;return XR_XIR_CTFE_OK;
    }
    if (op->op==XR_XIR_CLEANUP_ABANDON || op->op==XR_XIR_UNWIND) return XR_XIR_CTFE_BAD_ARTIFACT;
    if (op->op==XR_XIR_FUNCTION_REF || op->op==XR_XIR_FUNCTION_WEAKEN) return ctfe_function_step(run,&frame->state,&execution->owned,frame->function);
    if (ctfe_float_opcode(run,op)) return ctfe_float_step(run,&frame->state.instruction);
    if (ctfe_owned_equal_opcode(run,op)) return ctfe_owned_equal_step(run,&frame->state.instruction,&execution->owned);
    if (op->op==XR_XIR_CLASS_NEW || op->op==XR_XIR_CLASS_GET || op->op==XR_XIR_CLASS_SET) return ctfe_class_step(run,&frame->state,&execution->owned);
    if (ctfe_nominal_opcode(op->op)) return ctfe_nominal_step(run,&frame->state,&execution->owned);
    if (ctfe_array_opcode(run->function,op)) return ctfe_array_step(run,&frame->state,&execution->owned);
    if (ctfe_nullable_opcode(op)) return ctfe_nullable_step(run,&frame->state.instruction,&execution->owned);
    if (ctfe_tuple_opcode(op->op)) return ctfe_tuple_step(run,&frame->state,&execution->owned);
    if (ctfe_cell_opcode(run->function,op)) return ctfe_cell_step(run,&frame->state.instruction,&execution->owned);
    if (ctfe_string_opcode(run,op)) return ctfe_string_step(run,&frame->state.instruction,&execution->owned);
    XrXirRunStatus ran=xir_scalar_core_step(run,&frame->state.instruction,action);
    return ran==XR_XIR_RUN_OK?XR_XIR_CTFE_OK:ran==XR_XIR_RUN_DIVIDE_BY_ZERO?XR_XIR_CTFE_DIVIDE_BY_ZERO:
        ran==XR_XIR_RUN_NUMERIC_RANGE?XR_XIR_CTFE_NUMERIC_RANGE:XR_XIR_CTFE_BAD_ARTIFACT;
}
