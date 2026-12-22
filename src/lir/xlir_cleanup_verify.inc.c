/*
 * xray - Lightweight typed scripting with native concurrency
 * https://xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_cleanup_verify.inc.c - Authenticate static cleanup edges and captures
 */

static const XrLirCleanupBlock *lir_cleanup_registration(const XrLirModule *m,
    uint32_t owner, uint32_t target) {
    if (!owner || owner > m->function_count || !target || target > m->function_count)
        return NULL;
    const XrLirFunctionData *body = &m->functions[owner - 1];
    const XrLirFunctionData *cleanup = &m->functions[target - 1];
    uint32_t block = cleanup->cleanup_registration;
    if (!body->has_cleanups || cleanup->cleanup_owner != owner ||
        !body->blocks || !block || block > body->block_count) return NULL;
    const XrLirCleanupBlock *registration = body->blocks[block - 1].cleanup;
    return registration && registration->registration == target ? registration : NULL;
}

/* Closing an Iterator runs guest code only through its producer's own
 * cleanup, and no generator body in this module registers one. */
static bool lir_iterator_close_silent(const XrLirModule *m) {
    for (uint32_t i = 0; i < m->function_count; ++i)
        if (m->functions[i].generator && m->functions[i].has_cleanups) return false;
    return true;
}

/* A for-in registration body that only closes its single Iterator capture. */
static bool lir_iterator_closer(const XrLirModule *m, uint32_t function) {
    if (!function || function > m->function_count) return false;
    const XrLirFunctionData *f = &m->functions[function - 1];
    if (!f->cleanup_owner || f->has_cleanups || f->parameter_count != 1 || !f->parameter_types ||
        !f->parameters || !xr_lir_iterator_handle(f->parameter_types[0]) || f->result != XR_LIR_UNIT ||
        f->error || !f->blocks) return false;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (v->op == XR_LIR_BR || v->op == XR_LIR_RET) continue;
            if (v->op != XR_LIR_ITERATOR_CLOSE || v->operands[0] != f->parameters[0]) return false;
        }
    return true;
}

/* A close-only helper borrows its one endpoint from the registering scope. */
static bool lir_cleanup_channel_closer(const XrLirFunctionData *f) {
    if (!f->cleanup_owner || f->has_cleanups || f->block_count != 1 || !f->blocks ||
        f->parameter_count != 1 || !f->parameter_types || !f->parameters ||
        f->consumed_parameter_count || f->result != XR_LIR_UNIT || f->error)
        return false;
    XrLirType endpoint = f->parameter_types[0];
    const XrLirBlockData *block = &f->blocks[0];
    if (!xr_lir_channel_endpoint(endpoint) || xr_lir_channel_byte_array_endpoint(endpoint) ||
        block->instruction_count != 2 || !block->instructions) return false;
    const XrLirInstructionView *close = &block->instructions[0].view;
    return close->op == XR_LIR_CHANNEL_CLOSE && close->operand_count == 1 && close->operands &&
        close->operands[0] == f->parameters[0] && block->instructions[1].view.op == XR_LIR_RET;
}

/* Skipping such a registration on a panic leaves no observable effect, so
 * the blocks under it need no panic landing. */
static bool lir_transparent_frontier(const XrLirModule *m, uint32_t owner, uint32_t role) {
    if (!role || !lir_iterator_close_silent(m)) return false;
    while (role) {
        const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, role);
        if (!registration || !lir_iterator_closer(m, role)) return false;
        role = registration->frontier;
    }
    return true;
}

static bool lir_task_scope_frontier(const XrLirModule *m, const XrLirFunctionData *f, uint32_t owner, uint32_t role) {
    if (!lir_cleanup_registration(m,owner,role)) return false;
    uint32_t registration = m->functions[role - 1].cleanup_registration;
    const XrLirInstructionView *branch = lir_terminator(f,registration - 1);
    if (branch->op != XR_LIR_BR) return false;
    return f->blocks[branch->edges[0].target - 1].instructions[0].view.op == XR_LIR_SCOPE_BEGIN;
}

static bool lir_cleanup_retirement(XrLirOp op) {
    switch (op) {
    case XR_LIR_STRING_DROP: case XR_LIR_STRING_CELL_DROP:
    case XR_LIR_HELD_DROP:
    case XR_LIR_ARRAY_DROP: case XR_LIR_ARRAY_CELL_DROP:
    case XR_LIR_MAP_DROP: case XR_LIR_MAP_CELL_DROP:
    case XR_LIR_SET_DROP: case XR_LIR_SET_CELL_DROP:
    case XR_LIR_VALUE_DROP: case XR_LIR_FUNCTION_SCOPE_LEAVE: case XR_LIR_TASK_RELEASE: case XR_LIR_TASK_UNWIND_RELEASE:
        return true;
    default:
        return false;
    }
}

static bool lir_cleanup_scalar(XrLirType type) {
    return type == XR_LIR_I64 || type == XR_LIR_I1;
}

static const XrLirInstructionView *lir_cleanup_directory_close(const XrLirFunctionData *f) {
    if (!f->cleanup_owner || f->has_cleanups || f->block_count != 1 || !f->blocks ||
        f->parameter_count != 1 || !f->parameter_types || !f->parameters ||
        f->result != XR_LIR_UNIT || f->error)
        return NULL;
    const XrLirBlockData *block = &f->blocks[0];
    bool read = f->parameter_types[0] == XR_LIR_I64_REF;
    if ((!read && f->parameter_types[0] != XR_LIR_I64) ||
        block->instruction_count != 2u + read || !block->instructions)
        return NULL;
    const XrLirInstructionView *load = &block->instructions[0].view;
    const XrLirInstructionView *close = &block->instructions[read].view;
    if ((read && (load->op != XR_LIR_CELL_READ || load->operand_count != 1 ||
                    !load->operands || load->operands[0] != f->parameters[0])) ||
        close->op != XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE ||
        close->operand_count != 1 || !close->operands ||
        close->operands[0] != (read ? load->result : f->parameters[0]) ||
        block->instructions[read + 1].view.op != XR_LIR_RET)
        return NULL;
    return close;
}

/* Whether a sum of TYPE is built in place from scalars only: constructing
 * it neither allocates nor fails. */
static bool lir_sum_scalar_inline(const XrLirModule *m, XrLirType type) {
    const XrLirRecordField *fields;
    const XrLirSumVariant *variants;
    uint32_t field_count, variant_count;
    if (xr_lir_boxed_type(m, type) ||
        !xr_lir_sum_variants(m, type, &fields, &field_count, &variants, &variant_count)) return false;
    for (uint32_t i = 0; i < field_count; ++i)
        if (fields[i].type == XR_LIR_RUNE || lir_pod_scalar(fields[i].type) >= XR_POD_SCALAR_COUNT) return false;
    return true;
}

static bool lir_cleanup_nopanic(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *op) {
    /* In an active scope a verifier-checked aggregate projection or
     * transfer runs no guest code. An exhausted allocation or reference
     * count is fatal. Rune construction still requires its range check. */
    if (f->may_cancel && !f->cleanup_owner) {
        if (op->op == XR_LIR_RECORD_FIELD || op->op == XR_LIR_RECORD_NEW) return true;
        if (op->op == XR_LIR_SUM_NEW) {
            for (uint32_t i = 0; i < op->operand_count; ++i)
                if (f->values[op->operands[i] - 1].type == XR_LIR_RUNE) return false;
            return true;
        }
        if (op->op == XR_LIR_VALUE_RETAIN || op->op == XR_LIR_VALUE_DROP ||
            op->op == XR_LIR_NULLABLE_NONE || op->op == XR_LIR_NULLABLE_SOME) {
            XrLirType type = op->op == XR_LIR_VALUE_DROP ? f->values[op->operands[0] - 1].type : op->type;
            XrLirTypeView shape;
            if (xr_lir_type_view(m, type, &shape) == XR_LIR_OK &&
                (shape.kind == XR_LIR_TYPE_RECORD || shape.kind == XR_LIR_TYPE_TUPLE ||
                    shape.kind == XR_LIR_TYPE_SUM || shape.kind == XR_LIR_TYPE_NULLABLE ||
                    shape.kind == XR_LIR_TYPE_JSON_SCALAR_MAP)) return true;
        }
    }
    switch (op->op) {
    case XR_LIR_CONST:
        /* A landing compares its u8 status with constants. */
        return lir_cleanup_scalar(op->type) || op->type == XR_LIR_U64 || op->type == XR_LIR_U8 ||
            op->type == XR_LIR_F64;
    case XR_LIR_FCMP:
        /* Comparing two verified floating-point operands runs no guest code. */
        return true;
    case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL:
        return lir_cleanup_scalar(op->type);
    case XR_LIR_TASK_LOCAL_LOOKUP: case XR_LIR_TASK_LOCAL_PUSH: case XR_LIR_TASK_LOCAL_POP:
    case XR_LIR_CONTEXT_CAPTURE: case XR_LIR_CONTEXT_SPREAD:
    case XR_LIR_CLASS_NEW: case XR_LIR_CLASS_FIELD: case XR_LIR_GO: case XR_LIR_TASK_RELEASE:
    case XR_LIR_THREAD_DONE:
        /* These operations allocate, borrow or schedule without running a guest callback. */
        return true;
    case XR_LIR_CLASS_ATOMIC_I64_RMW:
        /* The ordinary verifier already bound the exact readonly Class formal
         * and the Atomic<i64> slot to a legal read-modify-write order. */
        return !f->cleanup_owner;
    case XR_LIR_CLASS_SCALAR_WRITE:
        return !f->cleanup_owner && f->parameter_count && f->parameters[0] == op->operands[0] &&
            !lir_consumed_formal(f, op->operands[0]) && f->values[op->operands[1] - 1].type == XR_LIR_I64;
    case XR_LIR_CHANNEL_CLOSE:
        return xr_lir_channel_endpoint(f->values[op->operands[0] - 1].type);
    case XR_LIR_ATOMIC_LOAD: case XR_LIR_ATOMIC_STORE:
        return lir_cleanup_scalar(xr_lir_atomic_payload(f->values[op->operands[0] - 1].type));
    case XR_LIR_VALUE_DROP:
        /* A final Iterator release closes its producer. Require the same
         * proof as an explicit close before accepting it under a defer. */
        if (xr_lir_iterator_handle(f->values[op->operands[0] - 1].type))
            return lir_iterator_close_silent(m);
        return xr_lir_class_payload(m, f->values[op->operands[0] - 1].type, NULL) ||
            xr_lir_failure_snapshot(f->values[op->operands[0] - 1].type) ||
            lir_cleanup_scalar(xr_lir_atomic_payload(f->values[op->operands[0] - 1].type)) ||
            xr_lir_channel_endpoint(f->values[op->operands[0] - 1].type) ||
            xr_lir_channel_pair(m, f->values[op->operands[0] - 1].type) ||
            xr_lir_string_receive_layout(m, f->values[op->operands[0] - 1].type);
    case XR_LIR_STATE_REFERENCE: return true;
    /* A function value without captures is a code address. */
    case XR_LIR_FUNCTION_REF: return !op->operand_count;
    case XR_LIR_STATE_READ:
        if (op->operand_count == 1 && op->operands && op->operands[0] && op->operands[0] <= f->value_count) {
            const XrLirStateReference *reference = &f->values[op->operands[0] - 1].state_reference;
            if (!reference->mutable && reference->payload == op->type &&
                lir_cleanup_scalar(xr_lir_atomic_payload(op->type))) return true;
        }
        return xr_lir_class_payload(m, op->type, NULL);
    case XR_LIR_VALUE_RETAIN: case XR_LIR_PARAMETER_ADOPT:
        return xr_lir_class_payload(m, op->type, NULL);
    case XR_LIR_TASK_BEGIN_CANCEL_UNWIND: case XR_LIR_TASK_IS_MAIN: return true;
    case XR_LIR_REPLACED_ERROR_ENTER: case XR_LIR_REPLACED_ERROR_LEAVE:
        /* Recording the error in flight runs no guest code. */
        return true;
    case XR_LIR_UNWIND_BEGIN: case XR_LIR_FAIL_STATUS: case XR_LIR_FAIL_DOUBLE:
        return true;
    case XR_LIR_TASK_CANCEL: {
        const XrLirInstructionView *owner = xr_lir_internal_value_definition(f, op->operands[0]);
        return owner && owner->op == XR_LIR_GO;
    }
    case XR_LIR_TASK_CHECK_CANCELLED: case XR_LIR_CLEANUP_CLASS_BOOL_CLEAR: case XR_LIR_CLEANUP_CLASS_READ_RELEASE: return f->cleanup_owner != 0;
    case XR_LIR_ITERATOR_CLOSE:
        return lir_iterator_closer(m, (uint32_t)(f - m->functions) + 1) && lir_iterator_close_silent(m);
    case XR_LIR_ICMP: {
        XrLirType compared = f->values[op->operands[0] - 1].type;
        return lir_cleanup_scalar(compared) || compared == XR_LIR_U8;
    }
    case XR_LIR_CALL_INTRINSIC: {
        if (xr_lir_string_role(m, op) == XR_LIR_STRING_OP_BORROW_CELL) return true;
        if (xr_lir_internal_map_role(m, op) == XR_LIR_MAP_OP_LEN) return true;
        const XrLirArrayIntrinsic *shape = xr_lir_internal_array_intrinsic(m, op->intrinsic);
        return shape && ((shape->operation == XR_LIR_ARRAY_OP_NEW && op->operand_count == 0) ||
            (shape->operation == XR_LIR_ARRAY_OP_LEN && op->operand_count == 1));
    }
    /* Borrowing a local collection names its existing binding. Any access
     * through that binding still needs its own failure proof. */
    case XR_LIR_ARRAY_BORROW: return f->values[op->operands[0] - 1].type == XR_LIR_ARRAY_CELL;
    case XR_LIR_MAP_BORROW: return f->values[op->operands[0] - 1].type == XR_LIR_MAP_STRING_I64_CELL;
    case XR_LIR_SET_BORROW: return f->values[op->operands[0] - 1].type == XR_LIR_SET_I64_CELL;
    case XR_LIR_SET_LEN:
    case XR_LIR_STRING_HOLD: case XR_LIR_STRING_UNHOLD: case XR_LIR_STRING_HELD_LEN:
    case XR_LIR_ARRAY_HOLD: case XR_LIR_ARRAY_UNHOLD: case XR_LIR_ARRAY_HELD_LEN:
        /* Frame-local view moves and header reads never acquire a backing.
         * An access or edit still requires its own landed status point. */
        return true;
    case XR_LIR_MAP_CELL_DROP:
        return f->values[op->operands[0] - 1].type == XR_LIR_MAP_STRING_I64_CELL;
    case XR_LIR_MAP_DROP: case XR_LIR_SET_DROP: case XR_LIR_SET_CELL_DROP:
    case XR_LIR_ARRAY_RETAIN: case XR_LIR_ARRAY_DROP: case XR_LIR_ARRAY_CELL_DROP:
        /* Retiring a builtin collection snapshot or binding runs no guest code. */
        return true;
    case XR_LIR_SLICE_CLEANUP: case XR_LIR_SLICE_FORMAL_CLEANUP:
        /* Retiring a temporary view loan only releases the recorded loan. */
        return true;
    case XR_LIR_STRING_RETAIN: case XR_LIR_STRING_DROP: case XR_LIR_STRING_CELL_DROP:
        /* Retaining or releasing a temporary string runs no guest code. */
        return true;
    case XR_LIR_STRING_LEN:
        /* The landed unwrap already owns a complete String. */
        return f->may_cancel && f->values[op->operands[0] - 1].type == XR_LIR_STRING;
    case XR_LIR_STRING_LITERAL: case XR_LIR_STRING_I64: case XR_LIR_STRING_F64:
    case XR_LIR_STRING_CONCAT: case XR_LIR_PRINT:
        /* Formatting, concatenation and output fail only through the host
         * failure policy, as allocation does; none reaches a guest panic. */
        return true;
    case XR_LIR_HOST_PROCESS_EXIT:
        /* Process exit and a refused host authority never enter a guest panic landing. */
        return true;
    case XR_LIR_HOST_TOKEN_CLOSE:
        /* Retiring a token reports a host failure as false. It works on the
         * existing execution root, so it neither allocates nor cancels. */
        return true;
    case XR_LIR_CELL_NEW:
        return op->type == XR_LIR_I64_CELL || op->type == XR_LIR_ARRAY_CELL;
    case XR_LIR_CELL_READ: case XR_LIR_CELL_WRITE: {
        XrLirType type = f->values[op->operands[0] - 1].type;
        return type == XR_LIR_I64_CELL || type == XR_LIR_I64_REF ||
            (op->op == XR_LIR_CELL_READ && type == XR_LIR_ARRAY_CELL);
    }
    case XR_LIR_NULLABLE_IS_SOME:
        /* The verified presence test reads only the initialized tag. */
        return true;
    case XR_LIR_RECORD_FIELD: {
        XrLirType type = f->values[op->operands[0] - 1].type;
        /* The pair is constructed before its projections. Each validated
         * field only retains the endpoint already owned by that pair. */
        if (f->may_cancel && xr_lir_channel_pair(m, type) && xr_lir_channel_endpoint(op->type)) return true;
        /* A timeout's checked carrier contains the expired bit and an i64
         * or fieldless error tag. Neither projection acquires an owner. */
        const XrLirInstructionView *producer = xr_lir_internal_value_definition(f, op->operands[0]);
        if (f->may_cancel && producer && (producer->op == XR_LIR_TASK_TIMEOUT_I64 ||
            producer->op == XR_LIR_TASK_TIMEOUT_ERROR)) return true;
        XrLirTypeView layout;
        const XrLirRecordField *fields;
        uint32_t count;
        return op->type == XR_LIR_I64 && xr_lir_type_view(m, type, &layout) == XR_LIR_OK &&
            layout.kind == XR_LIR_TYPE_TUPLE && xr_lir_aggregate_fields(m, type, &fields, &count) == XR_LIR_OK &&
            count == 2 && fields[0].type == XR_LIR_I64 && fields[1].type == XR_LIR_I64;
    }
    case XR_LIR_RECORD_NEW: {
        XrLirTypeView shape;
        const XrLirRecordField *fields;
        uint32_t count;
        return xr_lir_type_view(m, op->type, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_TUPLE &&
            xr_lir_aggregate_fields(m, op->type, &fields, &count) == XR_LIR_OK && count == 2 &&
            xr_lir_internal_optional_i64_field(m, fields[0].type) && fields[1].type == XR_LIR_I1;
    }
    case XR_LIR_SUM_NEW:
        return lir_sum_scalar_inline(m, op->type);
    case XR_LIR_NULLABLE_SOME: case XR_LIR_NULLABLE_NONE: {
        if (xr_lir_internal_optional_i64_field(m, op->type)) return true;
        XrLirTypeView optional, member;
        const XrLirRecordField *fields;
        const XrLirSumVariant *variants;
        uint32_t field_count, variant_count;
        return !xr_lir_boxed_type(m, op->type) &&
            xr_lir_type_view(m, op->type, &optional) == XR_LIR_OK && optional.kind == XR_LIR_TYPE_NULLABLE &&
            xr_lir_type_view(m, optional.element, &member) == XR_LIR_OK && member.kind == XR_LIR_TYPE_SUM &&
            xr_lir_sum_variants(m, optional.element, &fields, &field_count, &variants, &variant_count) && !field_count;
    }
    case XR_LIR_SUM_TAG: case XR_LIR_SUM_GET:
        /* The tag and the String payload of a channel result are read in place. */
        return xr_lir_string_receive_layout(m, f->values[op->operands[0] - 1].type) ||
            (lir_cleanup_scalar(op->type) && !xr_lir_boxed_type(m, f->values[op->operands[0] - 1].type));
    default:
        return false;
    }
}

static bool lir_cleanup_captures(const XrLirModule *m, const XrLirFunctionData *f, const LirGraph *g,
    uint32_t block, const XrLirCleanupBlock *registration, const XrLirFunctionData *target) {
    if (registration->capture_count != target->parameter_count ||
        (registration->capture_count && (!registration->captures || !target->parameter_types))) return false;
    bool receiver = registration->capture_count && xr_lir_class_payload(m, target->parameter_types[0], NULL);
    uint32_t transfer = f->blocks[block].instruction_count - 1;
    for (uint32_t a = 0; a < registration->capture_count; ++a) {
        uint32_t value = registration->captures[a];
        if (!value || value > f->value_count || !lir_dominates_use(f, g, value, block, transfer))
            return false;
        XrLirType actual = f->values[value - 1].type, expected = target->parameter_types[a];
        if (actual != expected && !(expected == XR_LIR_I64_REF && actual == XR_LIR_I64_CELL))
            return false;
        if (receiver && a && !lir_cleanup_scalar(expected) && expected != XR_LIR_I64_REF) return false;
        if (xr_lir_class_payload(m, actual, NULL) &&
            (xr_lir_class_storage(m, actual) || a != 0 ||
                target->consumed_parameter_count || !f->parameter_count ||
                f->parameters[0] != value || lir_consumed_formal(f, value))) return false;
    }
    return true;
}

/* A failure point that ends its block with a failure edge leaves through the
 * landing that edge enters, which is proved as a block of its own. */
static bool lir_cleanup_landed_point(const XrLirBlockData *block, uint32_t i) {
    return i + 3 == block->instruction_count && block->instructions[i + 1].view.op == XR_LIR_FAIL_STATUS &&
        block->instructions[i + 2].view.op == XR_LIR_FAIL_BR;
}

/* Each active immutable capture moves through at most one parameter per
 * block. Every incoming edge, including a loop backedge, must transfer the
 * same registration's owner. Channel endpoints still require unique edges. */
static bool lir_cleanup_forwarded(const XrLirFunctionData *f, const LirGraph *g,
    uint32_t operand, uint32_t capture, bool endpoint) {
    const XrLirValueData *value = &f->values[operand - 1];
    if (!value->parameter || !value->block) return false;
    uint32_t count = 1;
    bool found = false;
    g->stack[0] = value->block - 1;
    g->next[value->block - 1] = operand;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t block = g->stack[i];
        uint32_t first = g->offsets[block], limit = g->offsets[block + 1];
        if (first == limit || (endpoint && limit - first != 1)) return false;
        uint32_t position = f->values[g->next[block] - 1].instruction;
        for (uint32_t p = first; p < limit; ++p) {
            const XrLirInstructionView *branch = lir_terminator(f, g->predecessors[p]);
            for (uint32_t e = 0; e < branch->edge_count; ++e) {
                if (branch->edges[e].target != block + 1) continue;
                uint32_t offset = xr_lir_edge_parameter_offset(branch, e);
                if (position < offset || position - offset >= branch->edges[e].argument_count) return false;
                uint32_t id = branch->edges[e].arguments[position - offset];
                if (id == capture) { found = true; continue; }
                const XrLirValueData *input = &f->values[id - 1];
                if (!input->parameter || !input->block) return false;
                uint32_t from = input->block - 1;
                if (g->next[from] && g->next[from] != id) return false;
                if (!g->next[from]) {
                    g->next[from] = id;
                    g->stack[count++] = from;
                }
            }
        }
    }
    for (uint32_t i = 0; i < count; ++i) g->next[g->stack[i]] = 0;
    return found;
}

static bool lir_cleanup_one_predecessor(const LirGraph *, uint32_t);

/* awaitResult resumes with a poll and a known-present projection. The
 * wait certifies that projection only for the task it actually waited on.
 * Poll itself cannot suspend, so it no longer introduces a status edge. */
static bool lir_cleanup_observation(const XrLirFunctionData *f, const LirGraph *g,
    const XrLirInstructionView *wait) {
    uint32_t resume = wait->edges[0].target - 1;
    const XrLirBlockData *block = &f->blocks[resume];
    if (!lir_cleanup_one_predecessor(g, resume) || block->instruction_count < 3) return false;
    const XrLirInstructionView *poll = &block->instructions[0].view;
    const XrLirInstructionView *unwrap = &block->instructions[1].view;
    return poll->op == XR_LIR_TASK_POLL && poll->operands[0] == wait->operands[0] &&
        unwrap->op == XR_LIR_NULLABLE_UNWRAP && unwrap->bits == XR_LIR_UNWRAP_PRESENT &&
        unwrap->operands[0] == poll->result;
}

/* After the final cleanup, a return can acquire its result owner or
 * widen the replaced error. Neither operation may feed another use. Owners
 * the cleanup left behind, such as a closed iterator, may retire first. */
static bool lir_cleanup_prepare_return(const XrLirBlockData *block, uint32_t i) {
    if (!i || i + 1 >= block->instruction_count) return false;
    const XrLirInstructionView *before = &block->instructions[i - 1].view;
    const XrLirInstructionView *hold = &block->instructions[i].view;
    const XrLirInstructionView *ret = &block->instructions[block->instruction_count - 1].view;
    if (hold->operand_count != 1 || ret->operand_count != 1 || ret->operands[0] != hold->result) return false;
    if (hold->op == XR_LIR_SUM_WIDEN) {
        if (before->op != XR_LIR_REPLACED_ERROR_LEAVE || ret->op != XR_LIR_RETURN_ERROR) return false;
        uint32_t enter = i - 1;
        while (enter && block->instructions[enter - 1].view.op == XR_LIR_CALL) --enter;
        if (!enter || enter == i - 1) return false;
        const XrLirInstructionView *save = &block->instructions[enter - 1].view;
        return save->op == XR_LIR_REPLACED_ERROR_ENTER && save->operand_count == 1 &&
            save->operands[0] == hold->operands[0];
    }
    uint32_t last = i - 1;
    while (last && lir_cleanup_retirement(block->instructions[last].view.op)) --last;
    return block->instructions[last].view.op == XR_LIR_CALL && ret->op == XR_LIR_RET &&
        (hold->op == XR_LIR_STRING_RETAIN || hold->op == XR_LIR_ARRAY_RETAIN || hold->op == XR_LIR_MAP_RETAIN ||
            hold->op == XR_LIR_SET_RETAIN || hold->op == XR_LIR_VALUE_RETAIN);
}
/* A failure landing runs its cleanups between UNWIND_BEGIN and UNWIND_END,
 * which skip them for a fatal status; no other block may. */
static bool lir_cleanup_calls(const XrLirModule *m, const XrLirFunctionData *f, const LirGraph *g,
    uint32_t owner, const XrLirBlockData *block, uint32_t count, uint32_t *frontier,
    bool guarded_arithmetic, bool landing) {
    enum { BODY, CLEANUPS, RETIREMENT } phase = BODY;
    enum { UNWIND_NONE, UNWIND_OPEN, UNWIND_CLOSED } unwind = UNWIND_NONE;
    bool guarded = *frontier || f->cleanup_owner;
    bool directory_closed = false;
    for (uint32_t i = 0; i < count; ++i) {
        const XrLirInstructionView *call = &block->instructions[i].view;
        if (!i && guarded_arithmetic) continue;
        if (call->op == XR_LIR_UNWIND_BEGIN || call->op == XR_LIR_UNWIND_END) {
            bool begin = call->op == XR_LIR_UNWIND_BEGIN;
            if (!landing || unwind != (begin ? UNWIND_NONE : UNWIND_OPEN) || phase != (begin ? BODY : CLEANUPS))
                return false;
            unwind = begin ? UNWIND_OPEN : UNWIND_CLOSED;
            if (!begin) phase = RETIREMENT;
            continue;
        }
        if (call->op == XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE) {
            if (call != lir_cleanup_directory_close(f)) return false;
            continue;
        }
        if (call->op == XR_LIR_HOST_DIRECTORY_CLEANUP_POLL) {
            if (!f->may_cancel || !i || !directory_closed || landing || f->cleanup_owner ||
                !lir_cleanup_landed_point(block, i)) return false;
            const XrLirInstructionView *last = &block->instructions[i - 1].view;
            if (last->op != XR_LIR_CALL || !lir_cleanup_directory_close(&m->functions[last->callee - 1]))
                return false;
            directory_closed = false;
            continue;
        }
        if (xr_lir_guarded_call(call->op) || call->op == XR_LIR_GUARDED_CLASS_SLOT_READ || call->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE) {
            uint32_t receiver = call->operands[call->op == XR_LIR_GUARDED_CLASS_SLOT_READ ? 0 : 1];
            const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, call->callee);
            if (phase != BODY || *frontier != call->callee || !registration || registration->frontier ||
                registration->capture_count != 1 || registration->captures[0] != receiver ||
                !xr_lir_class_guard_cleanup(m, call->callee, call->op != XR_LIR_GUARDED_UNIT_CALL && call->op != XR_LIR_GUARDED_CLASS_SLOT_WRITE, NULL)) return false;
            continue;
        }
        /* A cleanup body that lands its failures ends the block with its
         * status read; both edges continue at the registration above it. */
        if (call->op == XR_LIR_FAIL_STATUS && phase == CLEANUPS && i && lir_cleanup_landed_point(block, i - 1))
            continue;
        if (call->op != XR_LIR_CALL || !m->functions[call->callee - 1].cleanup_owner) {
            if (phase != BODY) {
                /* The cleanups an error's propagation ran have ended. */
                if (!lir_cleanup_retirement(call->op) &&
                    call->op != XR_LIR_REPLACED_ERROR_LEAVE &&
                    !(!landing && !*frontier && lir_cleanup_prepare_return(block, i))) return false;
                phase = RETIREMENT;
            } else if (*frontier && !f->cleanup_owner && lir_task_scope_frontier(m,f,owner,*frontier) &&
                (lir_scope_callable_marker(call) || call->op == XR_LIR_SCOPE_BEGIN || call->op == XR_LIR_CHANNEL_SEND ||
                (!i && (call->op == XR_LIR_SCOPE_DRAIN_SLEEP || call->op == XR_LIR_SCOPE_DRAIN_SUBMIT ||
                    call->op == XR_LIR_SCOPE_FINISH_OK || call->op == XR_LIR_SCOPE_OPEN_STATUS)) ||
                call->op == XR_LIR_SCOPE_JOIN_CHECK || call->op == XR_LIR_SCOPE_OPEN_FAILED || call->op == XR_LIR_SCOPE_SUBMIT_FAILED ||
                call->op == XR_LIR_SCOPE_WATCH_UNIT || call->op == XR_LIR_SCOPE_AWAIT_UNIT ||
                call->op == XR_LIR_SCOPE_WATCH_RESULT ||
                ((call->op == XR_LIR_NULLABLE_IS_SOME || call->op == XR_LIR_VALUE_DROP) &&
                    xr_lir_nullable_bytes(m,f->values[call->operands[0] - 1].type)) ||
                call->op == XR_LIR_CHANNEL_CLOSE || (call->op == XR_LIR_STATE_READ && xr_lir_channel_endpoint(call->type)) ||
                (call->op == XR_LIR_STATE_REFERENCE && xr_lir_channel_endpoint(f->values[call->result - 1].state_reference.payload)) ||
                call->op == XR_LIR_SCOPED_GO || (call->op == XR_LIR_VALUE_DROP &&
                xr_lir_channel_endpoint(f->values[call->operands[0] - 1].type)) || (call->op == XR_LIR_TASK_RELEASE && i &&
                block->instructions[i - 1].view.op == XR_LIR_SCOPED_GO))) {
                continue;
            } else if ((xr_lir_channel_wait_guard(call->op) || call->op == XR_LIR_SLEEP_GUARD ||
                    call->op == XR_LIR_TASK_AWAIT_DISCARD_GUARD || call->op == XR_LIR_TASK_GUARDED_I64) &&
                    *frontier && !f->cleanup_owner) {
                continue;
            } else if (f->cleanup_owner && !*frontier &&
                (call->op == XR_LIR_GO || call->op == XR_LIR_TASK_RELEASE || call->op == XR_LIR_THREAD_JOIN ||
                    call->op == XR_LIR_TASK_YIELD ||
                    (call->op == XR_LIR_SLEEP && !call->operand_count))) {
                /* A join raises its body's panic from the cleanup as an await does. */
                continue;
            } else if (guarded && call->op == XR_LIR_CALL &&
                m->functions[call->callee - 1].kind == XR_LIR_FUNCTION_DEFINITION) {
                /* Inspect other function bodies after their SSA and operands have been validated. */
                continue;
            } else if (guarded && lir_cleanup_landed_point(block, i)) {
                continue;
            } else if (landing && lir_cleanup_retirement(call->op) && (call->op != XR_LIR_VALUE_DROP ||
                    !xr_lir_class_payload(m, f->values[call->operands[0] - 1].type, NULL))) {
                /* A landing releases the owners its edge delivered. */
                continue;
            } else if (guarded && xr_lir_internal_suspend_point(call->op) && !lir_cleanup_nopanic(m, f, call) &&
                !lir_transparent_frontier(m, owner, *frontier)) return false;
            continue;
        }
        if (phase == RETIREMENT || call->callee != *frontier || (landing && unwind != UNWIND_OPEN)) return false;
        const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, *frontier);
        if (!registration || call->operand_count != registration->capture_count) return false;
        const XrLirFunctionData *target = &m->functions[call->callee - 1];
        if (call->operand_count != target->parameter_count) return false;
        for (uint32_t a = 0; a < call->operand_count; ++a) {
            if (call->operands[a] == registration->captures[a]) continue;
            bool endpoint = lir_cleanup_channel_closer(target);
            if ((!endpoint && target->parameter_types[a] != XR_LIR_STRING && target->parameter_types[a] != XR_LIR_ARRAY) ||
                !lir_cleanup_forwarded(f, g, call->operands[a], registration->captures[a], endpoint)) return false;
        }
        if (lir_cleanup_directory_close(target)) directory_closed = !landing;
        *frontier = registration->frontier;
        phase = CLEANUPS;
    }
    return !directory_closed && unwind != UNWIND_OPEN;
}

static bool lir_class_release_chain(const XrLirModule *m, uint32_t owner, uint32_t frontier, bool allow_counted) {
    uint32_t remaining = m->functions[owner - 1].block_count;
    while (frontier) {
        const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, frontier);
        if (!remaining-- || !registration || !xr_lir_class_guard_cleanup(m, frontier, allow_counted, NULL)) return false;
        frontier = registration->frontier;
    }
    return true;
}

static uint32_t lir_cleanup_frontier(const XrLirFunctionData *f, uint32_t target) {
    const XrLirCleanupBlock *block = f->blocks[target - 1].cleanup;
    return block ? block->frontier : 0;
}

/* The handler runs in `scope`: outside every scope after the landing ran its
 * cleanups, or inside the landing's own scope, which stays active. */
static bool lir_cleanup_catch_shape(const XrLirFunctionData *f, const XrLirBlockData *failure,
    const XrLirInstructionView *exit, uint32_t scope) {
    if (!lir_catch_receives_error(failure, exit)) return false;
    const XrLirEdgeView *edge = &exit->edges[0];
    if (lir_cleanup_frontier(f, edge->target) != scope) return false;
    for (uint32_t a = 1; a < edge->argument_count; ++a) {
        uint32_t value = edge->arguments[a];
        if (value == failure->parameters[0] || lir_pod_scalar(f->values[value - 1].type) >= XR_POD_SCALAR_COUNT)
            return false;
    }
    return true;
}

static bool lir_cleanup_invoke_shape(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *call, uint32_t frontier, const LirGraph *g, uint32_t owner) {
    /* A dispatch forwards the business error and owners to the real
     * handler. Its other edge reaches a separate failure landing. */
    uint32_t failed = xr_lir_invoke_handler(f, call->edges[1].target) - 1;
    const XrLirBlockData *failure = &f->blocks[failed];
    const XrLirInstructionView *first = &failure->instructions[0].view;
    const XrLirInstructionView *exit = lir_terminator(f, failed);
    /* Outside every boundary the landing first names the error it carries. */
    if (first->op == XR_LIR_REPLACED_ERROR_ENTER && failure->instruction_count > 1)
        first = &failure->instructions[1].view;
    if (xr_lir_invoke_edge_owner_type(m, call->type)) {
        /* The same-scope normal receiver owns the result. Only a cancellable
         * callee needs a dispatch; one built before the callee's facts were
         * final stays correct, and pruning removes it later. */
        uint32_t normal = call->edges[0].target;
        const XrLirBlockData *success = &f->blocks[normal - 1];
        if (!call->callee || call->callee > m->function_count) return false;
        bool cancellable = m->functions[call->callee - 1].may_cancel;
        if ((cancellable && (!f->may_cancel || !xr_lir_invoke_dispatch(f, call->edges[1].target))) ||
            lir_cleanup_frontier(f, normal) != frontier || !success->parameter_count ||
            f->values[success->parameters[0] - 1].type != call->type) return false;
    } else if (call->type != XR_LIR_UNIT && !lir_cleanup_scalar(call->type)) return false;
    if (exit->op == XR_LIR_FAIL_BR) {
        const XrLirInstructionView *forward = lir_invoke_cleanup_catch(m, f, g, owner, failed, frontier);
        return forward && lir_cleanup_catch_shape(f, failure, forward, 0);
    }
    /* A handler in the same scope is reached by an ordinary branch; the scope's
     * own exits still run its cleanups, so the landing runs none. */
    if (lir_cleanup_frontier(f, failed + 1) == frontier &&
        (lir_cleanup_catch_shape(f, failure, exit, frontier) ||
         (lir_invoke_owned_landing(m, f, call, failure, exit) &&
          lir_cleanup_frontier(f, exit->edges[0].target) == frontier))) return true;
    if (exit->op == XR_LIR_PANIC_ERROR) return !exit->edge_count;
    bool typed_exit =
        (exit->op == XR_LIR_RETURN_ERROR && f->error && f->error == m->functions[call->callee - 1].error) ||
        lir_cleanup_catch_shape(f, failure, exit, 0);
    return typed_exit && first->op == XR_LIR_CALL && first->callee == frontier;
}

static bool lir_cleanup_same_source(const XrLirSource *a, const XrLirSource *b) {
    return a->path && b->path && a->path_length == b->path_length &&
        a->line == b->line && a->column == b->column &&
        a->end_line == b->end_line && a->end_column == b->end_column &&
        !memcmp(a->path, b->path, a->path_length);
}

static bool lir_cleanup_one_predecessor(const LirGraph *g, uint32_t block) {
    return g->offsets[block + 1] - g->offsets[block] == 1;
}

static XrLirOp lir_cleanup_guard_raise(XrLirOp probe, bool scoped) {
    if (xr_lir_channel_wait_guard(probe)) return XR_LIR_CHANNEL_SEND_RAISE;
    switch (probe) {
    case XR_LIR_SLEEP_GUARD: return scoped ? XR_LIR_SCOPE_RAISE_DRAINED : XR_LIR_SLEEP_RAISE;
    case XR_LIR_TASK_BEGIN_CANCEL_UNWIND: return XR_LIR_TASK_RAISE_CANCEL;
    case XR_LIR_TASK_AWAIT_DISCARD_GUARD: return XR_LIR_TASK_AWAIT_RAISE;
    case XR_LIR_SCOPE_JOIN_CHECK: case XR_LIR_SCOPE_SUBMIT_FAILED: case XR_LIR_SCOPE_AWAIT_UNIT:
        return scoped ? XR_LIR_SCOPE_RAISE_DRAINED : XR_LIR_OP_INVALID;
    case XR_LIR_SCOPE_OPEN_FAILED: return scoped ? XR_LIR_SCOPE_RAISE_OPEN : XR_LIR_OP_INVALID;
    default: return XR_LIR_OP_INVALID;
    }
}

static bool lir_test_deadline_split(const XrLirFunctionData *f, uint32_t b) {
    const XrLirBlockData *block = &f->blocks[b];
    if (block->instruction_count < 2 || lir_terminator(f, b)->op != XR_LIR_CONDBR) return false;
    const XrLirInstructionView *poll = &block->instructions[block->instruction_count - 2].view;
    return poll->op == XR_LIR_TASK_BEGIN_CANCEL_UNWIND && xr_lir_test_deadline_guard(poll->op, poll->bits);
}

/* Cyclic actions must poll on every backedge. An acyclic action must poll
 * before each ordinary return, while its frame can still unwind. */
static bool lir_test_deadline_paths(const XrLirFunctionData *f, const LirGraph *g) {
    bool cycle = false, returned = false, unguarded_return = false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirInstructionView *term = lir_terminator(f, b);
        if (term->op == XR_LIR_RET) {
            returned = true;
            if (lir_cleanup_one_predecessor(g, b)) {
                uint32_t pred = g->predecessors[g->offsets[b]];
                unguarded_return |= !lir_test_deadline_split(f, pred) ||
                    lir_terminator(f, pred)->edges[1].target != b + 1;
            } else {
                unguarded_return = true;
            }
        }
        for (uint32_t e = 0; e < term->edge_count; ++e) {
            if (g->rank[term->edges[e].target - 1] > g->rank[b]) continue;
            /* The normal edge may return directly or via its unique empty jump. */
            if (e != 1 || !lir_test_deadline_split(f, b)) {
                if (term->op != XR_LIR_BR || f->blocks[b].instruction_count != 1 ||
                    !lir_cleanup_one_predecessor(g, b)) return false;
                uint32_t pred = g->predecessors[g->offsets[b]];
                if (!lir_test_deadline_split(f, pred) || lir_terminator(f, pred)->edges[1].target != b + 1)
                    return false;
            }
            cycle = true;
        }
    }
    return cycle || (returned && !unguarded_return);
}

/* A managed value may be constructed after the last possible check, but no
 * path may bring one to these scalar-only landings. Walk back from the exact
 * guards using the graph's construction scratch. */
static bool lir_test_deadline_scalar_prefix(const XrLirFunctionData *f, const LirGraph *g) {
    memset(g->cursor, 0, (size_t)g->count * sizeof(*g->cursor));
    uint32_t count = 0;
    for (uint32_t b = 0; b < g->count; ++b) {
        if (!lir_test_deadline_split(f, b)) continue;
        g->cursor[b] = 1;
        g->stack[count++] = b;
    }
    while (count) {
        uint32_t b = g->stack[--count];
        for (uint32_t p = g->offsets[b]; p < g->offsets[b + 1]; ++p) {
            uint32_t pred = g->predecessors[p];
            if (g->cursor[pred]) continue;
            g->cursor[pred] = 1;
            g->stack[count++] = pred;
        }
    }
    for (uint32_t v = 0; v < f->value_count; ++v) {
        const XrLirValueData *value = &f->values[v];
        if (!value->block || !g->cursor[value->block - 1] || lir_cleanup_scalar(value->type)) continue;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v + 1);
        /* A checked call's status byte owns nothing across the poll. */
        if (value->type == XR_LIR_U8 && definition && definition->op == XR_LIR_FAIL_STATUS) continue;
        if (value->type != XR_LIR_I64_CELL || !definition || definition->op != XR_LIR_CELL_NEW) return false;
    }
    return true;
}

static bool lir_cleanup_landed_paths(const XrLirModule *, const XrLirFunctionData *, uint32_t, const LirGraph *,
    const uint8_t *);
static bool lir_cleanup_verified_paths(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t owner, const LirGraph *g) {
    if (!f->has_cleanups && !f->cleanup_owner && !f->test_deadline_guarded) return true;
    if (f->test_deadline_guarded &&
        (!lir_test_deadline_paths(f, g) || !lir_test_deadline_scalar_prefix(f, g))) return false;
    if (lir_cleanup_frontier(f, f->entry)) return false;
    /* The blocks a failure edge reaches before a panic handler takes it. */
    uint8_t *landing = xr_calloc(f->block_count, sizeof(*landing));
    uint32_t *queue = xr_calloc(f->block_count, sizeof(*queue));
    bool valid = landing && queue;
    uint32_t queued = 0;
    for (uint32_t b = 0; valid && b < f->block_count; ++b) {
        const XrLirInstructionView *term = lir_terminator(f, b);
        /* A landed await's failure edge is its last. */
        uint32_t target = term->op == XR_LIR_FAIL_BR ? term->edges[1].target - 1 :
            xr_lir_failure_landed(term) ? term->edges[term->edge_count - 1].target - 1 : UINT32_MAX;
        if (target != UINT32_MAX && !landing[target]) landing[target] = 1, queue[queued++] = target;
    }
    for (uint32_t head = 0; valid && head < queued; ++head) {
        const XrLirInstructionView *term = lir_terminator(f, queue[head]);
        for (uint32_t e = 0; e < term->edge_count; ++e) {
            uint32_t target = term->edges[e].target - 1;
            if (landing[target]) continue;
            landing[target] = 1;
            queue[queued++] = target;
        }
    }
    xr_free(queue);
    if (valid) valid = lir_cleanup_landed_paths(m, f, owner, g, landing);
    xr_free(landing);
    return valid;
}

static bool lir_cleanup_landed_paths(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t owner, const LirGraph *g, const uint8_t *landing) {
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        const XrLirCleanupBlock *meta = block->cleanup;
        const XrLirInstructionView *term = lir_terminator(f, b);
        uint32_t from = meta ? meta->frontier : 0, remaining = from;
        if (from && !lir_cleanup_registration(m, owner, from)) return false;
        bool scoped = lir_task_scope_frontier(m, f, owner, from);
        bool scope_raise = term->op == XR_LIR_SCOPE_RAISE_DRAINED;
        bool scope_open_failure = term->op == XR_LIR_SCOPE_RAISE_OPEN;
        const XrLirInstructionView *first = &block->instructions[0].view;
        bool timer_drain = first->op == XR_LIR_SCOPE_DRAIN_SLEEP;
        bool submit_drain = first->op == XR_LIR_SCOPE_DRAIN_SUBMIT;
        bool drains = timer_drain || submit_drain;
        if (scope_open_failure != (first->op == XR_LIR_SCOPE_OPEN_STATUS) ||
            (scope_open_failure && (first->operands[0] != term->operands[0] || first->result != term->operands[1] ||
                !lir_cleanup_same_source(&first->source,&term->source)))) return false;
        if ((scope_raise && !scoped) || (drains && (!scope_raise || first->operands[0] != term->operands[0] ||
            !lir_cleanup_same_source(&first->source, &term->source)))) return false;
        if (first->op == XR_LIR_SCOPE_FINISH_OK && (!scoped || !lir_cleanup_one_predecessor(g,b))) return false;
        for (uint32_t i = 0; i + 1 < block->instruction_count; ++i) {
            const XrLirInstructionView *probe = &block->instructions[i].view;
            if ((probe->op == XR_LIR_SCOPE_DRAIN_SLEEP || probe->op == XR_LIR_SCOPE_DRAIN_SUBMIT ||
                probe->op == XR_LIR_SCOPE_FINISH_OK || probe->op == XR_LIR_SCOPE_OPEN_STATUS) && i) return false;
            if (probe->op == XR_LIR_SCOPE_AWAIT_UNIT && i) return false;
            if ((probe->op == XR_LIR_SCOPE_JOIN_CHECK || probe->op == XR_LIR_SCOPE_OPEN_FAILED ||
                probe->op == XR_LIR_SCOPE_SUBMIT_FAILED || probe->op == XR_LIR_SCOPE_AWAIT_UNIT) && !scoped) return false;
            if (probe->op == XR_LIR_SCOPE_BEGIN && probe->bits == XR_LIR_SCOPE_CHECKED &&
                (i || block->instructions[i + 1].view.op != XR_LIR_SCOPE_OPEN_FAILED)) return false;
            if (probe->op == XR_LIR_SCOPE_OPEN_FAILED && (i != 1 || first->op != XR_LIR_SCOPE_BEGIN ||
                first->bits != XR_LIR_SCOPE_CHECKED || first->result != probe->operands[0])) return false;
            if (probe->op == XR_LIR_SCOPE_SUBMIT_FAILED) {
                if (i < 2) return false;
                const XrLirInstructionView *spawn = &block->instructions[i - 2].view;
                const XrLirInstructionView *retire = &block->instructions[i - 1].view;
                if (spawn->op != XR_LIR_SCOPED_GO || spawn->operands[0] != probe->operands[0] ||
                    (retire->op != XR_LIR_TASK_RELEASE && retire->op != XR_LIR_SCOPE_WATCH_UNIT &&
                     retire->op != XR_LIR_SCOPE_WATCH_RESULT)) return false;
                if (retire->op == XR_LIR_SCOPE_WATCH_UNIT) {
                    if (term->op != XR_LIR_CONDBR) return false;
                    uint32_t success = term->edges[1].target - 1;
                    const XrLirInstructionView *await = &f->blocks[success].instructions[0].view;
                    if (!lir_cleanup_one_predecessor(g,success) || await->op != XR_LIR_SCOPE_AWAIT_UNIT ||
                        await->operands[0] != probe->operands[0]) return false;
                }
            }
            XrLirOp raise = lir_cleanup_guard_raise(probe->op, scoped);
            if (raise == XR_LIR_OP_INVALID) continue;
            if (i + 2 != block->instruction_count || term->op != XR_LIR_CONDBR ||
                term->operands[0] != probe->result || term->edges[0].target == term->edges[1].target ||
                lir_terminator(f,term->edges[0].target - 1)->op != raise) return false;
            if (probe->op == XR_LIR_SCOPE_JOIN_CHECK) {
                uint32_t success = term->edges[1].target - 1;
                const XrLirInstructionView *finish = &f->blocks[success].instructions[0].view;
                if (!lir_cleanup_one_predecessor(g,success) || finish->op != XR_LIR_SCOPE_FINISH_OK ||
                    finish->operands[0] != probe->operands[0] || !lir_cleanup_same_source(&finish->source,&probe->source))
                    return false;
            }
        }
        if (first->op == XR_LIR_SCOPE_AWAIT_UNIT) {
            if (!lir_cleanup_one_predecessor(g,b)) return false;
            uint32_t pred = g->predecessors[g->offsets[b]];
            const XrLirBlockData *check = &f->blocks[pred];
            const XrLirInstructionView *branch = lir_terminator(f,pred);
            if (check->instruction_count < 4 || branch->op != XR_LIR_CONDBR || branch->edges[1].target != b + 1 ||
                check->instructions[check->instruction_count - 2].view.op != XR_LIR_SCOPE_SUBMIT_FAILED ||
                check->instructions[check->instruction_count - 3].view.op != XR_LIR_SCOPE_WATCH_UNIT)
                return false;
        }
        if (first->op == XR_LIR_SCOPE_FINISH_OK) {
            uint32_t pred = g->predecessors[g->offsets[b]];
            const XrLirBlockData *check = &f->blocks[pred];
            const XrLirInstructionView *branch = lir_terminator(f,pred);
            if (check->instruction_count < 2 || branch->op != XR_LIR_CONDBR || branch->edges[1].target != b + 1 ||
                check->instructions[check->instruction_count - 2].view.op != XR_LIR_SCOPE_JOIN_CHECK) return false;
        }
        if (term->op == XR_LIR_SLEEP_RAISE || term->op == XR_LIR_TASK_RAISE_CANCEL ||
            term->op == XR_LIR_CHANNEL_SEND_RAISE || term->op == XR_LIR_TASK_AWAIT_RAISE || scope_raise || scope_open_failure) {
            if (!lir_cleanup_one_predecessor(g,b)) return false;
            const XrLirBlockData *check = &f->blocks[g->predecessors[g->offsets[b]]];
            const XrLirInstructionView *branch = &check->instructions[check->instruction_count - 1].view;
            bool result_failure = branch->op == XR_LIR_SCOPE_AWAIT_RESULT;
            if (check->instruction_count < 2 && !result_failure) return false;
            const XrLirInstructionView *probe = result_failure ? branch :
                &check->instructions[check->instruction_count - 2].view;
            if (result_failure) {
                if (!scope_raise || !submit_drain || branch->edges[1].target != b + 1 ||
                    branch->operands[0] != term->operands[0] ||
                    !lir_cleanup_same_source(&branch->source,&term->source)) return false;
            } else if (lir_cleanup_guard_raise(probe->op, scoped) != term->op || branch->op != XR_LIR_CONDBR ||
                branch->edges[0].target != b + 1 || !lir_cleanup_same_source(&probe->source,&term->source))
                return false;
            if (term->op == XR_LIR_TASK_RAISE_CANCEL && probe->bits != term->bits) return false;
            if (probe->op == XR_LIR_SLEEP_GUARD || probe->op == XR_LIR_TASK_BEGIN_CANCEL_UNWIND) {
                const XrLirEdgeView *fault = &branch->edges[0];
                bool class_owner = false;
                for (uint32_t a = 0; a < fault->argument_count; ++a) {
                    XrLirType type = f->values[fault->arguments[a] - 1].type;
                    if (!xr_lir_class_payload(m, type, NULL)) continue;
                    if (class_owner || !f->parameter_count || f->parameter_types[0] != type ||
                        lir_consumed_formal(f, f->parameters[0]) ||
                        !lir_class_release_chain(m, owner, from, probe->op == XR_LIR_SLEEP_GUARD))
                        return false;
                    class_owner = true;
                }
            }
            if (term->op == XR_LIR_TASK_AWAIT_RAISE && term->operands[0] != probe->operands[0]) return false;
            if (scope_open_failure && term->operands[0] != probe->operands[0]) return false;
            if (scope_raise && (timer_drain != (probe->op == XR_LIR_SLEEP_GUARD) ||
                submit_drain != (probe->op == XR_LIR_SCOPE_SUBMIT_FAILED || probe->op == XR_LIR_SCOPE_AWAIT_UNIT ||
                    result_failure) ||
                (!timer_drain && term->operands[0] != probe->operands[0]))) return false;
            if (!lir_cleanup_same_source(&branch->source, &probe->source)) return false;
            for (uint32_t i = drains || scope_open_failure; i + 1 < block->instruction_count; ++i) {
                const XrLirInstructionView *op = &block->instructions[i].view;
                if (result_failure)
                    for (uint32_t a = 0; a < op->operand_count; ++a)
                        if (op->operands[a] == block->parameters[0]) return false;
                if (op->op == XR_LIR_TASK_RELEASE || (!lir_cleanup_retirement(op->op) &&
                    !(op->op == XR_LIR_CALL && m->functions[op->callee - 1].cleanup_owner == owner)))
                    return false;
            }
        }
        if (term->op == XR_LIR_PANIC_ERROR && term->edge_count) return false;
        if (term->op == XR_LIR_ARITHMETIC_PANIC) return false;
        if (!lir_cleanup_calls(m, f, g, owner, block, block->instruction_count - 1,
                &remaining, false, landing[b] != 0)) return false;
        if (term->op == XR_LIR_PANIC_ERROR && remaining != from) return false;
        if (meta && meta->registration) {
            uint32_t target = meta->registration;
            if (lir_cleanup_registration(m, owner, target) != meta || target == from ||
                remaining != from || term->op != XR_LIR_BR ||
                !lir_cleanup_captures(m, f, g, b, meta, &m->functions[target - 1])) return false;
            remaining = target;
        }
        if (xr_lir_checked_managed(term->op)) {
            if (term->op == XR_LIR_CHECKED_STRING_RECV) {
                const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, from);
                if (!registration || registration->frontier ||
                    !lir_cleanup_channel_closer(&m->functions[from - 1])) return false;
            }
            if (term->op == XR_LIR_CHECKED_NULLABLE_I64_UNWRAP &&
                !lir_class_release_chain(m, owner, from, false))
                return false;
            if (!from || remaining != from ||
                !lir_cleanup_one_predecessor(g, term->edges[0].target - 1) ||
                !lir_cleanup_one_predecessor(g, term->edges[1].target - 1) ||
                lir_cleanup_frontier(f, term->edges[0].target) != from ||
                lir_cleanup_frontier(f, term->edges[1].target) != from ||
                lir_terminator(f, term->edges[1].target - 1)->op !=
                    (term->op == XR_LIR_SCOPE_AWAIT_RESULT ?
                     XR_LIR_SCOPE_RAISE_DRAINED : XR_LIR_MANAGED_FAILURE)) return false;
            continue;
        }
        if (term->op == XR_LIR_MANAGED_FAILURE) {
            if (!lir_cleanup_one_predecessor(g, b)) return false;
            const XrLirInstructionView *origin = lir_terminator(f, g->predecessors[g->offsets[b]]);
            if (origin->edge_count != 2 || origin->edges[1].target != b + 1 ||
                term->bits != xr_lir_managed_failure_mode(origin->op)) return false;
            if (xr_lir_checked_managed(origin->op)) {
                if (!from || remaining || term->operand_count != 1 || term->operands[0] != block->parameters[0] ||
                    !lir_cleanup_same_source(&origin->source, &term->source)) return false;
                for (uint32_t i = 0; i + 1 < block->instruction_count; ++i) {
                    const XrLirInstructionView *instruction = &block->instructions[i].view;
                    if (!lir_cleanup_retirement(instruction->op) &&
                        !(instruction->op == XR_LIR_CALL && m->functions[instruction->callee - 1].cleanup_owner == owner))
                        return false;
                }
            } else return false;
            continue;
        }
        if (f->cleanup_owner && term->op == XR_LIR_TASK_WAIT_RESULT &&
            !lir_cleanup_observation(f, g, term)) return false;
        if (from || f->cleanup_owner) {
            if (term->op == XR_LIR_INVOKE) {
                if (!lir_cleanup_invoke_shape(m, f, term, from, g, owner)) return false;
            } else if (term->op != XR_LIR_BR && term->op != XR_LIR_CONDBR && term->op != XR_LIR_SCOPE_JOIN &&
                !(f->cleanup_owner && !from && (term->op == XR_LIR_TASK_AWAIT || term->op == XR_LIR_TASK_WAIT_RESULT)) &&
                /* A landed await's own landing runs the frontier's cleanup. */
                !xr_lir_await_landed(term) && !(f->may_cancel && xr_lir_await_error(term) &&
                    xr_lir_invoke_dispatch(f, term->edges[1].target)) &&
                !xr_lir_function_exit(term->op) && term->op != XR_LIR_PANIC_ERROR &&
                term->op != XR_LIR_FAIL_BR && term->op != XR_LIR_FAIL_RETURN &&
                term->op != XR_LIR_ARITHMETIC_PANIC && term->op != XR_LIR_SLEEP_RAISE && term->op != XR_LIR_CHANNEL_SEND_RAISE &&
                term->op != XR_LIR_TASK_RAISE_CANCEL && term->op != XR_LIR_TASK_AWAIT_RAISE && !scope_raise && !scope_open_failure) {
                return false;
            }
        }
        if ((term->op == XR_LIR_CONDBR || term->op == XR_LIR_INVOKE) && remaining != from) return false;
        /* The invoke verifier already ties PANIC_ERROR to the original
         * failure value. Every terminal must empty the active frontier. */
        if (!term->edge_count && remaining && term->op != XR_LIR_PANIC_ERROR) return false;
        /* A failed join, or a timed scope's landed failure exit, has drained
         * and dropped its group or never opened it: its landing runs the
         * cleanup code outside the group's own. */
        uint32_t joined = remaining;
        bool joined_dispatch = term->op == XR_LIR_FAIL_BR && xr_lir_invoke_dispatch(f, b + 1) &&
            lir_cleanup_one_predecessor(g, b) &&
            lir_terminator(f, g->predecessors[g->offsets[b]])->op == XR_LIR_SCOPE_JOIN;
        if (joined_dispatch || (term->op == XR_LIR_SCOPE_JOIN && xr_lir_await_landed(term)) ||
            ((scope_raise || scope_open_failure) && term->edge_count)) {
            const XrLirCleanupBlock *group = scoped ? lir_cleanup_registration(m, owner, remaining) : NULL;
            if (!group) return false;
            joined = group->frontier;
        }
        /* A guarded call that fails has run its own release, the innermost
         * cleanup, so its failure edge enters the landing outside it. */
        if (term->op == XR_LIR_FAIL_BR && term->edge_count == 2) {
            const XrLirBlockData *body = &f->blocks[b];
            uint32_t point = body->instruction_count;
            while (point && (body->instructions[point - 1].view.op == XR_LIR_FAIL_BR ||
                body->instructions[point - 1].view.op == XR_LIR_FAIL_STATUS)) --point;
            const XrLirInstructionView *guarded = point ? &body->instructions[point - 1].view : NULL;
            if (guarded && xr_lir_guard_released_on_failure(guarded->op)) {
                const XrLirCleanupBlock *release = guarded->callee == remaining ?
                    lir_cleanup_registration(m, owner, remaining) : NULL;
                if (!release) return false;
                joined = release->frontier;
            }
        }
        for (uint32_t e = 0; e < term->edge_count; ++e)
            if (lir_cleanup_frontier(f, term->edges[e].target) !=
                (e + 1 == term->edge_count ? joined : remaining)) return false;
    }
    return true;
}

static bool lir_cleanup_paths(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t owner, const LirGraph *g) {
    memset(g->next, 0, (size_t)g->count * sizeof(*g->next));
    return lir_cleanup_verified_paths(m, f, owner, g);
}

/* A task operation can return a panic or cancellation even when its result
 * has no business-error alternative. Only a final cleanup on a normal exit
 * may currently propagate that outcome directly to its caller. */
static bool lir_cleanup_may_fail_task(const XrLirFunctionData *body) {
    if (!body->cleanup_owner) return false;
    for (uint32_t b = 0; b < body->block_count; ++b)
        for (uint32_t i = 0; i < body->blocks[b].instruction_count; ++i) {
            XrLirOp op = body->blocks[b].instructions[i].view.op;
            if (op == XR_LIR_GO || op == XR_LIR_TASK_AWAIT || op == XR_LIR_TASK_WAIT_RESULT || op == XR_LIR_TASK_YIELD ||
                (op == XR_LIR_SLEEP && !body->blocks[b].instructions[i].view.operand_count) ||
                op == XR_LIR_TASK_AWAIT_DISCARD_GUARD || op == XR_LIR_THREAD_JOIN || xr_lir_task_timeout(op)) return true;
        }
    return false;
}

typedef struct LirCleanupCallProof {
    uint8_t state[2];
    uint32_t function, block, next;
} LirCleanupCallProof;

/* The blocks a body runs when nothing fails: its first block, then the normal
 * successor of each failure edge, up to a return. A failure landing only
 * releases owners and leaves with the callee's status, which the callee's
 * own proof already covered. */
static bool lir_cleanup_straight(const XrLirFunctionData *f) {
    uint32_t b = 0;
    for (uint32_t step = 0; step < f->block_count; ++step) {
        const XrLirInstructionView *term = lir_terminator(f, b);
        if (term->op == XR_LIR_RET) return true;
        if (term->op != XR_LIR_FAIL_BR || !term->edges[0].target || term->edges[0].target - 1 <= b) return false;
        b = term->edges[0].target - 1;
    }
    return false;
}

/* The indexed states memoize call targets. The same workspace provides a bounded DFS
 * stack: only a previously unseen function may be pushed. A backedge needs a panic landing. */
static bool lir_cleanup_ordinary_safe(const XrLirModule *m, uint32_t id, bool masked, bool allow_spawn,
    LirCleanupCallProof *proofs) {
    enum { ACTIVE = 1, SAFE };
    if (proofs[id - 1].state[masked]) return proofs[id - 1].state[masked] == SAFE;
    uint32_t depth = 1;
    proofs[0].function = id;
    proofs[0].block = proofs[0].next = 0;
    while (depth) {
        LirCleanupCallProof *frame = &proofs[depth - 1];
        const XrLirFunctionData *f = &m->functions[frame->function - 1];
        uint8_t *state = &proofs[frame->function - 1].state[masked];
        if (!frame->block && !frame->next) {
            if (f->has_cleanups || f->cleanup_owner || f->error || !lir_cleanup_straight(f)) return false;
            *state = ACTIVE;
        }
        const XrLirBlockData *block = &f->blocks[frame->block];
        if (frame->next == block->instruction_count - 1) {
            const XrLirInstructionView *term = &block->instructions[frame->next].view;
            if (term->op == XR_LIR_FAIL_BR) {
                frame->block = term->edges[0].target - 1;
                frame->next = 0;
                continue;
            }
            *state = SAFE;
            --depth;
            continue;
        }
        const XrLirInstructionView *op = &block->instructions[frame->next++].view;
        if (op->op == XR_LIR_FAIL_STATUS) continue;
        if (op->op == XR_LIR_GO && !allow_spawn) return false;
        if (op->op == XR_LIR_TASK_CHECK_CANCELLED && masked) continue;
        if (op->op != XR_LIR_CALL || m->functions[op->callee - 1].kind != XR_LIR_FUNCTION_DEFINITION) {
            if (!lir_cleanup_nopanic(m, f, op)) return false;
            continue;
        }
        uint8_t child = proofs[op->callee - 1].state[masked];
        if (child == SAFE) continue;
        if (child == ACTIVE) return false;
        proofs[depth].function = op->callee;
        proofs[depth].block = 0;
        proofs[depth++].next = 0;
    }
    return true;
}

/* A propagated child failure needs arbitration against the saved exit reason.
 * A private child whose body cannot panic can be awaited during this unwind. */
static bool lir_cleanup_private_children(const XrLirModule *m, const XrLirFunctionData *cleanup,
    LirCleanupCallProof *proofs) {
    for (uint32_t b = 0; b < cleanup->block_count; ++b) {
        const XrLirBlockData *block = &cleanup->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            if (op->op == XR_LIR_GO || (op->op == XR_LIR_CALL &&
                    m->functions[op->callee - 1].kind == XR_LIR_FUNCTION_DEFINITION)) {
                if (!lir_cleanup_ordinary_safe(m, op->callee, op->op == XR_LIR_CALL, false, proofs)) return false;
            }
            if (op->op == XR_LIR_TASK_AWAIT) {
                const XrLirInstructionView *spawn = xr_lir_internal_value_definition(cleanup, op->operands[0]);
                if (!spawn || spawn->op != XR_LIR_GO) return false;
            } else if (op->op != XR_LIR_TASK_RELEASE && op->op != XR_LIR_TASK_WAIT_RESULT) {
                for (uint32_t a = 0; a < op->operand_count; ++a)
                    if (xr_lir_task_handle(cleanup->values[op->operands[a] - 1].type)) return false;
            }
        }
    }
    return true;
}

static XrLirStatus lir_cleanup_call_targets(const XrLirModule *m, XrLirDiagnostic *d) {
    uint8_t *task_roles = NULL;
    LirCleanupCallProof *child_proofs = NULL;
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t f = 0; f < m->function_count; ++f) {
        if (!lir_cleanup_may_fail_task(&m->functions[f])) continue;
        if (!task_roles) {
            task_roles = xr_calloc(m->function_count, sizeof(*task_roles));
            if (!task_roles) return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "cleanup task proof allocation failed");
        }
        task_roles[f] = 1;
    }
    for (uint32_t f = 0; f < m->function_count && status == XR_LIR_OK; ++f) {
        const XrLirFunctionData *body = &m->functions[f];
        if (!body->has_cleanups) continue;
        for (uint32_t b = 0; b < body->block_count; ++b) {
            const XrLirInstructionView *term = lir_terminator(body, b);
            const XrLirBlockData *block = &body->blocks[b];
            bool unwinding = false;
            for (uint32_t i = 0; task_roles && i + 1 < block->instruction_count; ++i) {
                const XrLirInstructionView *call = &block->instructions[i].view;
                if (call->op == XR_LIR_UNWIND_BEGIN) unwinding = true;
                if (call->op == XR_LIR_UNWIND_END) unwinding = false;
                if (call->op != XR_LIR_CALL || !task_roles[call->callee - 1])
                    continue;
                const XrLirCleanupBlock *registration = lir_cleanup_registration(m, f + 1, call->callee);
                bool final_exit = term->op == XR_LIR_RET || term->op == XR_LIR_TASK_RAISE_CANCEL;
                if (term->op == XR_LIR_SLEEP_RAISE) {
                    if (!child_proofs) child_proofs = xr_calloc(m->function_count, sizeof(*child_proofs));
                    if (!child_proofs) {
                        status = lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "cleanup child proof allocation failed");
                        break;
                    }
                    if (!lir_cleanup_private_children(m, &m->functions[call->callee - 1], child_proofs)) {
                        status = xr_lir_internal_error(d, "awaited cleanup task may replace the saved timer failure",
                            f + 1, b + 1, i + 1, &call->source);
                        break;
                    }
                    final_exit = true;
                }
                if (term->op == XR_LIR_BR) {
                    /* Retiring the frame's owners on the way to the return keeps the exit final. */
                    const XrLirBlockData *next = &body->blocks[term->edges[0].target - 1];
                    uint32_t last = next->instruction_count ? next->instruction_count - 1 : 0;
                    final_exit = next->instruction_count && next->instructions[last].view.op == XR_LIR_RET;
                    for (uint32_t r = 0; final_exit && r < last; ++r)
                        final_exit = lir_cleanup_retirement(next->instructions[r].view.op);
                }
                /* A cancellation during normal cleanup follows a marked edge.
                 * During unwind the existing mask owns the failure. */
                bool cancellable = body->may_cancel && m->functions[call->callee - 1].may_cancel;
                if (!registration || body->cleanup_owner || (cancellable ?
                        (!unwinding && !lir_cleanup_landed_point(block, i)) : (registration->frontier || !final_exit))) {
                    status = xr_lir_internal_error(d, "suspending cleanup requires a final normal exit",
                        f + 1, b + 1, i + 1, &call->source);
                    break;
                }
            }
            if (status != XR_LIR_OK) break;
            if (term->op == XR_LIR_INVOKE && lir_cleanup_frontier(body, b + 1) &&
                m->functions[term->callee - 1].may_cancel && !xr_lir_invoke_dispatch(body, term->edges[1].target)) {
                status = xr_lir_internal_error(d, "suspending invoke under cleanup requires cancellation dispatch",
                    f + 1, b + 1, block->instruction_count, &term->source);
                break;
            }
        }
    }
    xr_free(child_proofs);
    xr_free(task_roles);
    return status;
}
