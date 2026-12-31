/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * A ready await stays in the current C activation. Only a pending probe
 * moves live scalar locals and owned task references into a continuation.
 */

static bool c_task_step(const LirC *c, uint32_t id) {
    return (c->seen[id - 1] & (LIR_C_TASK_BODY | LIR_C_TASK_FORWARD)) != 0;
}

static bool c_compact_task(const LirC *c, uint32_t id) {
    return (c->seen[id - 1] & LIR_C_COMPACT_STEP) != 0;
}

/* A landed instruction transfers directly to its failure successor.
 * A step without a landing may still be on its caller's C stack. Retire
 * its active frame before letting the caller observe the failure. A
 * parked frame stays with the continuation until it resumes or drops. */
static void c_leave_pending(LirC *c, const char *indent) {
    if (c->leave_edge) {
        XR_CHECK(!c->driven_failure || c->driven_failure == c->leave_edge, "one failure edge per call");
        c->driven_failure = c->leave_edge;
        c_format(c, "%sgoto xrl_driven_failure%" PRIu32 ";\n", indent, c->leave_edge);
        return;
    }
    c->pending_return = true;
    c_format(c, "%sgoto xrl_pending;\n", indent);
}
static bool c_task_root_adapter(const LirC *c, uint32_t id);
static bool c_test_timer_root(const LirC *c, uint32_t id) {
    return c->request->module->functions[id - 1].test_deadline_guarded &&
        xr_lir_test_deadlines_include(c->test_deadlines, id);
}
/* Code the root runs synchronously outside every task: the startup entry,
 * module initializers, and the adapters only the root calls that drive
 * steps, in a program with tasks. A step it drives that fails returns here
 * with the failure pending, and such code returns to the root with it. */
static bool c_root_driver(const LirC *c, uint32_t id) {
    return c->runtime && c->tasks && !c_task_step(c, id) && !c_compact_task(c, id) &&
        (id == c->request->entry.id || c->request->module->functions[id - 1].initializer_module != 0 ||
            c_task_root_adapter(c, id) || c_test_timer_root(c, id));
}
/* Leaves after a step drive or a root driver's call when a failure is
 * pending: a root driver takes the failure edge after the call, if it has
 * one, or returns with the pending status. */
static void c_root_driven(LirC *c, const char *indent) {
    uint32_t status = c_root_driver(c, c->function.id) ? c_failure_status(c) : 0;
    if (status) {
        XR_CHECK(!c->driven_failure || c->driven_failure == status, "one failure edge per call");
        c->driven_failure = status;
        c_format(c, "%sif (%s->status != XRT_STATUS_OK) goto xrl_driven_failure%" PRIu32 ";\n",
            indent, c_exec(c), status);
        return;
    }
    c_format(c, "%sif (%s->status != XRT_STATUS_OK) {\n", indent, c_exec(c));
    c_leave_pending(c, "        ");
    c_format(c, "%s}\n", indent);
}

/* The end of the step CHILD in a function that keeps no continuation. The
 * checked program proves that some of these never wait, whatever a callee does
 * for its other callers. Theirs is the result the step came back with. */
static void c_step_end(LirC *c, const char *result, const char *child, uint32_t site) {
    if (c->view.may_suspend) {
        c_format(c, "      %sxrt_native_task_drive_step(%s, %" PRIu32 ");\n", result, child, site);
        return;
    }
    c_format(c, "      if (%s.wait_for || %s.failed) xrt_fatal_managed(%s, XRT_MANAGED_ARGUMENT, %" PRIu32 ");\n",
        child, child, c_exec(c), site);
    c_format(c, "      %s%s.result;\n", result, child);
}
/* Leaves with the failure of the step that ended last. */
static void c_step_ended(LirC *c, const char *indent) {
    if (c->view.may_suspend) c_root_driven(c, indent);
}

#include "xlir_c_task_leaf.inc.c"
#include "xlir_c_recursive_range.inc.c"

/* An untimed operation on words tells a failure apart in its answer. */
static bool c_channel_i64_answer(LirC *c, const XrLirInstructionView *v) {
    if (!xr_lir_channel_blocking_status(v->op)) return false;
    return !xr_lir_channel_owner_message(c->request->module, c_value_type(c, v->operands[0]), v->op == XR_LIR_CHANNEL_SEND);
}

static bool c_task_points(const XrLirInstructionView *v) {
    const XrLirOp op = v->op;
    return xr_lir_internal_task_wait(v) ||
        op == XR_LIR_TASK_LOCAL_LOOKUP || op == XR_LIR_TASK_LOCAL_PUSH || op == XR_LIR_TASK_LOCAL_POP ||
        op == XR_LIR_CONTEXT_CAPTURE || op == XR_LIR_CONTEXT_SPREAD ||
        op == XR_LIR_ERROR_IS || op == XR_LIR_ERROR_NARROW ||
        op == XR_LIR_ERROR_SNAPSHOT || op == XR_LIR_TASK_ERROR_EXACT || op == XR_LIR_SCOPE_BEGIN || op == XR_LIR_SCOPED_GO ||
        op == XR_LIR_GO ||
        op == XR_LIR_TASK_POLL || op == XR_LIR_TASK_CANCEL || op == XR_LIR_TASK_QUERY ||
        op == XR_LIR_THREAD_JOIN || op == XR_LIR_THREAD_DONE ||
        op == XR_LIR_TEST_DEADLINE || op == XR_LIR_TASK_GATHER;
}


static bool c_task_forward_candidate(const XrLirFunctionData *f) {
    if (f->parameter_count || f->block_count != 1 || f->blocks[0].instruction_count != 2) return false;
    const XrLirInstructionView *call = &f->blocks[0].instructions[0].view;
    const XrLirInstructionView *ret = &f->blocks[0].instructions[1].view;
    return call->op == XR_LIR_CALL && ret->op == XR_LIR_RET && (call->result ?
        ret->operand_count == 1 && ret->operands[0] == call->result : ret->operand_count == 0);
}

static bool c_synchronous_root_caller(const LirC *c, uint32_t id) {
    const uint32_t other_roles = LIR_C_NONROOT_USE | LIR_C_TASK_BODY | LIR_C_TASK_FORWARD;
    const uint32_t roles = c->seen[id - 1];
    return (roles & LIR_C_CALLED_FROM_ROOT) && !(roles & other_roles) &&
        !(c->seen[c->request->entry.id - 1] & (other_roles | LIR_C_CALLED_FROM_ROOT));
}
/* A scalar adapter called only by a synchronous image root is itself still
 * on the root stack. Its direct call can drive the callee without allocating
 * another continuation or catching the same failure at every resume. */
static bool c_task_root_adapter(const LirC *c, uint32_t id) {
    if (!c_synchronous_root_caller(c,id)) return false;
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    if (!f->block_count || f->parameter_count || f->closure.callable || f->error || f->result > XR_LIR_F64) return false;
    /* A cancellation edge splits an otherwise straight-line adapter into
     * a normal continuation and an exit that propagates the pending status. */
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        if (!block->instruction_count) return false;
        XrLirOp end = block->instructions[block->instruction_count - 1].view.op;
        if (f->block_count > 1 && end != XR_LIR_RET && end != XR_LIR_FAIL_BR && end != XR_LIR_FAIL_RETURN)
            return false;
    }
    for (uint32_t i = 0; i < f->value_count; ++i)
        if (f->values[i].type < XR_LIR_UNIT || f->values[i].type > XR_LIR_F64) return false;
    return true;
}

/* Scalar recursion can return in a register until a child actually parks.
 * Keep the scheduler ABI at the boundary and limit this entry to operations
 * whose only continuation is the ordinary direct-call continuation. */
static bool c_compact_recursive_step(LirC *c, uint32_t id, const XrLirFunctionData *f) {
    if (!(c->seen[id - 1] & LIR_C_TASK_BODY) || f->result != XR_LIR_I64 ||
        !f->parameter_count || f->parameter_count > 4 || f->error || f->closure.callable) return false;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (f->parameter_types[p] != XR_LIR_I64) return false;
    for (uint32_t i = 0; i < f->value_count; ++i)
        if (f->values[i].type < XR_LIR_I1 || f->values[i].type > XR_LIR_U64) return false;
    bool recursive = false;
    for (uint32_t b = 0; b < f->block_count && c_request_poll(c); ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count && c_request_poll(c); ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            switch (v->op) {
            case XR_LIR_CALL:
                recursive |= v->callee == id;
                break;
            case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL: case XR_LIR_NEG:
            case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR: case XR_LIR_ICMP:
            case XR_LIR_INTCAST: case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET:
            case XR_LIR_PRINT: case XR_LIR_FAIL_STATUS: case XR_LIR_FAIL_BR: case XR_LIR_FAIL_RETURN: break;
            default: return false;
            }
        }
    }
    return recursive;
}

/* Only direct callers provide a destination for a managed success value.
 * The scheduler carries the fieldless error independently of that destination. */
static bool c_typed_class_step(const LirC *c, uint32_t function) {
    const XrLirModule *module = c->request->module;
    const XrLirFunctionData *f = &module->functions[function - 1];
    return (c->seen[function - 1] & LIR_C_TASK_BODY) &&
        !(c->seen[function - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER)) &&
        !(c->callable_used && c->callable_used[function - 1]) &&
        !f->closure.callable && !f->initializer_module &&
        xr_lir_worker_arguments(f->parameter_count, f->parameter_types) &&
        xr_lir_fieldless_error(module, f->error, NULL) && xr_lir_class_reference_field_type(module, f->result);
}

static bool c_step_i64_pair(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    const XrLirRecordField *fields;
    uint32_t count;
    return xr_lir_type_view(module,type,&shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_RECORD &&
        xr_lir_aggregate_fields(module,type,&fields,&count) == XR_LIR_OK &&
        count == 2 && fields[0].type == XR_LIR_I64 && fields[1].type == XR_LIR_I64;
}

static bool c_typed_pair_step(const LirC *c, uint32_t id) {
    const XrLirModule *module = c->request->module;
    const XrLirFunctionData *f = &module->functions[id - 1];
    return (c->seen[id - 1] & LIR_C_TASK_BODY) &&
        !(c->seen[id - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER)) &&
        !(c->callable_used && c->callable_used[id - 1]) && !f->closure.callable &&
        !f->consumed_parameter_count && f->parameter_count == 2 &&
        xr_lir_net_argument_storage(module,f->parameter_types[0]) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
        xr_lir_net_argument_storage(module,f->parameter_types[1]) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
        xr_lir_fieldless_error(module,f->error,NULL) && c_step_i64_pair(module,f->result);
}

static bool c_direct_class_result(const XrLirModule *, XrLirType);
static bool c_direct_step_tuple(const XrLirModule *, XrLirType);
static bool c_direct_read_step(const LirC *, uint32_t function);

/* Admission already owns the verified physical shapes, before any entry
 * or transfer convention is selected. */
static bool c_step_inline_shape(const LirC *c, XrLirType type) {
    if (type < XR_LIR_TYPE_COUNT || type - XR_LIR_TYPE_COUNT >= c->constructed_count) return false;
    const XrLirTypeKind kind = c->constructed_types[type - XR_LIR_TYPE_COUNT].shape.kind;
    return kind == XR_LIR_TYPE_SUM || kind == XR_LIR_TYPE_NULLABLE ||
        kind == XR_LIR_TYPE_TUPLE || kind == XR_LIR_TYPE_RECORD || kind == XR_LIR_TYPE_CALLABLE ||
        kind == XR_LIR_TYPE_FIXED_ARRAY;
}

/* A step whose result is an inline value, a function or a reference that the
 * result slot has no name for copies the whole value, with every owner it
 * holds, into storage its direct caller provides. A value that fits the words
 * of the result slot, and any other reference, has its own narrower transfer. */
static bool c_step_inline_result(const LirC *c, XrLirType type) {
    const XrLirModule *m = c->request->module;
    if (c_managed_leaf(c, type)) return !c_step_owner_kind(c, type);
    return c_step_inline_shape(c, type) && !c_direct_class_result(m, type) && !c_step_i64_pair(m, type) &&
        !c_direct_step_tuple(m, type) && !xr_lir_internal_optional_i64_field(m, type) &&
        !xr_lir_nullable_bytes(m, type);
}

static bool c_private_direct_step(const LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    return (c->seen[id - 1] & LIR_C_TASK_BODY) &&
        !(c->seen[id - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER)) &&
        !(c->callable_used && c->callable_used[id - 1]) && !f->closure.callable;
}

/* A step that function values enter as well. Its callers all use the transfer
 * that the signature selects, however they name it. */
static bool c_stored_step(const LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    return f->closure.callable && c->callable_used && c->callable_used[id - 1] &&
        !f->initializer_module && !f->generator && (c->seen[id - 1] & LIR_C_TASK_BODY);
}

/* A step that a task runs. */
static bool c_started_step(const LirC *c, uint32_t id) {
    return (c->seen[id - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER)) != 0;
}

/* A step whose callers can lend it storage for an outcome. The same step may
 * run as a task, which has no caller: it then finds no storage and leaves its
 * outcome in the result of the task. */
static bool c_called_step(const LirC *c, uint32_t id) {
    if (c_private_direct_step(c, id) || c_stored_step(c, id)) return true;
    const uint32_t roles = c->seen[id - 1];
    return (roles & LIR_C_TASK_BODY) && (roles & LIR_C_CALLED_BY_NAME) && c_started_step(c, id) &&
        !c->request->module->functions[id - 1].generator;
}

static bool c_word_error_result(const XrLirModule *m, XrLirType result) {
    return result == XR_LIR_UNIT || xr_lir_word_scalar(result) || xr_lir_nullable_bytes(m, result);
}

/* A step whose error is one word and whose result has a transfer that such an
 * error leaves alone: a word, a byte Array that may be absent, or the result
 * slot of a class reference or a pair. */
static bool c_word_error_step(const LirC *c, uint32_t id) {
    const XrLirModule *m = c->request->module;
    const XrLirFunctionData *f = &m->functions[id - 1];
    return xr_lir_fieldless_error(m, f->error, NULL) && !c_stored_step(c, id) &&
        (c_word_error_result(m, f->result) || c_typed_class_step(c, id) || c_typed_pair_step(c, id));
}

static bool c_payload_error_shape(const LirC *c, const XrLirFunctionData *f) {
    const XrLirModule *m = c->request->module;
    if (f->error != XR_LIR_ERASED_ERROR && !c_step_inline_shape(c, f->error)) return false;
    return f->result == XR_LIR_UNIT || (f->result >= XR_LIR_I1 && f->result <= XR_LIR_F64) || f->result == XR_LIR_RUNE ||
        c_managed_leaf(c, f->result) || c_direct_class_result(m, f->result) ||
        c_step_inline_shape(c, f->result);
}

/* A direct caller and one through a function value receive the whole error
 * value in the storage of the call. */
static bool c_direct_payload_error_step(const LirC *c, uint32_t id) {
    return c_called_step(c, id) && !c_word_error_step(c, id) &&
        c_payload_error_shape(c, &c->request->module->functions[id - 1]);
}

/* A step that throws a payload uses that storage for either outcome, so a
 * result that has another transfer of its own travels there too. */
static bool c_step_stages_result(const LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    if (f->result == XR_LIR_UNIT || c_direct_class_result(c->request->module, f->result)) return false;
    return c_step_inline_result(c, f->result) || c_direct_payload_error_step(c, id);
}

static bool c_direct_class_result(const XrLirModule *module, XrLirType type) {
    return xr_lir_optional_class_reference(module, type) || xr_lir_class_reference_field_type(module, type);
}
/* A step that a caller enters by name or through a function value, with a
 * result that no word and no result slot holds. */
static bool c_placed_step(const LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    return !f->error && (c_stored_step(c, id) || c_private_direct_step(c, id)) &&
        c_callable_step_result(c, f->result) == LIR_C_STEP_PLACED;
}

static bool c_step_implicit_result_arg(const LirC *c, uint32_t id) {
    return c_direct_payload_error_step(c, id) || c_placed_step(c, id);
}

/* The direct result destination is an ABI argument even if Xray has no
 * source parameters. A scheduler callback still takes only frame/result. */
/* The arms that the frame of the C function holds; a longer `select` allocates
 * them. */
enum { C_SELECT_ARMS = 8 };
static uint32_t c_select_arms(const XrLirInstructionView *v) {
    return v->operand_count - (v->bits == XR_LIR_SELECT_AFTER);
}
/* What the waits of a body fill before it parks, once for the whole body. A
 * wait inside a loop is entered again by a jump, and GCC takes the address of
 * a variable of the block for a pointer that outlived it. */
static void c_wait_state(LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    bool word = false, owner = false, sleep = false, native = false, select = false;
    uint32_t arms = 0;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (v->op == XR_LIR_CHANNEL_SELECT) {
                const uint32_t count = c_select_arms(v);
                select = true;
                if (count <= C_SELECT_ARMS && count > arms) arms = count;
            }
            sleep |= v->op == XR_LIR_SLEEP;
            native |= (v->op == XR_LIR_CALL_NATIVE || v->op == XR_LIR_ITERATOR_ADVANCE) && xr_lir_internal_suspends(v);
            if (!xr_lir_channel_wait(v->op))
                continue;
            if (xr_lir_channel_owner_message(c->request->module, c_value_type(c, v->operands[0]), xr_lir_channel_send(v->op)))
                owner = true;
            else word = true;
        }
    }
    if (word) c_text(c, "    XrtChannelI64Result xrl_i64_answer;\n    (void)&xrl_i64_answer;\n");
    if (owner) c_text(c, "    XrtChannelOwnerResult xrl_owner_answer;\n    (void)&xrl_owner_answer;\n");
    if (word || owner) c_text(c, "    XrtChannelI64Wait xrl_channel_pending;\n    (void)&xrl_channel_pending;\n");
    if (sleep) c_text(c, "    XrtSleepWait xrl_sleep_pending;\n    (void)&xrl_sleep_pending;\n");
    if (native) c_text(c, "    XrtNativeWait xrl_native_pending;\n    (void)&xrl_native_pending;\n");
    if (select) c_text(c, "    XrtChannelI64Select xrl_select_pending;\n    (void)&xrl_select_pending;\n"
        "    XrtChannelI64SelectResult xrl_select_answer;\n    (void)&xrl_select_answer;\n");
    if (arms) c_format(c, "    XrtChannelI64SelectArm xrl_select_arms[%" PRIu32 "];\n    (void)&xrl_select_arms;\n", arms);
}

static bool c_step_restores(const LirC *c) {
    return c->view.parameter_count || c_step_implicit_result_arg(c, c->function.id);
}
static const char *c_step_resume_symbol(const LirC *c) {
    return c_step_restores(c) ? "xrl_restore" : "xrl_f";
}
/* The scheduler callback of a step with arguments: it resumes TARGET, which
 * reads them from the frame. */
static void c_step_restore(LirC *c, const char *target) {
    uint32_t id = c->function.id, count = c->view.parameter_count;
    c_format(c, "static XrtTaskStep xrl_restore%" PRIu32 "(void *frame, XrtTaskResult result) {\n"
        "    return %s%" PRIu32 "(frame, result, NULL%s);\n}\n", id, target, id,
        count && c->view.parameter_types[count - 1] == XR_LIR_STATE &&
        (count > 1 || c_step_implicit_result_arg(c, id)) ? ", NULL" : "");
}

static bool c_step_invoke_callee(const LirC *c, uint32_t callee) {
    return c_word_error_step(c, callee) || c_direct_payload_error_step(c, callee);
}

/* Whether a call through a function value takes the entry that returns a step. */
static bool c_indirect_can_step(const LirC *c, const XrLirFunctionData *caller, const XrLirInstructionView *v) {
    return xr_lir_indirect_wait(v) && c_callable_can_step(c, caller->values[v->operands[0] - 1].type);
}

static bool c_step_call_in(const LirC *c, uint32_t caller, const XrLirInstructionView *v) {
    if (xr_lir_indirect_call(v->op)) return c_indirect_can_step(c, &c->request->module->functions[caller - 1], v);
    return (v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) && c_task_step(c, v->callee);
}

static bool c_step_ref_placed(const LirC *c, const XrLirFunctionData *target) {
    return c_callable_step_transfer(c, target->error != XR_LIR_TYPE_INVALID, target->result) == LIR_C_STEP_PLACED;
}

static bool c_step_class_receiver(const LirC *, uint32_t function);
static bool c_direct_step_tuple(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    const XrLirRecordField *fields;
    uint32_t count;
    return xr_lir_type_view(module, type, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_TUPLE &&
        !xr_lir_boxed_type(module, type) &&
        xr_lir_aggregate_fields(module, type, &fields, &count) == XR_LIR_OK && count == 2 &&
        xr_lir_internal_optional_i64_field(module, fields[0].type) && fields[1].type == XR_LIR_I1;
}
/* Direct calls and calls of function values return through the same owning
 * result slot. The scheduler never receives a raw class pointer. */
static bool c_direct_step_result_target(const LirC *c, uint32_t function) {
    const XrLirModule *module = c->request->module;
    const XrLirFunctionData *f = &module->functions[function - 1];
    if (c_typed_class_step(c, function) || c_typed_pair_step(c,function) || c_step_implicit_result_arg(c, function)) return true;
    return (c->seen[function - 1] & LIR_C_TASK_BODY) && !f->error && !f->initializer_module &&
        c_step_class_receiver(c, function) &&
        (xr_lir_internal_optional_i64_field(module, f->result) || c_direct_step_tuple(module, f->result) ||
            c_direct_class_result(module, f->result));
}
/* A call of a function value that may suspend and returns through storage of
 * this call. The error of one that can throw lands there as well. */
static bool c_indirect_placed_step(const LirC *c, const XrLirFunctionData *caller, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_INVOKE_INDIRECT) return c_indirect_can_step(c, caller, v);
    if (v->op != XR_LIR_CALL_INDIRECT || !v->result) return false;
    return c_indirect_can_step(c, caller, v) &&
        c_callable_step_result(c, caller->values[v->result - 1].type) == LIR_C_STEP_PLACED;
}

static bool c_direct_step_result_call(const LirC *c, const XrLirInstructionView *v) {
    return (v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) && v->callee &&
        c_direct_step_result_target(c, v->callee);
}

static bool c_step_staged_call(const LirC *c, const XrLirFunctionData *caller, const XrLirInstructionView *v) {
    if (c_indirect_placed_step(c, caller, v)) {
        if (v->op == XR_LIR_INVOKE_INDIRECT) return true;
        return c_step_inline_result(c, caller->values[v->result - 1].type);
    }
    return c_direct_step_result_call(c, v) &&
        (c_direct_payload_error_step(c, v->callee) || c_step_stages_result(c, v->callee));
}

static bool c_unit_step_site(const LirC *c, const XrLirFunctionData *f, const XrLirInstructionView *v) {
    return v->op == XR_LIR_CALL_INDIRECT && v->type == XR_LIR_UNIT && v->operand_count == 1 &&
        c_indirect_can_step(c, f, v);
}

/* A session drives each action to its end before the next begins, so an
 * action may wait but not start, join or exchange with another task. */
static bool c_test_session_waits(const LirC *c) {
    for (uint32_t n = 0; n < c->closure_count; ++n) {
        const XrLirFunctionData *f = &c->request->module->functions[c->closure[n] - 1];
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if (c_task_points(v) && v->op != XR_LIR_SLEEP && v->op != XR_LIR_CALL_NATIVE &&
                    !xr_lir_test_deadline_guard(v->op)) return false;
            }
        }
    }
    return true;
}

/* What a step keeps by itself when it suspends: a scalar, a function, one
 * counted reference that it retains, or a small value of these. */
static bool c_step_formal(const LirC *, XrLirType);

/* A direct invoke supplies storage for the success or error value. A
 * throwing target with its own body cannot be a root adapter, and remains
 * callable by name even if a worker also runs it. Startup and forwarding
 * entries still need the final placement decision. */
static bool c_declared_error_step(const LirC *c, const XrLirInstructionView *v,
    const XrLirFunctionData *target) {
    const XrLirModule *m = c->request->module;
    if (c_word_error_result(m, target->result) && xr_lir_fieldless_error(m, target->error, NULL)) return true;
    return v->op == XR_LIR_INVOKE && !m->functions[c->function.id - 1].initializer_module &&
        !target->generator && !target->closure.callable && !c_task_forward_candidate(target) &&
        c_payload_error_shape(c, target);
}

static void c_admit_step_successor(LirC *c, const XrLirInstructionView *v, const XrLirFunctionData *target) {
    /* Starting a worker or making an Iterator does not wait for its body.
     * A pull that can park its caller carries XR_LIR_PULL_WAITS itself. */
    if (v->op == XR_LIR_GO || v->op == XR_LIR_SCOPED_GO || v->op == XR_LIR_GENERATOR_NEW) return;
    /* A synchronous target needs no step entry, even when its value is
     * stored in a callable type that permits suspension. Taking the
     * reference cannot establish a waiting successor for the caller. */
    if (v->op == XR_LIR_FUNCTION_REF && v->callee != c->request->entry.id && !target->may_suspend) return;
    if ((v->op != XR_LIR_CALL && v->op != XR_LIR_INVOKE) || v->callee == c->request->entry.id) {
        c->direct_step_calls = false;
        return;
    }
    if (!target->may_suspend) return;
    /* A nonthrowing call needs its destination now only when the caller
     * could forward the step. Other calls plan their storage after all
     * entries have been selected. */
    const XrLirModule *module = c->request->module;
    const bool word = target->result == XR_LIR_UNIT || xr_lir_word_scalar(target->result);
    if (target->suspend_conditional || !target->block_count || target->initializer_module ||
        (target->error && !c_declared_error_step(c, v, target)) ||
        (!word && !c_task_owner_kind(target->result) && c_task_forward_candidate(&module->functions[c->function.id - 1])))
        c->direct_step_calls = false;
    else if (!(c->seen[v->callee - 1] & LIR_C_SCANNED) || (c->seen[v->callee - 1] & LIR_C_TASK_BODY))
        c->step_successor = true;
}

/* Only a reference's captures or an invoke's landing need checking after
 * the caller's own entry is known. A producer can yield without waiting. */
static bool c_step_use_needs_check(const LirC *c, const XrLirInstructionView *v) {
    if (v->op != XR_LIR_FUNCTION_REF && v->op != XR_LIR_INVOKE) return false;
    const XrLirFunctionData *target = &c->request->module->functions[v->callee - 1];
    return target->may_suspend || target->generator;
}

static void c_admit_call_role(LirC *c, const XrLirInstructionView *v) {
    const XrLirFunctionData *target = &c->request->module->functions[v->callee - 1];
    if (c->direct_step_calls) c_admit_step_successor(c, v, target);
    bool root_call = c->function.id == c->request->entry.id && (v->op == XR_LIR_CALL ||
        (v->op == XR_LIR_INVOKE && target->initializer_module));
    c->seen[v->callee - 1] |= root_call ? LIR_C_CALLED_FROM_ROOT : LIR_C_NONROOT_USE;
    if (v->op != XR_LIR_CALL) c->seen[v->callee - 1] |= LIR_C_LANDING_REQUIRED;
    if (c_step_use_needs_check(c, v)) c->seen[c->function.id - 1] |= LIR_C_CHECK_STEP_USES;
}

/* Entry selection revisits callers after admission has moved on. Locate
 * the offending use in that caller, independently of the previous scan. */
static void c_task_call_refusal(LirC *c, uint32_t id, uint32_t block, uint32_t instruction, const char *message) {
    const XrLirFunctionData *caller = &c->request->module->functions[id - 1];
    c->function = (XrLirFunction){c->request->module, id};
    c->block = block + 1;
    c->instruction = instruction + 1;
    c->source = caller->blocks[block].instructions[instruction].view.source;
    c_error(c, XR_LIR_C_UNSUPPORTED, message);
}

/* A root CALL drives its child without becoming a step. An INVOKE still
 * checks the landing, and a function value must check its captures and
 * signature. A worker or an Iterator alone has no such caller. */
static bool c_step_has_caller(const LirC *c, uint32_t id) {
    const uint32_t roles = c->seen[id - 1];
    return ((roles & LIR_C_CALLED_BY_NAME) && (roles & (LIR_C_NONROOT_USE | LIR_C_LANDING_REQUIRED))) ||
        (c->callable_used && c->callable_used[id - 1]);
}

/* When an upper bound has no physical wait, only a call of a known
 * waiting body can start propagation. Admission already recorded both. */
static bool c_has_called_wait(LirC *c) {
    for (uint32_t n = 0; n < c->closure_count && c_request_poll(c); ++n) {
        const uint32_t id = c->closure[n];
        if ((c->seen[id - 1] & LIR_C_TASK_BODY) && c_step_has_caller(c, id)) return true;
    }
    return false;
}

/* Root adapters may drive an unfinished step. A synchronous helper with a
 * terminal call can pass that step back unchanged. Other call sites of a
 * caller that may wait need a separate continuation of their own. */
static void c_task_calls(LirC *c) {
    if (!c->tasks) return;
    if (c->test_action_count && !c_test_session_waits(c)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "tasks in native test sessions");
        return;
    }
    /* Direct calls with no outstanding placement decision can read
     * the declaration regardless of sharing or admission order. */
    const bool declared = c->direct_step_calls && !c->test_action_count;
    bool revisit = declared || c_has_called_wait(c);
    while (revisit && c->status == XR_LIR_C_OK) {
        revisit = false;
        for (uint32_t n = 0; n < c->closure_count && c_request_poll(c); ++n) {
            uint32_t id = c->closure[n];
            const XrLirFunctionData *f = &c->request->module->functions[id - 1];
            bool needs_entry = f->may_suspend && id != c->request->entry.id && !c_task_step(c, id) &&
                !c_task_root_adapter(c, id) && !c_test_timer_root(c, id);
            if (declared) {
                /* Admission proved every waiting declaration reaches a wait
                 * and excluded forwarding calls that need a result slot. */
                if (needs_entry)
                    c->seen[id - 1] |= c_task_forward_candidate(f) ? LIR_C_TASK_FORWARD : LIR_C_TASK_BODY;
                continue;
            }
            /* Selected entries never change their ABI. Retain a check only
             * for a target that could become a step in a later round. */
            if (!needs_entry && !(c->seen[id - 1] & LIR_C_CHECK_STEP_USES)) continue;
            c->seen[id - 1] &= ~(uint32_t)LIR_C_CHECK_STEP_USES;
            bool root_initializer = f->initializer_module && c_synchronous_root_caller(c,id);
            for (uint32_t b = 0; b < f->block_count; ++b) {
                const XrLirBlockData *block = &f->blocks[b];
                for (uint32_t i = 0; i < block->instruction_count; ++i) {
                    const XrLirInstructionView *v = &block->instructions[i].view;
                    if (xr_lir_indirect_call(v->op)) {
                        if (!c_indirect_can_step(c, f, v)) continue;
                    } else if (!v->callee || !c_task_step(c, v->callee)) {
                        if (v->callee && c_step_use_needs_check(c, v)) c->seen[id - 1] |= LIR_C_CHECK_STEP_USES;
                        continue;
                    }
                    if (v->op == XR_LIR_FUNCTION_REF) {
                        const XrLirFunctionData *target = &c->request->module->functions[v->callee - 1];
                        if (c_step_ref_placed(c, target) && !c_step_implicit_result_arg(c, v->callee)) {
                            c_task_call_refusal(c, id, b, i, "suspending callable requires a resumable owned result");
                            return;
                        }
                        const uint32_t argument_count = target->parameter_count - target->closure.state_capture;
                        for (uint32_t p = 0; p < argument_count; ++p)
                            if (!c_step_formal(c, target->parameter_types[p]) &&
                                (p < target->closure.capture_count ||
                                 !xr_lir_lent_payload(c->request->module, target->parameter_types[p]))) {
                                c_task_call_refusal(c, id, b, i, "suspending callable cannot keep this capture or parameter");
                                return;
                            }
                        /* A previously marked signature has already marked
                         * every weaker receiver. Capture checks above still
                         * apply to each individual target. */
                        if (!c_callable_can_step(c, target->closure.callable)) {
                            XrLirCallableForms receivers = c_step_receivers(c, target->closure.callable);
                            for (uint32_t t = 0; t < receivers.count; ++t) {
                                c->constructed_types[receivers.types[t] - XR_LIR_TYPE_COUNT].step_callable = true;
                                c->step_callables = true;
                                revisit = true;
                            }
                        }
                        continue;
                    }
                    if ((v->op == XR_LIR_GO || v->op == XR_LIR_SCOPED_GO) && (v->bits & XR_LIR_GO_MAY_SUSPEND)) continue;
                    /* An Iterator drives its body synchronously; the creator never waits on it. */
                    if (v->op == XR_LIR_GENERATOR_NEW) continue;
                    if (v->op == XR_LIR_INVOKE && !c_step_invoke_callee(c, v->callee)) {
                        c_task_call_refusal(c, id, b, i, "suspending call has an unsupported result or error payload");
                        return;
                    }
                    if (v->op != XR_LIR_CALL && v->op != XR_LIR_CALL_INDIRECT && !xr_lir_typed_invoke(v->op)) {
                        c_task_call_refusal(c, id, b, i, "suspending callable requires ordinary direct step transport");
                        return;
                    }
                    /* The initializer stays on the synchronous startup stack.
                     * A direct invoke with its own result slot can drive the
                     * child here and return through the normal typed error ABI. */
                    if (root_initializer && (v->op == XR_LIR_INVOKE_INDIRECT ||
                            (v->op == XR_LIR_INVOKE && c_direct_step_result_call(c,v)))) continue;
                    if (needs_entry) {
                        bool forward = c_task_forward_candidate(f) && !c_direct_step_result_call(c, v);
                        c->seen[id - 1] |= forward ? LIR_C_TASK_FORWARD : LIR_C_TASK_BODY;
                        needs_entry = false;
                        revisit |= c_step_has_caller(c, id);
                    }
                }
            }
        }
    }
    if (c->status != XR_LIR_C_OK) return;
    /* The selected entries determine call storage and source locations.
     * Account for both once, after the calling conventions are known. */
    for (uint32_t n = 0; n < c->closure_count && c_request_poll(c); ++n) {
        uint32_t id = c->closure[n];
        const XrLirFunctionData *f = &c->request->module->functions[id - 1];
        /* Root adapters and synchronous initializers have no step body.
         * A timer root drives its children without a caller frame. */
        const bool body = (c->seen[id - 1] & LIR_C_TASK_BODY) != 0;
        const bool keeps_caller = body && f->may_suspend && !c_test_timer_root(c, id);
        /* The start of a body that never waits names its error even if the
         * body throws none. */
        if (f->task_error_literal && c_started_step(c, id) && !c_task_step(c, id))
            c->used_literals[f->task_error_literal - 1] |= C_LITERAL_ERROR_METADATA;
        if (c_compact_recursive_step(c, id, f)) {
            c->seen[id - 1] |= LIR_C_COMPACT_STEP;
            if (c_compact_leaf_returns(f, f->entry, C_COMPACT_LEAF_BLOCKS))
                c->seen[id - 1] |= LIR_C_COMPACT_READY_LEAF;
            c->compact_steps = true;
        }
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if (v->op == XR_LIR_FUNCTION_REF && c_task_step(c, v->callee)) {
                    /* The thunk needs its result type even if no call uses it. */
                    const XrLirFunctionData *target = &c->request->module->functions[v->callee - 1];
                    if (c_step_ref_placed(c, target)) {
                        c->direct_step_results = true;
                        c->step_staged_results |= target->error || c_step_stages_result(c, v->callee);
                    }
                    continue;
                }
                if (!c_step_call_in(c, id, v)) continue;
                if (keeps_caller) c->seen[id - 1] |= LIR_C_TASK_CALLER;
                if (body && c_unit_step_site(c, f, v)) c->unit_step_callers = true;
                if (c_direct_step_result_call(c, v) || c_indirect_placed_step(c, f, v)) {
                    c->step_staged_results |= c_step_staged_call(c, f, v);
                    c->direct_step_results = true;
                }
                if (!v->callee || !c_located(&v->source)) continue;
                /* An owned Invoke already reserves its location at admission. */
                if (v->op == XR_LIR_INVOKE && c_status_result_point(c, v->type)) continue;
                if (c->location_count == UINT32_MAX) {
                    c_error(c, XR_LIR_C_UNSUPPORTED, "task call source map overflow");
                    return;
                }
                ++c->location_count;
            }
        }
    }
}

static bool c_task_call_site(const LirC *c, const XrLirInstructionView *v) {
    return c_step_call_in(c, c->function.id, v);
}

static bool c_task_boundary(const LirC *c, const XrLirInstructionView *v) {
    return xr_lir_internal_suspends(v) || c_task_call_site(c, v);
}

/* A pending call or wait inside a loop resumes by jumping back into the loop
 * body. That second way into the loop keeps the C compiler from rotating it
 * or hoisting what does not change, on the fresh path too. Such a body of
 * moderate size is emitted once and inlined behind two entries: the resume
 * entry passes the saved frame and the fresh entry passes none, so the fresh
 * copy loses the resume dispatch and its loops have one entry. Address-taken
 * bodies already have the two entries, compact steps resume their own way,
 * and a generator that yields in its loop seldom goes round it afresh. */
static bool c_task_resume_in_loop(LirC *c, uint32_t id) {
    XrLirCfg g = {0};
    if (xr_lir_cfg_build(c->request->module, (XrLirFunction){c->request->module, id}, &g) != XR_LIR_OK) {
        xr_lir_cfg_free(&g);
        c_error(c, XR_LIR_C_OUT_OF_MEMORY, "cannot build the control flow of a step body");
        return false;
    }
    void *marks = NULL, *stack = NULL;
    bool found = false;
    if (c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)g.block_count + 1, 1, &marks)) &&
        c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)g.block_count + 1,
            sizeof(uint32_t), &stack))) {
        const XrLirFunctionData *f = &c->request->module->functions[id - 1];
        uint8_t *seen = marks; uint32_t *todo = stack;
        for (uint32_t b = 1; b <= g.block_count && !found; ++b) {
            const XrLirBlockData *block = &f->blocks[b - 1];
            bool boundary = false;
            for (uint32_t i = 0; i < block->instruction_count && !boundary; ++i)
                boundary = c_task_boundary(c, &block->instructions[i].view);
            if (!boundary) continue;
            memset(seen, 0, (size_t)g.block_count + 1);
            uint32_t depth = 0;
            for (uint32_t s = g.succ_first[b]; s < g.succ_first[b + 1]; ++s)
                if (!seen[g.succ[s]]) { seen[g.succ[s]] = 1; todo[depth++] = g.succ[s]; }
            while (depth && !found) {
                uint32_t next = todo[--depth];
                found = next == b;
                for (uint32_t s = g.succ_first[next]; s < g.succ_first[next + 1] && !found; ++s)
                    if (!seen[g.succ[s]]) { seen[g.succ[s]] = 1; todo[depth++] = g.succ[s]; }
            }
        }
    }
    xr_compile_resources_free(marks); xr_compile_resources_free(stack);
    xr_lir_cfg_free(&g);
    return found;
}

/* A split body is compiled once behind each entry. The budget keeps that
 * doubling to bodies of moderate size. */
static bool c_task_split_size(const XrLirFunctionData *f) {
    if (f->block_count > 64 || f->value_count > 512) return false;
    uint32_t instructions = 0;
    for (uint32_t b = 0; b < f->block_count; ++b) instructions += f->blocks[b].instruction_count;
    return instructions <= 1024;
}

static void c_task_split_mark(LirC *c) {
    XrLirFunction current = c->function;
    for (uint32_t n = 0; n < c->closure_count && c->status == XR_LIR_C_OK; ++n) {
        uint32_t id = c->closure[n];
        const XrLirFunctionData *f = &c->request->module->functions[id - 1];
        if (!(c->seen[id - 1] & LIR_C_TASK_BODY) || c_compact_task(c, id) || f->generator ||
            (c->callable_used && c->callable_used[id - 1]) || !c_task_split_size(f)) continue;
        c->function = (XrLirFunction){c->request->module, id};
        if (c_task_resume_in_loop(c, id)) {
            c->seen[id - 1] |= LIR_C_TASK_SPLIT;
            c->task_splits = true;
        }
    }
    c->function = current;
}

/* A stored callable returns its value beside a pending flag. The x64
 * Windows convention returns a two-word struct through memory, so there the
 * flag goes in the caller's cold record and the value comes back alone in a
 * register. */
static void c_step_value_types(LirC *c) {
    c_text(c, "typedef struct { XrtTaskStep step; bool slow; } XrlColdStep;\n"
        "#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))\n"
        "typedef int64_t XrlStepValue;\n"
        "#define XRL_STEP_READY(value) ((XrlStepValue)(value))\n"
        "#define XRL_STEP_PENDING(cold) ((cold)->slow = true, (XrlStepValue)0)\n"
        "#define XRL_STEP_ARM(cold) ((cold).slow = false)\n"
        "#define XRL_STEP_VALUE(got) (got)\n"
        "#define XRL_STEP_SLOW(got, cold) ((cold).slow)\n"
        "#else\n"
        "typedef struct { int64_t value; uintptr_t slow; } XrlStepValue;\n"
        "#define XRL_STEP_READY(value) ((XrlStepValue){(value), 0})\n"
        "#define XRL_STEP_PENDING(cold) ((XrlStepValue){0, 1})\n"
        "#define XRL_STEP_ARM(cold) ((void)0)\n"
        "#define XRL_STEP_VALUE(got) ((got).value)\n"
        "#define XRL_STEP_SLOW(got, cold) ((got).slow)\n"
        "#endif\n");
    if (c->unit_step_callers)
        c_text(c, "typedef struct { XrlStepValue (*entry)(uintptr_t, XrlColdStep *); uintptr_t environment; } XrlFirstUnitCall;\n"
            "static XrtTaskStep xrl_first_unit_call(void *context) {\n"
            "    const XrlFirstUnitCall *call = context;\n"
            "    XrlColdStep cold; XRL_STEP_ARM(cold);\n"
            "    XrlStepValue got = call->entry(call->environment, &cold);\n"
            "    if (XRL_STEP_SLOW(got, cold)) return xrt_task_pending_step(&cold.step);\n"
            "    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE,.value=XRL_STEP_VALUE(got)}};\n"
            "}\n");
}

/* Inline step bodies are forced where the host compiler allows it. */
static void c_step_body_macro(LirC *c) {
    c_text(c, "#if defined(_MSC_VER)\n#define XRL_STEP_BODY static __forceinline\n"
        "#elif defined(__GNUC__)\n#define XRL_STEP_BODY static inline __attribute__((always_inline))\n"
        "#else\n#define XRL_STEP_BODY static inline\n#endif\n");
}

/* The entries around the one inlined body. A split body has a fresh entry and
 * a resume entry, each holding the body itself; any other keeps one entry of
 * the ordinary ABI for both. */
static void c_task_step_entries(LirC *c, const char *arguments, const char *passed, uint32_t state) {
    uint32_t id = c->function.id;
    bool split = (c->seen[id - 1] & LIR_C_TASK_SPLIT) != 0;
    char extra[48] = "", forward[24] = "";
    if (state != UINT32_MAX) {
        snprintf(extra, sizeof(extra), ", XrtModuleState *p%" PRIu32, state);
        snprintf(forward, sizeof(forward), ", p%" PRIu32, state);
    }
    c_format(c, "%s XrtTaskStep xrl_step_body%" PRIu32 "(void *, XrtTaskResult%s%s);\n",
        split ? "XRL_STEP_BODY" : c_callable_step_body(c), id, arguments, state != UINT32_MAX ? ", XrtModuleState *" : "");
    if (split && c_step_restores(c)) c_step_restore(c, "xrl_step_body");
    else c_format(c, "static XrtTaskStep xrl_f%" PRIu32 "(void *saved, XrtTaskResult dependency%s%s) {\n"
        "    return xrl_step_body%" PRIu32 "(saved, dependency%s%s);\n}\n", id, arguments, extra, id, passed, forward);
    if (split)
        c_format(c, "static XrtTaskStep xrl_new%" PRIu32 "(XrtTaskResult dependency%s%s) {\n"
            "    return xrl_step_body%" PRIu32 "(NULL, dependency%s%s);\n}\n", id, arguments, extra, id, passed, forward);
}

/* A fresh call of a step body, before its arguments. */
static void c_fresh_step_call(LirC *c, uint32_t callee) {
    if (c->seen[callee - 1] & LIR_C_TASK_SPLIT) c_format(c, "xrl_new%" PRIu32 "((XrtTaskResult){0}", callee);
    else c_format(c, "xrl_f%" PRIu32 "(NULL, (XrtTaskResult){0}", callee);
}

enum { C_TASK_CELL_OTHER_ADDRESS_USE = 1, C_TASK_CELL_TURN_BORROW = 2 };

/* A callee cannot keep the address of its `ref` parameter, so a call that ends
 * in this turn borrows a C variable of the turn. */
static uint8_t c_task_cell_use(LirC *c, const XrLirInstructionView *v, uint32_t argument) {
    if (!argument && (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE)) return 0;
    if ((v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) && v->callee) {
        const XrLirFunctionData *callee = &c->request->module->functions[v->callee - 1];
        if (argument < callee->parameter_count && callee->parameter_types[argument] == XR_LIR_I64_REF &&
            !c_task_step(c, v->callee)) return C_TASK_CELL_TURN_BORROW;
    }
    if ((v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_INVOKE_INDIRECT) && (v->bits & XR_LIR_CALL_SYNC) && argument)
        return C_TASK_CELL_TURN_BORROW;
    return C_TASK_CELL_OTHER_ADDRESS_USE;
}

static bool c_task_spilled(const LirC *c, uint32_t id, uint32_t pc) {
    if (c->task_spills) return (c->task_spills[(size_t)(pc - 1) * c->task_row_bytes + id / 8] &
        (1u << (id % 8))) != 0;
    return c->task_live[id].birth < pc && pc <= c->task_live[id].last;
}

/* The masks of the cleanups that are open where this function parks, joined
 * by AND. The outermost one holds the mask of the caller and the others are
 * set, so the result is the mask of the caller. False when none is open. */
static bool c_task_caller_mask(LirC *c, const char *before) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    bool open = false;
    for (uint32_t id = 1; id <= f->value_count && c->view.may_suspend; ++id) {
        const XrLirInstructionView *mask = xr_lir_internal_value_definition(f, id);
        if (!mask || mask->op != XR_LIR_CANCEL_MASK || !c_task_spilled(c, id, c->task_pc)) continue;
        c_format(c, "%sv%" PRIu32, open ? " & " : before, id);
        open = true;
    }
    return open;
}
/* Starts the step that this function returns to park. MASKED is the mask
 * its wait runs under. */
static void c_task_park(LirC *c, const char *indent, const char *masked) {
    c_format(c, "%sreturn (XrtTaskStep){.cancel_masked=", indent);
    if (c_task_caller_mask(c, "xrt_native_task_park_mask(")) c_text(c, "), ");
    else c_format(c, "%s, ", masked);
}
/* The same where a callee has parked already. */
static void c_task_park_caller(LirC *c) {
    if (c_task_caller_mask(c, "        xrt_native_task_restore_cleanup_mask(")) c_text(c, ");\n");
}

static void c_task_use(LirC *c, uint32_t value, uint32_t epoch) {
    c->task_live[value].last = epoch;
}

/* The direct step borrows its first Class formal while on its caller's stack.
 * The first pending edge retains that exact handle in the continuation. */
static bool c_step_class_receiver(const LirC *c, uint32_t function) {
    const XrLirModule *module = c->request->module;
    const XrLirFunctionData *f = &module->functions[function - 1];
    if (!f->parameter_count || f->closure.callable ||
        (c->seen[function - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER)) ||
        (c->callable_used && c->callable_used[function - 1])) return false;
    XrLirType type = f->parameter_types[0];
    if (!xr_lir_class_payload(module, type, NULL) || xr_lir_class_storage(module, type)) return false;
    for (uint32_t n = 0; n < f->consumed_parameter_count; ++n)
        if (!f->consumed_parameters[n]) return false;
    return true;
}

/* A step that its caller enters with typed arguments, by name or through a
 * function value. A task starts from a packet instead. */
static bool c_direct_read_step(const LirC *c, uint32_t function) {
    return !(c->seen[function - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER));
}

/* A formal that a direct step takes by value: its tag and fields, with the
 * caller still holding every owner in them. */
static bool c_step_value_formal(const LirC *c, XrLirType type) {
    XrLirTypeView shape;
    return xr_lir_type_view(c->request->module, type, &shape) == XR_LIR_OK && !c_indirect_parameter(c, type) &&
        (shape.kind == XR_LIR_TYPE_NULLABLE || shape.kind == XR_LIR_TYPE_SUM ||
         shape.kind == XR_LIR_TYPE_TUPLE || shape.kind == XR_LIR_TYPE_RECORD || shape.kind == XR_LIR_TYPE_FIXED_ARRAY);
}

static bool c_step_formal(const LirC *c, XrLirType type) {
    return xr_lir_word_scalar(type) || c_managed_leaf(c, type) ||
        xr_lir_task_callable_argument(c->request->module, type) || xr_lir_class_payload(c->request->module, type, NULL) || c_step_value_formal(c, type);
}

static bool c_step_struct_arguments(LirC *c, uint32_t function) {
    const XrLirFunctionData *f = &c->request->module->functions[function - 1];
    uint32_t count = xr_lir_worker_arguments(f->parameter_count, f->parameter_types);
    if (f->consumed_parameter_count || c_typed_class_step(c, function) || c_typed_pair_step(c,function) || c_step_implicit_result_arg(c, function) ||
        c_step_class_receiver(c, function) ||
        c_step_typed_arguments(c, count, f->parameter_types)) return true;
    if (!c_direct_read_step(c, function)) return false;
    /* The entry of a stored function has no packet to read tagged words from. */
    for (uint32_t p = 0; p < count; ++p)
        if (c_step_value_formal(c, f->parameter_types[p]) || xr_lir_iterator_handle(c->request->module, f->parameter_types[p]) ||
            (f->closure.callable && f->parameter_types[p] != XR_LIR_I64) ||
            (xr_lir_class_payload(c->request->module, f->parameter_types[p], NULL) &&
             !xr_lir_class_storage(c->request->module, f->parameter_types[p])) ||
            (f->parameter_types[p] != XR_LIR_STRING && c_managed_leaf(c, f->parameter_types[p]) &&
             !xr_lir_runtime_handle(c->request->module, f->parameter_types[p])))
            return true;
    return false;
}

/* A formal whose owner this body adopts on entry. No later turn names it. */
static bool c_task_consumed_formal(const LirC *c, uint32_t value) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    const XrLirValueData *data = &f->values[value - 1];
    return data->parameter && !data->block && xr_lir_internal_consumes(f, data->instruction);
}

static bool c_task_class_formal(const LirC *c, uint32_t value) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    if (!f->parameter_count || !c->homes || c_task_consumed_formal(c, value)) return false;
    const XrLirValueHome *home = &c->homes->values[value];
    if (!home->parameter || home->owner_count != 1 || home->first_owner != SIZE_MAX) return false;
    if (home->parameter == 1 && f->parameters[0] == value && c_step_class_receiver(c, c->function.id)) return true;
    if ((c_private_direct_step(c, c->function.id) || (f->closure.callable && c_direct_read_step(c, c->function.id))) &&
        home->parameter <= f->parameter_count && f->parameters[home->parameter - 1] == value &&
        xr_lir_class_payload(c->request->module, f->parameter_types[home->parameter - 1], NULL)) return true;
    /* Ordered connections in a direct copy step use the same retain/restore
     * contract as its first Class formal. There is no worker/callable ABI. */
    return !f->closure.callable &&
        !(c->seen[c->function.id - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER)) &&
        !(c->callable_used && c->callable_used[c->function.id - 1]) &&
        c_net_conn_wrapper(c->request->module, f->values[value - 1].type);
}

static bool c_task_managed_leaf(const LirC *c,uint32_t id) {
    const XrLirFunctionData *f=&c->request->module->functions[c->function.id-1];
    const XrLirValueData *value=&f->values[id-1];
    XrLirType type=value->type;
    if (value->parameter && !value->block &&
        (xr_lir_task_class_argument(c->request->module,type) || c_task_class_formal(c, id))) return true;
    return c_managed_leaf(c, type);
}

static bool c_task_owned_leaf(const LirC *c, uint32_t id) {
    return c->homes && c->homes->values[id].owner_count == 1 &&
        !c->homes->values[id].literal_borrow &&
        c_task_managed_leaf(c,id);
}

static uint32_t c_task_channel_owners(const LirC *c, XrLirType type) {
    if (xr_lir_channel_pair(c->request->module, type)) return 2;
    const XrLirSelectArm arm = xr_lir_channel_select_arm(c->request->module, type);
    if (arm.kind == XR_LIR_SELECT_SEND) return xr_lir_channel_scalar(arm.message) ? 1 : 2;
    return arm.kind == XR_LIR_SELECT_CLOSED ? 1 : 0;
}

/* Whether TYPE is the arm that sends a scalar, which has no owner of its own. */
static bool c_task_scalar_send(const LirC *c, XrLirType type) {
    const XrLirSelectArm arm = xr_lir_channel_select_arm(c->request->module, type);
    return arm.kind == XR_LIR_SELECT_SEND && xr_lir_channel_scalar(arm.message);
}
static uint32_t c_task_copied_parameter(LirC *, uint32_t id);
/* The channel ends of a local record that a wait moves into the frame. */
static uint32_t c_task_moved_ends(LirC *c, uint32_t id) {
    return c_task_copied_parameter(c, id) ? 0 : c_task_channel_owners(c, c_value_type(c, id));
}

/* Whether the body starts from tagged arguments. An Iterator keeps all of
 * them that way. */
static bool c_tagged_arguments(const LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    const uint32_t count = xr_lir_worker_arguments(f->parameter_count, f->parameter_types);
    return (count && f->generator && (c->seen[id - 1] & LIR_C_STEP_WORKER)) ||
        xr_lir_task_mixed_parameters(c->request->module, count, f->parameter_types);
}

static bool c_task_borrowed_parameter(LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    const XrLirValueData *value = &f->values[id - 1];
    if (!value->parameter || value->block || c_task_consumed_formal(c, id)) return false;
    if (xr_lir_runtime_handle(c->request->module, value->type) ||
        xr_lir_task_class_argument(c->request->module,value->type) || c_task_class_formal(c, id)) return true;
    if (!c_managed_leaf(c, value->type)) return false;
    return c_step_struct_arguments(c, c->function.id) ||
        (value->type == XR_LIR_STRING && c_tagged_arguments(c, c->function.id));
}

/* A managed leaf a resumed step reloads from its frame field: a borrowed
 * parameter always, since the frame retained it, and any other leaf that no
 * frame home owns. Every resume path uses this one rule. */
static bool c_task_reloaded_leaf(LirC *c, uint32_t id) {
    return c_task_managed_leaf(c, id) && (c_task_borrowed_parameter(c, id) || !c_task_owned_leaf(c, id));
}

/* Weakening a captureless function may create one borrowed alias for a
 * synchronous use. Both its constructor and alias must have no owner home. */
/* A function without an environment in this activation is plain words: its
 * entry, and the module state that it reads if there is any. */
static bool c_task_static_callable(const LirC *c, const XrLirFunctionData *f, const XrLirInstructionView *op) {
    while (op && op->op == XR_LIR_FUNCTION_WEAKEN && xr_lir_internal_unowned_value(f, op->result))
        op = xr_lir_internal_value_definition(f, op->operands[0]);
    return op && op->op == XR_LIR_FUNCTION_REF && op->bits == XR_LIR_CLOSURE_FRAME &&
        (!op->operand_count || c_callable_state_context(c, op));
}

static bool c_task_callable_parameter(LirC *c, uint32_t id) {
    const XrLirValueData *v = &c->request->module->functions[c->function.id - 1].values[id - 1];
    return v->parameter && !v->block && c_callable_type(c, v->type, NULL);
}

/* A value formal of a direct step. */
static bool c_task_value_parameter(LirC *c, uint32_t id) {
    const XrLirValueData *v = &c->request->module->functions[c->function.id - 1].values[id - 1];
    return v->parameter && !v->block && c_direct_read_step(c, c->function.id) && c_step_value_formal(c, v->type) &&
        !c_task_consumed_formal(c, id);
}
/* The plan of a value formal that holds owners, or zero. The caller owns the
 * value, so a frame that keeps it across a wait holds a copy of its own. */
static uint32_t c_task_copied_parameter(LirC *c, uint32_t id) {
    return c_task_value_parameter(c, id) ? c_step_owning_row(c, id) : 0;
}

/* Where a suspended frame finds the one owner it retained for parameter ID,
 * as a member of the saved value, or NULL when it retained none. */
static const char *c_task_parameter_owner(LirC *c, uint32_t id) {
    return c_task_callable_parameter(c, id) ? ".owner" : c_task_borrowed_parameter(c, id) ? "" : NULL;
}

static uint32_t c_task_local_borrow(LirC *c, uint32_t id, XrLirType type);
/* The value that WAIT still needs when it completes, although no later
 * instruction may name it: a fallback, a joined scope, or the cell behind the
 * place of a suspending callee's ref Array formal. The last names a slot of
 * the activation that owns the cell. A module variable is lent only to a call
 * that returns in the same turn, so its place is not kept. */
static uint32_t c_task_held_operand(LirC *c, const XrLirInstructionView *wait, uint32_t argument) {
    uint32_t id = wait->operands[argument];
    if (wait->op == XR_LIR_CHANNEL_RECV_OR) return argument == 1 ? id : 0;
    if (wait->op == XR_LIR_SCOPE_JOIN) return argument == 0 ? id : 0;
    if (c_value_type(c, id) != XR_LIR_ARRAY_REF) return 0;
    if (!c_task_call_site(c, wait)) return 0;
    return c_task_local_borrow(c, id, XR_LIR_ARRAY_REF);
}

/* A formal that a spawned body reads but does not take over, and whose release
 * others can observe. The task holds it until the body ends: the packet that
 * brought it is gone after the first turn, so a parked frame keeps it although
 * no later instruction may name it. A value without identity can go earlier. */
static bool c_task_kept_formal(LirC *c, uint32_t id) {
    if (!(c->seen[c->function.id - 1] & LIR_C_STEP_WORKER)) return false;
    const XrLirValueData *value = &c->request->module->functions[c->function.id - 1].values[id - 1];
    if (!value->parameter || value->block || c_task_consumed_formal(c, id)) return false;
    if (!c_task_borrowed_parameter(c, id)) return false;
    if (value->type == XR_LIR_ARRAY)
        return value->array_element >= XR_LIR_TYPE_COUNT ||
            xr_lir_channel_endpoint(c->request->module, value->array_element);
    return xr_lir_channel_endpoint(c->request->module, value->type) ||
        xr_lir_task_handle(c->request->module, value->type) || xr_lir_task_class_argument(c->request->module, value->type) ||
        xr_lir_hash_table_type(c->request->module, value->type);
}
static bool c_task_leaves(const XrLirBlockData *block, uint32_t instruction) {
    return instruction + 1 == block->instruction_count && !block->instructions[instruction].view.edge_count;
}

/* An SSA result and a successor's block parameters are defined after the
 * boundary. Edge arguments, including await's carried owners, are read on
 * departure. Compute the live set at the exact resume PC for branched CFGs. */
static void c_task_live_operand(uint8_t *row, uint32_t id, bool live) {
    uint8_t mask = (uint8_t)(1u << (id % 8));
    if (live) row[id / 8] |= mask;
    else row[id / 8] &= (uint8_t)~mask;
}

static bool c_task_branch_spills(LirC *c, const XrLirFunctionData *f, uint32_t sites) {
    size_t width = (size_t)f->value_count / 8 + 1;
    c->task_row_bytes = width;
    void *memory = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, sites, width, &memory))) return false;
    c->task_spills = memory;
    memory = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)f->block_count + 1,
        width, &memory))) return false;
    uint8_t *entries = memory;
    uint8_t *current = entries + (size_t)f->block_count * width;
    bool changed;
    do {
        changed = false;
        uint32_t pc = sites;
        for (uint32_t end = f->block_count; end; --end) {
            const XrLirBlockData *block = &f->blocks[end - 1];
            memset(current, 0, width);
            if (block->instruction_count && c_task_leaves(block, block->instruction_count - 1))
                for (uint32_t p = 0; p < f->parameter_count; ++p)
                    if (c_task_kept_formal(c, f->parameters[p])) c_task_live_operand(current, f->parameters[p], true);
            for (uint32_t i = block->instruction_count; i; --i) {
                const XrLirInstructionView *v = &block->instructions[i - 1].view;
                if (!c_request_poll(c)) { xr_compile_resources_free(entries); return false; }
                for (uint32_t e = 0; e < v->edge_count; ++e) {
                    const XrLirEdgeView *edge = &v->edges[e];
                    const uint8_t *target = entries + (size_t)(edge->target - 1) * width;
                    for (size_t n = 0; n < width; ++n) current[n] |= target[n];
                    for (uint32_t a = 0; a < edge->argument_count; ++a)
                        c_task_live_operand(current, edge->arguments[a], true);
                }
                if (v->result) c_task_live_operand(current, v->result, false);
                if (c_task_boundary(c, v)) {
                    for (uint32_t a = 0; a < v->operand_count; ++a) {
                        uint32_t held = c_task_held_operand(c, v, a);
                        if (held) c_task_live_operand(current, held, true);
                    }
                    --pc;
                    memcpy(c->task_spills + (size_t)pc * width, current, width);
                }
                for (uint32_t a = 0; a < v->operand_count; ++a)
                    c_task_live_operand(current, v->operands[a], true);
            }
            for (uint32_t p = 0; p < block->parameter_count; ++p)
                c_task_live_operand(current, block->parameters[p], false);
            uint8_t *entry = entries + (size_t)(end - 1) * width;
            if (memcmp(current, entry, width)) {
                memcpy(entry, current, width);
                changed = true;
            }
        }
    } while (changed);
    memset(current, 0, width);
    for (uint32_t pc = 0; pc < sites; ++pc) {
        if (!c_request_poll(c)) { xr_compile_resources_free(entries); return false; }
        const uint8_t *row = c->task_spills + (size_t)pc * width;
        for (size_t n = 0; n < width; ++n) current[n] |= row[n];
    }
    for (uint32_t id = 1; id <= f->value_count; ++id)
        c->task_live[id].spilled = (current[id / 8] & (1u << (id % 8))) != 0;
    xr_compile_resources_free(entries);
    return true;
}

/* Rebuild a local borrow from its cell after reattaching this activation.
 * A State place is the address of a record of this turn and cannot be saved. */
static uint32_t c_task_local_borrow(LirC *c, uint32_t id, XrLirType type) {
    if (!c->homes || !c->homes->bindings ||
        c->homes->bindings[id].kind != XR_LIR_HOME_BINDING_CELL_BORROW) return 0;
    uint32_t source = c->homes->bindings[id].source;
    if (!source || source > c->view.value_count || c->homes->bindings[source].kind != XR_LIR_HOME_BINDING_LOCAL)
        return 0;
    XrLirType cell;
    switch (type) {
    case XR_LIR_STRING_REF: cell = XR_LIR_STRING_CELL; break;
    case XR_LIR_ARRAY_REF: cell = XR_LIR_ARRAY_CELL; break;
    case XR_LIR_MAP_STRING_I64_REF: cell = XR_LIR_MAP_STRING_I64_CELL; break;
    default: return 0;
    }
    return c_value_type(c, source) == cell ? source : 0;
}

static void c_task_frame(LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c->task_parks_frame = false;
    bool direct_result = c_direct_step_result_target(c, c->function.id);
    bool result_calls = false, staged_calls = false;
    c->task_parks_aggregates = false;
    if (!(c->seen[c->function.id - 1] & LIR_C_TASK_BODY)) return;
    bool accepts_ref =
        !(c->seen[c->function.id - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER));
    bool direct_read = c_direct_read_step(c, c->function.id);
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (!xr_lir_word_scalar(f->parameter_types[p]) &&
            !(accepts_ref && (f->parameter_types[p] == XR_LIR_ARRAY_REF || f->parameter_types[p] == XR_LIR_STRING_REF ||
                f->parameter_types[p] == XR_LIR_I64_REF || xr_lir_collection_ref(c->request->module, f->parameter_types[p]) ||
                xr_lir_inline_ref_payload(c->request->module, f->parameter_types[p]))) &&
            !(direct_read && c_step_value_formal(c, f->parameter_types[p])) &&
            !c_task_callable_parameter(c, f->parameters[p]) && !xr_lir_internal_consumes(f, p) &&
            !c_task_borrowed_parameter(c, f->parameters[p]) &&
            !(p + 1 == f->parameter_count && f->parameter_types[p] == XR_LIR_STATE)) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation parameter type"); return;
        }
    if ((f->error && !f->task_error_literal && !xr_lir_fieldless_error(c->request->module, f->error, NULL) &&
            !c_direct_payload_error_step(c, c->function.id)) ||
        (!xr_lir_task_continuation_result(f->result) &&
            !direct_result && !xr_lir_nullable_bytes(c->request->module, f->result) &&
            xr_lir_class_storage(c->request->module, f->result) != XR_NATIVE_DECLARATION_NET_CONN_STORAGE)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation signature");
        return;
    }
    void *memory = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)f->value_count + 1,
        sizeof(*c->task_live), &memory))) return;
    c->task_live = memory;
    /* The initial local-owner family uses an acyclic chain. Derive live ranges
     * from definitions and uses, including explicit owner releases. */
    uint32_t epoch = 0;
    bool branched = false, select = false, managed_select = false, sleep = false, timeout = false;
    bool native_wait = false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t p = 0; p < block->parameter_count; ++p)
            c->task_live[block->parameters[p]].birth = epoch;
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            /* A checked child can resume directly into owner cleanup. Park
             * the real frame so restoring those homes cannot allocate. */
            if (c->homes && c->homes->owned_frame_needed && i + 1 < block->instruction_count &&
                block->instructions[i + 1].view.op == XR_LIR_FAIL_STATUS && c_task_call_site(c, v))
                c->task_parks_aggregates = true;
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                uint32_t id = v->operands[a];
                c_task_use(c, id, epoch);
                if (f->values[id - 1].type == XR_LIR_I64_CELL)
                    c->task_live[id].cell_use |= c_task_cell_use(c, v, a);
            }
            if (v->op == XR_LIR_CHANNEL_SELECT) {
                select = true;
                if (c->homes && c->homes->values[v->result].owner_count) managed_select = true;
            }
            if ((v->op == XR_LIR_CALL_NATIVE || v->op == XR_LIR_ITERATOR_ADVANCE) && xr_lir_internal_suspends(v))
                native_wait = true;
            if (v->op == XR_LIR_SLEEP)
                sleep = true;
            if (v->op == XR_LIR_TASK_TIMEOUT) timeout = true;
            result_calls |= c_direct_step_result_call(c, v) || c_indirect_placed_step(c, f, v);
            staged_calls |= c_step_staged_call(c, f, v);
            if (c_task_boundary(c, v)) ++epoch;
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                uint32_t held = c_task_held_operand(c, v, a);
                if (held) c_task_use(c, held, epoch);
            }
            for (uint32_t p = 0; p < f->parameter_count && c_task_leaves(block, i); ++p)
                if (c_task_kept_formal(c, f->parameters[p])) c_task_use(c, f->parameters[p], epoch);
            if (v->result) c->task_live[v->result].birth = epoch;
            for (uint32_t e = 0; e < v->edge_count; ++e) {
                if (v->edge_count != 1 || v->edges[e].target != b + 2) branched = true;
                for (uint32_t a = 0; a < v->edges[e].argument_count; ++a) {
                    uint32_t id = v->edges[e].arguments[a];
                    c_task_use(c, id, epoch);
                    if (f->values[id - 1].type == XR_LIR_I64_CELL)
                        c->task_live[id].cell_use |= C_TASK_CELL_OTHER_ADDRESS_USE;
                }
            }
        }
    }
    if (branched && epoch && !c_task_branch_spills(c, f, epoch)) return;
    c_text(c, "typedef struct { ");
    if (c->seen[c->function.id - 1] & LIR_C_TASK_CALLER) c_text(c, "XrtTaskCaller caller; ");
    c_text(c, "uint32_t pc;\n");
    if (direct_result) c_text(c, "    XrlDirectStepResult *result_out;\n");
    if (result_calls) c_text(c, "    XrlDirectStepResult step_result;\n");
    if (staged_calls) {
        c_text(c,"    union {\n");
        for (uint32_t b = 0; b < f->block_count && c_request_poll(c); ++b)
            for (uint32_t i = 0; i < f->blocks[b].instruction_count && c_request_poll(c); ++i) {
                const XrLirInstructionView *call = &f->blocks[b].instructions[i].view;
                if (!c_step_staged_call(c, f, call)) continue;
                if (!call->callee) {
                    if (call->type != XR_LIR_UNIT) c_format(c, "        %s b%u_i%u;\n", c_type(c, call->type), b, i);
                    if (call->op == XR_LIR_INVOKE_INDIRECT)
                        c_format(c, "        %s b%u_e%u;\n", c_type(c, c_invoked_error(c, call)), b, i);
                    continue;
                }
                const XrLirFunctionData *callee = &c->request->module->functions[call->callee - 1];
                if (c_step_stages_result(c, call->callee))
                    c_format(c, "        %s b%u_i%u;\n", c_type(c, callee->result), b, i);
                if (callee->error) c_format(c, "        %s b%u_e%u;\n", c_type(c, callee->error), b, i);
            }
        c_text(c,"    } staged_result;\n");
    }
    bool managed = c->homes && c->homes->owned_frame_needed;
    c->task_parks_frame = managed && (sleep || native_wait || timeout || managed_select ||
        (c->seen[c->function.id - 1] & LIR_C_CHANNEL_WAIT));
    if (sleep) c_text(c, "    XrtSleepWait sleep;\n");
    if (native_wait) c_text(c, "    XrtNativeWait native;\n");
    if (timeout) c_text(c, "    XrtTaskHandle timeout_wait;\n");
    if (select) c_text(c, "    XrtChannelI64Select selection;\n");
    if (c->seen[c->function.id - 1] & LIR_C_CHANNEL_WAIT)
        c_text(c, "    XrtChannelI64Wait wait;\n    XrtScheduler *tasks;\n");
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        if (!c->task_spills) c->task_live[id].spilled = c->task_live[id].birth < c->task_live[id].last;
        XrLirType type = f->values[id - 1].type;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
        XrLirTypeView shape;
        bool plain_local = xr_lir_type_view(c->request->module, type, &shape) == XR_LIR_OK &&
            (shape.kind == XR_LIR_TYPE_RECORD || shape.kind == XR_LIR_TYPE_TUPLE || shape.kind == XR_LIR_TYPE_SUM ||
             shape.kind == XR_LIR_TYPE_NULLABLE || shape.kind == XR_LIR_TYPE_CLASS ||
             xr_lir_fixed_record_array(c->request->module, type));
        bool state_context = definition && definition->op == XR_LIR_FUNCTION_REF &&
            c_callable_state_context(c, definition);
        if (c->step_callables && definition && definition->op == XR_LIR_FUNCTION_REF &&
            definition->operand_count && !state_context && definition->bits == XR_LIR_CLOSURE_FRAME) {
            c_error(c,XR_LIR_C_UNSUPPORTED,"borrowed stack captures in a resumable caller"); return;
        }
        /* A fieldless business error is just its tag. It may outlive a
         * suspending cleanup before the original throw is delivered. */
        bool error_value = xr_lir_fieldless_error(c->request->module,type,NULL);
        bool local_only = !c->task_live[id].spilled && definition &&
            (type == XR_LIR_ARRAY || type == XR_LIR_ARRAY_CELL || type == XR_LIR_STATE_REF ||
             plain_local || definition->op == XR_LIR_VALUE_REF_STATE);
        bool static_callable = c_task_static_callable(c, f, definition);
        bool managed_leaf = c_task_managed_leaf(c,id) && (!c->task_live[id].spilled ||
            c_task_borrowed_parameter(c, id) || c_task_owned_leaf(c, id) || (c->homes && c->homes->values[id].literal_borrow));
        /* The driver keeps both the root capability and its read-only worker view alive. */
        bool state = type == XR_LIR_STATE && f->parameter_count && id == f->parameters[f->parameter_count - 1];
        /* The reference of a module member stays at one address for as long
         * as the module state. */
        bool member = type == XR_LIR_STATE_REF;
        bool turn_cell = type == XR_LIR_I64_CELL && definition && definition->op == XR_LIR_CELL_NEW &&
            c->task_live[id].cell_use && !(c->task_live[id].cell_use & C_TASK_CELL_OTHER_ADDRESS_USE);
        bool optional_i64 = xr_lir_type_view(c->request->module, type, &shape) == XR_LIR_OK &&
            shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_I64;
        /* A value without owners is saved and reloaded whole, as a scalar is. */
        bool plain_row = c_plain_value(c, id) && !c->homes->values[id].parameter;
        bool channel_result = definition && (definition->op == XR_LIR_CHANNEL_RECV ||
            definition->op == XR_LIR_CHANNEL_RECV_TIMEOUT || definition->op == XR_LIR_CHANNEL_TRY_RECV ||
            xr_lir_channel_send(definition->op) || definition->op == XR_LIR_CHANNEL_SELECT);
        uint32_t owners = c_task_channel_owners(c, type);
        bool channel_record = owners && c->homes && c->homes->values[id].owner_count == owners &&
            !c->homes->values[id].parameter;
        /* The local home holds both the payload and its registered owners.
         * Reattach that same home after suspension, including for class handles. */
        bool aggregate = type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(c->request->module, type, &shape) == XR_LIR_OK &&
            (shape.kind == XR_LIR_TYPE_NULLABLE || shape.kind == XR_LIR_TYPE_SUM ||
             shape.kind == XR_LIR_TYPE_TUPLE || shape.kind == XR_LIR_TYPE_RECORD ||
             shape.kind == XR_LIR_TYPE_CALLABLE || shape.kind == XR_LIR_TYPE_CLASS ||
             xr_lir_fixed_record_array(c->request->module, type) ||
             xr_lir_cell_value_type(c->request->module, type, NULL));
        const XrLirHomeBindingKind binding = c->homes && c->homes->bindings ?
            c->homes->bindings[id].kind : XR_LIR_HOME_BINDING_NONE;
        /* A local cell has a real slot in this activation, which can be
         * reconstructed from the same frame after reattaching it. */
        bool local_cell = (type == XR_LIR_ARRAY_CELL || type == XR_LIR_STRING_CELL ||
            type == XR_LIR_MAP_STRING_I64_CELL || type == XR_LIR_I64_CELL) &&
            binding == XR_LIR_HOME_BINDING_LOCAL;
        bool local_value_cell = binding == XR_LIR_HOME_BINDING_LOCAL && xr_lir_value_ref_payload(c->request->module, type);
        /* The place it names stays at its address while its owner is parked. */
        bool inline_ref = binding != XR_LIR_HOME_BINDING_LOCAL && xr_lir_inline_ref_payload(c->request->module, type);
        bool aggregate_home = aggregate && !owners && c->homes &&
            (c->homes->values[id].owner_count || c->homes->values[id].value_home) &&
            !c->homes->values[id].parameter && !c->homes->values[id].landing && c->homes->values[id].offset != SIZE_MAX;
        /* A local readonly Slice names a window and keeper in the same
         * managed frame. Park the bundle, never a bare window or a loan
         * from the caller's activation. */
        bool local_view = c->homes && c->homes->values[id].view_storage == XR_LIR_SLICE_STORAGE_LOCAL_KEEPER &&
            c_slice_type(c, type) && c_view_value_valid(c, c->homes, id);
        if (c->task_live[id].spilled && (local_cell || local_value_cell || aggregate_home || local_view ||
            c_task_local_borrow(c, id, type))) {
            c->task_live[id].parked_aggregate = true;
            c->task_parks_aggregates = true;
            continue;
        }
        bool local_home = !c->task_live[id].spilled && c->homes &&
            (c->homes->values[id].value_home || c->homes->values[id].owner_count);
        /* A block argument that no suspension separates from its uses is an
         * ordinary C local of this activation. */
        bool local_row = !c->task_live[id].spilled && !definition && f->values[id - 1].parameter &&
            c_step_value_formal(c, type) && c->homes &&
            !c->homes->values[id].parameter && !c->homes->values[id].landing;
        /* An incoming place of a String, an Array, a Map, a Set or an integer
         * names a slot of a caller's activation, which stays parked at the same address
         * until this step ends. */
        bool owner_place = type == XR_LIR_STRING_REF || type == XR_LIR_ARRAY_REF ||
            xr_lir_collection_ref(c->request->module, type);
        bool caller_place = binding == XR_LIR_HOME_BINDING_PARAMETER && (owner_place || type == XR_LIR_I64_REF);
        /* A continuation reconstructs every other place from its own frame. */
        bool active_ref = caller_place || (!c->task_live[id].spilled &&
            ((owner_place &&
              (binding == XR_LIR_HOME_BINDING_PARAMETER || binding == XR_LIR_HOME_BINDING_CELL_BORROW ||
               binding == XR_LIR_HOME_BINDING_STATE_BORROW)) ||
             c_task_local_borrow(c, id, type)));
        bool entry_value = c_task_value_parameter(c, id) || (!c->task_live[id].spilled && c_task_consumed_formal(c, id));
        bool scalar = (type >= XR_LIR_I1 && type <= XR_LIR_F64) || type == XR_LIR_RUNE ||
            xr_lir_internal_enum_tag_count(c->request->module,type) != 0;
        /* A field borrowed from a sum, and a part of any value, is read in
         * this step from the home of the whole, which the step keeps. */
        bool lent = !c->task_live[id].spilled && c->homes && c->homes->values[id].borrow_source;
        if (!c_task_callable_parameter(c,id) && !local_value_cell && !local_cell && !local_home && !local_row && !optional_i64 && !plain_row && !lent &&
            !c_step_i64_pair(c->request->module,type) &&
            !c_direct_step_tuple(c->request->module, type) && !channel_result && !channel_record && !local_only && !static_callable &&
            !error_value && !state && !member && !managed_leaf && !active_ref && !entry_value && type != XR_LIR_TASK_GROUP &&
            !scalar && !inline_ref && !turn_cell && !local_view) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation with managed or borrowed local storage");
            return;
        }
        if (c->task_live[id].spilled)
            c_format(c, "    %s v%" PRIu32 ";\n", turn_cell ? "int64_t" : c_type(c, type), id);
        if (c->task_live[id].spilled && c_task_copied_parameter(c, id)) c_format(c, "    uint8_t copied%" PRIu32 ";\n", id);
    }
    c->task_parks_frame |= c->task_parks_aggregates;
    if (managed && c->task_parks_frame) c_text(c, "    XrtManagedFrame *owned; XrtManagedRoot *root;\n");
    c_format(c, "} XrlTaskFrame%" PRIu32 ";\nstatic void xrl_task_drop%" PRIu32 "(void *saved) {\n"
        "    XrlTaskFrame%" PRIu32 " *frame = saved;\n", c->function.id, c->function.id, c->function.id);
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        if (!c->task_live[id].spilled) continue;
        uint32_t owners = c_task_moved_ends(c, id);
        if (owners) {
            for (uint32_t end = 0; end < owners; ++end)
                c_format(c, "    if (frame->v%" PRIu32 ".f%u) xrt_managed_drop(frame->v%" PRIu32 ".f%u);\n", id, end, id, end);
        } else if (c_task_copied_parameter(c, id)) {
            uint32_t row = c_task_copied_parameter(c, id);
            if (c_value_helper_use(c, row, LIR_C_VALUE_DROP))
                c_format(c, "    if (frame->copied%" PRIu32 ") xrl_drop_%" PRIu32 "(&frame->v%" PRIu32 ");\n", id, row, id);
        } else if (c_task_parameter_owner(c, id) || c_task_owned_leaf(c, id)) {
            const char *owner = c_task_parameter_owner(c, id);
            if (!owner) owner = "";
            c_format(c, "    if (frame->v%" PRIu32 "%s) xrt_managed_drop(frame->v%" PRIu32 "%s);\n", id, owner, id, owner);
        } else if (f->values[id - 1].type == XR_LIR_TASK_GROUP)
            c_format(c, "    xrt_native_scope_drop(frame->v%" PRIu32 ");\n", id);
    }
    if (native_wait) c_text(c, "    xrt_native_wait_drop(&frame->native);\n");
    if (managed && c->task_parks_frame)
        c_text(c,"    if (frame->owned) (void)xrt_managed_frame_discard(&frame->owned);\n");
    if (sleep) c_text(c, "    xrt_native_sleep_drop(&frame->sleep);\n");
    if (timeout) c_text(c, "    if (frame->timeout_wait) xrt_native_task_unwind_release(frame->timeout_wait, 0);\n");
    if (result_calls) c_text(c, "    xrt_managed_drop(frame->step_result.owner);\n");
    if (staged_calls)
        c_text(c,"    if (frame->step_result.staged_drop) frame->step_result.staged_drop(&frame->staged_result);\n");
    if (select) c_text(c, "    xrt_native_channel_i64_select_drop(&frame->selection);\n");
    if (c->seen[c->function.id - 1] & LIR_C_CHANNEL_WAIT) c_text(c, "    xrt_native_channel_i64_wait_drop(&frame->wait);\n");
    c_text(c, "    xrt_native_task_frame_free(frame);\n}\n");
}

static uint32_t c_task_boundaries(const LirC *c, const XrLirFunctionData *f) {
    uint32_t count = 0;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i)
            count += c_task_boundary(c, &f->blocks[b].instructions[i].view);
    return count;
}

/* The argument that a fresh step always has and the resume entry never names,
 * or NULL. */
static const char *c_step_argument(const LirC *c) {
    if (c_compact_task(c, c->function.id)) return NULL;
    if (xr_lir_worker_arguments(c->view.parameter_count, c->view.parameter_types)) return "args";
    return c->view.parameter_count ? "p0" : NULL;
}

/* A saved frame always goes on where it waited, so the last place is not
 * compared. A step without a frame has its arguments. An entry that passes
 * neither would run the start of the body on nothing, and a C compiler that
 * inlines the body there has to be told that it does not. */
static void c_task_dispatch(LirC *c) {
    if (!c->task_live) return;
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    const uint32_t last = c_task_boundaries(c, f);
    c_format(c, "    XrlTaskFrame%" PRIu32 " *frame = saved;\n", c->function.id);
    if (c_direct_step_result_target(c, c->function.id))
        c_text(c, "    XrlDirectStepResult *xrl_result_out = frame ? frame->result_out : args ? args->result_out : NULL;\n"
            "    XrlDirectStepResult ***xrl_result_pending = !frame && args ? args->result_pending : NULL;\n");
    /* Channel waits pass the scheduler; the frame keeps it across suspensions. */
    if (c->seen[c->function.id - 1] & LIR_C_CHANNEL_WAIT)
        c_text(c, "    XrtScheduler *xrl_tasks = frame ? frame->tasks : NULL;\n    (void)xrl_tasks;\n");
    c_wait_state(c);
    c_text(c, "    if (frame) {\n");
    uint32_t pc = 0;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            if (!c_task_boundary(c, &block->instructions[i].view)) continue;
            ++pc;
            if (pc < last) c_format(c, "        if (frame->pc == %" PRIu32 ")", pc);
            else c_text(c, "       ");
            c_text(c, " {\n");
            for (uint32_t id = 1; id <= f->value_count; ++id)
                if (c_task_spilled(c, id, pc) && !c->task_live[id].parked_aggregate && !c_task_managed_leaf(c,id) &&
                    !c_task_moved_ends(c, id)) {
                    if (f->values[id - 1].type == XR_LIR_I64_CELL) {
                        c_format(c, "            xrl_cell_%u = frame->v%u; v%u = &xrl_cell_%u;\n", id, id, id, id);
                    } else {
                        c_text(c, "            ");
                        c_value(c, id);
                        c_format(c, " = frame->v%" PRIu32 ";\n", id);
                        if (f->values[id - 1].type == XR_LIR_STATE_REF) c_state_reference_cache(c, id, 0);
                    }
                }
            c_format(c, "            goto xrl_resume%" PRIu32 ";\n        }\n", pc);
        }
    }
    c->task_pc = 0;
    c_text(c, "    }\n");
    const char *argument = c_step_argument(c);
    if (argument) c_format(c, "    if (!%s) XRT_STEP_UNREACHABLE();\n", argument);
}

/* The function a task of this body starts from: its arguments arrive tagged
 * or as integers, and a start of integers may suspend. */
static const char *c_task_worker_prefix(const LirC *c, const XrLirFunctionView *view, bool may_suspend) {
    uint32_t count = xr_lir_worker_arguments(view->parameter_count, view->parameter_types);
    if (view->generator || xr_lir_task_mixed_parameters(c->request->module, count, view->parameter_types))
        return "xrl_mixed_start";
    return may_suspend ? "xrl_start" : "xrl_worker";
}

static const char *c_task_argument_member(XrLirType type) {
    return xr_lir_word_scalar(type) ? "scalar" : "managed";
}

/* An adopted argument leaves the task's record, which then has nothing left
 * to release for it. */
static void c_task_read_mixed_argument(LirC *c, uint32_t index) {
    XrLirType type = c->view.parameter_types[index];
    const bool consumed = xr_lir_function_consumes(&c->view, index);
    if (xr_lir_task_callable_argument(c->request->module, type))
        c_format(c, consumed ? "xrt_task_argument_function_take(&args[%u])" : "*xrt_task_argument_function(&args[%u])", index);
    else if (consumed)
        c_format(c, "xrt_managed_home_take(&args[%u].as.managed)", index);
    else if (xr_lir_task_word_argument(type)) {
        char word[32];
        snprintf(word, sizeof(word), "args[%" PRIu32 "].as.scalar", index);
        c_from_word(c, type, word);
    } else c_format(c, "args[%u].as.%s", index, c_task_argument_member(type));
}
static void c_task_read_argument(LirC *c, bool mixed, uint32_t index) {
    char word[24];
    if (mixed) {
        c_task_read_mixed_argument(c, index);
        return;
    }
    snprintf(word, sizeof(word), "args[%" PRIu32 "]", index);
    c_from_word(c, c->view.parameter_types[index], word);
}

static void c_task_worker_error(LirC *c, bool step, uint32_t variants) {
    uint32_t literal = c->view.task_error_literal;
    if (literal) {
        c_format(c, "    if (worker_failed) {\n"
            "        (void)xrt_native_worker_error_take(xrt_exec_current(), &xrl_value_image, "
            "xrl_error_metadata%u, sizeof(xrl_error_metadata%u), &worker_error, sizeof(worker_error));\n"
            "        %s\n    }\n", literal, literal,
            step ? "return (XrtTaskStep){.failed=true};" : "return (XrtTaskResult){0};");
    } else {
        c_format(c, step ? "    if (worker_failed) return (XrtTaskStep){.result={.kind=XRT_TASK_ERROR, .value=%s}};\n" :
            "    if (worker_failed) return (XrtTaskResult){.kind=XRT_TASK_ERROR, .value=%s};\n",
            variants == 1 ? "0" : "worker_error.tag");
    }
}

static void c_task_worker(LirC *c, bool may_suspend) {
    uint32_t count = xr_lir_worker_arguments(c->view.parameter_count, c->view.parameter_types);
    bool has_state = count != c->view.parameter_count;
    const char *prefix = c_task_worker_prefix(c, &c->view, may_suspend);
    bool mixed = strcmp(prefix, "xrl_mixed_start") == 0;
    if (mixed) {
        c_format(c, "static XrtTaskStep %s%" PRIu32 "(void *context) {\n    %sXrtTaskArgument *args = context;%s\n", prefix,
            c->function.id, c->view.consumed_parameter_count ? "" : "const ", count ? "" : " (void)args;");
    } else {
        c_format(c, "static %s %s%" PRIu32 "(const int64_t *args, uint32_t count) {\n"
            "    (void)args; (void)count;\n", may_suspend ? "XrtTaskStep" : "XrtTaskResult", prefix, c->function.id);
    }
    if (c_task_step(c, c->function.id)) {
        c_text(c, "    return "); c_fresh_step_call(c, c->function.id);
        const bool fields = c_step_struct_arguments(c, c->function.id);
        if (fields && count) {
            c_format(c, ", &(XrlStepArgs%u){", c->function.id);
            for (uint32_t p = 0; p < count; ++p) {
                c_format(c, "%s.p%u=", p ? ", " : "", p);
                c_task_read_argument(c, mixed, p);
            }
            c_text(c, "}");
        } else c_text(c, fields ? ", NULL" : count ? ", args" : "");
        c_format(c, "%s);\n}\n", has_state ? ", xrt_native_worker_state()" : "");
        return;
    }
    /* A typed body reports its business error through a separate receiver.
     * Only fieldless variants fit in the ordinal lane. */
    uint32_t variants = 0;
    bool typed = c->view.error != XR_LIR_TYPE_INVALID;
    if (typed && !c->view.task_error_literal && !xr_lir_fieldless_error(c->request->module, c->view.error, &variants)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "typed worker lost its fieldless error receiver");
        return;
    }
    const char *owner_kind = c_task_owner_kind(c->view.result);
    /* The argument that the body hands back: it goes in and out through the
     * landing of the result. */
    const uint32_t landing = xr_lir_landing_formal(c->request->module, c->function.id, NULL);
    bool step = may_suspend || mixed;
    const char *failed = step ? "return (XrtTaskStep){.failed=true};" : "return (XrtTaskResult){0};";
    if (typed) c_format(c, "    %s worker_error = {0};\n", c_type(c, c->view.error));
    if (owner_kind) {
        c_text(c, "    static const size_t offsets[] = {0};\n"
            "    static const XrtManagedFrameSpec spec = {.slot_count=1, .payload_size=sizeof(XrtManagedHeader *),"
            " .payload_alignment=_Alignof(XrtManagedHeader *), .owned_offsets=offsets};\n"
            "    XrtManagedRoot *root = xrt_native_managed_root(0); XrtManagedFrame *landing = NULL; void *storage = NULL;\n");
        c_text(c, "    XrtManagedStatus status = xrt_managed_frame_enter_payload(root, &spec, &landing, &storage);\n");
        c_text(c, "    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, 0);\n");
        c_text(c, "    XrtManagedHeader **slots = storage;\n    ");
        if (landing) {
            c_text(c, "xrt_managed_home_store(slots, ");
            c_task_read_mixed_argument(c, landing - 1);
            c_text(c, ");\n    ");
        }
    } else if (typed) {
        if (c->view.result != XR_LIR_UNIT) c_format(c, "    %s value = 0;\n", c_type(c, c->view.result));
        c_text(c, "    ");
    } else c_text(c, c->view.result == XR_LIR_UNIT ? "    " : "    int64_t value = ");
    if (typed) c_text(c, "uint8_t worker_failed = ");
    c_function_name(c, c->function.id);
    c_text(c, "(");
    bool separated = false;
    if (owner_kind) {
        c_format(c, "(XrlLanding_%u){landing, 0, slots}", c->function.id);
        separated = true;
    }
    for (uint32_t a = 0; a < count; ++a) {
        if (a + 1 == landing) continue;
        if (separated) c_text(c, ", ");
        c_task_read_argument(c, mixed, a);
        separated = true;
    }
    if (has_state) {
        c_text(c, separated ? ", xrt_native_worker_state()" : "xrt_native_worker_state()");
        separated = true;
    }
    if (typed && !owner_kind && c->view.result != XR_LIR_UNIT) {
        c_text(c, separated ? ", &value" : "&value");
        separated = true;
    }
    if (typed) c_text(c, separated ? ", &worker_error" : "&worker_error");
    if (owner_kind) {
        c_text(c, ");\n");
        if (c->view.may_suspend)
            c_format(c, "    if (xrt_exec_current()->status != XRT_STATUS_OK) {\n"
                "        (void)xrt_managed_frame_leave(root, landing); %s\n    }\n", failed);
        c_text(c, "    XrtManagedHeader *value = NULL;\n");
        if (typed) c_text(c, "    if (!worker_failed) value = xrt_managed_home_take(slots);\n");
        else c_text(c, "    value = xrt_managed_home_take(slots);\n");
        c_text(c, "    status = xrt_managed_frame_leave(root, landing);\n"
            "    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, 0);\n");
        if (typed) c_task_worker_error(c, step, variants);
        c_format(c, step ? "    return (XrtTaskStep){.result={.kind=%s, .managed=value}};\n}\n" :
            "    return (XrtTaskResult){.kind=%s, .managed=value};\n}\n", owner_kind);
        return;
    }
    c_text(c, ");\n");
    if (c->view.may_suspend)
        c_format(c, "    if (xrt_exec_current()->status != XRT_STATUS_OK) %s\n", failed);
    if (typed) c_task_worker_error(c, step, variants);
    c_text(c, "    return ");
    c_text(c, step ? "(XrtTaskStep){.result={.kind=XRT_TASK_VALUE" : "(XrtTaskResult){.kind=XRT_TASK_VALUE");
    if (c->view.result != XR_LIR_UNIT) c_text(c, ", .value=value");
    c_text(c, step ? "}};\n}\n" : "};\n}\n");
}

/* The tag of an argument that is not a function value. */
static const char *c_task_argument_kind(const LirC *c, XrLirType type) {
    const XrLirModule *module = c->request->module;
    switch (type) {
    case XR_LIR_SENDER_STRING: return "SENDER_STRING";
    case XR_LIR_RECEIVER_STRING: return "RECEIVER_STRING";
    case XR_LIR_STRING: return "STRING";
    case XR_LIR_ATOMIC_I64: return "ATOMIC_I64";
    case XR_LIR_ATOMIC_BOOL: return "ATOMIC_BOOL";
    case XR_LIR_I1: return "BOOL";
    default: break;
    }
    if (xr_lir_task_word_argument(type)) return "I64";
    if (xr_lir_channel_scalar(xr_lir_channel_element(module, type, true))) return "SENDER_I64";
    if (xr_lir_channel_scalar(xr_lir_channel_element(module, type, false))) return "RECEIVER_I64";
    if (xr_lir_shared_class(module, type)) return "SHARED_CLASS";
    const uint32_t storage = xr_lir_net_argument_storage(module, type);
    return storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE ? "NET_LISTENER" :
        storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE ? "NET_CONN" : "MANAGED";
}

/* The tagged arguments of V, whose operands from FIRST on have TYPES. */
static void c_task_mixed_arguments(LirC *c, const XrLirInstructionView *v, uint32_t first, uint32_t count,
    const XrLirType *types) {
    c_text(c, "(const XrtTaskArgument[]){");
    const XrLirModule *module = c->request->module;
    for (uint32_t a = 0; a < count; ++a) {
        if (a) c_text(c, ", ");
        if (xr_lir_task_callable_argument(module, types[a])) {
            c_format(c, "{.kind=XRT_TASK_ARGUMENT_FUNCTION, %s.as.function=(const XrtFunction[]){",
                c_argument_consumed(c, v, first + a) ? ".moved=true, " : "");
            c_passed_argument(c, v, types[a], first + a);
            c_text(c, "}}");
            continue;
        }
        c_format(c, "{.kind=XRT_TASK_ARGUMENT_%s, %s.as.%s=", c_task_argument_kind(c, types[a]),
            c_argument_consumed(c, v, first + a) ? ".moved=true, " : "",
            c_task_argument_member(types[a]));
        if (xr_lir_task_word_argument(types[a])) c_word(c, types[a], v->operands[first + a]);
        else c_passed_argument(c, v, types[a], first + a);
        c_text(c, "}");
    }
    c_text(c, "}");
}

static void c_task_arguments(LirC *c, const XrLirInstructionView *v) {
    if (!v->operand_count) { c_text(c, "NULL"); return; }
    c_text(c, "(const int64_t[]){");
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        if (a) c_text(c, ", ");
        c_word(c, c_value_type(c, v->operands[a]), v->operands[a]);
    }
    c_text(c, "}");
}

/* Held Array and String metadata lives in C locals. Publish it while the
 * original activation is live and rebuild the view after adopting its owner. */
static void c_task_held_views(LirC *c, bool restore) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        if (!c_task_spilled(c, id, c->task_pc) || !c_held(c, id)) continue;
        bool string = f->values[id - 1].type == XR_LIR_STRING;
        if (restore) {
            if (string) c_held_text_load(c, id);
            else c_held_load(c, id);
        } else if (string) c_held_text_flush(c, id);
        else c_held_flush(c, id);
    }
}

static void c_task_save_frame_values(LirC *c, uint32_t site, const char *previous);
static void c_task_resume_homes(LirC *c);

static void c_task_prepare_captures(LirC *, uint32_t site, bool managed, const char *previous);

/* A pending first call hands back the pointer slot of its real continuation.
 * The caller must bind it before making the pending step visible. */
static void c_task_save_result_target(LirC *c) {
    if (c_direct_step_result_target(c, c->function.id))
        c_text(c, "        frame->result_out = xrl_result_pending ? NULL : xrl_result_out;\n"
            "        if (xrl_result_pending) *xrl_result_pending = &frame->result_out;\n");
}

/* Assign first, then clear the old field before another capture can fail. */
static void c_task_save_field(LirC *c, uint32_t id, const char *previous) {
    c_format(c, "        frame->v%" PRIu32 " = ", id);
    if (c_value_type(c, id) == XR_LIR_I64_CELL) c_format(c, "xrl_cell_%u", id);
    else c_value(c, id);
    c_text(c, ";\n");
    if (previous && c_value_type(c, id) == XR_LIR_TASK_GROUP)
        c_format(c, "        if (%s) %s->v%" PRIu32 " = 0;\n", previous, previous, id);
}

static void c_task_save_values(LirC *c, uint32_t site, const char *previous) {
    if (c->task_parks_aggregates) { c_task_save_frame_values(c, site, previous); return; }
    c_task_held_views(c, false);
    c_task_prepare_captures(c, site, false, previous);
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c_format(c, "        frame->pc = %" PRIu32 ";\n", c->task_pc);
    c_task_save_result_target(c);
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        if (!c_task_spilled(c, id, c->task_pc) || c_task_copied_parameter(c, id)) continue;
        uint32_t owners = c_task_moved_ends(c, id);
        if (owners) {
            if (c_task_scalar_send(c, f->values[id - 1].type)) {
                c_format(c, "        frame->v%" PRIu32 ".f1 = ", id);
                c_value(c, id);
                c_text(c, ".f1;\n");
            }
            for (uint32_t end = 0; end < owners; ++end) {
                c_format(c, "        frame->v%" PRIu32 ".f%u = xrt_managed_home_take(", id, end);
                c_frame_owner(c, c->homes->values[id].first_owner + end); c_text(c, ");\n");
            }
        } else if (c_task_parameter_owner(c, id)) {
            c_task_save_field(c, id, NULL);
        } else if (c_task_owned_leaf(c, id)) {
            c_format(c, "        frame->v%" PRIu32 " = xrt_managed_home_take(", id);
            c_frame_owner(c, c->homes->values[id].first_owner); c_text(c, ");\n");
        } else c_task_save_field(c, id, previous);
    }
    c_values_leave(c, site);
}

static void c_task_save(LirC *c, uint32_t site) {
    c_task_save_values(c, site, NULL);
}

static void c_task_restore_values(LirC *c, uint32_t site) {
    if (c->task_parks_aggregates) { c_task_resume_homes(c); return; }
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    bool restored_frame = false;
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        uint32_t owners = c_task_moved_ends(c, id);
        if (!c_task_spilled(c, id, c->task_pc) || (!owners && !c_task_managed_leaf(c,id))) continue;
        if (owners || (c_task_owned_leaf(c, id) && !c_task_borrowed_parameter(c, id))) {
            if (!restored_frame) {
                c->array_frame_block = 0;
                c_values_ensure(c, site);
                restored_frame = true;
            }
            if (c_task_scalar_send(c, f->values[id - 1].type)) {
                c_text(c, "    ");
                c_value(c, id);
                c_format(c, ".f1 = frame->v%" PRIu32 ".f1;\n", id);
            }
            for (uint32_t end = 0; end < (owners ? owners : 1u); ++end) {
                c_text(c, "    *"); c_frame_owner(c, c->homes->values[id].first_owner + end);
                c_format(c, " = xrt_managed_home_take(&frame->v%" PRIu32, id);
                if (owners) c_format(c, ".f%u", end);
                c_text(c, ");\n");
            }
        } else {
            c_text(c, "    ");
            c_value(c, id);
            c_format(c, " = frame->v%" PRIu32 ";\n", id);
        }
    }
    c_task_held_views(c, true);
}

/* With STATUS a failed dependency is left in the execution's status. */
static void c_task_restore_as(LirC *c, uint32_t site, const char *result, bool status) {
    c_format(c, "xrl_resume%" PRIu32 ": ;\n", c->task_pc);
    /* A failed child can enter a caller-local cleanup block. Its drops
     * require the caller's homes even when there is no result to publish. */
    if (c->leave_edge) c_task_restore_values(c, site);
    if (status) c_format(c, "    (void)xrt_native_task_result_status(%s, %" PRIu32 ");\n", result, site);
    else c_result_check(c, "    ", NULL, result, site);
    if (!c->leave_edge) c_task_restore_values(c, site);
}
static void c_task_restore(LirC *c, uint32_t site) {
    c_task_restore_as(c, site, "dependency", false);
}

static void c_task_prepare_check(LirC *, uint32_t site, const char *cleanup);

/* A generator body yields through the step ABI: the element travels as the
 * result of a step whose frame continues the body. An abandoned body resumes
 * there with a cancellation and leaves as from any other wait. */
static void c_generator_yield(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const XrLirType element = v->operand_count ? c_value_type(c, v->operands[0]) : XR_LIR_UNIT;
    ++c->task_pc;
    c_text(c, "    if (!frame) { void *storage = NULL;\n"
        "      const XrtManagedStatus status = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n");
    c_task_prepare_check(c, site, "");
    c_text(c, "      frame = storage; }\n    {\n");
    c_task_save(c, site);
    /* The task of the consumer goes on, so its mask stays what it is. */
    c_task_park(c, "        ", "false");
    if (v->bits == XR_LIR_ITERATOR_ERROR || c_owner_pointer(c, element)) {
        c_format(c, ".result={.kind=%s, .managed=", v->bits == XR_LIR_ITERATOR_ERROR ? "XRT_TASK_ERROR" : "XRT_TASK_OWNER");
        c_passed_argument(c, v, element, 0);
    } else {
        c_text(c, ".result={.kind=XRT_TASK_VALUE, .value=");
        if (v->operand_count) c_word(c, element, v->operands[0]);
        else c_text(c, "0");
    }
    c_format(c, "}, .wait_for=XRT_TASK_PRODUCED, .resume=%s%" PRIu32 ", .frame=frame,\n"
        "            .drop_frame=xrl_task_drop%" PRIu32 ", .wait_source=%" PRIu32 "};\n    }\n",
        c_step_resume_symbol(c), c->function.id, c->function.id, site);
    c_task_restore(c, site);
}
/* Moves the element, or the error, that the last pull found. */
static void c_iterator_take(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    if (c_owner_pointer(c, v->type)) {
        c_values_ensure(c, site);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, v->bits == XR_LIR_ITERATOR_ERROR ? "xrt_native_iterator_error(" : "xrt_native_iterator_take_owner(");
        c_value(c, v->operands[0]);
        if (v->bits == XR_LIR_ITERATOR_ERROR) c_format(c, ", UINT32_C(%" PRIu32 ")", site);
        c_text(c, "));\n");
        return;
    }
    c_text(c, "    { const int64_t xrl_word = xrt_native_iterator_take_word(");
    c_value(c, v->operands[0]);
    c_text(c, ");\n      ");
    if (v->result) {
        c_value(c, v->result);
        c_text(c, " = ");
        c_from_word(c, v->type, "xrl_word");
        c_text(c, "; }\n");
    } else c_text(c, "(void)xrl_word; }\n");
}
static void c_iterator_advance(LirC *c, const XrLirInstructionView *v, const char *wait, bool again, uint32_t site) {
    const uint64_t pull = v->bits & ~(uint64_t)XR_LIR_PULL_WAITS;
    c_format(c, "xrt_native_iterator_advance(%s, ", wait);
    if (again) c_text(c, "NULL");
    else c_value(c, v->operands[0]);
    c_format(c, ", %s, ", pull == XR_LIR_PULL_NEXT ? "XRT_ITERATOR_NEXT" : pull == XR_LIR_PULL_NTH ? "XRT_ITERATOR_NTH" :
        "XRT_ITERATOR_HAS_NEXT");
    if (!again && pull == XR_LIR_PULL_NTH) c_value(c, v->operands[1]);
    else c_text(c, "0");
    c_format(c, ", UINT32_C(%" PRIu32 "))", site);
}
static void c_native_wait_instruction(LirC *, const XrLirInstructionView *, uint32_t site);
static void c_generator_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
    switch (v->op) {
    case XR_LIR_STRING_RUNES:
        c_values_ensure(c, site);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrt_native_iterator_rune_new((const struct XrtStringBacking *)");
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n", site);
        return;
    case XR_LIR_GENERATOR_NEW:
        c_values_ensure(c, site);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_format(c, "xrt_native_generator_new(xrl_mixed_start%" PRIu32 ", ", v->callee);
        if (v->operand_count)
            c_task_mixed_arguments(c, v, 0, v->operand_count, c->request->module->functions[v->callee - 1].parameter_types);
        else c_text(c, "NULL");
        c_format(c, ", UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")));\n", v->operand_count, site);
        return;
    case XR_LIR_GENERATOR_YIELD: c_generator_yield(c, v, site); return;
    case XR_LIR_ITERATOR_ADVANCE:
        if (xr_lir_internal_suspends(v)) { c_native_wait_instruction(c, v, site); return; }
        c_format(c, "    v%" PRIu32 " = ", v->result);
        c_iterator_advance(c, v, "NULL", false, site);
        /* Only an answer without an element can carry a failure. */
        c_format(c, ";\n    if (!v%" PRIu32 ") {\n", v->result);
        c_status_leave(c, "        ");
        c_text(c, "    }\n");
        return;
    case XR_LIR_ITERATOR_ANSWERED:
        c_format(c, "    v%" PRIu32 " = !xrt_native_iterator_failed(", v->result);
        c_value(c, v->operands[0]);
        c_text(c, ");\n");
        return;
    case XR_LIR_ITERATOR_TAKE: c_iterator_take(c, v, site); return;
    default:
        c_text(c, "    xrt_native_iterator_close(");
        c_value(c, v->operands[0]);
        c_text(c, ");\n");
        return;
    }
}

/* The detached activation keeps every slot owner, value home and payload
 * byte, so only scalars, borrowed leaves and endpoint parameters are copied.
 * Resuming links the same frame into the root that runs the next step: the
 * continuation sees exactly the state an immediate completion would have. */
static void c_task_frame_fields(LirC *c, const char *previous) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c_format(c, "        frame->pc = %" PRIu32 ";\n", c->task_pc);
    c_task_save_result_target(c);
    for (uint32_t id = 1; id <= f->value_count && c_request_poll(c); ++id) {
        if (!c_task_spilled(c, id, c->task_pc)) continue;
        if (c_task_copied_parameter(c, id)) continue;
        if (c_task_moved_ends(c, id)) {
            if (c_task_scalar_send(c, f->values[id - 1].type)) {
                c_format(c, "        frame->v%" PRIu32 ".f1 = ", id);
                c_value(c, id);
                c_text(c, ".f1;\n");
            }
        } else if (c_task_parameter_owner(c, id)) {
            c_task_save_field(c, id, NULL);
        } else if (!c_task_owned_leaf(c, id) && !c->task_live[id].parked_aggregate)
            c_task_save_field(c, id, previous);
    }
}

static void c_task_save_frame_values(LirC *c, uint32_t site, const char *previous) {
    c_task_held_views(c, false);
    c_task_prepare_captures(c, site, true, previous);
    c_task_frame_fields(c, previous);
}

static void c_task_save_frame(LirC *c, uint32_t site) {
    c_task_save_frame_values(c, site, NULL);
}

static void c_task_restore_frame_values(LirC *c);

/* Whether this wait keeps an owner in the managed frame. The frame then exists,
 * and the resumed step says so: a C compiler that follows a missing frame finds
 * the drop of the owner at address zero. */
static bool c_task_keeps_home(LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    for (uint32_t id = 1; c->homes && id <= f->value_count; ++id) {
        const XrLirValueHome *home = &c->homes->values[id];
        const bool formal = f->values[id - 1].parameter && !f->values[id - 1].block;
        const bool elsewhere = formal || home->parameter || home->landing || home->field_owner || home->borrow_source;
        if ((home->owner_count || home->value_home) && !elsewhere && !home->vacant && !c_task_moved_ends(c, id) &&
            c_task_spilled(c, id, c->task_pc) && (c_task_owned_leaf(c, id) || c->task_live[id].parked_aggregate))
            return true;
    }
    return false;
}

static void c_task_resume_homes(LirC *c) {
    c_format(c, "    %s{ XrtManagedFrameLocations homes = {0};\n"
        "        xrl_root = frame->root;\n", c_task_keeps_home(c) ? "" : "if (frame->owned) ");
    c_text(c, "        xrt_managed_frame_resume(xrl_root, &frame->owned, &homes);\n");
    c_text(c, "        xrl_frame = homes.frame; xrl_payload = homes.payload;\n");
    if (c->binding_forwarding) c_text(c, "        xrl_frame_locations = homes;\n");
    c_text(c, "    }\n");
    c_task_restore_frame_values(c);
}

/* A failed wait may enter the caller's cleanup blocks. Restore the live
 * homes before inspecting the result and retire the registration before
 * a handler can reuse the continuation. */
static void c_task_restore_wait(LirC *c, uint32_t site, bool managed, const char *cleanup) {
    c_format(c, "xrl_resume%" PRIu32 ": ;\n", c->task_pc);
    if (managed) c_task_resume_homes(c);
    else c_task_restore_values(c, site);
    c_format(c, "    if (xrt_native_task_result_status(dependency, %u)) {\n        %s\n", site, cleanup);
    c_leave_pending(c, "        ");
    c_text(c, "    }\n");
}

/* One runtime call checks the dependency, links the parked frame into the
 * Root it was parked from and takes the channel result. The values copied
 * back below are plain loads, so they may follow the take. */
static void c_channel_restore_frame(LirC *c, uint32_t site) {
    c_format(c, "xrl_resume%" PRIu32 ": ;\n    { XrtManagedFrameLocations homes = {0};\n"
        "      xrl_i64_answer = xrt_native_channel_i64_resume_status(&frame->wait, dependency, frame->root, &frame->owned, &homes, %" PRIu32 ");\n",
        c->task_pc, site);
    c_format(c, "      %s{ xrl_root = frame->root; xrl_frame = homes.frame; xrl_payload = homes.payload;",
        c_task_keeps_home(c) ? "" : "if (homes.frame) ");
    if (c->binding_forwarding) c_text(c, " xrl_frame_locations = homes;");
    c_text(c, " }\n    }\n");
    c_task_restore_frame_values(c);
}

static void c_task_restore_frame_values(LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c->array_frame_block = 0;
    for (uint32_t id = 1; id <= f->value_count && c_request_poll(c); ++id) {
        XrLirType type = f->values[id - 1].type;
        if (!c_task_spilled(c, id, c->task_pc)) continue;
        uint32_t source = c_task_local_borrow(c, id, type);
        if (source) {
            c_format(c, "    v%" PRIu32 " = ", id);
            c_value(c, source);
            c_text(c, ";\n");
        } else if (c_task_moved_ends(c, id)) {
            if (c_task_scalar_send(c, type)) {
                c_text(c, "    ");
                c_value(c, id);
                c_format(c, ".f1 = frame->v%" PRIu32 ".f1;\n", id);
            }
        } else if (c_task_reloaded_leaf(c, id)) {
            c_text(c, "    ");
            c_value(c, id);
            c_format(c, " = frame->v%" PRIu32 ";\n", id);
        }
    }
    c_task_held_views(c, true);
}

/* A pending native leaf transfers its token into this activation. Only
 * the scheduler resumes it. A token-aware spill rolls back on allocation failure. */
static void c_task_park_leaf(LirC *c, uint32_t site, const char *pending, const char *member, const char *spill,
    const char *masked, const char *origin, bool scheduler) {
    c_format(c, "        if (!frame) frame = %s(sizeof(*frame), &%s, %" PRIu32 ");\n", spill, pending, site);
    c_format(c, "        frame->%s = %s;\n", member, pending);
    if (scheduler) c_text(c, "        frame->tasks = xrl_tasks;\n");
    if (c->task_parks_frame) c_task_save_frame(c, site);
    else c_task_save(c, site);
    c_task_park(c, "        ", masked);
    c_format(c, ".wait_for=frame->%s.ready, .resume=%s%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 ", ",
        member, c_step_resume_symbol(c), c->function.id, c->function.id);
    c_format(c, "%s%" PRIu32 "};\n", origin, site);
}

/* Prepare all fallible work before the scheduler owns the continuation. Its
 * old fields and the active homes stay intact if a later capture fails. */
static uint32_t c_task_frame_captures(LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    uint32_t captures = 0;
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        uint32_t id = f->parameters[p];
        const char *owner = c_task_parameter_owner(c, id);
        if (!c_task_spilled(c, id, c->task_pc) || !owner) continue;
        if (!captures) c_text(c, "        const XrtManagedFrameCapture captures[] = {\n");
        ++captures;
        c_format(c, "            {frame->v%u%s, ", id, owner);
        c_value(c, id);
        c_format(c, "%s},\n", owner);
    }
    if (captures) c_text(c, "        };\n");
    return captures;
}

/* The first wait that a value formal survives copies it into the frame, which
 * keeps the copy until it ends. The copies come before anything moves. */
static bool c_task_copy_parameters(LirC *c) {
    const XrLirFunctionData *body = &c->request->module->functions[c->function.id - 1];
    bool any = false;
    for (uint32_t p = 0; p < body->parameter_count; ++p) {
        uint32_t id = body->parameters[p], row = c_task_copied_parameter(c, id);
        if (!row || !c_task_spilled(c, id, c->task_pc) || !c_value_helper_use(c, row, LIR_C_VALUE_COPY)) continue;
        if (!any) c_text(c, "        XrtManagedStatus copy_status = XRT_MANAGED_OK;\n");
        c_format(c, "        if (%s!frame->copied%" PRIu32 ") {\n            copy_status = xrl_copy_%" PRIu32 "(&",
            any ? "copy_status == XRT_MANAGED_OK && " : "", id, row);
        c_value(c, id);
        c_format(c, ", &frame->v%" PRIu32 ");\n            frame->copied%" PRIu32 " = copy_status == XRT_MANAGED_OK;\n"
            "        }\n", id, id);
        any = true;
    }
    return any;
}

/* From its second wait on, the frame holds every capture already and only the
 * managed frame moves. Longer lists leave the comparison to the runtime. */
#define PARK_HELD_LIMIT 4u
static void c_task_park_held(LirC *c, uint32_t captures, bool managed) {
    const char *join = "";
    for (uint32_t i = 0; i < captures; ++i, join = " && ")
        c_format(c, "%scaptures[%u].previous == captures[%u].next", join, i, i);
    c_format(c, " ? %s :\n            ", managed ?
        "(xrl_frame ? xrt_managed_frame_park(xrl_root, xrl_frame, &frame->owned) : XRT_MANAGED_OK)" : "XRT_MANAGED_OK");
}

/* Acquire borrowed owners before transferring a single owned field. A failed
 * park keeps all active homes and the previously published caller intact. */
static void c_task_prepare_captures(LirC *c, uint32_t site, bool managed, const char *previous) {
    uint32_t captures = c_task_frame_captures(c);
    bool copies = c_task_copy_parameters(c);
    const char *before = copies ? "copy_status != XRT_MANAGED_OK ? copy_status : " : "";
    if (captures) {
        c_format(c, "        XrtManagedStatus capture_status = %s", before);
        if (captures <= PARK_HELD_LIMIT) c_task_park_held(c, captures, managed);
        c_format(c, "xrt_managed_frame_park_captures(%s, captures, %u);\n",
            managed ? "xrl_frame ? xrl_root : NULL, xrl_frame, xrl_frame ? &frame->owned : NULL" : "NULL, NULL, NULL",
            captures);
    } else if (managed)
        c_format(c, "        XrtManagedStatus capture_status = %sxrl_frame ? "
            "xrt_managed_frame_park(xrl_root, xrl_frame, &frame->owned) : XRT_MANAGED_OK;\n", before);
    else if (copies) c_text(c, "        XrtManagedStatus capture_status = copy_status;\n");
    else return;
    c_text(c, "        if (capture_status != XRT_MANAGED_OK) {\n");
    if (previous) c_format(c, "            frame = %s; child.drop_frame(child.frame);\n", previous);
    else c_format(c, "            if (!saved) { xrl_task_drop%u(frame); frame = NULL; }\n", c->function.id);
    c_format(c, "            xrt_fatal_managed(%s, capture_status, %u);\n", c_exec(c), site);
    c_text(c, "        }\n");
    if (managed) c_text(c, "        if (xrl_frame) frame->root = xrl_root;\n");
}

/* Retire a pending request before reporting a failed preparation. */
static void c_task_prepare_check(LirC *c, uint32_t site, const char *cleanup) {
    c_format(c, "      if (status != XRT_MANAGED_OK) { %s\n"
        "        xrt_fatal_managed(xrt_exec_current(), status, %u);\n", cleanup, site);
    c_text(c, "      }\n");
}

static void c_native_waiting_call(LirC *c, const XrLirInstructionView *v, const char *wait, bool again, uint32_t site) {
    if (v->op == XR_LIR_CALL_NATIVE) c_native_entry(c, v, wait, again, site);
    else c_iterator_advance(c, v, wait, again, site);
}
/* The body behind a pull waits with its own mask, and only a wait for another
 * task to end may outlive a cancellation. */
#define C_NATIVE_WAIT_MASKED "frame->native.cancel_masked || xrt_native_task_cancel_masked()"
#define C_NATIVE_WAIT_ORIGIN ".completion_only=frame->native.completion_only,\n" \
    "            .wait_source=frame->native.source_id ? frame->native.source_id : "
#define C_WAIT_ORIGIN ".wait_source="
/* A native operation that waits is called twice: to start it, and for its
 * answer after the task has parked. The value it makes is stored only after
 * the status says that it succeeded. */
static void c_native_wait_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const XrNativeEntry *entry = v->op == XR_LIR_CALL_NATIVE ? xr_native_entry((uint32_t)v->bits) : NULL;
    const bool owned = entry && entry->result >= XR_NATIVE_VALUE_STRING;
    const char *answer = entry && entry->result == XR_NATIVE_VALUE_UNIT ? "" : "xrl_made = ";
    ++c->task_pc;
    if (owned) c_values_ensure(c, site);
    if (entry) c_checkpoint(c, "    ", site);
    c_text(c, "    { xrl_native_pending = (XrtNativeWait){0};\n");
    if (*answer) c_format(c, "      %s xrl_made;\n", owned ? "XrtManagedHeader *" : c_type(c, v->type));
    c_format(c, "      %s", answer);
    c_native_waiting_call(c, v, "&xrl_native_pending", false, site);
    c_text(c, ";\n");
    c_status_leave(c, "      ");
    c_text(c, "      if (xrl_native_pending.ready) {\n");
    c_task_park_leaf(c, site, "xrl_native_pending", "native", "xrt_native_wait_spill", C_NATIVE_WAIT_MASKED,
        C_NATIVE_WAIT_ORIGIN, false);
    c_format(c, "xrl_resume%" PRIu32 ": ;\n        xrt_native_wait_resume(&frame->native, dependency);\n"
        "        if (frame->native.ready)\n", c->task_pc);
    c_task_park(c, "      ", C_NATIVE_WAIT_MASKED);
    c_format(c, ".wait_for=frame->native.ready,.resume=%s%u,.frame=frame,\n"
        "          .drop_frame=xrl_task_drop%u," C_NATIVE_WAIT_ORIGIN "%u};\n",
        c_step_resume_symbol(c), c->function.id, c->function.id, site);
    if (c->task_parks_frame) c_task_resume_homes(c);
    else c_task_restore_values(c, site);
    c_format(c, "        %s", answer);
    c_native_waiting_call(c, v, "&frame->native", true, site);
    c_text(c, ";\n");
    c_status_leave(c, "        ");
    c_text(c, "      }\n");
    if (entry && entry->nullable) { c_nullable_home_close(c, v->result); return; }
    if (owned) {
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrl_made);\n");
    } else if (*answer) c_format(c, "      v%" PRIu32 " = xrl_made;\n", v->result);
    c_text(c, "    }\n");
}

/* A yield that fails leaves: on its failure edge, if it has one. */
static void c_sleep_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    ++c->task_pc;
    c_format(c, "    { xrl_sleep_pending = (XrtSleepWait){0};\n      if (%s(&xrl_sleep_pending, %" PRIu32 ")) {\n",
        v->bits ? "xrt_native_checkpoint_begin" : "xrt_native_yield_begin", site);
    c_leave_pending(c, "        ");
    c_format(c, "      }\n      if (!xrl_sleep_pending.ready) goto xrl_sleep_done%" PRIu32 ";\n", c->task_pc);
    c_task_park_leaf(c, site, "xrl_sleep_pending", "sleep", "xrt_native_sleep_spill", "xrt_native_task_cancel_masked()",
        C_WAIT_ORIGIN, false);
    c_task_restore_wait(c, site, c->task_parks_frame, "xrt_native_sleep_drop(&frame->sleep);");
    c_format(c, "      if (xrt_native_sleep_finish(&frame->sleep, %" PRIu32 ")) {\n", site);
    c_leave_pending(c, "        ");
    c_format(c, "      }\nxrl_sleep_done%" PRIu32 ": ;\n    }\n", c->task_pc);
}

static void c_channel_leave_failed(LirC *c, bool scalar) {
    if (scalar) c_text(c, "      if (xrl_i64_answer.tag == XRT_CHANNEL_ANSWER_FAILED) {\n");
    else c_format(c, "      if (%s->status != XRT_STATUS_OK) {\n", c_exec(c));
    c_leave_pending(c, "        ");
    c_text(c, "      }\n");
}
static void c_channel_wait_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    bool send = xr_lir_channel_send(v->op);
    bool timed = v->op == XR_LIR_CHANNEL_SEND_TIMEOUT || v->op == XR_LIR_CHANNEL_RECV_TIMEOUT;
    ++c->task_pc;
    XrLirType message = xr_lir_channel_element(c->request->module, c_value_type(c, v->operands[0]), send);
    bool owned = !xr_lir_channel_scalar(message), scalar = c_channel_i64_answer(c, v);
    const char *family = owned ? "owner" : "i64";
    /* The operation leaves its failure in the status: a failure edge reads
     * it, and without one the step leaves with it. A scalar answer names the
     * failure, so the common case needs no execution context. */
    uint32_t failure = c_failure_status(c);
    if (owned) c_values_ensure(c, site);
    c_text(c, "    { xrl_channel_pending = (XrtChannelI64Wait){0};\n");
    if (!timed) c_text(c, "      if (!xrl_tasks) xrl_tasks = xrt_native_task_scheduler();\n");
    c_format(c, "      xrl_%s_answer = xrt_native_channel_%s_%s%s_begin_status(%s", family, family, send ? "send" : "recv",
        timed ? "_timeout" : "", timed ? "" : "xrl_tasks, ");
    c_value(c, v->operands[0]);
    if (send) c_text(c, ", ");
    if (send && owned) c_passed_argument(c, v, message, 1);
    else if (send) c_word(c, message, v->operands[1]);
    if (timed) { c_text(c, ", "); c_value(c, v->operands[v->operand_count - 1]); }
    c_format(c, ", &xrl_channel_pending, %" PRIu32 ");\n", site);
    if (!failure) c_channel_leave_failed(c, scalar);
    c_text(c, "      if (xrl_channel_pending.ready) {\n");
    bool checked = xr_lir_channel_blocking_status(v->op);
    c_task_park_leaf(c, site, "xrl_channel_pending", "wait", "xrt_native_channel_i64_spill",
        checked ? "frame->wait.masked" : "xrt_native_task_cancel_masked()", C_WAIT_ORIGIN, true);
    c_format(c, "      }\n      goto xrl_channel_ready%" PRIu32 ";\n", c->task_pc);
    if (checked && c->task_parks_frame && !owned) {
        c_channel_restore_frame(c, site);
        if (!failure) c_channel_leave_failed(c, scalar);
    } else {
        c_task_restore_wait(c, site, c->task_parks_frame, "xrt_native_channel_i64_wait_drop(&frame->wait);");
        c_format(c, "      xrl_%s_answer = xrt_native_channel_%s_finish_status(&frame->wait, %" PRIu32 ");\n",
            family, family, site);
        if (!failure) c_channel_leave_failed(c, scalar);
    }
    c_format(c, "xrl_channel_ready%" PRIu32 ": ;\n", c->task_pc);
    if (scalar && failure)
        c_format(c, "      v%" PRIu32 " = xrl_i64_answer.tag == XRT_CHANNEL_ANSWER_FAILED ? %s->status : 0;\n", failure, c_exec(c));
    if (v->op == XR_LIR_CHANNEL_RECV_OR) {
        c_format(c, "      v%" PRIu32 " = xrl_i64_answer.tag == XRT_RECV_CLOSED ? ", v->result);
        c_value(c, v->operands[1]);
        c_text(c, " : ");
        c_from_word(c, message, "xrl_i64_answer.value");
        c_text(c, ";\n");
    } else if (send) {
        c_channel_sent(c, v, message, owned ? "xrl_owner_answer.tag" : "xrl_i64_answer.tag",
            owned ? "xrl_owner_answer.value" : "xrl_i64_answer.value", !owned);
    } else {
        c_text(c, "      "); c_value(c, v->result);
        c_format(c, " = (%s){0};\n      ", c_type(c, v->type)); c_value(c, v->result);
        c_format(c, ".tag = (uint8_t)xrl_%s_answer.tag;\n      ", family); c_value(c, v->result);
        c_text(c, ".payload.variant0.f0 = ");
        if (owned) c_text(c, "xrl_owner_answer.value");
        else c_from_word(c, message, "xrl_i64_answer.value");
        c_text(c, ";\n");
    }
    c_text(c, "    }\n");
}

#include "xlir_c_channel_select.inc.c"

/* The static name of the task, the last two arguments of every spawn: the
 * task carries it from submission on. */
static void c_task_name_arguments(LirC *c, const XrLirInstructionView *v) {
    if (xr_lir_spawn_name(v)) {
        XrLirLiteral literal = {0};
        const uint8_t *bytes = NULL;
        size_t length = 0;
        xr_lir_literal_at(c->request->module, xr_lir_spawn_name(v) - 1, &literal);
        xr_lir_literal_view(c->request->module, literal, &bytes, &length);
        c_format(c, ", (const char *)xrl_literal%" PRIu32 ", %" PRIu32, xr_lir_spawn_name(v), (uint32_t)length);
        return;
    }
    const XrLirFunctionData *worker = &c->request->module->functions[v->callee - 1];
    if (!worker->task_name_length) {
        c_text(c, ", NULL, 0");
        return;
    }
    c_text(c, ", ");
    c_path(c, &(XrLirSource){.path=worker->name + worker->task_name_offset, .path_length=worker->task_name_length});
    c_format(c, ", %" PRIu32, worker->task_name_length);
}

/* Scalar and atomic workers both use a closed body and a private C stack.
 * Only atomic ones may access shared objects, through their retained formals. */
static bool c_scalar_worker(const XrLirFunctionData *f, bool atomic) {
    if (f->kind==XR_LIR_FUNCTION_EXTERNAL || f->result!=XR_LIR_I64 || f->error) return false;
    bool has_atomic = false;
    for (uint32_t p=0;p<f->parameter_count;++p) {
        XrLirType type = f->parameter_types[p];
        if (atomic && type == XR_LIR_ATOMIC_I64) has_atomic = true;
        else if (type != XR_LIR_I64) return false;
    }
    if (atomic && !has_atomic) return false;
    for (uint32_t i=0;i<f->value_count;++i) {
        const XrLirValueData *value = &f->values[i];
        if (atomic && value->type == XR_LIR_ATOMIC_I64) continue;
        if (value->type<XR_LIR_I1 || value->type>XR_LIR_U64) return false;
    }
    for (uint32_t b=0;b<f->block_count;++b) {
        const XrLirBlockData *block=&f->blocks[b];
        for (uint32_t i=0;i<block->instruction_count;++i) {
            switch (block->instructions[i].view.op) {
            case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL: case XR_LIR_NEG:
            case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR: case XR_LIR_ICMP:
            case XR_LIR_INTCAST: case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET: break;
            case XR_LIR_ATOMIC_LOAD: case XR_LIR_ATOMIC_STORE:
            case XR_LIR_ATOMIC_FETCH_ADD: case XR_LIR_ATOMIC_SWAP:
                if (!atomic) return false;
                break;
            case XR_LIR_VALUE_RETAIN: case XR_LIR_VALUE_DROP:
                if (!atomic || f->values[block->instructions[i].view.operands[0]-1].type != XR_LIR_ATOMIC_I64)
                    return false;
                break;
            default: return false;
            }
        }
    }
    return true;
}
static void c_scope_end(LirC *, const XrLirInstructionView *, uint32_t);

static void c_scope_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    if (v->op == XR_LIR_SCOPE_BEGIN) {
        /* Reserve the activation and its continuation before the group can own
         * any children, so waiting for them never needs an allocation. */
        if (c->homes && c->homes->owned_frame_needed) c_values_ensure(c,site);
        c_format(c,"    v%u = xrt_native_scope_open_reserved(frame ? 0 : sizeof(*frame), %u);\n",v->result,site);
        if (v->bits) c_format(c, "    xrt_native_scope_isolate(v%" PRIu32 ");\n", v->result);
        return;
    }
    uint32_t group = v->operands[0];
    if (v->op == XR_LIR_SCOPED_GO) {
        const char *affinity = (v->bits & XR_LIR_GO_MAIN) ? "_main" : "";
        /* The scheduler reads a pinned member's mark from its source. */
        const char *mark = (v->bits & XR_LIR_GO_PINNED) ? " | XRT_TASK_SITE_PINNED" : "";
        XrLirInstructionView worker = *v;
        ++worker.operands;
        --worker.operand_count;
        const XrLirFunctionData *target = &c->request->module->functions[v->callee - 1];
        uint32_t member = xr_lir_scope_member_error(c->request->module,
            &c->request->module->functions[c->function.id - 1], v);
        if (member) c_format(c, "    xrt_native_scope_member_error(v%" PRIu32 ", %" PRIu32 ");\n", group, member);
        c_values_ensure(c, site);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        if (xr_lir_task_mixed_parameters(c->request->module, worker.operand_count,target->parameter_types)) {
            c_format(c, "xrt_native_scope_submit%s_arguments(v%" PRIu32 ", xrl_mixed_start%" PRIu32 ", ",
                affinity, group, v->callee);
            c_task_mixed_arguments(c, v, 1, worker.operand_count, target->parameter_types);
        } else {
            if (xr_lir_spawn_facts(v) == XR_LIR_GO_SYNC && c_scalar_worker(target,false))
                c_format(c, "xrt_native_scope_submit_scalar(v%" PRIu32 ", xrl_worker%" PRIu32 ", ", group, v->callee);
            else {
                c_format(c, "xrt_native_scope_submit%s(v%" PRIu32 ", ", affinity, group);
                if (v->bits & XR_LIR_GO_MAY_SUSPEND) c_format(c, "0, xrl_start%" PRIu32 ", ", v->callee);
                else c_format(c, "xrl_worker%" PRIu32 ", 0, ", v->callee);
            }
            c_task_arguments(c, &worker);
        }
        c_format(c, ", %u, %u%s", worker.operand_count,site,mark);
        c_task_name_arguments(c, v);
        c_text(c, "));\n");
        return;
    }
    ++c->task_pc;
    bool waits = v->op == XR_LIR_SCOPE_WAIT, cancelled = (v->bits & XR_LIR_AWAIT_CANCELLED) != 0;
    /* The wait of a join is masked: the group ends only after all its members. */
    c_format(c, "    { void *scope_frame = frame; XrtTaskHandle wait = xrt_native_scope_poll(v%" PRIu32
        ", %s, &scope_frame, &dependency, %" PRIu32 ");\n      if (wait) { frame = scope_frame;\n", group,
        cancelled ? "XRT_SCOPE_PARENT_CANCEL" : v->bits & XR_LIR_AWAIT_ABANDON ? "XRT_SCOPE_TRANSFER" :
        "XRT_SCOPE_NORMAL", site);
    c_task_save(c, site);
    c_task_park(c, "        ", waits ? "xrt_native_task_cancel_masked()" : "true");
    c_format(c, ".wait_for=wait, .resume=%s%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 "%s, .wait_source=%" PRIu32 "};\n      } }\n"
        "    goto xrl_ready%" PRIu32 ";\n", c_step_resume_symbol(c), c->function.id, c->function.id,
        waits ? ", .completion_only=true" : "", site, c->task_pc);
    if (waits) {
        /* The join that follows takes the result, so only a cancellation of
         * this task arrives here. */
        c_task_restore_wait(c, site, false, "");
        c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
        return;
    }
    c_format(c, "xrl_resume%" PRIu32 ": ;\n", c->task_pc);
    c_task_restore_values(c, site);
    c_format(c, "xrl_ready%" PRIu32 ": ;\n    if (frame) frame->v%" PRIu32 " = NULL;\n    ", c->task_pc, group);
    if (cancelled) {
        /* The group either lets the cancellation go on or had caused it. In
         * that case it has dropped the cancellation and passes on the error
         * of the member that failed. */
        c_format(c, "if (!xrt_native_scope_unwinds(v%" PRIu32 ")) {\n", group);
        if (v->edge_count == 2) c_scope_end(c, v, site);
        c_text(c, "    abort();\n    }\n");
        c_edge(c, &v->edges[0], 1, site, 0);
        return;
    }
    c_scope_end(c, v, site);
    c_edge(c, &v->edges[0], 1, site, 0);
}

/* A typed task or step call finishes with an error result whose value is the
 * variant ordinal of its fieldless error. Rebuild E in the edge's first
 * formal and leave through that edge; other results fall through. */
/* A landed await takes its failure edge when RESULT, or a pending
 * cancellation when RESULT is NULL, sets the execution's status. */
static void c_await_failure(LirC *c, const XrLirInstructionView *v, uint32_t site, const char *result) {
    XrLirBlockView failure;
    const XrLirModule *module = c->request->module;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[v->edge_count - 1].target}, &failure);
    if (result) c_format(c, "    v%" PRIu32 " = xrt_native_task_result_status(%s, %" PRIu32 ");\n",
        failure.parameters[0], result, site);
    else c_format(c, "    v%" PRIu32 " = xrt_native_task_checkpoint_status(%" PRIu32 ");\n", failure.parameters[0], site);
    c_format(c, "    if (v%" PRIu32 " != 0) {\n", failure.parameters[0]);
    c_edge(c, &v->edges[v->edge_count - 1], v->edge_count, 0, 1);
    c_text(c, "    }\n");
}
static void c_task_error_edge(LirC *c, const XrLirEdgeView *edge, const char *result, uint32_t site) {
    XrLirBlockView failed;
    xr_lir_block_view(c->request->module, (XrLirBlock){c->request->module, c->function.id, edge->target}, &failed);
    uint32_t variants = 0;
    XrLirType type = failed.parameter_count ? c_value_type(c, failed.parameters[0]) : XR_LIR_TYPE_INVALID;
    if (!xr_lir_fieldless_error(c->request->module, type, &variants)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "task error edge lost its fieldless error formal");
        return;
    }
    /* A pending failure follows this same edge without reading the
     * worker's error. Only a business error supplies a variant tag. */
    c_text(c, "    if (");
    if (c_status_handler(c, edge->target)) c_format(c, "%s->status != XRT_STATUS_OK || ", c_exec(c));
    c_format(c, "(%s.kind == XRT_TASK_ERROR && !%s.failure)) {\n", result, result);
    if (c->homes && c->homes->values[failed.parameters[0]].value_home) c_values_ensure(c, site);
    c_text(c, "        ");
    c_value(c, failed.parameters[0]);
    c_format(c, " = (%s){0};\n", c_type(c, type));
    if (variants > 1) {
        unsigned width = variants <= 256 ? 8 : variants <= 65536 ? 16 : 32;
        c_text(c, "        ");
        if (c_status_handler(c, edge->target)) c_format(c, "if (%s->status == XRT_STATUS_OK) ", c_exec(c));
        c_value(c, failed.parameters[0]);
        c_format(c, ".tag = (uint%u_t)%s.value;\n", width, result);
    }
    c_edge(c, edge, 2, site, 1);
    c_text(c, "    }\n");
}

/* The row of the value image that describes a type. */
static uint32_t c_value_image_type(LirC *c, XrLirType type) {
    const XrtValuePlan *plan = NULL;
    uint32_t id = 0;
    if (xr_lir_value_layouts_lookup(c->value_layouts, (XrLirValueLayoutKey){type, 0, 0}, &plan, &id) !=
        XR_LIR_VALUE_LAYOUT_OK) c_error(c, XR_LIR_C_INVALID_LIR, "a received error has no row in the value image");
    return id;
}
static void c_scope_finish(LirC *c, uint32_t group, const char *result, uint32_t site) {
    c_format(c, "    (void)xrt_native_scope_finish_status(v%" PRIu32 ", %s, %" PRIu32 ");\n", group, result, site);
}
/* Copies the local `error`, whose owners belong to the task that threw it. */
static void c_received_error(LirC *c, uint32_t value, uint32_t site) {
    const XrLirValueHome *home = c->homes ? &c->homes->values[value] : NULL;
    if (home && home->value_home) {
        c_values_ensure(c, site);
        c_record_value_copy_begin(c, home);
        c_text(c, "&error");
        c_record_value_copy_end(c, home, site);
        return;
    }
    c_text(c, "    ");
    c_value(c, value);
    c_text(c, " = error;\n");
}
/* An error with fields travels as a snapshot that the finished task owns.
 * Copy it into the first formal of the error edge of V and leave through that
 * edge. Other results fall through. The members of a group own what it passes
 * on, so the group ends behind the copy. */
static void c_task_payload_edge(LirC *c, const XrLirInstructionView *v, uint32_t literal, uint32_t site) {
    const XrLirEdgeView *edge = &v->edges[1];
    XrLirBlockView failed;
    xr_lir_block_view(c->request->module, (XrLirBlock){c->request->module, c->function.id, edge->target}, &failed);
    uint32_t formal = failed.parameters[0];
    const bool pending = c_status_handler(c, edge->target);
    /* The handler of a pending failure reads the same home. A value without
     * owners is assigned there as well, as zero, because a C compiler has to
     * see that every path to the handler gives it one. */
    const bool home = pending && c->homes && c->homes->values[formal].value_home;
    c_format(c, "    { %s error%s;\n    bool received = ", c_type(c, c_value_type(c, formal)), pending ? " = {0}" : "");
    if (pending) c_format(c, "%s->status == XRT_STATUS_OK && ", c_exec(c));
    if (v->op == XR_LIR_SCOPE_JOIN)
        c_format(c, "xrt_native_scope_error_receive(v%" PRIu32 ", dependency, &xrl_value_image, %" PRIu32 ", ",
            v->operands[0], c_value_image_type(c, c_value_type(c, formal)));
    else c_text(c, "xrt_native_task_error_receive(dependency, &xrl_value_image, ");
    c_format(c, "xrl_error_metadata%" PRIu32 ", sizeof(xrl_error_metadata%" PRIu32 "), &error, sizeof(error), %" PRIu32
        ");\n    if (", literal, literal, site);
    if (pending) c_format(c, "%s->status != XRT_STATUS_OK || ", c_exec(c));
    c_text(c, "received) {\n");
    if (home) {
        c_values_ensure(c, site);
        c_text(c, "    if (received) {\n");
    }
    c_received_error(c, formal, site);
    if (home) c_text(c, "    }\n");
    if (v->op == XR_LIR_SCOPE_JOIN) c_scope_finish(c, v->operands[0], "xrt_native_task_error_taken(dependency)", site);
    c_edge(c, edge, 2, site, 1);
    c_text(c, "    } }\n");
}
/* Ends the group that V joins. It leaves through the error edge with the first
 * error of a member. */
static void c_scope_end(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    uint32_t literal = xr_lir_received_error_literal(v);
    if (literal) c_task_payload_edge(c, v, literal, site);
    c_scope_finish(c, v->operands[0], "dependency", site);
    if (v->edge_count == 2 && !literal) c_task_error_edge(c, &v->edges[1], "dependency", site);
}

static void c_task_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
    if (v->op == XR_LIR_TASK_LOCAL_LOOKUP) {
        c_text(c, "    { XrtManagedHeader *bound = xrt_native_task_local_lookup(");
        c_value(c, v->operands[0]);
        c_text(c, ");\n");
        c_values_replace_begin(c, v->result, site);
        c_text(c, "&bound");
        c_values_replace_end(c, site);
        c_text(c, "    }\n");
        return;
    }
    if (v->op == XR_LIR_TASK_LOCAL_PUSH) {
        c_text(c, "    xrt_native_task_local_push(");
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
        return;
    }
    if (v->op == XR_LIR_TASK_LOCAL_POP) {
        c_format(c, "    xrt_native_task_local_pop(UINT32_C(%" PRIu32 "));\n", site);
        return;
    }
    if (v->op == XR_LIR_CONTEXT_CAPTURE) {
        c_format(c, "    v%" PRIu32 " = xrt_native_context_capture();\n", v->result);
        return;
    }
    if (v->op == XR_LIR_CONTEXT_SPREAD) {
        c_text(c, "    xrt_native_context_spread(");
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
        return;
    }
    if (v->op == XR_LIR_TASK_TIMEOUT) {
        ++c->task_pc;
        c_checkpoint(c, "    ", site);
        /* Register while homes still belong to the caller. A failed start
         * retires only the fresh, empty allocation. A rejected capture
         * retires the observation before taking the same failure edge. */
        c_text(c, "    { bool fresh = !frame;\n"
            "      if (fresh) { void *storage = NULL;\n"
            "        XrtManagedStatus status = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n");
        c_task_prepare_check(c, site, "");
        c_text(c, "        frame = storage; }\n");
        c_text(c, "      XrtTaskHandle pending = xrt_native_task_timeout_start(");
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_format(c, ", %u, fresh ? frame : NULL, xrt_native_task_frame_free);\n", site);
        c_text(c, "      if (!pending) { if (fresh) frame = NULL;\n");
        c_leave_pending(c, "        ");
        c_text(c, "      }\n");
        uint32_t captures = c_task_frame_captures(c);
        c_task_held_views(c, false);
        const char *cleanup = "xrt_native_task_unwind_release(pending, 0); "
            "if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }";
        if (c_task_copy_parameters(c)) {
            c_text(c, "      { XrtManagedStatus status = copy_status;\n");
            c_task_prepare_check(c, site, cleanup);
            c_text(c, "      }\n");
        }
        if (captures || c->task_parks_frame) {
            if (captures) {
                const char *homes = c->task_parks_frame ?
                    "xrl_frame ? xrl_root : NULL, xrl_frame, xrl_frame ? &frame->owned : NULL" : "NULL, NULL, NULL";
                c_format(c, "      XrtManagedStatus status = xrt_managed_frame_park_captures(%s, captures, %u);\n",
                    homes, captures);
            } else c_text(c, "      XrtManagedStatus status = xrl_frame ? "
                "xrt_managed_frame_park(xrl_root, xrl_frame, &frame->owned) : XRT_MANAGED_OK;\n");
            c_task_prepare_check(c, site, cleanup);
        }
        if (c->task_parks_frame) c_text(c, "      if (xrl_frame) frame->root = xrl_root;\n");
        c_task_frame_fields(c, NULL);
        c_text(c, "      frame->timeout_wait = pending; }\n");
        c_task_park(c, "    ", "xrt_native_task_cancel_masked()");
        c_format(c,".wait_for=frame->timeout_wait, .resume=%s%u, .frame=frame,"
            " .drop_frame=xrl_task_drop%u, .wait_source=%u};\n",
            c_step_resume_symbol(c),c->function.id,c->function.id,site);
        c_format(c,"xrl_resume%u: ;\n"
            "    { XrtTaskHandle timeout_wait = frame->timeout_wait; frame->timeout_wait = 0;\n",c->task_pc);
        c_format(c,"      uint8_t timeout_expired = xrt_native_task_timeout_finish(timeout_wait, dependency, %u);\n",site);
        if (c->task_parks_frame) c_task_resume_homes(c);
        else c_task_restore_values(c,site);
        c_status_leave(c,"      ");
        c_text(c,"      "); c_value(c,v->result);
        c_text(c," = timeout_expired; }\n");
        return;
    }
    /* A landed await reads its cancellation as a status instead. */
    bool dispatch = xr_lir_await_error(v) && c_status_handler(c, v->edges[1].target);
    if (xr_lir_await_landed(v) || dispatch) {
        if (v->op == XR_LIR_TASK_WAIT_RESULT) c_await_failure(c, v, site, NULL);
    } else if (v->op == XR_LIR_TASK_AWAIT || v->op == XR_LIR_TASK_WAIT_RESULT ||
        v->op == XR_LIR_SLEEP || v->op == XR_LIR_SCOPE_WAIT || v->op == XR_LIR_CHANNEL_SELECT ||
        (xr_lir_channel_wait(v->op) && !xr_lir_channel_blocking_status(v->op))) {
        c_checkpoint(c, "    ", site);
    }
    if (v->op == XR_LIR_SCOPE_BEGIN || v->op == XR_LIR_SCOPED_GO || v->op == XR_LIR_SCOPE_WAIT ||
        v->op == XR_LIR_SCOPE_JOIN) {
        c_scope_instruction(c, v, site);
        return;
    }
    if (v->op == XR_LIR_CALL_NATIVE) { c_native_wait_instruction(c, v, site); return; }
    if (v->op == XR_LIR_SLEEP) { c_sleep_instruction(c, v, site); return; }
    if (v->op == XR_LIR_CHANNEL_SELECT) { c_channel_select_instruction(c, v, site); return; }
    if (xr_lir_channel_wait(v->op)) { c_channel_wait_instruction(c, v, site); return; }
    if (v->op == XR_LIR_GO) {
        bool main = (v->bits & XR_LIR_GO_MAIN) != 0;
        const char *affinity = main ? "_main" : "";
        /* The scheduler reads a background or pinned spawn's marks from its
         * source. */
        bool pinned = (v->bits & XR_LIR_GO_PINNED) != 0;
        const char *mark = (v->bits & XR_LIR_GO_THREAD) ? " | XRT_TASK_SITE_PINNED | XRT_TASK_SITE_THREAD" :
            (v->bits & XR_LIR_GO_BACKGROUND) ?
            (pinned ? " | XRT_TASK_SITE_BACKGROUND | XRT_TASK_SITE_PINNED" : " | XRT_TASK_SITE_BACKGROUND") :
            pinned ? " | XRT_TASK_SITE_PINNED" : "";
        const XrLirFunctionData *worker = &c->request->module->functions[v->callee - 1];
        c_values_ensure(c, site);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        if (xr_lir_task_mixed_parameters(c->request->module, v->operand_count, worker->parameter_types)) {
            const char *route = xr_lir_spawn_facts(v) == XR_LIR_GO_SYNC && c_scalar_worker(worker,true) ? "_atomic" : affinity;
            c_format(c, "xrt_native_task_spawn%s_arguments_status(xrl_mixed_start%" PRIu32 ", ", route, v->callee);
            c_task_mixed_arguments(c, v, 0, v->operand_count, worker->parameter_types);
        } else {
            bool step = (v->bits & XR_LIR_GO_MAY_SUSPEND) != 0;
            const char *kind = step ? "_step" : !main && !pinned && c_scalar_worker(worker,false) ? "_scalar" : "";
            c_format(c, "xrt_native_task_spawn%s%s_status(%s%" PRIu32 ", ", affinity, kind,
                step ? "xrl_start" : "xrl_worker", v->callee);
            c_task_arguments(c, v);
        }
        c_format(c, ", %" PRIu32 ", %" PRIu32 "%s", v->operand_count, site, mark);
        c_task_name_arguments(c, v);
        c_text(c, "));\n");
        return;
    }
    if (v->op == XR_LIR_TASK_GATHER) {
        c_values_ensure(c, site);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, v->bits == XR_LIR_GATHER_FIRST ? "xrt_native_task_first(" : "xrt_native_task_all(");
        c_value(c, v->operands[0]);
        if (v->bits == XR_LIR_GATHER_ALL) {
            const XrtValuePlan *rows = NULL;
            uint32_t id = 0;
            if (xr_lir_value_layouts_lookup(c->value_layouts, (XrLirValueLayoutKey){XR_LIR_ARRAY,
                    xr_lir_task_array_element(c->request->module, v->type), 0}, &rows, &id) != XR_LIR_VALUE_LAYOUT_OK)
                c_error(c, XR_LIR_C_INVALID_LIR, "collected results have no row in the value image");
            c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 ")", id);
        }
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n", site);
        return;
    }
    if (v->op == XR_LIR_TEST_DEADLINE) {
        c_format(c, "    (void)xrt_test_action_deadline_check(%s, %" PRIu32 ");\n", c_exec(c), site);
        return;
    }
    if (v->op == XR_LIR_TASK_QUERY) {
        c_format(c, "    v%" PRIu32 " = %s();\n", v->result,
            v->bits ? "xrt_native_task_is_cancelled" : "xrt_native_task_main_domain");
        return;
    }
    uint32_t arg = v->operands[0];
    if (v->op == XR_LIR_ERROR_SNAPSHOT) {
        uint32_t literal = (uint32_t)v->bits;
        c_values_ensure(c, site);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_format(c, "xrt_native_error_snapshot(&xrl_value_image, xrl_error_metadata%u, sizeof(xrl_error_metadata%u), &",
            literal, literal);
        c_value(c, arg);
        c_text(c, ", sizeof(");
        c_value(c, arg);
        c_format(c, "), UINT32_C(%u)));\n", site);
        return;
    }
    if (v->op == XR_LIR_TASK_ERROR_EXACT && v->bits) {
        uint32_t literal = (uint32_t)v->bits;
        c_format(c, "    { %s error;\n      xrt_native_task_error_read(", c_type(c, v->type));
        c_value(c, arg);
        c_format(c, ", &xrl_value_image, xrl_error_metadata%" PRIu32 ", sizeof(xrl_error_metadata%" PRIu32
            "), &error, sizeof(error), UINT32_C(%" PRIu32 "));\n", literal, literal, site);
        c_received_error(c, v->result, site);
        c_text(c, "    }\n");
        return;
    }
    if (v->op == XR_LIR_ERROR_IS || v->op == XR_LIR_ERROR_NARROW) {
        bool test = v->op == XR_LIR_ERROR_IS;
        uint32_t literal = (uint32_t)v->bits;
        const XrLirValueHome *home = test ? NULL : &c->homes->values[v->result];
        if (home && home->value_home) c_values_ensure(c, site);
        c_text(c, "    { const void *xrl_snapshot_payload = xrt_native_error_payload(");
        c_value(c, arg);
        c_format(c, ", xrl_error_metadata%" PRIu32 ", sizeof(xrl_error_metadata%" PRIu32 "), ", literal, literal);
        if (test) c_format(c, "0, UINT32_C(%" PRIu32 "));\n      v%" PRIu32 " = xrl_snapshot_payload != NULL;\n", site, v->result);
        else {
            c_text(c, "sizeof(");
            c_value(c, v->result);
            c_format(c, "), UINT32_C(%" PRIu32 "));\n", site);
            if (home->value_home) {
                c_record_value_copy_begin(c, home);
                c_text(c, "xrl_snapshot_payload");
                c_record_value_copy_end(c, home, site);
            } else c_format(c, "      memcpy(&v%" PRIu32 ", xrl_snapshot_payload, sizeof(v%" PRIu32 "));\n", v->result, v->result);
        }
        c_text(c, "    }\n");
        return;
    }
    if (v->op == XR_LIR_TASK_ERROR_EXACT) {
        uint32_t variants = 0;
        if (!xr_lir_fieldless_error(c->request->module, v->type, &variants)) {
            c_error(c, XR_LIR_C_INVALID_LIR, "TaskResult error read lost its fieldless error");
            return;
        }
        if (c->homes && c->homes->values[v->result].value_home) c_values_ensure(c, site);
        c_text(c, "    { uint32_t xrl_ordinal = xrt_native_task_error_ordinal("); c_value(c, arg);
        c_format(c, ", UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 "));\n      ", variants, site);
        c_value(c, v->result);
        c_format(c, " = (%s){0};\n      ", c_type(c, v->type));
        if (variants > 1) {
            unsigned width = variants <= 256 ? 8 : variants <= 65536 ? 16 : 32;
            c_value(c, v->result);
            c_format(c, ".tag = (uint%u_t)xrl_ordinal; }\n", width);
        } else c_text(c, "(void)xrl_ordinal; }\n");
        return;
    }
    if (v->op == XR_LIR_THREAD_DONE) {
        c_format(c, "    v%" PRIu32 " = xrt_native_thread_done(", v->result);
        c_value(c, arg);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
        return;
    }
    if (v->op == XR_LIR_THREAD_JOIN) {
        /* The handle keeps the result's owner; the receiver takes a copy. */
        const char *owner_kind = c_task_owner_kind(v->type);
        if (owner_kind) {
            c->array_frame_block = 0;
            c_values_ensure(c, site);
        }
        c_text(c, "    {\n");
        c_text(c, "      XrtTaskResult joined = xrt_native_thread_join(");
        c_value(c, arg);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
        if (owner_kind) {
            c_text(c, "      if (xrt_exec_current()->status == XRT_STATUS_OK)\n");
            c_frame_home_store(c, c->homes->values[v->result].first_owner);
            c_text(c, "joined.managed);\n");
        } else if (v->result && v->type != XR_LIR_UNIT)
            c_format(c, "      v%" PRIu32 " = joined.value;\n", v->result);
        else
            c_text(c, "      (void)joined;\n");
        c_status_leave(c, "      ");
        c_text(c, "    }\n");
        return;
    }
    if (v->op == XR_LIR_TASK_POLL) {
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_values_ensure(c, site);
        c_text(c, "    xrt_native_task_poll_into_status(");
        c_value(c, arg);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), ", home->type);
        c_format(c, "(unsigned char *)xrl_payload + %zu, UINT32_C(%" PRIu32 "));\n", home->offset, site);
        return;
    }
    if (v->op == XR_LIR_TASK_CANCEL) {
        c_text(c, "    xrt_native_task_cancel(");
        c_value(c, arg);
        c_format(c, ", %" PRIu32 ");\n", site);
        return;
    }
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    ++c->task_pc;
    bool observing = v->op == XR_LIR_TASK_WAIT_RESULT;
    bool landed = xr_lir_await_landed(v);
    uint32_t literal = xr_lir_received_error_literal(v);
    /* The error edge receives an error with fields. The rest of a result can
     * still be a failure that leaves the function. */
    const char *outcome = literal ? "xrt_native_task_error_taken(dependency)" : "dependency";
    /* Parking moves the handle into the frame, which then holds the task. */
    c_text(c, "    { bool ready = false; XrtTaskHandle awaited = ");
    c_value(c, arg);
    c_format(c, ";\n      XrtManagedStatus probe = xrt_native_task_probe(awaited, %s, &ready, &dependency, %u);\n",
        dispatch || (landed && !observing) ? "true" : "false", site);
    c_text(c, "      if (probe == XRT_MANAGED_OK && !ready && !frame) { void *storage = NULL;\n"
        "        probe = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n"
        "        frame = storage; }\n");
    c_format(c, "      if (probe != XRT_MANAGED_OK) {\n"
        "        xrt_fatal_managed(%s, probe, %u);\n", c_exec(c), site);
    c_text(c, "      }\n      if (!ready) {\n");
    c_task_save(c, site);
    c_task_park(c, "        ", "xrt_native_task_cancel_masked()");
    c_format(c, ".wait_for=awaited, .resume=%s%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 "%s"
        ", .wait_source=%" PRIu32 "};\n      } }\n",
        c_step_resume_symbol(c), c->function.id, c->function.id,
        observing ? ", .completion_only=true" : "", site);
    /* A result that was ready at once leaves with its failure here; a
     * resumed one does where it is restored. */
    if (!landed && !dispatch && !observing) c_result_check(c, "    ", NULL, outcome, site);
    c_format(c, "    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
    if (landed || dispatch) {
        c_format(c, "xrl_resume%" PRIu32 ": ;\n", c->task_pc);
        c_task_restore_values(c, site);
        if (observing) c_await_failure(c, v, site, "dependency");
    } else c_task_restore_as(c, site, outcome, false);
    uint32_t target = v->edges[0].target;
    c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
    if (landed && !observing) c_await_failure(c, v, site, outcome);
    if (dispatch) c_format(c, "    (void)xrt_native_task_result_status(%s, %u);\n", outcome, site);
    if (literal) c_task_payload_edge(c, v, literal, site);
    else if (v->op == XR_LIR_TASK_AWAIT && v->edge_count - landed == 2)
        c_task_error_edge(c, &v->edges[1], "dependency", site);
    uint32_t produced = xr_lir_edge_parameter_offset(v, 0);
    if (produced && !c_task_owner_kind(v->type))
        c_format(c, "    v%" PRIu32 " = dependency.value;\n", f->blocks[target - 1].parameters[0]);
    c_edge(c, &v->edges[0], 1, site, produced);
}
