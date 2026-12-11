/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_string_verify.inc.c - Synchronous String references preserve their binding
 */
/* A local reference can enter a direct recoverable call whose entire
 * callee path completes on the current activation, including its error path.
 * Unknown callable execution and scheduling have no receipt for this loan. */
static bool lir_string_loan_boundary(XrLirOp op) {
    return (op >= XR_LIR_GO && op <= XR_LIR_TASK_TIMEOUT_ERROR) ||
        xr_lir_generator_op(op) || xr_lir_channel_stream(op) || op == XR_LIR_THREAD_JOIN ||
        op == XR_LIR_CALL_INDIRECT || op == XR_LIR_INVOKE_INDIRECT;
}

static XrLirStatus lir_string_invoke_synchronous(const XrLirModule *m, uint32_t root) {
    uint8_t *seen = xr_calloc(m->function_count, sizeof(*seen));
    uint32_t *work = xr_calloc(m->function_count, sizeof(*work));
    if (!seen || !work) {
        xr_free(seen);
        xr_free(work);
        return XR_LIR_OUT_OF_MEMORY;
    }
    uint32_t count = 1;
    seen[root - 1] = 1;
    work[0] = root;
    bool admitted = true;
    for (uint32_t at = 0; at < count && admitted; ++at) {
        const XrLirFunctionData *f = &m->functions[work[at] - 1];
        if (f->kind == XR_LIR_FUNCTION_EXTERNAL) {
            admitted = f->extern_kind != XR_LIR_EXTERN_PACKAGE_C_I64;
            continue;
        }
        for (uint32_t b = 0; b < f->block_count && admitted; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count && admitted; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                XrLirOp op = v->op;
                if (lir_string_loan_boundary(op)) {
                    admitted = false;
                } else if (op == XR_LIR_CALL || op == XR_LIR_INVOKE) {
                    if (!v->callee || v->callee > m->function_count) admitted = false;
                    else if (!seen[v->callee - 1]) {
                        seen[v->callee - 1] = 1;
                        work[count++] = v->callee;
                    }
                }
            }
        }
    }
    xr_free(seen);
    xr_free(work);
    return admitted ? XR_LIR_OK : XR_LIR_VERIFY_ERROR;
}

static bool lir_string_invoke_uses(const XrLirInstructionView *call, uint32_t id) {
    if (call->op != XR_LIR_INVOKE) return false;
    for (uint32_t a = 0; a < call->operand_count; ++a)
        if (call->operands[a] == id) return true;
    return false;
}

static XrLirStatus lir_string_invoke_reference(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *call, const XrLirInstructionView *reference, uint32_t id, uint32_t block) {
    if (call->type != XR_LIR_UNIT || !call->callee || call->callee > m->function_count ||
        f->values[id - 1].block != block || xr_lir_string_role(m, reference) != XR_LIR_STRING_OP_BORROW_CELL)
        return XR_LIR_VERIFY_ERROR;
    const XrLirInstructionView *cell = xr_lir_internal_value_definition(f, reference->operands[0]);
    if (!cell || cell->op != XR_LIR_CELL_NEW || cell->type != XR_LIR_STRING_CELL)
        return XR_LIR_VERIFY_ERROR;
    const XrLirBlockData *origin = &f->blocks[block - 1];
    bool started = false;
    for (uint32_t i = 0; i + 1 < origin->instruction_count; ++i) {
        const XrLirInstructionView *step = &origin->instructions[i].view;
        if (started && (lir_string_loan_boundary(step->op) || step->op == XR_LIR_CALL))
            return XR_LIR_VERIFY_ERROR;
        started |= step == reference;
    }
    if (!started) return XR_LIR_VERIFY_ERROR;
    const XrLirFunctionData *callee = &m->functions[call->callee - 1];
    if (callee->kind != XR_LIR_FUNCTION_DEFINITION || callee->closure.callable || !callee->error ||
        call->operand_count != callee->parameter_count) return XR_LIR_VERIFY_ERROR;
    uint32_t references = 0;
    for (uint32_t a = 0; a < callee->parameter_count; ++a) {
        XrLirType type = callee->parameter_types[a];
        if (type == XR_LIR_STRING_REF) ++references;
        if (type == XR_LIR_I64_REF || type == XR_LIR_ARRAY_REF || type == XR_LIR_MAP_STRING_I64_REF ||
            type == XR_LIR_SET_I64_REF || type == XR_LIR_STATE_REF) return XR_LIR_VERIFY_ERROR;
    }
    return references == 1 ? lir_string_invoke_synchronous(m, call->callee) : XR_LIR_VERIFY_ERROR;
}

static XrLirStatus lir_string_references(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t function, uint8_t *released, XrLirDiagnostic *d) {
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        const XrLirValueData *value = &f->values[id - 1];
        if (value->type != XR_LIR_STRING_REF) continue;
        if (value->parameter && !value->block && function != m->state_entry) continue;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
        uint32_t role = xr_lir_string_role(m, definition);
        if (role != XR_LIR_STRING_OP_BORROW_CELL && role != XR_LIR_STRING_OP_BORROW_STATE)
            return xr_lir_internal_error(d, "String reference requires an actual synchronous binding",
                function, value->block, 0, NULL);
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        memset(released, 0, f->value_count);
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                uint32_t id = v->operands[a];
                if (f->values[id - 1].type != XR_LIR_STRING_REF) continue;
                uint32_t role = xr_lir_string_role(m, v);
                const XrLirValueData *reference = &f->values[id - 1];
                const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
                const XrLirInstructionView *home_call = reference->block ?
                    lir_terminator(f, reference->block - 1) : NULL;
                if (v->op == XR_LIR_INVOKE) {
                    XrLirStatus status = lir_string_invoke_reference(m, f, v, definition, id, b + 1);
                    if (status == XR_LIR_OUT_OF_MEMORY) return status;
                    if (status != XR_LIR_OK)
                        return xr_lir_internal_error(d, "Recoverable String reference requires a local synchronous borrow",
                            function, b + 1, i + 1, &v->source);
                } else if ((home_call && lir_string_invoke_uses(home_call, id)) ||
                    (v->op != XR_LIR_CALL && role != XR_LIR_STRING_OP_READ_REF &&
                     role != XR_LIR_STRING_OP_WRITE_REF && role != XR_LIR_STRING_OP_APPEND_REF)) {
                    return xr_lir_internal_error(d, "String reference cannot escape its synchronous call",
                        function, b + 1, i + 1, &v->source);
                }
                if (xr_lir_string_role(m, definition) == XR_LIR_STRING_OP_BORROW_CELL &&
                    released[definition->operands[0] - 1])
                    return xr_lir_internal_error(d, "String reference outlives its actual Cell",
                        function, b + 1, i + 1, &v->source);
            }
            if (v->op == XR_LIR_STRING_CELL_DROP) released[v->operands[0] - 1] = 1;
        }
        const XrLirInstructionView *term = lir_terminator(f, b);
        for (uint32_t e = 0; e < term->edge_count; ++e)
            for (uint32_t a = 0; a < term->edges[e].argument_count; ++a)
                if (f->values[term->edges[e].arguments[a] - 1].type == XR_LIR_STRING_REF)
                    return xr_lir_internal_error(d, "String reference cannot transfer on an edge",
                        function, b + 1, 0, &term->source);
    }
    return XR_LIR_OK;
}
