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

static bool lir_suspend_point(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *op) {
    if (op->op == XR_LIR_CALL)
        return op->callee && op->callee <= m->function_count &&
            m->functions[op->callee - 1].may_suspend && !m->functions[op->callee - 1].may_error;
    if (op->op == XR_LIR_CALL_INDIRECT) {
        XrLirCallableType signature;
        return op->operand_count &&
            xr_lir_callable_type_view(m, f->values[op->operands[0] - 1].type, &signature) == XR_LIR_OK &&
            !signature.throws && !(signature.flags & XR_LIR_CALLABLE_NO_SUSPEND);
    }
    return xr_lir_internal_suspends(op);
}

/* A function reference, even after weakening, still names its target.
 * Unknown values and conditional calls keep the proof from Closed. */
static bool lir_calls_suspending_target(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *op) {
    uint32_t target;
    if (op->op == XR_LIR_CALL || op->op == XR_LIR_INVOKE) target = op->callee;
    else if ((op->op == XR_LIR_CALL_INDIRECT || op->op == XR_LIR_INVOKE_INDIRECT) && op->operand_count)
        target = lir_scoped_target(f, op);
    else return false;
    return target && target <= m->function_count && m->functions[target - 1].may_suspend &&
        !m->functions[target - 1].suspend_conditional;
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
                bool expires = i && block->instructions[i - 1].view.op == XR_LIR_TEST_DEADLINE;
                if (op->op == XR_LIR_FAIL_STATUS && !expires && (!f->may_suspend ||
                    (i && !lir_suspend_point(m, f, &block->instructions[i - 1].view))))
                    message = "failure edge requires a suspending operation";
                /* A waiting pull parks the caller even without a failure
                 * edge. Yield suspends only the iterator's producer. */
                else if (!f->may_suspend && op->op != XR_LIR_GENERATOR_YIELD && xr_lir_internal_suspends(op))
                    message = "synchronous function contains a suspending task instruction";
                else if (op->op == XR_LIR_FUNCTION_REF && op->callee && op->callee <= m->function_count &&
                    m->functions[op->callee - 1].may_suspend &&
                    xr_lir_callable_type_view(m, op->type, &signature) == XR_LIR_OK &&
                    (signature.flags & XR_LIR_CALLABLE_NO_SUSPEND))
                    message = "suspending target has a synchronous function type";
                else if (!f->may_suspend && lir_calls_suspending_target(m, f, op))
                    message = "synchronous function calls a suspending target";
                if (message) return xr_lir_internal_error(d, message, id, b + 1, i + 1, &op->source);
            }
        }
    }
    return XR_LIR_OK;
}

/* Whether VALUE is a failure status: a block parameter every incoming edge fills with a status. The status a failure
 * edge delivers seeds the greatest fixpoint over u8 block parameters. */
static XrLirStatus lir_fail_statuses(const XrLirFunctionData *f, uint8_t *status) {
    for (uint32_t value = 0; value < f->value_count; ++value) {
        status[value] = !xr_lir_internal_value_definition(f, value + 1) &&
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
 * point and the FAIL_BR that alone reads it, and FAIL_RETURN reads only a
 * status that came from a failure edge. */
static XrLirStatus lir_fail_shape(const XrLirFunctionData *f, uint32_t function, XrLirDiagnostic *d) {
    bool any = false;
    for (uint32_t b = 0; b < f->block_count && !any; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count && !any; ++i) {
            XrLirOp op = f->blocks[b].instructions[i].view.op;
            any = op == XR_LIR_HELD_DROP ||
                op == XR_LIR_FAIL_STATUS || op == XR_LIR_FAIL_BR || op == XR_LIR_FAIL_RETURN;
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
            /* A failure may arrive through a Cell cleanup pad. In both
             * forms its first formal carries the delivered status, and the
             * retired view must be another formal of that landing. */
            if (op->op == XR_LIR_HELD_DROP) {
                const XrLirValueData *owner = &f->values[op->operands[0] - 1];
                if (!block->parameter_count || !status[block->parameters[0] - 1] ||
                    !owner->parameter || owner->block != b + 1 || f->entry == b + 1) {
                    result = xr_lir_internal_error(d, owner->type == XR_LIR_ARRAY ?
                        "held Array discard requires a failure edge owner" : "held String discard requires a failure edge owner",
                        function, b + 1, i + 1, &op->source);
                    break;
                }
            }
            if (op->op == XR_LIR_FAIL_RETURN && !status[op->operands[0] - 1])
                result = xr_lir_internal_error(d, "failure status does not come from a failure edge",
                    function, b + 1, i + 1, &op->source);
        }
    }
    xr_free(status);
    return result;
}

/* Every path sets a cancellation aside before cleanup code ends it, brings
 * the same number of them to a join and holds none where the function ends. A
 * group joined for a cancellation also ends it on the way to its error. */
static XrLirStatus lir_unwind_depths(const XrLirFunctionData *f, uint32_t function, const LirGraph *g,
    XrLirDiagnostic *d) {
    bool any = false;
    for (uint32_t b = 0; b < f->block_count && !any; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count && !any; ++i) {
            const XrLirInstructionView *op = &f->blocks[b].instructions[i].view;
            any = op->op == XR_LIR_UNWIND_BEGIN || op->op == XR_LIR_UNWIND_CONTINUE || op->op == XR_LIR_UNWIND_END ||
                (op->op == XR_LIR_SCOPE_JOIN && (op->bits & XR_LIR_AWAIT_CANCELLED));
        }
    if (!any) return XR_LIR_OK;
    /* The depth a block starts with, plus one once an edge has reached it. */
    uint32_t *rows = xr_calloc(g->count, sizeof(*rows));
    if (!rows) return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "cannot own the unwind depths");
    rows[g->entry] = 1;
    XrLirStatus result = XR_LIR_OK;
    for (uint32_t n = 0; n < g->count && result == XR_LIR_OK; ++n) {
        uint32_t b = g->order[n], depth = rows[b] - 1;
        XR_DCHECK(rows[b], "each reachable block has a preceding path in reverse postorder");
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count && result == XR_LIR_OK; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            const char *error = NULL;
            bool joined = op->op == XR_LIR_SCOPE_JOIN && (op->bits & XR_LIR_AWAIT_CANCELLED);
            if ((op->op == XR_LIR_UNWIND_CONTINUE || op->op == XR_LIR_UNWIND_END || joined) && !depth)
                error = "unwinding has no cancellation set aside";
            else if ((xr_lir_function_exit(op->op) || op->op == XR_LIR_FAIL_RETURN) && depth)
                error = "function ends with a cancellation set aside";
            depth += op->op == XR_LIR_UNWIND_BEGIN;
            depth -= op->op == XR_LIR_UNWIND_END && !error;
            for (uint32_t e = 0; e < op->edge_count && !error; ++e) {
                uint32_t *target = &rows[op->edges[e].target - 1], arrives = depth + 1 - (joined && e);
                if (*target && *target != arrives) error = "unwinding disagrees at join";
                *target = arrives;
            }
            if (error) result = xr_lir_internal_error(d, error, function, b + 1, i + 1, &op->source);
        }
    }
    xr_free(rows);
    return result;
}
