/*
 * xray - Lightweight typed scripting with native concurrency
 * https://xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_fail_facts.inc.c - Verify error and cancellation transfers
 *
 * A declaration carries its own error type and the suspension fact from
 * Closed. Neither depends on the contents of another function's body.
 */

static bool lir_cancel_point(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *op) {
    if (op->op == XR_LIR_CALL)
        return op->callee && op->callee <= m->function_count &&
            m->functions[op->callee - 1].may_cancel && !m->functions[op->callee - 1].may_error;
    if (op->op == XR_LIR_CALL_INDIRECT) {
        XrLirCallableType signature;
        return op->operand_count &&
            xr_lir_callable_type_view(m, f->values[op->operands[0] - 1].type, &signature) == XR_LIR_OK &&
            !signature.throws && (f->sync_cancel || !(signature.flags & XR_LIR_CALLABLE_NO_SUSPEND));
    }
    return xr_lir_cancel_point(op->op, op->bits);
}

static XrLirStatus lir_fail_facts(const XrLirModule *m, XrLirDiagnostic *d) {
    for (uint32_t id = 1; id <= m->function_count; ++id) {
        const XrLirFunctionData *f = &m->functions[id - 1];
        if (f->suspend_conditional && (!f->may_suspend || !f->parameter_count))
            return lir_status_error(d, XR_LIR_VERIFY_ERROR, "conditional suspension requires a parameter");
        if (f->task_error_literal && (!f->task_name_length || !f->error ||
            xr_lir_fieldless_error(m, f->error, NULL) ||
            !xr_lir_error_literal_matches(m, f->error, f->task_error_literal)))
            return lir_status_error(d, XR_LIR_VERIFY_ERROR, "task error metadata disagrees with its worker");
        if (f->may_error != (f->error != 0))
            return lir_status_error(d, XR_LIR_VERIFY_ERROR, "error fact disagrees with the declared error type");
        if (f->kind != XR_LIR_FUNCTION_DEFINITION) continue;
        XrLirCallableType signature;
        if (f->closure.callable && f->may_suspend &&
            xr_lir_callable_type_view(m, f->closure.callable, &signature) == XR_LIR_OK &&
            (signature.flags & XR_LIR_CALLABLE_NO_SUSPEND))
            return lir_status_error(d, XR_LIR_VERIFY_ERROR, "suspending closure has a synchronous type");
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *op = &block->instructions[i].view;
                const char *message = NULL;
                if (op->op == XR_LIR_FAIL_STATUS && (!f->may_cancel ||
                    (i && !lir_cancel_point(m, f, &block->instructions[i - 1].view))))
                    message = "failure edge requires a cancellable operation";
                else if (op->op == XR_LIR_FUNCTION_REF && op->callee && op->callee <= m->function_count &&
                    m->functions[op->callee - 1].may_suspend &&
                    xr_lir_callable_type_view(m, op->type, &signature) == XR_LIR_OK &&
                    (signature.flags & XR_LIR_CALLABLE_NO_SUSPEND))
                    message = "suspending target has a synchronous function type";
                /* A synchronous caller can specialize a conditional suspension
                 * away by passing a synchronous callback. Closed already proved
                 * this for the caller, even if the callee's ABI is more general. */
                else if (op->op == XR_LIR_CALL && op->callee && op->callee <= m->function_count &&
                    m->functions[op->callee - 1].may_suspend && !m->functions[op->callee - 1].suspend_conditional &&
                    !f->may_suspend)
                    message = "synchronous function calls a suspending target";
                if (message) return xr_lir_internal_error(d, message, id, b + 1, i + 1, &op->source);
            }
        }
    }
    return XR_LIR_OK;
}

/* Whether VALUE is a failure status: a FAIL_DOUBLE result, or a block
 * parameter every incoming edge fills with a status. The status a failure
 * edge delivers seeds the greatest fixpoint over u8 block parameters. */
static XrLirStatus lir_fail_statuses(const XrLirFunctionData *f, uint8_t *status) {
    for (uint32_t value = 0; value < f->value_count; ++value) {
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, value + 1);
        status[value] = definition ? definition->op == XR_LIR_FAIL_DOUBLE :
            f->values[value].block && f->values[value].type == XR_LIR_U8;
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
            for (uint32_t e = 0; e < term->edge_count; ++e) {
                const XrLirEdgeView *edge = &term->edges[e];
                const XrLirBlockData *target = &f->blocks[edge->target - 1];
                uint32_t offset = xr_lir_edge_parameter_offset(term, e);
                bool delivered = (term->op == XR_LIR_FAIL_BR && e) ||
                    (xr_lir_failure_landed(term) && e + 1 == term->edge_count);
                if (offset && target->parameter_count && !delivered && status[target->parameters[0] - 1]) {
                    status[target->parameters[0] - 1] = 0;
                    changed = true;
                }
                for (uint32_t a = 0; a < edge->argument_count && a + offset < target->parameter_count; ++a) {
                    uint32_t formal = target->parameters[a + offset];
                    if (status[formal - 1] && !status[edge->arguments[a] - 1]) {
                        status[formal - 1] = 0;
                        changed = true;
                    }
                }
            }
        }
    }
    return XR_LIR_OK;
}

static bool lir_fail_reads(const XrLirFunctionData *f, uint32_t value, uint32_t *uses, bool *other) {
    *uses = 0;
    *other = false;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *op = &f->blocks[b].instructions[i].view;
            for (uint32_t a = 0; a < op->operand_count; ++a)
                if (op->operands[a] == value) {
                    ++*uses;
                    if (op->op != XR_LIR_FAIL_DOUBLE || a != 1) *other = true;
                }
            for (uint32_t e = 0; e < op->edge_count; ++e)
                for (uint32_t a = 0; a < op->edges[e].argument_count; ++a)
                    if (op->edges[e].arguments[a] == value) { ++*uses; *other = true; }
        }
    return *uses != 0;
}

/* A status read at entry must belong to the unique error predecessor. */
static bool lir_fail_invoke_entry(const XrLirFunctionData *f, uint32_t b) {
    uint32_t entries = 0;
    bool invoke = false;
    for (uint32_t p = 0; p < f->block_count; ++p) {
        const XrLirBlockData *other = &f->blocks[p];
        if (!other->instruction_count) continue;
        const XrLirInstructionView *term = &other->instructions[other->instruction_count - 1].view;
        for (uint32_t e = 0; e < term->edge_count; ++e)
            if (term->edges[e].target == b + 1) {
                ++entries;
                invoke = e == 1 && (xr_lir_typed_invoke(term->op) || (xr_lir_await_error(term)));
            }
    }
    return entries == 1 && invoke;
}

/* The local shape of failure edges: each status sits between its failure
 * point and the FAIL_BR that alone reads it; FAIL_RETURN and FAIL_DOUBLE
 * read only statuses that came from failure edges; and the status of a
 * failing cleanup body escalates through FAIL_DOUBLE. */
static XrLirStatus lir_fail_shape(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    XrLirDiagnostic *d) {
    bool any = false;
    for (uint32_t b = 0; b < f->block_count && !any; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count && !any; ++i) {
            XrLirOp op = f->blocks[b].instructions[i].view.op;
            any = op == XR_LIR_ARRAY_HELD_DROP || op == XR_LIR_STRING_HELD_DROP ||
                op == XR_LIR_FAIL_STATUS || op == XR_LIR_FAIL_BR || op == XR_LIR_FAIL_RETURN || op == XR_LIR_FAIL_DOUBLE;
        }
    if (!any) return XR_LIR_OK;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        uint32_t count = block->instruction_count;
        for (uint32_t i = 0; i < count; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            if (op->op == XR_LIR_FAIL_STATUS) {
                const XrLirInstructionView *term = &block->instructions[count - 1].view;
                if (i + 2 != count || term->op != XR_LIR_FAIL_BR || term->operands[0] != op->result ||
                    (!i && !lir_fail_invoke_entry(f, b)))
                    return xr_lir_internal_error(d, "failure status must sit between its failure point and its FAIL_BR",
                        function, b + 1, i + 1, &op->source);
                /* A dispatch block hands the handler exactly what it received. */
                bool forwards = i || term->edges[0].argument_count == block->parameter_count;
                for (uint32_t a = 0; !i && forwards && a < block->parameter_count; ++a)
                    forwards = term->edges[0].arguments[a] == block->parameters[a];
                if (!forwards)
                    return xr_lir_internal_error(d, "failure dispatch must forward its formals to the handler",
                        function, b + 1, i + 1, &op->source);
                /* Neither a failed call nor a failed await produced E. */
                for (uint32_t a = 0; !i && block->parameter_count && a < term->edges[1].argument_count; ++a)
                    if (term->edges[1].arguments[a] == block->parameters[0])
                        return xr_lir_internal_error(d, "failure dispatch reads an undefined business error",
                            function, b + 1, i + 1, &op->source);
            }
            if (op->op == XR_LIR_FAIL_BR) {
                const XrLirInstructionView *status = count >= 2 ? &block->instructions[count - 2].view : NULL;
                if (!status || status->op != XR_LIR_FAIL_STATUS || status->result != op->operands[0])
                    return xr_lir_internal_error(d, "failure status must sit between its failure point and its FAIL_BR",
                        function, b + 1, i + 1, &op->source);
            }
            for (uint32_t a = 0; a < op->operand_count; ++a) {
                const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, op->operands[a]);
                if (definition && definition->op == XR_LIR_FAIL_STATUS && op->op != XR_LIR_FAIL_BR)
                    return xr_lir_internal_error(d, "failure status is read outside its FAIL_BR",
                        function, b + 1, i + 1, &op->source);
            }
            for (uint32_t e = 0; e < op->edge_count; ++e)
                for (uint32_t a = 0; a < op->edges[e].argument_count; ++a) {
                    const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, op->edges[e].arguments[a]);
                    if (definition && definition->op == XR_LIR_FAIL_STATUS)
                        return xr_lir_internal_error(d, "failure status is read outside its FAIL_BR",
                            function, b + 1, i + 1, &op->source);
                }
        }
    }
    uint8_t *status = xr_calloc(f->value_count ? f->value_count : 1, sizeof(*status));
    if (!status) return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "cannot own the failure status facts");
    lir_fail_statuses(f, status);
    XrLirStatus result = XR_LIR_OK;
    for (uint32_t b = 0; b < f->block_count && result == XR_LIR_OK; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count && result == XR_LIR_OK; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            bool valid = true;
            /* A failure may arrive through a Cell cleanup pad. In both
             * forms its first formal carries the delivered status, and the
             * retired view must be another formal of that landing. */
            if (op->op == XR_LIR_ARRAY_HELD_DROP || op->op == XR_LIR_STRING_HELD_DROP) {
                const XrLirValueData *owner = &f->values[op->operands[0] - 1];
                if (!block->parameter_count || !status[block->parameters[0] - 1] ||
                    !owner->parameter || owner->block != b + 1 || f->entry == b + 1) {
                    result = xr_lir_internal_error(d, op->op == XR_LIR_ARRAY_HELD_DROP ?
                        "held Array discard requires a failure edge owner" : "held String discard requires a failure edge owner",
                        function, b + 1, i + 1, &op->source);
                    break;
                }
            }
            if (op->op == XR_LIR_FAIL_RETURN) valid = status[op->operands[0] - 1] != 0;
            /* The exit a cleanup body fails in is a normal exit (0) or a
             * business error's propagation (1), so the escalated status is
             * the body's own failure. An exit that is already failing runs
             * its cleanup code between UNWIND_BEGIN and UNWIND_END, where
             * the runtime ends the process for a second failure. */
            if (op->op == XR_LIR_FAIL_DOUBLE) {
                const XrLirInstructionView *outer = xr_lir_internal_value_definition(f, op->operands[0]);
                valid = status[op->operands[1] - 1] &&
                    (op->bits || (outer && outer->op == XR_LIR_CONST && !outer->bits));
            }
            if (!valid) {
                result = xr_lir_internal_error(d, "failure status does not come from a failure edge",
                    function, b + 1, i + 1, &op->source);
                break;
            }
            if (op->op != XR_LIR_FAIL_BR) continue;
            /* A cleanup body that fails while its frame leaves is a double fault. */
            if (block->instruction_count < 3) continue;
            const XrLirInstructionView *point = &block->instructions[block->instruction_count - 3].view;
            if (point->op != XR_LIR_CALL || !point->callee || point->callee > m->function_count ||
                !m->functions[point->callee - 1].cleanup_owner) continue;
            uint32_t delivered = f->blocks[op->edges[1].target - 1].parameters[0], uses;
            bool other;
            if (!lir_fail_reads(f, delivered, &uses, &other) || other)
                result = xr_lir_internal_error(d, "a failing cleanup must escalate through FAIL_DOUBLE",
                    function, b + 1, i + 1, &op->source);
        }
    }
    xr_free(status);
    return result;
}
