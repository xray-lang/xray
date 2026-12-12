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

static const XrLirInstructionView *lir_cleanup_pipe_closer(const XrLirFunctionData *f) {
    if (!f->cleanup_owner || f->has_cleanups || f->block_count != 1 || !f->blocks || f->parameter_count != 2 ||
        !f->parameter_types || !f->parameters || f->consumed_parameter_count || f->result != XR_LIR_UNIT ||
        f->error) return NULL;
    const XrLirBlockData *body = &f->blocks[0];
    if (body->instruction_count < 2 || !body->instructions) return NULL;
    const XrLirInstructionView *close = &body->instructions[body->instruction_count - 2].view;
    if (close->op != XR_LIR_HOST_PIPE_CLEANUP_CLOSE || close->operand_count != 2 || !close->operands ||
        body->instructions[body->instruction_count - 1].view.op != XR_LIR_RET) return NULL;
    uint32_t read = 0;
    for (uint32_t p = 0; p < 2; ++p) {
        uint32_t value = f->parameters[p];
        if (f->parameter_types[p] != XR_LIR_I64) {
            if (f->parameter_types[p] != XR_LIR_I64_REF || read >= body->instruction_count - 2) return NULL;
            const XrLirInstructionView *load = &body->instructions[read++].view;
            if (load->op != XR_LIR_CELL_READ || load->operand_count != 1 || !load->operands ||
                load->operands[0] != value || load->type != XR_LIR_I64) return NULL;
            value = load->result;
        }
        if (close->operands[p] != value) return NULL;
    }
    return body->instruction_count == read + 2 ? close : NULL;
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
    case XR_LIR_STRING_HELD_DROP:
    case XR_LIR_ARRAY_DROP: case XR_LIR_ARRAY_CELL_DROP: case XR_LIR_ARRAY_HELD_DROP:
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
    if (f->recovered && !f->cleanup_owner) {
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
        return lir_cleanup_scalar(op->type) || op->type == XR_LIR_U64 || op->type == XR_LIR_U8;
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
            lir_exec_spawn_result(m, f->values[op->operands[0] - 1].type) ||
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
        return f->fast;
    case XR_LIR_RECOVERY_SET: case XR_LIR_UNWIND_BEGIN: case XR_LIR_PANIC_TAKE: case XR_LIR_FAIL_STATUS:
    case XR_LIR_FAIL_DOUBLE:
        /* Moving the recovery count or a failure runs no guest code. */
        return true;
    case XR_LIR_PANIC_INFO_CODE: case XR_LIR_PANIC_INFO_MESSAGE: case XR_LIR_PANIC_INFO_REPLACED_ERROR:
        /* A PanicInfo field fails only as the host does, which is fatal. */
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
        const XrLirArrayIntrinsic *shape = xr_lir_internal_array_intrinsic(m, op->intrinsic);
        return shape && ((shape->operation == XR_LIR_ARRAY_OP_NEW && op->operand_count == 0) ||
            (shape->operation == XR_LIR_ARRAY_OP_LEN && op->operand_count == 1));
    }
    case XR_LIR_ARRAY_BORROW: return f->values[op->operands[0] - 1].type == XR_LIR_ARRAY_CELL;
    case XR_LIR_STRING_HOLD: case XR_LIR_STRING_UNHOLD: case XR_LIR_STRING_HELD_LEN:
    case XR_LIR_ARRAY_HOLD: case XR_LIR_ARRAY_UNHOLD: case XR_LIR_ARRAY_HELD_LEN:
        /* Frame-local view moves and header reads never acquire a backing.
         * An access or edit still requires its own landed status point. */
        return true;
    case XR_LIR_ARRAY_RETAIN: case XR_LIR_ARRAY_DROP: case XR_LIR_ARRAY_CELL_DROP:
        /* Snapshots and local bindings retain and retire within the active scope. */
        return true;
    case XR_LIR_SLICE_CLEANUP: case XR_LIR_SLICE_FORMAL_CLEANUP:
        /* Retiring a temporary view loan only releases the recorded loan. */
        return true;
    case XR_LIR_STRING_RETAIN: case XR_LIR_STRING_DROP: case XR_LIR_STRING_CELL_DROP:
        /* Retaining or releasing a temporary string runs no guest code. */
        return true;
    case XR_LIR_STRING_LEN:
        /* The landed unwrap already owns a complete String. */
        return f->recovered && f->values[op->operands[0] - 1].type == XR_LIR_STRING;
    case XR_LIR_STRING_LITERAL: case XR_LIR_STRING_I64: case XR_LIR_STRING_F64:
    case XR_LIR_STRING_CONCAT: case XR_LIR_PRINT:
        /* Formatting, concatenation and output fail only through the host
         * failure policy, as allocation does; none reaches a guest panic. */
        return true;
    case XR_LIR_HOST_PROCESS_EXIT:
        /* Process exit and a refused host authority never enter a guest panic landing. */
        return true;
    case XR_LIR_HOST_PIPE_CLOSE:
        /* The write-only capture leaf reports host failures as false and
         * works on the existing Root without a guest call frame or allocation. */
        return !f->cleanup_owner && op->bits == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE_WRITE;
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
        if (f->recovered && xr_lir_channel_pair(m, type) && xr_lir_channel_endpoint(op->type)) return true;
        /* A timeout's checked carrier contains the expired bit and an i64
         * or fieldless error tag. Neither projection acquires an owner. */
        const XrLirInstructionView *producer = xr_lir_internal_value_definition(f, op->operands[0]);
        if (f->recovered && producer && (producer->op == XR_LIR_TASK_TIMEOUT_I64 ||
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

static bool lir_cleanup_scalar_frame(const XrLirFunctionData *f);
/* A failure point that ends its block with a failure edge leaves through the
 * landing that edge enters, which is proved as a block of its own. */
static bool lir_cleanup_landed_point(const XrLirBlockData *block, uint32_t i) {
    return i + 3 == block->instruction_count && block->instructions[i + 1].view.op == XR_LIR_FAIL_STATUS &&
        block->instructions[i + 2].view.op == XR_LIR_FAIL_BR;
}
/* A recovery callback reads the registered token(s), closes the handle
 * or Pipe pair without polling cancellation and returns on success. A
 * captured reference load can itself be a status point. */
static const XrLirInstructionView *lir_landed_host_close(const XrLirFunctionData *f, bool pipe) {
    uint32_t count = pipe ? 2 : 1;
    if (!f->cleanup_owner || f->has_cleanups || !f->recovered || !f->entry || f->entry > f->block_count ||
        !f->blocks || f->parameter_count != count || !f->parameter_types || !f->parameters || f->consumed_parameter_count ||
        f->result != XR_LIR_UNIT || f->error) return NULL;
    const XrLirBlockData *block = &f->blocks[f->entry - 1];
    uint32_t tokens[2] = {0}, i = 0;
    for (uint32_t p = 0; p < count; ++p) {
        tokens[p] = f->parameters[p];
        if (f->parameter_types[p] == XR_LIR_I64) continue;
        if (f->parameter_types[p] != XR_LIR_I64_REF || i >= block->instruction_count || !block->instructions)
            return NULL;
        const XrLirInstructionView *read = &block->instructions[i].view;
        if (read->op != XR_LIR_CELL_READ || read->operand_count != 1 || !read->operands ||
            read->operands[0] != tokens[p] || read->type != XR_LIR_I64) return NULL;
        tokens[p] = read->result;
        if (lir_cleanup_landed_point(block, i)) {
            uint32_t next = block->instructions[i + 2].view.edges[0].target;
            if (!next || next > f->block_count) return NULL;
            block = &f->blocks[next - 1];
            i = 0;
        } else ++i;
    }
    if (!block->instructions || !lir_cleanup_landed_point(block, i)) return NULL;
    const XrLirInstructionView *close = &block->instructions[i].view;
    if (close->op != (pipe ? XR_LIR_HOST_PIPE_CLOSE : XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE) ||
        (pipe && close->bits != XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE) ||
        close->operand_count != count || !close->operands) return NULL;
    for (uint32_t p = 0; p < count; ++p)
        if (close->operands[p] != tokens[p]) return NULL;
    uint32_t next = block->instructions[i + 2].view.edges[0].target;
    if (!next || next > f->block_count) return NULL;
    block = &f->blocks[next - 1];
    return block->instruction_count == 1 && block->instructions &&
        block->instructions[0].view.op == XR_LIR_RET ? close : NULL;
}
static const XrLirInstructionView *lir_directory_landed_close(const XrLirFunctionData *f) {
    return lir_landed_host_close(f, false);
}
XR_FUNC bool xr_lir_internal_pipe_closer(const XrLirFunctionData *f) {
    return (f->recovered ? lir_landed_host_close(f, true) : lir_cleanup_pipe_closer(f)) != NULL;
}
static bool lir_directory_nopanic_name(const XrLirModule *m, const XrLirFunctionData *f,
    const uint8_t *names, uint32_t b, const XrLirInstructionView *op);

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

/* A completed read may retire the forwarded Pipe independently of the new
 * byte owner. The original field receiver and the incoming argument agree. */
static bool lir_cleanup_read_receiver_drop(const XrLirFunctionData *f, const LirGraph *g,
    uint32_t block, const XrLirInstructionView *operation) {
    uint32_t pred = g->offsets[block];
    if (operation->op != XR_LIR_VALUE_DROP || g->offsets[block + 1] - pred != 1) return false;
    const XrLirInstructionView *read = lir_terminator(f, g->predecessors[pred]);
    if (read->op != XR_LIR_CHECKED_PIPE_READ || read->edges[0].target != block + 1) return false;
    const XrLirValueData *owner = &f->values[operation->operands[0] - 1];
    if (!owner->parameter || owner->block != block + 1 || !owner->instruction ||
        owner->instruction - 1 >= read->edges[0].argument_count) return false;
    const XrLirInstructionView *field = xr_lir_internal_value_definition(f, read->operands[0]);
    return field && field->op == XR_LIR_CLASS_FIELD &&
        field->operands[0] == read->edges[0].arguments[owner->instruction - 1];
}

/* Checked synchronous calls reserve their complete value frame at entry. */
static bool lir_cleanup_capture_frame(const XrLirFunctionData *f, const LirGraph *g, uint32_t block) {
    while (block != g->entry) {
        block = g->idom[block];
        if (block >= g->count) return false;
        XrLirOp origin = lir_terminator(f, block)->op;
        if (xr_lir_checked_sync_call(origin) || origin == XR_LIR_SCOPE_AWAIT_RESULT) return true;
    }
    return false;
}

/* The checked operation has prepared the receiving frame. After testing the
 * tag, the present successor can retain the fresh owner and the absent
 * successor can discard the empty result without raising. */
static bool lir_cleanup_checked_projection(const XrLirModule *m, const XrLirFunctionData *f, const LirGraph *g,
    uint32_t block, const XrLirInstructionView *operation) {
    bool unwrap = operation->op == XR_LIR_NULLABLE_UNWRAP;
    if (!unwrap && operation->op != XR_LIR_VALUE_DROP) return false;
    const XrLirBlockData *landing = &f->blocks[block];
    const XrLirInstructionView *first = &landing->instructions[0].view;
    if (operation != first) {
        if (unwrap) return false;
        /* Retire a present wrapper after its initial projection, or an
         * absent wrapper alongside other owners on the same selected edge. */
        unwrap = first->op == XR_LIR_NULLABLE_UNWRAP && first->operands[0] == operation->operands[0];
        for (uint32_t i = 0; !unwrap && &landing->instructions[i].view != operation; ++i)
            if (!lir_cleanup_retirement(landing->instructions[i].view.op)) return false;
    }
    uint32_t value = operation->operands[0];
    bool capture = unwrap && xr_lir_capture_result_type(m, f->values[value - 1].type) &&
        lir_cleanup_capture_frame(f, g, block);
    for (uint32_t remaining = f->block_count; remaining; --remaining) {
        uint32_t begin = g->offsets[block];
        if (g->offsets[block + 1] - begin != 1) return false;
        uint32_t previous = g->predecessors[begin];
        const XrLirInstructionView *branch = lir_terminator(f, previous);
        uint32_t edge = 0;
        while (edge < branch->edge_count && branch->edges[edge].target != block + 1) ++edge;
        if (edge == branch->edge_count) return false;
        const XrLirValueData *input = &f->values[value - 1];
        if (input->parameter && input->block == block + 1) {
            if (input->instruction >= branch->edges[edge].argument_count) return false;
            value = branch->edges[edge].arguments[input->instruction];
        }
        block = previous;
        const XrLirBlockData *body = &f->blocks[block];
        if (branch->op == XR_LIR_BR && body->instruction_count == 1) continue;
        if (branch->op != XR_LIR_CONDBR || branch->edges[0].target == branch->edges[1].target) return false;
        const XrLirInstructionView *condition = xr_lir_internal_value_definition(f, branch->operands[0]);
        if (!condition) return false;
        const XrLirInstructionView *tag = condition, *constant = NULL;
        LirPipeOrigin sense = LIR_PIPE_PRESENT;
        if (condition->op == XR_LIR_ICMP) {
            tag = xr_lir_internal_value_definition(f, condition->operands[0]);
            constant = xr_lir_internal_value_definition(f, condition->operands[1]);
            if (tag && tag->op == XR_LIR_CONST) {
                const XrLirInstructionView *swap = tag;
                tag = constant;
                constant = swap;
            }
            if (!constant || constant->op != XR_LIR_CONST || constant->type != XR_LIR_I1) return false;
            sense = lir_pipe_presence_compare(condition, LIR_PIPE_PRESENT,
                constant->bits ? LIR_PIPE_TRUE : LIR_PIPE_FALSE);
        }
        if (!tag || tag->op != XR_LIR_NULLABLE_IS_SOME || tag->operands[0] != value || !sense ||
            (sense == (edge ? LIR_PIPE_ABSENT : LIR_PIPE_PRESENT)) != unwrap) return false;
        if (capture) return true;
        if (!body->parameter_count || body->parameters[0] != value) return false;
        begin = g->offsets[block];
        if (g->offsets[block + 1] - begin != 1) return false;
        const XrLirInstructionView *origin = lir_terminator(f, g->predecessors[begin]);
        if ((origin->op != XR_LIR_CHECKED_PIPE_CALL && origin->op != XR_LIR_CHECKED_PIPE_READ &&
             origin->op != XR_LIR_CHECKED_EXEC_SPAWN &&
             !(unwrap && origin->op == XR_LIR_CHECKED_EXEC_PIPE_OPEN)) ||
            origin->edges[0].target != block + 1) return false;
        uint32_t tested = 1;
        for (uint32_t i = 0; i + 1 < body->instruction_count; ++i) {
            const XrLirInstructionView *instruction = &body->instructions[i].view;
            if (instruction == condition || instruction == tag || instruction == constant) ++tested;
            else if (origin->op == XR_LIR_CHECKED_EXEC_SPAWN && instruction->op == XR_LIR_STRING_DROP) {
                /* The success edge may retire the now-unused command owner. */
                const XrLirValueData *command = &f->values[instruction->operands[0] - 1];
                if (!command->parameter || command->block != block + 1 || !command->instruction ||
                    command->instruction > origin->edges[0].argument_count ||
                    origin->edges[0].arguments[command->instruction - 1] != origin->operands[0]) return false;
            } else if (!lir_cleanup_read_receiver_drop(f, g, block, instruction)) return false;
        }
        return tested == (constant ? 4u : 2u);
    }
    return false;
}

static bool lir_cleanup_one_predecessor(const LirGraph *, uint32_t);

/* An awaitResult wait certifies the poll of that exact handle. A
 * cleanup may project its known-present result, inspect the tag and
 * retire the observation. Trace each owner back through private success
 * edges, which rename it when another failure point intervenes. */
static bool lir_cleanup_observation(const XrLirFunctionData *f, const LirGraph *g,
    const XrLirInstructionView *operation) {
    if (!f->cleanup_owner || !f->recovered) return false;
    if (operation->op != XR_LIR_NULLABLE_UNWRAP && operation->op != XR_LIR_SUM_TAG &&
        operation->op != XR_LIR_VALUE_DROP) return false;
    bool projected = operation->op == XR_LIR_NULLABLE_UNWRAP;
    if (projected && operation->bits != XR_LIR_UNWRAP_PRESENT) return false;
    uint32_t value = operation->operands[0];
    for (uint32_t remaining = f->block_count; remaining; --remaining) {
        const XrLirValueData *input = &f->values[value - 1];
        if (!input->parameter && !projected) {
            const XrLirInstructionView *unwrap = xr_lir_internal_value_definition(f, value);
            if (!unwrap || unwrap->op != XR_LIR_NULLABLE_UNWRAP || unwrap->bits != XR_LIR_UNWRAP_PRESENT) return false;
            projected = true;
            input = &f->values[unwrap->operands[0] - 1];
        }
        if (!input->parameter || !input->block || !lir_cleanup_one_predecessor(g, input->block - 1)) return false;
        uint32_t b = g->predecessors[g->offsets[input->block - 1]];
        const XrLirInstructionView *branch = lir_terminator(f, b);
        if (branch->op != XR_LIR_FAIL_BR || branch->edges[0].target != input->block ||
            input->instruction >= branch->edges[0].argument_count) return false;
        value = branch->edges[0].arguments[input->instruction];
        if (!value || value > f->value_count) return false;
        const XrLirBlockData *block = &f->blocks[b];
        const XrLirInstructionView *poll = &block->instructions[0].view;
        if (block->instruction_count != 3 || poll->op != XR_LIR_TASK_POLL || value != poll->result) continue;
        if (!lir_cleanup_one_predecessor(g, b)) return false;
        const XrLirInstructionView *wait = lir_terminator(f, g->predecessors[g->offsets[b]]);
        return wait->op == XR_LIR_TASK_WAIT_RESULT && wait->operands[0] == poll->operands[0];
    }
    return false;
}

/* The checked synchronous caller prepares its complete value frame at
 * entry in both products. Copies of this nullable carrier retain a Class
 * reference; clearing it retires that reference without allocating. */
static bool lir_cleanup_capture_transfer(const XrLirModule *m, const XrLirFunctionData *f,
    const LirGraph *g, uint32_t block, const XrLirInstructionView *operation) {
    XrLirType type;
    if (operation->op == XR_LIR_NULLABLE_NONE || operation->op == XR_LIR_VALUE_RETAIN)
        type = operation->type;
    else if (operation->op == XR_LIR_VALUE_DROP)
        return xr_lir_capture_result_type(m, f->values[operation->operands[0] - 1].type);
    else if (operation->op == XR_LIR_CLASS_FIELD)
        return xr_lir_capture_class(m, f->values[operation->operands[0] - 1].type) &&
            lir_cleanup_capture_frame(f, g, block);
    else if (operation->op == XR_LIR_ARRAY_DROP) {
        const XrLirInstructionView *field = xr_lir_internal_value_definition(f, operation->operands[0]);
        return field && field->op == XR_LIR_CLASS_FIELD &&
            xr_lir_capture_class(m, f->values[field->operands[0] - 1].type) &&
            lir_cleanup_capture_frame(f, g, block);
    }
    else return false;
    return xr_lir_capture_result_type(m, type) && lir_cleanup_capture_frame(f, g, block);
}

static bool lir_cleanup_capture_some(const XrLirModule *m, const XrLirFunctionData *f, const LirGraph *g,
    uint32_t block, const XrLirInstructionView *operation) {
    const XrLirBlockData *body = &f->blocks[block];
    bool exec_result = operation->op == XR_LIR_NULLABLE_SOME && xr_lir_exec_result_optional(m, operation->type);
    if (operation->op != XR_LIR_NULLABLE_SOME ||
        (!exec_result && !xr_lir_capture_result_type(m, operation->type)) ||
        operation != &body->instructions[0].view || !body->parameter_count ||
        operation->operands[0] != body->parameters[0] || !lir_cleanup_one_predecessor(g, block)) return false;
    const XrLirInstructionView *factory = lir_terminator(f, g->predecessors[g->offsets[block]]);
    if (factory->op != XR_LIR_CHECKED_CAPTURE_NEW || factory->edges[0].target != block + 1) return false;
    if (!exec_result) return true;
    const XrLirInstructionView *ret = lir_terminator(f, block);
    return xr_lir_exec_result_class(m, factory->type) && ret->op == XR_LIR_RET &&
        ret->operand_count == 1 && ret->operands[0] == operation->result;
}

/* Returning a snapshot retains it after the last logical lock release.
 * Keep only the exact result that the ordinary return will transfer. */
static bool lir_cleanup_snapshot_return(const XrLirBlockData *block, uint32_t i) {
    if (i < 2 || i + 1 >= block->instruction_count) return false;
    const XrLirInstructionView *read = &block->instructions[i - 2].view;
    const XrLirInstructionView *release = &block->instructions[i - 1].view;
    const XrLirInstructionView *hold = &block->instructions[i].view;
    const XrLirInstructionView *ret = &block->instructions[block->instruction_count - 1].view;
    return read->op == XR_LIR_GUARDED_CLASS_SLOT_READ && release->op == XR_LIR_CALL &&
        release->callee == read->callee && (hold->op == XR_LIR_STRING_RETAIN || hold->op == XR_LIR_ARRAY_RETAIN) &&
        hold->type == read->type && hold->operands[0] == read->result && ret->op == XR_LIR_RET && ret->operand_count == 1 &&
        ret->operands[0] == hold->result;
}
/* A failure landing runs its cleanups between UNWIND_BEGIN and UNWIND_END,
 * which skip them for a fatal status; no other block may. */
static bool lir_cleanup_calls(const XrLirModule *m, const XrLirFunctionData *f, const LirGraph *g,
    const uint8_t *names, uint32_t owner, const XrLirBlockData *block, uint32_t count, uint32_t *frontier,
    bool guarded_arithmetic, bool *scalar_frame, bool landing) {
    enum { BODY, CLEANUPS, RETIREMENT } phase = BODY;
    enum { UNWIND_NONE, UNWIND_OPEN, UNWIND_CLOSED } unwind = UNWIND_NONE;
    bool guarded = *frontier || f->cleanup_owner;
    bool directory_closed = false;
    bool ordinary_cleanup = false, pipe_cleanup = false;
    for (uint32_t i = 0; i < count; ++i) {
        const XrLirInstructionView *call = &block->instructions[i].view;
        if (!i && guarded_arithmetic) continue;
        if (call->op == XR_LIR_HOST_DIRECTORY_FRAME) {
            if (i || guarded || block != &f->blocks[f->entry - 1]) return false;
            continue;
        }
        if (call->op == XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED || call->op == XR_LIR_HOST_DIRECTORY_RETURN_GUARD)
            return false;
        if (call->op == XR_LIR_UNWIND_BEGIN || call->op == XR_LIR_UNWIND_END) {
            bool begin = call->op == XR_LIR_UNWIND_BEGIN;
            if (!landing || unwind != (begin ? UNWIND_NONE : UNWIND_OPEN) || phase != (begin ? BODY : CLEANUPS))
                return false;
            unwind = begin ? UNWIND_OPEN : UNWIND_CLOSED;
            if (!begin) phase = RETIREMENT;
            continue;
        }
        if (call->op == XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE) {
            if (call != lir_cleanup_directory_close(f) && call != lir_directory_landed_close(f)) return false;
            continue;
        }
        if (call->op == XR_LIR_HOST_PIPE_CLEANUP_CLOSE) {
            if (call != lir_cleanup_pipe_closer(f)) return false;
            continue;
        }
        if (call->op == XR_LIR_HOST_PIPE_CLEANUP_FINISH) {
            XrLirOp exit = block->instructions[block->instruction_count - 1].view.op;
            return i + 1 == count && pipe_cleanup && !*frontier && !f->cleanup_owner &&
                (exit == XR_LIR_RET || exit == XR_LIR_BR);
        }
        if (call->op == XR_LIR_HOST_DIRECTORY_CLEANUP_POLL) {
            if (!i && f->recovered && !landing && lir_cleanup_landed_point(block, i)) {
                uint32_t b = (uint32_t)(block - f->blocks);
                if (!lir_cleanup_one_predecessor(g, b)) return false;
                const XrLirBlockData *prior = &f->blocks[g->predecessors[g->offsets[b]]];
                if (prior->instruction_count < 3 || !lir_cleanup_landed_point(prior, prior->instruction_count - 3) ||
                    prior->instructions[prior->instruction_count - 1].view.edges[0].target != b + 1) return false;
                const XrLirInstructionView *close = &prior->instructions[prior->instruction_count - 3].view;
                if (close->op != XR_LIR_CALL || !lir_directory_landed_close(&m->functions[close->callee - 1]))
                    return false;
                continue;
            }
            XrLirOp exit = block->instructions[block->instruction_count - 1].view.op;
            if (i + 2 != block->instruction_count || !directory_closed || ordinary_cleanup ||
                *frontier || f->cleanup_owner || (exit != XR_LIR_RET && exit != XR_LIR_BR)) return false;
            if (!*scalar_frame) *scalar_frame = lir_cleanup_scalar_frame(f);
            return *scalar_frame;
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
                    !(f->fast && call->op == XR_LIR_REPLACED_ERROR_LEAVE) &&
                    !(phase == CLEANUPS && !*frontier && lir_cleanup_snapshot_return(block, i))) return false;
                phase = RETIREMENT;
            } else if (*frontier && !f->cleanup_owner && lir_task_scope_frontier(m,f,owner,*frontier) &&
                (lir_scope_callable_marker(call) || call->op == XR_LIR_SCOPE_BEGIN || call->op == XR_LIR_CHANNEL_SEND ||
                (!i && (call->op == XR_LIR_SCOPE_DRAIN_SLEEP || call->op == XR_LIR_SCOPE_DRAIN_SUBMIT ||
                    call->op == XR_LIR_SCOPE_DRAIN_PENDING ||
                    call->op == XR_LIR_SCOPE_FINISH_OK || call->op == XR_LIR_SCOPE_OPEN_STATUS)) ||
                call->op == XR_LIR_SCOPE_JOIN_CHECK || call->op == XR_LIR_SCOPE_OPEN_FAILED || call->op == XR_LIR_SCOPE_SUBMIT_FAILED ||
                call->op == XR_LIR_SCOPE_WATCH_UNIT || call->op == XR_LIR_SCOPE_AWAIT_UNIT ||
                call->op == XR_LIR_SCOPE_WATCH_RESULT ||
                ((call->op == XR_LIR_NULLABLE_IS_SOME || call->op == XR_LIR_VALUE_DROP) &&
                    xr_lir_capture_result_type(m,f->values[call->operands[0] - 1].type)) ||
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
            } else if (guarded && i + 1 == count && call->op == XR_LIR_CLASS_FIELD &&
                       block->instructions[count].view.op == XR_LIR_CHECKED_PIPE_READ) {
                const XrLirInstructionView *read = &block->instructions[count].view;
                if (read->operands[0] != call->result || call->bits ||
                    !xr_lir_sys_pipe_class(m, f->values[call->operands[0] - 1].type)) return false;
            } else if (f->cleanup_owner && !*frontier &&
                (call->op == XR_LIR_GO || call->op == XR_LIR_TASK_RELEASE || call->op == XR_LIR_THREAD_JOIN ||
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
            } else if (guarded && !f->fast && !lir_cleanup_nopanic(m, f, call) &&
                !lir_cleanup_observation(f, g, call) &&
                !lir_cleanup_capture_transfer(m, f, g, (uint32_t)(block - f->blocks), call) &&
                !lir_cleanup_checked_projection(m, f, g, (uint32_t)(block - f->blocks), call) &&
                !lir_cleanup_read_receiver_drop(f, g, (uint32_t)(block - f->blocks), call) &&
                !lir_cleanup_capture_some(m, f, g, (uint32_t)(block - f->blocks), call) &&
                !lir_directory_nopanic_name(m, f, names, (uint32_t)(block - f->blocks), call) &&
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
        if (lir_cleanup_pipe_closer(target)) {
            if (directory_closed || ordinary_cleanup) return false;
            pipe_cleanup = true;
        } else {
            if (pipe_cleanup) return false;
            if (lir_cleanup_directory_close(target)) directory_closed = true;
            else {
                if (!landing && lir_directory_landed_close(target)) {
                    if (!lir_cleanup_landed_point(block, i)) return false;
                    uint32_t next = block->instructions[i + 2].view.edges[0].target;
                    const XrLirBlockData *normal = &f->blocks[next - 1];
                    if (registration->frontier > m->function_count) return false;
                    bool more = registration->frontier &&
                        lir_directory_landed_close(&m->functions[registration->frontier - 1]);
                    if ((normal->instructions[0].view.op == XR_LIR_HOST_DIRECTORY_CLEANUP_POLL) == more)
                        return false;
                }
                ordinary_cleanup = true;
            }
        }
        *frontier = registration->frontier;
        phase = CLEANUPS;
    }
    if (pipe_cleanup) {
        uint32_t b = (uint32_t)(block - f->blocks);
        if (unwind == UNWIND_OPEN || *frontier || lir_terminator(f, b)->op != XR_LIR_MANAGED_FAILURE ||
            !lir_cleanup_one_predecessor(g, b)) return false;
        const XrLirInstructionView *origin = lir_terminator(f, g->predecessors[g->offsets[b]]);
        return xr_lir_pending_cleanup_failure(origin->op) && origin->edges[1].target == b + 1;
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
    if (f->fast && first->op == XR_LIR_REPLACED_ERROR_ENTER && failure->instruction_count > 1)
        first = &failure->instructions[1].view;
    if (call->type == XR_LIR_STRING) {
        /* The owned result is delivered solely to the same-scope normal
         * receiver. The separate dispatch carries no result through an
         * unwind. The ordinary owner verifier checks its move or drop. */
        uint32_t normal = call->edges[0].target;
        const XrLirBlockData *success = &f->blocks[normal - 1];
        if (!f->recovered || !call->callee || call->callee > m->function_count ||
            !m->functions[call->callee - 1].recovered ||
            !xr_lir_invoke_dispatch(f, call->edges[1].target) ||
            lir_cleanup_frontier(f, normal) != frontier || !success->parameter_count ||
            f->values[success->parameters[0] - 1].type != XR_LIR_STRING) return false;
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
    /* A landed assertion keeps the entire frontier until it records the
     * panic. Outside a boundary the panic ends the program immediately. */
    if (exit->op == XR_LIR_PANIC_ERROR) {
        if (f->fast) return true;
        if (xr_lir_failure_landed(exit))
            return f->recovered && lir_cleanup_frontier(f, failed + 1) == frontier &&
                lir_cleanup_frontier(f, exit->edges[0].target) == frontier;
    }
    bool typed_exit = exit->op == XR_LIR_PANIC_ERROR ||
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

static uint32_t lir_cleanup_arithmetic_code(XrLirOp op) {
    return op == XR_LIR_DIV ? 420u : op == XR_LIR_REM ? 421u : 0;
}

static bool lir_cleanup_one_predecessor(const LirGraph *g, uint32_t block) {
    return g->offsets[block + 1] - g->offsets[block] == 1;
}

static bool lir_cleanup_zero_test(const XrLirFunctionData *f, uint32_t check,
    const XrLirInstructionView *branch, const XrLirInstructionView *arithmetic) {
    const XrLirInstructionView *compare = xr_lir_internal_value_definition(f, branch->operands[0]);
    if (!compare || compare->op != XR_LIR_ICMP || compare->predicate != XR_LIR_NE ||
        f->values[compare->result - 1].block != check + 1 ||
        compare->operands[0] != arithmetic->operands[1]) return false;
    const XrLirInstructionView *zero = xr_lir_internal_value_definition(f, compare->operands[1]);
    return zero && zero->op == XR_LIR_CONST && zero->type == XR_LIR_I64 && !zero->bits;
}

/* Authenticate both edges before allowing the first instruction of the
 * nonzero successor to use normal arithmetic under an active frontier. */
static const XrLirInstructionView *lir_cleanup_arithmetic_pair(const XrLirFunctionData *f,
    const LirGraph *g, uint32_t nonzero, uint32_t frontier) {
    if (!frontier || !lir_cleanup_one_predecessor(g, nonzero)) return NULL;
    uint32_t check = g->predecessors[g->offsets[nonzero]];
    const XrLirInstructionView *branch = lir_terminator(f, check);
    if (branch->op != XR_LIR_CONDBR || branch->edges[0].target != nonzero + 1 ||
        branch->edges[0].argument_count || branch->edges[1].argument_count ||
        lir_cleanup_frontier(f, check + 1) != frontier) return NULL;
    uint32_t zero = branch->edges[1].target - 1;
    if (!lir_cleanup_one_predecessor(g, zero) || lir_cleanup_frontier(f, zero + 1) != frontier)
        return NULL;
    const XrLirInstructionView *arithmetic = &f->blocks[nonzero].instructions[0].view;
    const XrLirInstructionView *panic = lir_terminator(f, zero);
    uint32_t code = lir_cleanup_arithmetic_code(arithmetic->op);
    if (!code || arithmetic->type != XR_LIR_I64 || panic->op != XR_LIR_ARITHMETIC_PANIC ||
        panic->bits != code || !lir_cleanup_same_source(&arithmetic->source, &panic->source) ||
        !lir_cleanup_same_source(&branch->source, &panic->source) ||
        !lir_cleanup_zero_test(f, check, branch, arithmetic)) return NULL;
    return panic;
}

static bool lir_cleanup_arithmetic_landing(const XrLirModule *m, const XrLirFunctionData *f,
    const LirGraph *g, uint32_t block, uint32_t frontier) {
    if (!lir_cleanup_one_predecessor(g, block)) return false;
    const XrLirInstructionView *branch = lir_terminator(f, g->predecessors[g->offsets[block]]);
    if (branch->op != XR_LIR_CONDBR || branch->edges[1].target != block + 1 ||
        lir_cleanup_arithmetic_pair(f, g, branch->edges[0].target - 1, frontier) != lir_terminator(f, block))
        return false;
    // Cleanup calls and the terminal are the only effects on the zero edge.
    const XrLirBlockData *landing = &f->blocks[block];
    for (uint32_t i = 0; i + 1 < landing->instruction_count; ++i) {
        const XrLirInstructionView *call = &landing->instructions[i].view;
        if (call->op != XR_LIR_CALL || !m->functions[call->callee - 1].cleanup_owner) return false;
    }
    return true;
}

static bool lir_cleanup_scalar_frame(const XrLirFunctionData *f) {
    if (f->error || f->closure.callable || (f->result != XR_LIR_UNIT && !lir_cleanup_scalar(f->result))) return false;
    for (uint32_t v = 0; v < f->value_count; ++v) {
        XrLirType type = f->values[v].type;
        if (lir_cleanup_scalar(type)) continue;
        if (type != XR_LIR_I64_CELL) return false;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v + 1);
        if (!definition || definition->op != XR_LIR_CELL_NEW) return false;
    }
    return true;
}

static bool lir_checked_predecessor(const XrLirFunctionData *f, const LirGraph *g, uint32_t b,
    uint32_t edge, XrLirOp op) {
    if (!lir_cleanup_one_predecessor(g, b)) return false;
    const XrLirInstructionView *next = lir_terminator(f, g->predecessors[g->offsets[b]]);
    return next->op == op && next->edges[edge].target == b + 1;
}

static bool lir_directory_predecessor(const XrLirFunctionData *f, const LirGraph *g, uint32_t b,
    uint32_t edge) {
    return lir_checked_predecessor(f, g, b, edge, XR_LIR_HOST_DIRECTORY_NEXT_CHECKED);
}

enum { LIR_DIRECTORY_PRESENT = 1, LIR_DIRECTORY_ABSENT };

/* A sole predecessor dominates its receiving block and has already been
 * visited in reverse postorder. Only the exact owner can carry a tag fact. */
static void lir_directory_name_facts(const XrLirFunctionData *f, const LirGraph *g, uint8_t *names) {
    for (uint32_t index = 0; index < g->count; ++index) {
        uint32_t b = g->order[index];
        if (!lir_cleanup_one_predecessor(g, b)) continue;
        const XrLirBlockData *block = &f->blocks[b];
        if (!block->parameter_count) continue;
        uint32_t before = g->predecessors[g->offsets[b]];
        const XrLirInstructionView *term = lir_terminator(f, before);
        if (term->op != XR_LIR_CONDBR && term->op != XR_LIR_BR) continue;
        uint32_t edge = term->edges[0].target == b + 1 ? 0 : 1;
        if (edge >= term->edge_count || term->edges[edge].target != b + 1) continue;
        const XrLirEdgeView *transfer = &term->edges[edge];
        if (transfer->argument_count != block->parameter_count) continue;
        if (term->op == XR_LIR_CONDBR && lir_directory_predecessor(f, g, before, 0)) {
            const XrLirBlockData *receiver = &f->blocks[before];
            const XrLirInstructionView *tag = &receiver->instructions[0].view;
            if (receiver->instruction_count == 2 && receiver->parameter_count == 1 &&
                transfer->argument_count == 1 && transfer->arguments[0] == receiver->parameters[0] &&
                tag->op == XR_LIR_NULLABLE_IS_SOME && tag->operands[0] == receiver->parameters[0] &&
                term->operands[0] == tag->result)
                names[block->parameters[0] - 1] = edge == 0 ? LIR_DIRECTORY_PRESENT : LIR_DIRECTORY_ABSENT;
        } else if (term->op == XR_LIR_BR) {
            for (uint32_t p = 0; p < transfer->argument_count; ++p) {
                uint32_t from = transfer->arguments[p];
                if (f->values[from - 1].block == before + 1)
                    names[block->parameters[p] - 1] = names[from - 1];
            }
        }
    }
}

static bool lir_directory_nopanic_name(const XrLirModule *m, const XrLirFunctionData *f,
    const uint8_t *names, uint32_t b, const XrLirInstructionView *op) {
    if (!names || (op->op != XR_LIR_VALUE_DROP && op->op != XR_LIR_NULLABLE_UNWRAP && op->op != XR_LIR_STRING_LEN))
        return false;
    if (op->op == XR_LIR_STRING_LEN) {
        uint32_t name = op->operands[0];
        if (f->values[name - 1].block != b + 1) return false;
        op = xr_lir_internal_value_definition(f, name);
        if (!op || op->op != XR_LIR_NULLABLE_UNWRAP) return false;
    }
    uint32_t input = op->operands[0];
    const XrLirValueData *value = &f->values[input - 1];
    if (value->block != b + 1 || !lir_directory_string_result(m, value->type)) return false;
    return op->op == XR_LIR_VALUE_DROP ? names[input - 1] != 0 : names[input - 1] == LIR_DIRECTORY_PRESENT;
}

/* Class parameters and retained copies used only before registration are
 * checked by the same value flow as the scalar and Array directory frame. */
static bool lir_directory_prefix_class(const XrLirFunctionData *f, uint32_t id) {
    const XrLirValueData *value = &f->values[id - 1];
    if (value->parameter) {
        if (value->block) return false;
    } else {
        if (lir_cleanup_frontier(f, value->block)) return false;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
        if (!definition || definition->op != XR_LIR_VALUE_RETAIN) return false;
        const XrLirValueData *formal = &f->values[definition->operands[0] - 1];
        if (!formal->parameter || formal->block) return false;
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        if (!lir_cleanup_frontier(f, b + 1)) continue;
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            for (uint32_t a = 0; a < op->operand_count; ++a)
                if (op->operands[a] == id) return false;
            for (uint32_t e = 0; e < op->edge_count; ++e)
                for (uint32_t a = 0; a < op->edges[e].argument_count; ++a)
                    if (op->edges[e].arguments[a] == id) return false;
        }
    }
    return true;
}

static bool lir_directory_absent_result(const XrLirFunctionData *f, const XrLirValueData *value,
    const XrLirInstructionView *definition) {
    if (!definition || value->type != f->result || lir_cleanup_frontier(f, value->block)) return false;
    if (definition->op == XR_LIR_VALUE_RETAIN)
        definition = xr_lir_internal_value_definition(f, definition->operands[0]);
    return definition && definition->op == XR_LIR_NULLABLE_NONE;
}

static bool lir_directory_frame(const XrLirModule *m, const XrLirFunctionData *f, const LirGraph *g,
    const uint8_t *names) {
    if (f->cleanup_owner || f->error || f->closure.callable) return false;
    for (uint32_t v = 0; v < f->value_count; ++v) {
        const XrLirValueData *value = &f->values[v];
        if (lir_cleanup_scalar(value->type)) continue;
        if (lir_directory_loop_result(m, f->result) && xr_lir_class_payload(m, value->type, NULL) &&
            lir_directory_prefix_class(f, v + 1)) continue;
        if (value->parameter) {
            if (!value->block) return false;
            if ((lir_directory_string_result(m, value->type) &&
                 (lir_directory_predecessor(f, g, value->block - 1, 0) ||
                  (names && names[v]))) ||
                (value->type == XR_LIR_ARRAY && value->array_element == XR_LIR_STRING &&
                 lir_checked_predecessor(f, g, value->block - 1, 0, XR_LIR_CHECKED_EMPTY_ARRAY)) ||
                (value->type == XR_LIR_U64 && (lir_directory_predecessor(f, g, value->block - 1, 1) ||
                 lir_checked_predecessor(f, g, value->block - 1, 1, XR_LIR_CHECKED_EMPTY_ARRAY)))) continue;
            return false;
        }
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v + 1);
        if (definition && lir_directory_loop_result(m, f->result) && !lir_cleanup_frontier(f, value->block) &&
            (value->type == XR_LIR_STRING || value->type == XR_LIR_ARRAY ||
             (value->type == XR_LIR_ARRAY_CELL && definition->op == XR_LIR_CELL_NEW))) continue;
        if (definition && lir_directory_loop_result(m, f->result) && value->type == XR_LIR_ARRAY_CELL &&
            definition->op == XR_LIR_CELL_NEW) {
            const XrLirValueData *array = &f->values[definition->operands[0] - 1];
            if (array->parameter && array->block && array->array_element == XR_LIR_STRING &&
                lir_checked_predecessor(f, g, array->block - 1, 0, XR_LIR_CHECKED_EMPTY_ARRAY)) continue;
        }
        if (definition && lir_directory_loop_result(m, f->result) && value->type == XR_LIR_ARRAY &&
            value->array_element == XR_LIR_STRING && definition->op == XR_LIR_CELL_READ &&
            f->values[definition->operands[0] - 1].type == XR_LIR_ARRAY_CELL) continue;
        if (lir_directory_array_result(m, f->result) && value->type == f->result && definition &&
            (lir_directory_absent_result(f, value, definition) ||
             (lir_cleanup_frontier(f, value->block) &&
              (definition->op == XR_LIR_NULLABLE_NONE || definition->op == XR_LIR_NULLABLE_SOME)))) continue;
        if (definition && value->type == XR_LIR_STRING && definition->op == XR_LIR_NULLABLE_UNWRAP &&
            lir_directory_nopanic_name(m, f, names, value->block - 1, definition)) continue;
        if (!definition || !((value->type == XR_LIR_I64_CELL && definition->op == XR_LIR_CELL_NEW) ||
            (value->type == XR_LIR_U64 && (definition->op == XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED ||
             definition->op == XR_LIR_CHECKED_ARRAY_PUSH || (definition->op == XR_LIR_CONST && !definition->bits)))))
            return false;
    }
    return true;
}

static bool lir_directory_steps(const XrLirModule *m, uint32_t owner, uint32_t frontier,
    const XrLirBlockData *block, uint32_t *at, uint32_t *status) {
    uint32_t position = *at, previous = 0;
    while (frontier) {
        const XrLirCleanupBlock *role = lir_cleanup_registration(m, owner, frontier);
        if (!role || role->capture_count != 1 || !role->captures) return false;
        const XrLirFunctionData *callback = &m->functions[frontier - 1];
        const XrLirInstructionView *close = lir_cleanup_directory_close(callback);
        if (!close) return false;
        uint32_t token = role->captures[0];
        if (callback->parameter_types[0] == XR_LIR_I64_REF) {
            if (position >= block->instruction_count) return false;
            const XrLirInstructionView *load = &block->instructions[position++].view;
            if (load->op != XR_LIR_CELL_READ || load->operands[0] != token ||
                !lir_cleanup_same_source(&load->source, &close->source)) return false;
            token = load->result;
        }
        if (position >= block->instruction_count) return false;
        const XrLirInstructionView *step = &block->instructions[position++].view;
        if (step->op != XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED || step->bits != frontier || step->operands[0] != token ||
            step->operand_count != (previous ? 2u : 1u) || (previous && step->operands[1] != previous) ||
            !lir_cleanup_same_source(&step->source, &close->source)) return false;
        previous = step->result;
        frontier = role->frontier;
    }
    *at = position;
    *status = previous;
    return true;
}

static bool lir_directory_chain(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t owner, uint32_t frontier, const XrLirInstructionView *next, uint32_t edge) {
    const XrLirBlockData *block = &f->blocks[next->edges[edge].target - 1];
    uint32_t position = 0, previous = 0;
    if (block->cleanup || block->parameter_count != 1 ||
        !lir_directory_steps(m, owner, frontier, block, &position, &previous)) return false;
    if (edge && lir_directory_loop_result(m, f->result))
        while (position < block->instruction_count &&
               block->instructions[position].view.op == XR_LIR_ARRAY_CELL_DROP) ++position;
    if (position >= block->instruction_count) return false;
    const XrLirInstructionView *exit = &block->instructions[position++].view;
    if (exit->op != (edge ? XR_LIR_HOST_DIRECTORY_FAIL : XR_LIR_HOST_DIRECTORY_RETURN_GUARD) ||
        exit->operand_count != 2 || exit->operands[0] != block->parameters[0] ||
        exit->operands[1] != previous) return false;
    if (edge) return position == block->instruction_count && lir_cleanup_same_source(&exit->source, &next->source);
    if (position + 1 != block->instruction_count) return false;
    const XrLirInstructionView *ret = &block->instructions[position].view;
    return ret->op == XR_LIR_RET && ret->operands[0] == block->parameters[0] &&
        lir_cleanup_same_source(&ret->source, &exit->source);
}


/* Both successors share the same tag. Either the receiver retires the name
 * immediately, or the selected edge takes exactly that owner. */
static bool lir_directory_loop_receiver(const XrLirFunctionData *f, uint32_t frontier,
    const XrLirInstructionView *next) {
    uint32_t target = next->edges[0].target;
    const XrLirBlockData *block = &f->blocks[target - 1];
    bool forwards = block->instruction_count == 2;
    if (lir_cleanup_frontier(f, target) != frontier || block->cleanup->registration ||
        block->parameter_count != 1 || (!forwards && block->instruction_count != 3)) return false;
    const XrLirInstructionView *test = &block->instructions[0].view;
    const XrLirInstructionView *drop = &block->instructions[1].view;
    const XrLirInstructionView *branch = lir_terminator(f, target - 1);
    if (test->op != XR_LIR_NULLABLE_IS_SOME || test->operands[0] != block->parameters[0] ||
        (!forwards && (drop->op != XR_LIR_VALUE_DROP || drop->operands[0] != block->parameters[0])) ||
        branch->op != XR_LIR_CONDBR || branch->operands[0] != test->result) return false;
    for (uint32_t e = 0; e < branch->edge_count; ++e) {
        const XrLirEdgeView *edge = &branch->edges[e];
        if (lir_cleanup_frontier(f, edge->target) != frontier) return false;
        if (forwards) {
            if (edge->argument_count != 1 || edge->arguments[0] != block->parameters[0]) return false;
            continue;
        }
        for (uint32_t a = 0; a < edge->argument_count; ++a)
            if (!lir_cleanup_scalar(f->values[edge->arguments[a] - 1].type)) return false;
    }
    return true;
}

static bool lir_directory_array_return_tail(const XrLirFunctionData *f, const XrLirBlockData *block,
    uint32_t at, uint32_t cell) {
    uint32_t end = block->instruction_count - 1;
    const XrLirInstructionView *ret = &block->instructions[end].view;
    if (at >= end) return false;
    const XrLirInstructionView *read = NULL;
    const XrLirInstructionView *op = &block->instructions[at].view;
    if (op->op == XR_LIR_CELL_READ && op->type == XR_LIR_ARRAY &&
        f->values[op->operands[0] - 1].type == XR_LIR_ARRAY_CELL) {
        if (++at >= end) return false;
        read = op;
        op = &block->instructions[at].view;
    }
    if (ret->operands[0] != op->result ||
        (read ? read->operands[0] != cell || op->op != XR_LIR_NULLABLE_SOME || op->operands[0] != read->result :
            cell || op->op != XR_LIR_NULLABLE_NONE)) return false;
    for (++at; at < end; ++at)
        if (!lir_cleanup_retirement(block->instructions[at].view.op)) return false;
    return true;
}

static bool lir_directory_loop_exit(const XrLirModule *m, const XrLirFunctionData *f, const LirGraph *g,
    const uint8_t *names, uint32_t owner, uint32_t frontier, const XrLirBlockData *block, bool *scalar_frame) {
    if (block->cleanup->registration || block->instruction_count < 3) return false;
    uint32_t guard_index = block->instruction_count - 2;
    if (lir_directory_array_result(m, f->result)) {
        while (guard_index && block->instructions[guard_index].view.op != XR_LIR_HOST_DIRECTORY_RETURN_GUARD)
            --guard_index;
    }
    uint32_t start = guard_index;
    const XrLirInstructionView *guard = &block->instructions[guard_index].view;
    const XrLirInstructionView *ret = &block->instructions[block->instruction_count - 1].view;
    if (guard->op != XR_LIR_HOST_DIRECTORY_RETURN_GUARD ||
        !lir_cleanup_same_source(&guard->source, &ret->source)) return false;
    uint32_t cell = guard->operand_count == 2 ? guard->operands[0] : 0;
    if (lir_directory_array_result(m, f->result)) {
        if (!lir_directory_array_return_tail(f, block, guard_index + 1, cell)) return false;
    } else if (cell) return false;
    while (start && lir_cleanup_retirement(block->instructions[start - 1].view.op)) --start;
    uint32_t retired = start;
    for (uint32_t role = frontier; role;) {
        const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, role);
        if (!registration || !lir_cleanup_directory_close(&m->functions[role - 1])) return false;
        uint32_t steps = m->functions[role - 1].parameter_types[0] == XR_LIR_I64_REF ? 2u : 1u;
        if (start < steps) return false;
        start -= steps;
        role = registration->frontier;
    }
    uint32_t at = start, status = 0, remaining = frontier;
    return lir_directory_steps(m, owner, frontier, block, &at, &status) &&
        at == retired && status == guard->operands[guard->operand_count - 1] &&
        lir_cleanup_calls(m, f, g, names, owner, block, start, &remaining, false, scalar_frame, false) &&
        remaining == frontier;
}

static const XrLirInstructionView *lir_allocation_cleanup_print(const XrLirFunctionData *role) {
    if (!role->cleanup_owner || role->has_cleanups || role->error || role->result != XR_LIR_UNIT ||
        role->block_count != 1 || !role->blocks || role->parameter_count > 1 ||
        (role->parameter_count && (!role->parameters || !role->parameter_types))) return NULL;
    const XrLirBlockData *body = &role->blocks[0];
    if (!body->instructions || body->instruction_count < 2 || body->instruction_count > 3) return NULL;
    const XrLirInstructionView *print = &body->instructions[body->instruction_count - 2].view;
    const XrLirInstructionView *ret = &body->instructions[body->instruction_count - 1].view;
    if (ret->op != XR_LIR_RET || ret->operand_count || print->op != XR_LIR_PRINT ||
        print->operand_count != 1 || !print->operands || !print->operands[0] ||
        print->operands[0] > role->value_count || role->values[print->operands[0] - 1].type != XR_LIR_I64) return NULL;
    return print;
}

static bool lir_allocation_cleanup_chain(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t owner, uint32_t frontier, const XrLirInstructionView *allocation, bool directory) {
    const XrLirBlockData *block = &f->blocks[allocation->edges[1].target - 1];
    if (block->cleanup || block->parameter_count != 1) return false;
    uint32_t position = 0, close = 0;
    if (directory) {
        if (!lir_directory_steps(m, owner, frontier, block, &position, &close)) return false;
        frontier = 0;
    }
    while (frontier) {
        const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, frontier);
        if (!registration || (registration->capture_count && !registration->captures)) return false;
        const XrLirFunctionData *role = &m->functions[frontier - 1];
        if (registration->capture_count != role->parameter_count) return false;
        const XrLirInstructionView *print = lir_allocation_cleanup_print(role);
        if (!print) return false;
        uint32_t input = registration->capture_count ? registration->captures[0] : 0;
        const XrLirBlockData *body = &role->blocks[0];
        if (body->instruction_count == 3) {
            const XrLirInstructionView *original = &body->instructions[0].view;
            if (position >= block->instruction_count || original->result != print->operands[0] ||
                original->type != XR_LIR_I64) return false;
            const XrLirInstructionView *copy = &block->instructions[position++].view;
            if (copy->op != original->op || copy->type != XR_LIR_I64 ||
                !lir_cleanup_same_source(&copy->source, &original->source)) return false;
            if (original->op == XR_LIR_CONST) {
                if (input || copy->bits != original->bits) return false;
            } else if (original->op == XR_LIR_CELL_READ) {
                if (!input || role->parameter_types[0] != XR_LIR_I64_REF || original->operand_count != 1 ||
                    !original->operands || original->operands[0] != role->parameters[0] ||
                    !copy->operands || copy->operands[0] != input) return false;
            } else return false;
            input = copy->result;
        } else if (!input || role->parameter_types[0] != XR_LIR_I64 ||
            print->operands[0] != role->parameters[0]) return false;
        if (!input || position >= block->instruction_count) return false;
        const XrLirInstructionView *copy = &block->instructions[position++].view;
        if (copy->op != XR_LIR_PRINT || copy->operand_count != 1 || copy->operands[0] != input ||
            !lir_cleanup_same_source(&copy->source, &print->source)) return false;
        frontier = registration->frontier;
    }
    if (position + 1 != block->instruction_count) return false;
    const XrLirInstructionView *exit = &block->instructions[position].view;
    return exit->op == XR_LIR_MANAGED_FAILURE && exit->operands[0] == block->parameters[0] &&
        exit->operand_count == (directory ? 2u : 1u) && (!directory || exit->operands[1] == close) &&
        lir_cleanup_same_source(&exit->source, &allocation->source);
}

/* The cleanup suffix owns no slot before allocation. Non-scalar values
 * must be supplied on the normal edge or be defined after its receiver. */
static bool lir_allocation_cleanup_frame(const XrLirModule *m, const XrLirFunctionData *f, const LirGraph *g,
    const XrLirInstructionView *allocation, bool directory) {
    uint32_t normal = f->blocks[allocation->edges[0].target - 1].parameters[0];
    uint32_t status = f->blocks[allocation->edges[1].target - 1].parameters[0];
    if (f->error || f->cleanup_owner || f->closure.callable) return false;
    for (uint32_t i = 0; i < f->value_count; ++i) {
        const XrLirValueData *value = &f->values[i];
        if (lir_cleanup_scalar(value->type) || i + 1 == normal || i + 1 == status) continue;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, i + 1);
        if (value->type == XR_LIR_I64_CELL && definition && definition->op == XR_LIR_CELL_NEW) continue;
        if ((directory || value->type == XR_LIR_ARRAY || value->type == XR_LIR_ARRAY_CELL) &&
            value->block && lir_dominates_use(f, g, normal, value->block - 1, value->instruction)) continue;
        if (directory && (xr_lir_class_payload(m, value->type, NULL) ||
            (lir_directory_array_result(m, f->result) && lir_directory_absent_result(f, value, definition)) ||
            (value->type == XR_LIR_U64 && value->block == allocation->edges[1].target &&
             definition && definition->op == XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED))) continue;
        return false;
    }
    return true;
}

static const XrLirInstructionView *lir_directory_push_status(const XrLirFunctionData *f,
    const XrLirInstructionView *branch) {
    if (branch->op != XR_LIR_CONDBR) return NULL;
    const XrLirInstructionView *compare = xr_lir_internal_value_definition(f,branch->operands[0]);
    if (!compare || compare->op != XR_LIR_ICMP || compare->predicate != XR_LIR_EQ) return NULL;
    const XrLirInstructionView *push = xr_lir_internal_value_definition(f,compare->operands[0]);
    return push && push->op == XR_LIR_CHECKED_ARRAY_PUSH ? push : NULL;
}

static bool lir_directory_push_exit(const XrLirModule *m, const XrLirFunctionData *f,
    const LirGraph *g, const uint8_t *names, uint32_t owner, uint32_t from, uint32_t b,
    const XrLirInstructionView *push, bool *scalar_frame) {
    const XrLirBlockData *block = &f->blocks[b];
    const XrLirInstructionView *branch = lir_terminator(f,b);
    uint32_t instruction = f->values[push->result - 1].instruction;
    if (!from || block->cleanup->registration || f->values[push->result - 1].block != b + 1 ||
        !instruction || instruction + 3 >= block->instruction_count) return false;
    const XrLirInstructionView *unwrap = xr_lir_internal_value_definition(f,push->operands[1]);
    if (!unwrap || unwrap->op != XR_LIR_NULLABLE_UNWRAP ||
        !lir_directory_nopanic_name(m,f,names,b,unwrap)) return false;
    const XrLirInstructionView *zero = &block->instructions[block->instruction_count - 3].view;
    const XrLirInstructionView *compare = &block->instructions[block->instruction_count - 2].view;
    if (zero->op != XR_LIR_CONST || zero->type != XR_LIR_U64 || zero->bits ||
        compare->op != XR_LIR_ICMP || compare->result != branch->operands[0] ||
        compare->operands[1] != zero->result ||
        !lir_cleanup_same_source(&push->source,&branch->source)) return false;
    for (uint32_t i = instruction + 1; i + 3 < block->instruction_count; ++i)
        if (!lir_cleanup_retirement(block->instructions[i].view.op)) return false;
    uint32_t remaining = from;
    if (!lir_cleanup_calls(m,f,g,names,owner,block,instruction,&remaining,false,scalar_frame,false) ||
        remaining != from || lir_cleanup_frontier(f,branch->edges[0].target) != from) return false;
    uint32_t target = branch->edges[1].target - 1;
    const XrLirBlockData *failure = &f->blocks[target];
    uint32_t at = 0, close = 0;
    if (failure->cleanup || failure->parameter_count || !lir_cleanup_one_predecessor(g,target) ||
        !lir_directory_steps(m,owner,from,failure,&at,&close) || at + 2 != failure->instruction_count)
        return false;
    const XrLirInstructionView *drop = &failure->instructions[at].view;
    const XrLirInstructionView *report = &failure->instructions[at + 1].view;
    return drop->op == XR_LIR_ARRAY_CELL_DROP && drop->operands[0] == push->operands[0] &&
        report->op == XR_LIR_MANAGED_FAILURE && report->operand_count == 2 &&
        report->operands[0] == push->result && report->operands[1] == close &&
        lir_cleanup_same_source(&push->source,&report->source);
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

/* Scope settlement replaces its empty synthetic cleanup. The two
 * registered physical pipe closes still run in lexical order. */
static uint32_t lir_scope_pipe_chain(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t owner, uint32_t role) {
    if (!lir_task_scope_frontier(m,f,owner,role)) return 0;
    const XrLirCleanupBlock *group = lir_cleanup_registration(m,owner,role);
    const XrLirFunctionData *action = &m->functions[role - 1];
    if (group->capture_count || action->parameter_count || action->block_count != 1 ||
        action->blocks[0].instruction_count != 1 || lir_terminator(action,0)->op != XR_LIR_RET)
        return 0;
    uint32_t pipe = group->frontier;
    for (uint32_t count = 0; count < 2; ++count) {
        const XrLirCleanupBlock *registration = lir_cleanup_registration(m,owner,pipe);
        if (!registration || f->recovered != m->functions[pipe - 1].recovered ||
            !xr_lir_internal_pipe_closer(&m->functions[pipe - 1])) return 0;
        pipe = registration->frontier;
    }
    return pipe ? 0 : group->frontier;
}

/* Report the required preparation for the one failing predecessor. */
static bool lir_scope_pipe_origin(const XrLirFunctionData *f, const LirGraph *g, uint32_t block,
    uint32_t role, uint32_t group, XrLirOp *before, bool *checked) {
    uint32_t predecessor = g->predecessors[g->offsets[block]];
    const XrLirBlockData *check = &f->blocks[predecessor];
    const XrLirInstructionView *branch = lir_terminator(f,predecessor);
    if (lir_cleanup_frontier(f,predecessor + 1) != role ||
        !lir_cleanup_same_source(&branch->source,&lir_terminator(f,block)->source)) return false;
    *checked = branch->op == XR_LIR_SCOPE_AWAIT_RESULT || branch->op == XR_LIR_CHECKED_PROCESS_WAIT;
    if (*checked) {
        if (branch->edges[1].target != block + 1 || !f->blocks[block].parameter_count ||
            (branch->op == XR_LIR_SCOPE_AWAIT_RESULT && branch->operands[0] != group)) return false;
        *before = branch->op == XR_LIR_SCOPE_AWAIT_RESULT ? XR_LIR_SCOPE_DRAIN_SUBMIT : XR_LIR_SCOPE_DRAIN_PENDING;
        return true;
    }
    if (branch->op != XR_LIR_CONDBR || branch->edges[0].target != block + 1 ||
        branch->edges[1].target == block + 1 || check->instruction_count < 2) return false;
    const XrLirInstructionView *probe = &check->instructions[check->instruction_count - 2].view;
    XrLirOp raise = lir_cleanup_guard_raise(probe->op,true);
    if ((raise != XR_LIR_SCOPE_RAISE_OPEN && raise != XR_LIR_SCOPE_RAISE_DRAINED) ||
        branch->operands[0] != probe->result ||
        (probe->op != XR_LIR_SLEEP_GUARD && probe->operands[0] != group) ||
        !lir_cleanup_same_source(&probe->source,&branch->source)) return false;
    if (probe->op == XR_LIR_SCOPE_OPEN_FAILED) *before = XR_LIR_SCOPE_OPEN_STATUS;
    else if (probe->op == XR_LIR_SLEEP_GUARD) *before = XR_LIR_SCOPE_DRAIN_SLEEP;
    else if (probe->op != XR_LIR_SCOPE_JOIN_CHECK) *before = XR_LIR_SCOPE_DRAIN_SUBMIT;
    return true;
}

static bool lir_scope_pipe_failure(const XrLirModule *m, const XrLirFunctionData *f, const LirGraph *g,
    uint32_t owner, uint32_t block, uint32_t role, uint32_t pipe) {
    const XrLirBlockData *body = &f->blocks[block];
    const XrLirInstructionView *term = lir_terminator(f,block);
    if (!pipe || f->cleanup_owner || !lir_cleanup_one_predecessor(g,block) || body->instruction_count < 4)
        return false;
    uint32_t registration = m->functions[role - 1].cleanup_registration;
    const XrLirInstructionView *registered = lir_terminator(f,registration - 1);
    uint32_t group = f->blocks[registered->edges[0].target - 1].instructions[0].view.result;
    uint32_t at = 0, open_status = 0;
    XrLirOp before = XR_LIR_OP_INVALID;
    bool checked;
    if (!lir_scope_pipe_origin(f,g,block,role,group,&before,&checked)) return false;
    if (before != XR_LIR_OP_INVALID) {
        const XrLirInstructionView *prepare = &body->instructions[at++].view;
        if (prepare->op != before || prepare->operands[0] != group ||
            !lir_cleanup_same_source(&prepare->source,&term->source)) return false;
        if (before == XR_LIR_SCOPE_OPEN_STATUS) open_status = prepare->result;
    }
    const XrLirInstructionView *capture = &body->instructions[at++].view;
    if (capture->op != (open_status ? XR_LIR_SCOPE_CAPTURE_OPEN : XR_LIR_SCOPE_CAPTURE_DRAINED) ||
        capture->operands[0] != group || (open_status && capture->operands[1] != open_status) ||
        !lir_cleanup_same_source(&capture->source,&term->source)) return false;
    if (body->instruction_count - at < 3) return false;
    while (pipe) {
        const XrLirInstructionView *close = &body->instructions[at++].view;
        const XrLirCleanupBlock *cleanup = lir_cleanup_registration(m,owner,pipe);
        if (close->op != XR_LIR_CALL || close->callee != pipe ||
            close->operand_count != cleanup->capture_count) return false;
        for (uint32_t a = 0; a < close->operand_count; ++a)
            if (close->operands[a] != cleanup->captures[a]) return false;
        pipe = cleanup->frontier;
    }
    for (; at + 1 < body->instruction_count; ++at) {
        const XrLirInstructionView *retire = &body->instructions[at].view;
        if (!lir_cleanup_retirement(retire->op) || retire->op == XR_LIR_TASK_RELEASE) return false;
        for (uint32_t a = 0; checked && a < retire->operand_count; ++a)
            if (retire->operands[a] == body->parameters[0]) return false;
    }
    return true;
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
        if (value->type != XR_LIR_I64_CELL) return false;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v + 1);
        if (!definition || definition->op != XR_LIR_CELL_NEW) return false;
    }
    return true;
}

static bool lir_cleanup_landed_paths(const XrLirModule *, const XrLirFunctionData *, uint32_t, const LirGraph *,
    const uint8_t *, const uint8_t *, bool, bool);
static bool lir_cleanup_verified_paths(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t owner, const LirGraph *g, const uint8_t *names) {
    if (!f->has_cleanups && !f->cleanup_owner && !f->test_deadline_guarded) return true;
    if (f->test_deadline_guarded &&
        (!lir_test_deadline_paths(f, g) || !lir_test_deadline_scalar_prefix(f, g))) return false;
    if (lir_cleanup_frontier(f, f->entry)) return false;
    const XrLirInstructionView *entry = &f->blocks[f->entry - 1].instructions[0].view;
    bool directory = entry->op == XR_LIR_HOST_DIRECTORY_FRAME;
    bool directory_loop = directory && lir_directory_loop_result(m, f->result);
    if (directory && !lir_directory_frame(m, f, g, names)) return false;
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
            const XrLirBlockData *next = &f->blocks[target];
            if (landing[target] || (next->instruction_count && next->instructions[0].view.op == XR_LIR_PANIC_TAKE))
                continue;
            landing[target] = 1;
            queue[queued++] = target;
        }
    }
    xr_free(queue);
    if (valid) valid = lir_cleanup_landed_paths(m, f, owner, g, names, landing, directory, directory_loop);
    xr_free(landing);
    return valid;
}

static bool lir_cleanup_landed_paths(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t owner, const LirGraph *g, const uint8_t *names, const uint8_t *landing, bool directory,
    bool directory_loop) {
    const XrLirInstructionView *entry = &f->blocks[f->entry - 1].instructions[0].view;
    bool frame_source = false, scalar_frame = false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        const XrLirCleanupBlock *meta = block->cleanup;
        const XrLirInstructionView *term = lir_terminator(f, b);
        if ((directory && (lir_directory_predecessor(f, g, b, 0) || lir_directory_predecessor(f, g, b, 1))) ||
            (directory_loop && lir_checked_predecessor(f, g, b, 1, XR_LIR_CHECKED_EMPTY_ARRAY)))
            continue;
        if (directory_loop && term->op == XR_LIR_MANAGED_FAILURE && lir_cleanup_one_predecessor(g,b)) {
            const XrLirInstructionView *origin = lir_terminator(f,g->predecessors[g->offsets[b]]);
            if (lir_directory_push_status(f,origin) && origin->edges[1].target == b + 1) continue;
        }
        uint32_t from = meta ? meta->frontier : 0, remaining = from;
        if (from && !lir_cleanup_registration(m, owner, from)) return false;
        bool scoped = lir_task_scope_frontier(m, f, owner, from);
        uint32_t pipe_chain = scoped ? lir_scope_pipe_chain(m,f,owner,from) : 0;
        uint32_t scope_pipe = f->recovered ? 0 : pipe_chain;
        if (term->op == XR_LIR_SCOPE_PROPAGATE_PENDING) {
            if (!lir_scope_pipe_failure(m,f,g,owner,b,from,scope_pipe)) return false;
            continue;
        }
        bool scope_raise = term->op == XR_LIR_SCOPE_RAISE_DRAINED;
        bool scope_open_failure = term->op == XR_LIR_SCOPE_RAISE_OPEN;
        const XrLirInstructionView *first = &block->instructions[0].view;
        bool timer_drain = first->op == XR_LIR_SCOPE_DRAIN_SLEEP;
        bool submit_drain = first->op == XR_LIR_SCOPE_DRAIN_SUBMIT;
        bool process_drain = first->op == XR_LIR_SCOPE_DRAIN_PENDING;
        bool drains = timer_drain || submit_drain || process_drain;
        if (process_drain && (!f->recovered || !pipe_chain || !xr_lir_failure_landed(term))) return false;
        if (scope_open_failure != (first->op == XR_LIR_SCOPE_OPEN_STATUS) ||
            (scope_open_failure && (first->operands[0] != term->operands[0] || first->result != term->operands[1] ||
                !lir_cleanup_same_source(&first->source,&term->source)))) return false;
        if ((scope_raise && !scoped) || (drains && (!scope_raise || first->operands[0] != term->operands[0] ||
            !lir_cleanup_same_source(&first->source, &term->source)))) return false;
        if (first->op == XR_LIR_SCOPE_FINISH_OK && (!scoped || !lir_cleanup_one_predecessor(g,b))) return false;
        for (uint32_t i = 0; i + 1 < block->instruction_count; ++i) {
            const XrLirInstructionView *probe = &block->instructions[i].view;
            if ((i && probe->op == XR_LIR_SCOPE_DRAIN_PENDING) || probe->op == XR_LIR_SCOPE_CAPTURE_OPEN ||
                probe->op == XR_LIR_SCOPE_CAPTURE_DRAINED) return false;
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
            if (scope_pipe && (raise == XR_LIR_SCOPE_RAISE_OPEN || raise == XR_LIR_SCOPE_RAISE_DRAINED))
                raise = XR_LIR_SCOPE_PROPAGATE_PENDING;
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
            bool capture_failure = branch->op == XR_LIR_SCOPE_AWAIT_RESULT;
            bool process_failure = branch->op == XR_LIR_CHECKED_PROCESS_WAIT;
            if (check->instruction_count < 2 && !capture_failure && !process_failure) return false;
            const XrLirInstructionView *probe = capture_failure || process_failure ? branch :
                &check->instructions[check->instruction_count - 2].view;
            if (process_drain != process_failure) return false;
            if (capture_failure) {
                if (!scope_raise || !submit_drain || branch->edges[1].target != b + 1 ||
                    branch->operands[0] != term->operands[0] ||
                    !lir_cleanup_same_source(&branch->source,&term->source)) return false;
            } else if (process_failure) {
                uint32_t registration = m->functions[from - 1].cleanup_registration;
                const XrLirInstructionView *registered = lir_terminator(f, registration - 1);
                uint32_t group = f->blocks[registered->edges[0].target - 1].instructions[0].view.result;
                if (!scope_raise || branch->edges[1].target != b + 1 || term->operands[0] != group ||
                    !lir_cleanup_same_source(&branch->source, &term->source)) return false;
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
                    capture_failure) ||
                (!timer_drain && !process_drain && term->operands[0] != probe->operands[0]))) return false;
            if (!lir_cleanup_same_source(&branch->source, &probe->source)) return false;
            for (uint32_t i = drains || scope_open_failure; i + 1 < block->instruction_count; ++i) {
                const XrLirInstructionView *op = &block->instructions[i].view;
                if (capture_failure || process_failure)
                    for (uint32_t a = 0; a < op->operand_count; ++a)
                        if (op->operands[a] == block->parameters[0]) return false;
                if (op->op == XR_LIR_TASK_RELEASE || (!lir_cleanup_retirement(op->op) &&
                    !(op->op == XR_LIR_CALL && m->functions[op->callee - 1].cleanup_owner == owner)))
                    return false;
            }
        }
        const XrLirInstructionView *push = lir_directory_push_status(f,term);
        if (push) {
            if (!directory_loop || !lir_directory_push_exit(m,f,g,names,owner,from,b,push,&scalar_frame))
                return false;
            continue;
        }
        if (directory_loop && from && term->op == XR_LIR_RET) {
            if (!lir_directory_loop_exit(m, f, g, names, owner, from, block, &scalar_frame)) return false;
            continue;
        }
        /* A callback is already unwinding its owner's frontier and must
         * complete normally even when it registers its own cleanup. */
        if (f->cleanup_owner && (term->op == XR_LIR_INVOKE || term->op == XR_LIR_PANIC_ERROR))
            return false;
        /* Outside every recovery boundary a panic ends the program before any
         * cleanup runs, so it needs no landing. */
        bool guarded_arithmetic = from && !f->fast && lir_cleanup_arithmetic_code(block->instructions[0].view.op) &&
            !lir_cleanup_landed_point(block, 0);
        if (guarded_arithmetic && !lir_cleanup_arithmetic_pair(f, g, b, from)) return false;
        if (term->op == XR_LIR_ARITHMETIC_PANIC) {
            if (!scalar_frame) scalar_frame = lir_cleanup_scalar_frame(f);
            if (!scalar_frame || !lir_cleanup_arithmetic_landing(m, f, g, b, from)) return false;
        }
        if (!lir_cleanup_calls(m, f, g, names, owner, block, block->instruction_count - 1,
                &remaining, guarded_arithmetic, &scalar_frame, landing[b] != 0)) return false;
        if (meta && meta->registration) {
            uint32_t target = meta->registration;
            if (lir_cleanup_registration(m, owner, target) != meta || target == from ||
                remaining != from || term->op != XR_LIR_BR ||
                !lir_cleanup_captures(m, f, g, b, meta, &m->functions[target - 1])) return false;
            remaining = target;
        }
        if (term->op == XR_LIR_HOST_DIRECTORY_NEXT_CHECKED) {
            bool matching_source = lir_cleanup_same_source(&entry->source, &term->source);
            if (!directory || !from || remaining != from ||
                (directory_loop && (frame_source || !matching_source)) ||
                !lir_cleanup_one_predecessor(g, term->edges[0].target - 1) ||
                !lir_cleanup_one_predecessor(g, term->edges[1].target - 1) ||
                !(directory_loop ? lir_directory_loop_receiver(f, from, term) :
                    lir_directory_chain(m, f, owner, from, term, 0)) ||
                !lir_directory_chain(m, f, owner, from, term, 1))
                return false;
            frame_source |= matching_source;
            continue;
        }
        if (xr_lir_checked_managed(term->op)) {
            if (term->op == XR_LIR_CHECKED_CAPTURE_NEW || term->op == XR_LIR_CHECKED_CAPTURE_BYTE ||
                term->op == XR_LIR_CHECKED_CAPTURE_PUSH || term->op == XR_LIR_CHECKED_CAPTURE_EMPTY) {
                const bool exec_result = term->op == XR_LIR_CHECKED_CAPTURE_NEW && xr_lir_exec_result_class(m, term->type);
                const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, from);
                if (!registration || !lir_cleanup_pipe_closer(&m->functions[from - 1])) return false;
                if (exec_result) {
                    uint32_t outer = registration->frontier;
                    registration = lir_cleanup_registration(m, owner, outer);
                    const XrLirInstructionView *some = &f->blocks[term->edges[0].target - 1].instructions[0].view;
                    if (!registration || !lir_cleanup_pipe_closer(&m->functions[outer - 1]) ||
                        !lir_cleanup_capture_some(m, f, g, term->edges[0].target - 1, some)) return false;
                }
                if (registration->frontier) return false;
                if (term->op == XR_LIR_CHECKED_CAPTURE_PUSH) {
                    const XrLirInstructionView *binding = xr_lir_internal_value_definition(f, term->operands[0]);
                    if (!binding || binding->op != XR_LIR_CELL_NEW) return false;
                }
            }
            if (term->op == XR_LIR_CHECKED_PROCESS_WAIT && f->recovered) {
                if (!pipe_chain || f->blocks[term->edges[1].target - 1].instructions[0].view.op !=
                    XR_LIR_SCOPE_DRAIN_PENDING) return false;
            } else if (term->op == XR_LIR_CHECKED_PROCESS_WAIT) {
                for (uint32_t capture = scoped ? scope_pipe : from; capture;) {
                    const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, capture);
                    if (!registration || !lir_cleanup_pipe_closer(&m->functions[capture - 1])) return false;
                    capture = registration->frontier;
                }
                if (scoped && !scope_pipe) return false;
            }
            if (term->op == XR_LIR_CHECKED_PIPE_READ) {
                const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, from);
                const XrLirInstructionView *token = xr_lir_internal_value_definition(f, term->operands[0]);
                if (!registration || registration->frontier || !lir_cleanup_pipe_closer(&m->functions[from - 1]) ||
                    block->instruction_count < 2 || token != &block->instructions[block->instruction_count - 2].view ||
                    token->op != XR_LIR_CLASS_FIELD || token->bits ||
                    !xr_lir_sys_pipe_class(m, f->values[token->operands[0] - 1].type)) return false;
                /* The published module capability is supplied by the caller;
                 * only explicit guest arguments participate in this guard. */
                uint32_t arguments = xr_lir_worker_arguments(f->parameter_count, f->parameter_types);
                for (uint32_t p = 0; p < arguments; ++p)
                    if (f->parameter_types[p] != XR_LIR_I64) return false;
            }
            if (term->op == XR_LIR_CHECKED_STRING_RECV) {
                const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, from);
                if (!registration || registration->frontier ||
                    !lir_cleanup_channel_closer(&m->functions[from - 1])) return false;
            }
            if ((term->op == XR_LIR_CHECKED_CLASS_ARRAY_PUSH || term->op == XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64 ||
                 term->op == XR_LIR_CHECKED_DIRECT_CALL || term->op == XR_LIR_CHECKED_NULLABLE_I64_UNWRAP) &&
                !lir_class_release_chain(m, owner, from, false))
                return false;
            if (!from || remaining != from ||
                !lir_cleanup_one_predecessor(g, term->edges[0].target - 1) ||
                !lir_cleanup_one_predecessor(g, term->edges[1].target - 1) ||
                lir_cleanup_frontier(f, term->edges[0].target) != from ||
                lir_cleanup_frontier(f, term->edges[1].target) != from ||
                lir_terminator(f, term->edges[1].target - 1)->op !=
                    (scope_pipe && (term->op == XR_LIR_SCOPE_AWAIT_RESULT || term->op == XR_LIR_CHECKED_PROCESS_WAIT) ?
                     XR_LIR_SCOPE_PROPAGATE_PENDING : term->op == XR_LIR_SCOPE_AWAIT_RESULT ||
                     (term->op == XR_LIR_CHECKED_PROCESS_WAIT && f->recovered) ?
                     XR_LIR_SCOPE_RAISE_DRAINED : XR_LIR_MANAGED_FAILURE)) return false;
            continue;
        }
        if (term->op == XR_LIR_CHECKED_EMPTY_ARRAY) {
            if (!from || remaining != from ||
                !lir_cleanup_one_predecessor(g, term->edges[0].target - 1) ||
                !lir_cleanup_one_predecessor(g, term->edges[1].target - 1) ||
                lir_cleanup_frontier(f, term->edges[0].target) != from ||
                !lir_allocation_cleanup_frame(m, f, g, term, directory_loop) ||
                !lir_allocation_cleanup_chain(m, f, owner, from, term, directory_loop)) return false;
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
                    if (xr_lir_pending_cleanup_failure(origin->op)) {
                        for (uint32_t a = 0; a < instruction->operand_count; ++a)
                            if (instruction->operands[a] == block->parameters[0]) return false;
                    }
                    if (!lir_cleanup_retirement(instruction->op) &&
                        !(instruction->op == XR_LIR_CALL && m->functions[instruction->callee - 1].cleanup_owner == owner))
                        return false;
                }
            } else if (origin->op != XR_LIR_CHECKED_EMPTY_ARRAY) return false;
            continue;
        }
        if (term->op == XR_LIR_HOST_DIRECTORY_FAIL) return false;
        if (from || f->cleanup_owner) {
            if (term->op == XR_LIR_INVOKE) {
                if (!from || !lir_cleanup_invoke_shape(m, f, term, from, g, owner)) return false;
            } else if (term->op != XR_LIR_BR && term->op != XR_LIR_CONDBR && term->op != XR_LIR_SCOPE_JOIN &&
                !(f->cleanup_owner && !from && (term->op == XR_LIR_TASK_AWAIT || term->op == XR_LIR_TASK_WAIT_RESULT)) &&
                /* A landed await's own landing runs the frontier's cleanup. */
                !xr_lir_await_landed(term) && !(f->recovered && xr_lir_await_error(term) &&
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
        if (!term->edge_count && remaining && !(f->fast && term->op == XR_LIR_PANIC_ERROR)) return false;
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
    return !directory || frame_source;
}

static bool lir_cleanup_paths(const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t owner, const LirGraph *g) {
    memset(g->next, 0, (size_t)g->count * sizeof(*g->next));
    bool directory_loop = f->has_cleanups && lir_directory_loop_result(m, f->result) &&
        f->blocks[f->entry - 1].instructions[0].view.op == XR_LIR_HOST_DIRECTORY_FRAME;
    if (!directory_loop) return lir_cleanup_verified_paths(m, f, owner, g, NULL);
    uint8_t *names = xr_calloc(f->value_count, sizeof(*names));
    if (!names) return false;
    lir_directory_name_facts(f, g, names);
    bool valid = lir_cleanup_verified_paths(m, f, owner, g, names);
    xr_free(names);
    return valid;
}

/* Whether `test` compares `value` with the constant zero, and so which branch
 * edge leaves the comparison only when `value` is nonzero. */
static bool lir_cleanup_zero_compare(const XrLirFunctionData *f, uint32_t test, uint32_t value, uint32_t *nonzero) {
    const XrLirInstructionView *compare = xr_lir_internal_value_definition(f, test);
    if (!compare || compare->op != XR_LIR_ICMP || compare->operand_count != 2 ||
        (compare->predicate != XR_LIR_EQ && compare->predicate != XR_LIR_NE) ||
        f->values[value - 1].type != XR_LIR_I64) return false;
    uint32_t other = compare->operands[0] == value ? compare->operands[1] :
        compare->operands[1] == value ? compare->operands[0] : value;
    const XrLirInstructionView *zero = xr_lir_internal_value_definition(f, other);
    if (other == value || !zero || zero->op != XR_LIR_CONST || zero->type != XR_LIR_I64 || zero->bits) return false;
    *nonzero = compare->predicate == XR_LIR_EQ ? 1u : 0u;
    return true;
}

/* A divisor is nonzero when it is a nonzero constant, or when the division's
 * block is reached only through the nonzero edge of a branch that compares it
 * with zero. A block with one entry is dominated by its sole predecessor, so
 * the walk follows single-entry blocks back to such a branch. `block` is a
 * 1-based block id. */
static bool lir_cleanup_nonzero(const XrLirFunctionData *f, uint32_t block, uint32_t value) {
    if (!value || value > f->value_count) return false;
    const XrLirInstructionView *constant = xr_lir_internal_value_definition(f, value);
    if (constant && constant->op == XR_LIR_CONST && constant->type == XR_LIR_I64 && constant->bits) return true;
    for (uint32_t step = 0; step < f->block_count && block != f->entry; ++step) {
        uint32_t from = 0, edge = 0, entries = 0;
        for (uint32_t b = 0; b < f->block_count && entries < 2; ++b) {
            const XrLirInstructionView *term = lir_terminator(f, b);
            for (uint32_t e = 0; e < term->edge_count; ++e)
                if (term->edges[e].target == block) { from = b + 1; edge = e; ++entries; }
        }
        if (entries != 1) return false;
        const XrLirInstructionView *term = lir_terminator(f, from - 1);
        uint32_t nonzero = 0;
        if (term->op == XR_LIR_CONDBR && term->edges[0].target != term->edges[1].target &&
            lir_cleanup_zero_compare(f, term->operands[0], value, &nonzero) && nonzero == edge) return true;
        block = from;
    }
    return false;
}

/* A task operation can return a panic or cancellation even when its result
 * has no business-error alternative. Only a final cleanup on a normal exit
 * may currently propagate that outcome directly to its caller. */
static bool lir_cleanup_may_fail_task(const XrLirFunctionData *body) {
    if (!body->cleanup_owner) return false;
    for (uint32_t b = 0; b < body->block_count; ++b)
        for (uint32_t i = 0; i < body->blocks[b].instruction_count; ++i) {
            XrLirOp op = body->blocks[b].instructions[i].view.op;
            if (op == XR_LIR_GO || op == XR_LIR_TASK_AWAIT || op == XR_LIR_TASK_WAIT_RESULT ||
                (op == XR_LIR_SLEEP && !body->blocks[b].instructions[i].view.operand_count) ||
                op == XR_LIR_TASK_AWAIT_DISCARD_GUARD || op == XR_LIR_THREAD_JOIN || xr_lir_task_timeout(op)) return true;
        }
    return false;
}

/* Called after every function's instructions, registrations and whole CFG
 * have been verified. A direct leaf can call its own proved cleanups and the
 * scalar and String output sinks, and divide by a proved nonzero divisor. The
 * entire body must exclude other operations that can panic, including before
 * its own registrations. */
static bool lir_cleanup_direct_leaf(const XrLirModule *m, uint32_t function, const uint8_t *task_roles) {
    const XrLirFunctionData *f = &m->functions[function - 1];
    if (f->kind != XR_LIR_FUNCTION_DEFINITION || !f->error || f->closure.callable) return false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *body = &f->blocks[b];
        const XrLirInstructionView *term = lir_terminator(f, b);
        if (term->op != XR_LIR_BR && term->op != XR_LIR_CONDBR && !xr_lir_function_exit(term->op))
            return false;
        for (uint32_t n = 0; n + 1 < body->instruction_count; ++n) {
            const XrLirInstructionView *op = &body->instructions[n].view;
            if (op->op == XR_LIR_CALL && m->functions[op->callee - 1].cleanup_owner == function) {
                if (task_roles && task_roles[op->callee - 1]) return false;
                continue;
            }
            /* A division whose divisor is proved nonzero cannot fault. */
            if (lir_cleanup_arithmetic_code(op->op) && op->type == XR_LIR_I64 &&
                lir_cleanup_nonzero(f, b + 1, op->operands[1])) continue;
            if (!lir_cleanup_nopanic(m, f, op)) return false;
        }
    }
    return true;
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

static XrLirStatus lir_cleanup_ordinary_calls(const XrLirModule *m, XrLirDiagnostic *d) {
    LirCleanupCallProof *proofs = NULL;
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t n = 0; n < m->function_count && status == XR_LIR_OK; ++n) {
        const XrLirFunctionData *f = &m->functions[n];
        bool masked = f->cleanup_owner != 0;
        /* Outside every recovery boundary a callee's panic ends the program
         * before any cleanup runs. */
        if (!masked && (!f->has_cleanups || f->fast)) continue;
        for (uint32_t b = 0; b < f->block_count && status == XR_LIR_OK; ++b) {
            if (!masked && (!lir_cleanup_frontier(f, b + 1) ||
                lir_transparent_frontier(m, n + 1, lir_cleanup_frontier(f, b + 1)))) continue;
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i + 1 < block->instruction_count; ++i) {
                const XrLirInstructionView *op = &block->instructions[i].view;
                if (op->op != XR_LIR_CALL || (!masked && lir_cleanup_landed_point(block, i))) continue;
                const XrLirFunctionData *target = &m->functions[op->callee - 1];
                if (target->kind != XR_LIR_FUNCTION_DEFINITION || target->cleanup_owner) continue;
                /* A recovered callback propagates its marked call's failure
                 * to the exit that ran it. That exit arbitrates replacement
                 * or double fault and still owns the cancellation mask. */
                if (masked && f->recovered && target->recovered && lir_cleanup_landed_point(block, i)) continue;
                if (!proofs) proofs = xr_calloc(m->function_count, sizeof(*proofs));
                if (!proofs) status = lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "cleanup call proof allocation failed");
                else if (!lir_cleanup_ordinary_safe(m, op->callee, masked, true, proofs))
                    status = xr_lir_internal_error(d, "ordinary call with active cleanup needs a panic-free body", n + 1,
                        b + 1, i + 1, &op->source);
                if (status != XR_LIR_OK) break;
            }
        }
    }
    xr_free(proofs);
    return status;
}

static bool lir_exec_spawn_intrinsic(const XrLirModule *m, uint32_t id) {
    const XrLirArrayIntrinsic *array = xr_lir_internal_array_intrinsic(m, id);
    if (array && array->operation == XR_LIR_ARRAY_OP_NEW && array->result_element == XR_LIR_STRING) return true;
    for (uint32_t i = 0; i < m->intrinsic_count; ++i) {
        const XrLirIntrinsic *op = &m->intrinsics[i];
        if (op->id == id)
            return xr_lir_map_is_snapshot(op->operation) && xr_lir_map_intrinsic_valid(m, op) &&
                op->parameters[0] == XR_LIR_MAP_STRING_STRING;
    }
    return false;
}

/* The launch body may fail, but the execution guard cannot park it. Verify
 * its closed, synchronous operations before giving it a pending cause slot. */
static bool lir_exec_spawn_calls(const XrLirModule *m, uint32_t function, uint32_t depth,
    uint32_t *remaining, unsigned *providers) {
    const XrLirFunctionData *f = &m->functions[function - 1];
    if (depth == 16 || f->kind != XR_LIR_FUNCTION_DEFINITION || f->error || f->initializer_module ||
        f->closure.callable || f->generator || f->cleanup_owner || f->has_cleanups ||
        f->consumed_parameter_count) return false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            if (!*remaining) return false;
            --*remaining;
            const XrLirInstructionView *op = &f->blocks[b].instructions[i].view;
            switch (op->op) {
            case XR_LIR_CONST: case XR_LIR_ICMP: case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET:
            case XR_LIR_NULLABLE_NONE: case XR_LIR_NULLABLE_SOME: case XR_LIR_NULLABLE_IS_SOME:
            case XR_LIR_NULLABLE_UNWRAP: case XR_LIR_RECORD_NEW: case XR_LIR_RECORD_FIELD:
            case XR_LIR_CLASS_NEW: case XR_LIR_CLASS_FIELD: case XR_LIR_VALUE_RETAIN: case XR_LIR_VALUE_DROP:
            case XR_LIR_STRING_LITERAL: case XR_LIR_STRING_EQUAL: case XR_LIR_STRING_RETAIN: case XR_LIR_STRING_DROP:
            case XR_LIR_ARRAY_RETAIN: case XR_LIR_ARRAY_DROP: case XR_LIR_MAP_DROP:
                break;
            case XR_LIR_HOST_EXEC_SHELL_SPAWN:
                *providers |= 1u;
                break;
            case XR_LIR_HOST_PROCESS_SPAWN:
                *providers |= 2u;
                break;
            case XR_LIR_CALL_INTRINSIC:
                if (!lir_exec_spawn_intrinsic(m, op->intrinsic)) return false;
                break;
            case XR_LIR_CALL:
                if (!lir_exec_spawn_calls(m, op->callee, depth + 1, remaining, providers)) return false;
                break;
            default:
                return false;
            }
        }
    }
    return true;
}

static XrLirStatus lir_cleanup_call_targets(const XrLirModule *m, XrLirDiagnostic *d) {
    enum { UNKNOWN, SAFE_LEAF, NOT_SAFE };
    uint8_t *proofs = NULL, *task_roles = NULL;
    LirCleanupCallProof *child_proofs = NULL;
    XrLirStatus status = lir_cleanup_ordinary_calls(m, d);
    if (status != XR_LIR_OK) return status;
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
            if (term->op == XR_LIR_CHECKED_PIPE_CALL && !lir_pipe_call_body(m, term->callee, term->type, term->operand_count)) {
                status = xr_lir_internal_error(d, term->operand_count ?
                    "checked Pipe constructor must preserve the endpoint roles in the new Pipe" :
                    "checked Pipe call must return its provider endpoints in the new Pipe",
                    f + 1, b + 1, block->instruction_count, &term->source);
                break;
            }
            if (term->op == XR_LIR_CHECKED_EXEC_SPAWN) {
                uint32_t remaining = 1024;
                unsigned providers = 0;
                if (!lir_exec_spawn_calls(m, term->callee, 0, &remaining, &providers) || providers != 3u) {
                    status = xr_lir_internal_error(d, "checked exec spawn requires its synchronous host launch body",
                        f + 1, b + 1, block->instruction_count, &term->source);
                    break;
                }
            }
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
                /* Recovered cleanups check the dependency's status on
                 * ordinary exits. A landing has already bracketed its
                 * calls with UNWIND_BEGIN/END (lir_cleanup_calls). */
                bool recovered = body->recovered && m->functions[call->callee - 1].recovered;
                if (!registration || body->cleanup_owner || (recovered ?
                        (!unwinding && !lir_cleanup_landed_point(block, i)) : (registration->frontier || !final_exit))) {
                    status = xr_lir_internal_error(d, "suspending cleanup requires a final normal exit",
                        f + 1, b + 1, i + 1, &call->source);
                    break;
                }
            }
            if (status != XR_LIR_OK) break;
            if (term->op != XR_LIR_INVOKE || !lir_cleanup_frontier(body, b + 1) || body->fast) continue;
            /* Both functions must have verified failure edges. The error
             * dispatch then routes a panic to the caller's own landing. */
            if (body->recovered && m->functions[term->callee - 1].recovered &&
                xr_lir_invoke_dispatch(body, term->edges[1].target)) continue;
            if (!proofs) proofs = xr_calloc(m->function_count, sizeof(*proofs));
            if (!proofs) {
                status = lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "cleanup call proof allocation failed");
                break;
            }
            uint8_t *proof = &proofs[term->callee - 1];
            if (*proof == UNKNOWN) *proof = lir_cleanup_direct_leaf(m, term->callee, task_roles) ? SAFE_LEAF : NOT_SAFE;
            if (*proof != SAFE_LEAF) {
                status = xr_lir_internal_error(d, "call with active cleanups requires a panic-free leaf", f + 1,
                    b + 1, body->blocks[b].instruction_count, &term->source);
                break;
            }
        }
    }
    xr_free(child_proofs);
    xr_free(task_roles);
    xr_free(proofs);
    return status;
}
