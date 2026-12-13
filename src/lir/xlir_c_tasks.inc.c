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

static bool c_timeout_enum(const LirC *c, XrLirType type) {
    return xr_lir_prelude_timeout(c->request->module,type);
}

/* Startup can encode the singleton error as a scalar status across the
 * native driver. The synchronous caller restores the full fieldless value. */
static bool c_timeout_step_signature(const LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    return f->result == XR_LIR_UNIT && c_timeout_enum(c,f->error) &&
        (!f->parameter_count || (f->parameter_count == 1 && f->parameter_types[0] == XR_LIR_STATE));
}

static bool c_timeout_root_invoke(const LirC *c, uint32_t caller, uint32_t callee) {
    const XrLirModule *module = c->request->module;
    if (c_task_step(c,caller) || !c_task_step(c,callee) || !c_timeout_step_signature(c,callee) ||
        (c->seen[callee - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER)) ||
        (c->callable_used && c->callable_used[callee - 1])) return false;
    /* A typed initializer can be invoked only by the startup entry. Its
     * synchronous body therefore drives a nested step from the same root. */
    return caller == c->request->entry.id ? module->functions[callee - 1].initializer_module != 0 :
        module->functions[caller - 1].initializer_module != 0;
}

static bool c_compact_task(const LirC *c, uint32_t id) {
    return (c->seen[id - 1] & LIR_C_COMPACT_STEP) != 0;
}

/* A landed instruction transfers directly to its failure successor. A
 * failed step returns to its driver. Synchronous activations without a
 * landing retire their own Frame before the caller observes the status. */
static void c_leave_pending(LirC *c, const char *indent) {
    if (c->task_live && c->task_owner_slots)
        c_format(c, "%sif (xrl_owners.temporary) xrt_native_task_local_owners_drop(&xrl_owners);\n", indent);
    if (c->leave_edge) {
        XR_CHECK(!c->driven_failure || c->driven_failure == c->leave_edge, "one failure edge per call");
        c->driven_failure = c->leave_edge;
        c_format(c, "%sgoto xrl_driven_failure%" PRIu32 ";\n", indent, c->leave_edge);
        return;
    }
    if (c_compact_task(c, c->function.id))
        c_format(c, "%sout->step = (XrtTaskStep){.failed=true}; out->slow = true; return 0;\n", indent);
    else if (c_task_step(c, c->function.id))
        c_format(c, "%sreturn (XrtTaskStep){.failed=true};\n", indent);
    else {
        c->pending_return = true;
        c_format(c, "%sgoto xrl_pending;\n", indent);
    }
}
static bool c_task_root_adapter(const LirC *c, uint32_t id);
/* Code the root runs synchronously outside every task: the startup entry,
 * module initializers, and the adapters only the root calls that drive
 * steps, in a program with tasks. A step it drives that fails returns here
 * with the failure pending, and such code returns to the root with it. */
static bool c_root_driver(const LirC *c, uint32_t id) {
    return c->runtime && c->tasks && !c_task_step(c, id) && !c_compact_task(c, id) &&
        (id == c->request->entry.id || c->request->module->functions[id - 1].initializer_module != 0 ||
            c_task_root_adapter(c, id));
}
/* Leaves after a step drive or a root driver's call when a failure is
 * pending: a root driver takes the failure edge after the call, if it has
 * one, or returns with the pending status. */
static void c_root_driven(LirC *c, const char *indent) {
    uint32_t status = c_root_driver(c, c->function.id) ? c_failure_status(c) : 0;
    if (status) {
        XR_CHECK(!c->driven_failure || c->driven_failure == status, "one failure edge per call");
        c->driven_failure = status;
        c_format(c, "%sif (xrt_exec_current()->status != XRT_STATUS_OK) goto xrl_driven_failure%" PRIu32 ";\n",
            indent, status);
        return;
    }
    c_format(c, "%sif (xrt_exec_current()->status != XRT_STATUS_OK) {\n", indent);
    c_leave_pending(c, "        ");
    c_format(c, "%s}\n", indent);
}

#include "xlir_c_task_leaf.inc.c"
#include "xlir_c_recursive_range.inc.c"

static bool c_channel_wait(XrLirOp op) {
    return xr_lir_channel_wait_guard(op) || op == XR_LIR_CHECKED_STRING_RECV ||
        op == XR_LIR_CHANNEL_SEND || op == XR_LIR_CHANNEL_RECV || op == XR_LIR_CHANNEL_RECV_OR ||
        op == XR_LIR_CHANNEL_SEND_TIMEOUT || op == XR_LIR_CHANNEL_RECV_TIMEOUT;
}
/* An untimed begin is its own cancellation checkpoint and records the mask. */
static bool c_channel_checked(XrLirOp op) {
    return op == XR_LIR_CHANNEL_SEND_GUARD || op == XR_LIR_CHANNEL_SEND || op == XR_LIR_CHANNEL_RECV || op == XR_LIR_CHANNEL_RECV_OR;
}

static void c_tls_server_input_drop(LirC *c) {
    c_text(c, "    xrt_managed_drop(frame->tls_server_input.connection);\n"
        "    xrt_managed_drop((XrtManagedHeader *)frame->tls_server_input.context);\n");
}

static void c_tls_input_drop(LirC *c) {
    c_text(c, "    xrt_managed_drop(frame->tls_input.connection);\n"
        "    xrt_managed_drop((XrtManagedHeader *)frame->tls_input.hostname);\n"
        "    xrt_managed_drop((XrtManagedHeader *)frame->tls_input.alpn);\n");
}

static bool c_task_points(XrLirOp op) {
    return op == XR_LIR_TASK_YIELD || op == XR_LIR_TASK_TRACK || op == XR_LIR_TASK_LOCAL_LOOKUP || op == XR_LIR_TASK_LOCAL_PUSH || op == XR_LIR_TASK_LOCAL_POP ||
        op == XR_LIR_CONTEXT_CAPTURE || op == XR_LIR_CONTEXT_SPREAD ||
        op == XR_LIR_PANIC_INFO_CODE || op == XR_LIR_PANIC_INFO_MESSAGE || op == XR_LIR_PANIC_INFO_REPLACED_ERROR ||
        op == XR_LIR_ERROR_IS || op == XR_LIR_ERROR_NARROW ||
        op == XR_LIR_TASK_ERROR_EXACT || op == XR_LIR_SCOPE_BEGIN || op == XR_LIR_SCOPED_GO || op == XR_LIR_SCOPE_JOIN ||
        op == XR_LIR_HOST_ONCE_ACQUIRE || c_channel_wait(op) || op == XR_LIR_NET_RESOLVE || op == XR_LIR_NET_CONNECT ||
        op == XR_LIR_NET_ACCEPT || op == XR_LIR_NET_TLS_HANDSHAKE || op == XR_LIR_NET_TLS_READ_OWNED ||
        op == XR_LIR_NET_TCP_READ_OWNED || op == XR_LIR_NET_STREAM_READ_OWNED || op == XR_LIR_NET_WRITE || op == XR_LIR_NET_UDP_SEND ||
        op == XR_LIR_NET_READ_INTO ||
        op == XR_LIR_HOST_PIPE_READ || op == XR_LIR_CHECKED_PIPE_READ || op == XR_LIR_CHECKED_PROCESS_WAIT ||
        op == XR_LIR_HOST_PIPE_WRITE || op == XR_LIR_SLEEP_RAISE || op == XR_LIR_SLEEP_GUARD || op == XR_LIR_SLEEP ||
        op == XR_LIR_CHANNEL_SELECT || op == XR_LIR_GO || op == XR_LIR_TASK_AWAIT || op == XR_LIR_TASK_WAIT_RESULT ||
        op == XR_LIR_TASK_POLL || op == XR_LIR_TASK_CANCEL || op == XR_LIR_TASK_CHECK_CANCELLED || op == XR_LIR_TASK_IS_MAIN ||
        op == XR_LIR_THREAD_JOIN || op == XR_LIR_THREAD_DONE ||
        op == XR_LIR_CHANNEL_SEND_RAISE || op == XR_LIR_TASK_BEGIN_CANCEL_UNWIND || op == XR_LIR_TASK_RAISE_CANCEL ||
        op == XR_LIR_TASK_RELEASE || op == XR_LIR_TASK_UNWIND_RELEASE ||
        op == XR_LIR_TASK_AWAIT_DISCARD_GUARD || op == XR_LIR_TASK_GUARDED_I64 || op == XR_LIR_TASK_AWAIT_RAISE ||
        xr_lir_task_timeout(op) ||
        op == XR_LIR_SCOPE_DRAIN_SLEEP || op == XR_LIR_SCOPE_RAISE_DRAINED ||
        op == XR_LIR_SCOPE_JOIN_CHECK || op == XR_LIR_SCOPE_FINISH_OK ||
        op == XR_LIR_SCOPE_OPEN_FAILED || op == XR_LIR_SCOPE_RAISE_OPEN || op == XR_LIR_SCOPE_OPEN_STATUS ||
        op == XR_LIR_SCOPE_SUBMIT_FAILED || op == XR_LIR_SCOPE_DRAIN_SUBMIT ||
        op == XR_LIR_SCOPE_DRAIN_PENDING || op == XR_LIR_SCOPE_CAPTURE_DRAINED ||
        op == XR_LIR_SCOPE_CAPTURE_OPEN || op == XR_LIR_SCOPE_PROPAGATE_PENDING ||
        op == XR_LIR_SCOPE_WATCH_UNIT || op == XR_LIR_SCOPE_AWAIT_UNIT ||
        op == XR_LIR_SCOPE_WATCH_RESULT || op == XR_LIR_SCOPE_AWAIT_RESULT;
}


static bool c_task_tail_call(const XrLirBlockData *block, uint32_t i) {
    if (i + 2 != block->instruction_count) return false;
    const XrLirInstructionView *call = &block->instructions[i].view;
    const XrLirInstructionView *ret = &block->instructions[i + 1].view;
    return ret->op == XR_LIR_RET && (call->result ?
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
    if (f->block_count != 1 || f->parameter_count || f->closure.callable || f->error || f->result > XR_LIR_F64 ||
        f->cleanup_owner || f->scope_count || f->blocks[0].cleanup) return false;
    for (uint32_t i = 0; i < f->value_count; ++i)
        if (f->values[i].type < XR_LIR_UNIT || f->values[i].type > XR_LIR_F64) return false;
    return true;
}

/* Scalar recursion can return in a register until a child actually parks.
 * Keep the scheduler ABI at the boundary and limit this entry to operations
 * whose only continuation is the ordinary direct-call continuation. */
static bool c_compact_recursive_step(LirC *c, uint32_t id, const XrLirFunctionData *f) {
    if (!(c->seen[id - 1] & LIR_C_TASK_BODY) || f->result != XR_LIR_I64 ||
        !f->parameter_count || f->parameter_count > 4 || f->error || f->closure.callable ||
        f->cleanup_owner || f->has_cleanups || f->scope_count) return false;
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
                if (c->request->module->functions[v->callee - 1].cleanup_owner) return false;
                recursive |= v->callee == id;
                break;
            case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL: case XR_LIR_NEG:
            case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR: case XR_LIR_ICMP:
            case XR_LIR_INTCAST: case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET:
            case XR_LIR_PRINT: break;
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
        !(c->seen[function - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER | LIR_C_TIMEOUT_ROOT_STEP)) &&
        !(c->callable_used && c->callable_used[function - 1]) &&
        !f->closure.callable && !f->initializer_module && !f->generator && !f->scope_count &&
        !f->cleanup_owner && !f->consumed_parameter_count &&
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
        !(c->seen[id - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER | LIR_C_TIMEOUT_ROOT_STEP)) &&
        !(c->callable_used && c->callable_used[id - 1]) && !f->closure.callable && !f->initializer_module &&
        !f->generator && !f->cleanup_owner && !f->consumed_parameter_count && f->parameter_count == 2 &&
        xr_lir_net_argument_storage(module,f->parameter_types[0]) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
        xr_lir_net_argument_storage(module,f->parameter_types[1]) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
        xr_lir_fieldless_error(module,f->error,NULL) && c_step_i64_pair(module,f->result);
}

/* Cache each reachable tuple and error shape once across the direct-call fixed point. */
static void c_task_transfer_types(LirC *c) {
    const XrLirModule *m = c->request->module;
    for (uint32_t i = 0; i < c->closure_count && c_request_poll(c); ++i) {
        const XrLirFunctionData *f = &m->functions[c->closure[i] - 1];
        XrLirType result = f->result;
        if (result >= XR_LIR_TYPE_COUNT && result - XR_LIR_TYPE_COUNT < c->constructed_count) {
            LirCConstructedType *row = &c->constructed_types[result - XR_LIR_TYPE_COUNT];
            if (row->shape.kind == XR_LIR_TYPE_TUPLE && !row->step_tuple_checked) {
                row->step_tuple_checked = true;
                const XrLirRecordField *fields;
                uint32_t count;
                if (xr_lir_internal_invoke_result_type(m, result) &&
                    xr_lir_aggregate_fields(m, result, &fields, &count) == XR_LIR_OK)
                    for (uint32_t p = 0; p < count && c_request_poll(c); ++p)
                        row->step_owned_tuple |= fields[p].array_element != 0;
            }
        }
        XrLirType type = f->error;
        if (type < XR_LIR_TYPE_COUNT || type - XR_LIR_TYPE_COUNT >= c->constructed_count) continue;
        LirCConstructedType *checked = &c->constructed_types[type - XR_LIR_TYPE_COUNT];
        if (checked->shape.kind != XR_LIR_TYPE_SUM || checked->step_error_checked) continue;
        checked->step_error_checked = true;
        const XrLirTypeData *data = &m->types[type - XR_LIR_TYPE_COUNT];
        bool has_string = false;
        for (uint32_t v = 0; v < data->variant_count && c_request_poll(c); ++v) {
            const XrLirSumVariant *variant = &data->variants[v];
            if (!variant->field_count) continue;
            XrLirType field = data->fields[variant->field_begin].type;
            if (variant->field_count != 1 || (field != XR_LIR_STRING && !xr_lir_internal_enum_tag_count(m,field))) {
                has_string = false;
                break;
            }
            has_string |= field == XR_LIR_STRING;
        }
        /* The receiving error home must have an owner slot. */
        checked->step_payload_error = has_string;
    }
}

static bool c_step_owned_tuple(const LirC *c, XrLirType type) {
    return type >= XR_LIR_TYPE_COUNT && type - XR_LIR_TYPE_COUNT < c->constructed_count &&
        c->constructed_types[type - XR_LIR_TYPE_COUNT].step_owned_tuple;
}

static bool c_step_nullable_string(const LirC *c, XrLirType type) {
    if (type < XR_LIR_TYPE_COUNT || type - XR_LIR_TYPE_COUNT >= c->constructed_count) return false;
    const XrLirTypeView *shape = &c->constructed_types[type - XR_LIR_TYPE_COUNT].shape;
    return shape->kind == XR_LIR_TYPE_NULLABLE && shape->element == XR_LIR_STRING;
}

static bool c_step_staged_value(const LirC *c, XrLirType type) {
    return c_step_owned_tuple(c, type) || c_step_nullable_string(c, type);
}

static bool c_private_direct_step(const LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    return (c->seen[id - 1] & LIR_C_TASK_BODY) &&
        !(c->seen[id - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER | LIR_C_TIMEOUT_ROOT_STEP)) &&
        !(c->callable_used && c->callable_used[id - 1]) && !f->closure.callable && !f->initializer_module &&
        !f->scope_count && !f->generator && !f->cleanup_owner && !f->consumed_parameter_count;
}

/* A private direct caller receives the outer variant and its active string
 * owner or nested enum tag. Spawned tasks have no such result destination. */
static bool c_direct_payload_error_step(const LirC *c, uint32_t id) {
    const XrLirModule *m = c->request->module;
    const XrLirFunctionData *f = &m->functions[id - 1];
    return c_private_direct_step(c, id) &&
        (f->result == XR_LIR_UNIT || xr_lir_class_reference_field_type(m, f->result) || c_step_staged_value(c, f->result)) &&
        f->error >= XR_LIR_TYPE_COUNT && f->error - XR_LIR_TYPE_COUNT < c->constructed_count &&
        c->constructed_types[f->error - XR_LIR_TYPE_COUNT].step_payload_error;
}

static bool c_direct_class_result(const XrLirModule *module, XrLirType type) {
    if (xr_lir_capture_result_type(module, type) || xr_lir_exec_result_optional(module, type)) return false;
    return xr_lir_optional_class_reference(module, type) || xr_lir_class_reference_field_type(module, type);
}
static bool c_owned_direct_step(const LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    return !f->error && c_private_direct_step(c, id) &&
        (c_step_nullable_string(c, f->result) || c_direct_class_result(c->request->module, f->result));
}

static bool c_step_implicit_result_arg(const LirC *c, uint32_t id) {
    return c_direct_payload_error_step(c, id) || c_owned_direct_step(c, id);
}

/* The direct result destination is an ABI argument even if Xray has no
 * source parameters. A scheduler callback still takes only frame/result. */
static const char *c_step_resume_symbol(const LirC *c) {
    return c->view.parameter_count || c_step_implicit_result_arg(c, c->function.id) ? "xrl_restore" : "xrl_f";
}

static bool c_step_invoke_callee(const LirC *c, uint32_t callee) {
    const XrLirFunctionData *f = &c->request->module->functions[callee - 1];
    if (c_typed_class_step(c, callee) || c_typed_pair_step(c,callee) || c_direct_payload_error_step(c, callee)) return true;
    return xr_lir_fieldless_error(c->request->module, f->error, NULL) && !f->cleanup_owner &&
        (f->result == XR_LIR_UNIT || f->result == XR_LIR_I64 || f->result == XR_LIR_U64 ||
            xr_lir_nullable_array_element(c->request->module, f->result) == XR_LIR_U8);
}

static bool c_step_invoke(const LirC *c, uint32_t caller, const XrLirInstructionView *v) {
    return v->op == XR_LIR_INVOKE && c_task_step(c, v->callee) &&
        !((c->seen[v->callee - 1] & LIR_C_TIMEOUT_ROOT_STEP) && c_timeout_root_invoke(c, caller, v->callee));
}

static bool c_step_class_receiver(const LirC *, uint32_t function);
static void c_direct_step_result_pending_paths(LirC *);
static bool c_direct_step_tuple(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    const XrLirRecordField *fields;
    uint32_t count;
    return xr_lir_type_view(module, type, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_TUPLE &&
        !xr_lir_boxed_type(module, type) &&
        xr_lir_aggregate_fields(module, type, &fields, &count) == XR_LIR_OK && count == 2 &&
        xr_lir_internal_optional_i64_field(module, fields[0].type) && fields[1].type == XR_LIR_I1;
}
/* Direct calls and ordinary unary class callbacks return through the
 * same owning result slot. The scheduler never receives a raw class pointer. */
static bool c_direct_step_result_target(const LirC *c, uint32_t function) {
    const XrLirModule *module = c->request->module;
    const XrLirFunctionData *f = &module->functions[function - 1];
    if (c_typed_class_step(c, function) || c_typed_pair_step(c,function) || c_step_implicit_result_arg(c, function)) return true;
    return (c->seen[function - 1] & LIR_C_TASK_BODY) && !f->error && !f->initializer_module &&
        !f->scope_count && !f->generator && (c_step_class_receiver(c, function) || c_class_callback_target(c, function)) &&
        (xr_lir_internal_optional_i64_field(module, f->result) || c_direct_step_tuple(module, f->result) ||
            (!f->consumed_parameter_count && c_direct_class_result(module, f->result)));
}
static bool c_indirect_class_step(const LirC *c, const XrLirFunctionData *caller, const XrLirInstructionView *v) {
    if (v->op != XR_LIR_CALL_INDIRECT || v->operand_count != 2) return false;
    XrLirType type = caller->values[v->operands[0] - 1].type;
    XrLirCallableType signature;
    return c_callable_can_step(c, type) && xr_lir_callable_type_view(c->request->module, type, &signature) == XR_LIR_OK &&
        xr_lir_class_callback_signature(c->request->module, &signature);
}

static bool c_direct_step_result_call(const LirC *c, const XrLirInstructionView *v) {
    return (v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) && v->callee &&
        c_direct_step_result_target(c, v->callee);
}

static bool c_unit_step_site(const LirC *c, const XrLirFunctionData *f, const XrLirInstructionView *v) {
    return ((v->op == XR_LIR_CALL_INDIRECT && v->type == XR_LIR_UNIT && v->operand_count == 1) ||
        xr_lir_guarded_call(v->op)) &&
        c_callable_can_step(c, f->values[v->operands[0] - 1].type);
}

/* Root adapters may drive an unfinished step. A synchronous helper with a
 * terminal call can pass that step back unchanged. Other synchronous call
 * sites need a separate continuation of their own. */
static void c_task_calls(LirC *c) {
    if (!c->tasks) return;
    if (c->test_action_count) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "task scheduling in native test sessions");
        return;
    }
    c_task_transfer_types(c);
    bool changed;
    do {
        changed = false;
        for (uint32_t n = 0; n < c->closure_count && c_request_poll(c); ++n) {
            uint32_t id = c->closure[n];
            const XrLirFunctionData *f = &c->request->module->functions[id - 1];
            bool root_driver = c_task_root_adapter(c,id);
            bool root_initializer = f->initializer_module && c_synchronous_root_caller(c,id);
            for (uint32_t b = 0; b < f->block_count; ++b) {
                const XrLirBlockData *block = &f->blocks[b];
                for (uint32_t i = 0; i < block->instruction_count; ++i) {
                    const XrLirInstructionView *v = &block->instructions[i].view;
                    if (v->op == XR_LIR_CALL_INDIRECT || xr_lir_guarded_call(v->op)) {
                        if (!c_callable_can_step(c, f->values[v->operands[0] - 1].type)) continue;
                    } else if (!v->callee || !c_task_step(c, v->callee)) continue;
                    if (v->op == XR_LIR_FUNCTION_REF) {
                        const XrLirFunctionData *target = &c->request->module->functions[v->callee - 1];
                        /* A refusal names the callable. */
                        c->source = v->source;
                        bool class_result = c_class_callback_target(c, v->callee);
                        bool class_ref = xr_lir_scoped_class_ref_target(c->request->module, target);
                        if (class_result) {
                            if (!c_direct_step_result_target(c, v->callee)) {
                                c_error(c, XR_LIR_C_UNSUPPORTED, "class callback requires a resumable owned result");
                                return;
                            }
                            c->seen[v->callee - 1] |= LIR_C_DIRECT_RESULT_TARGET;
                            c->direct_step_results = true;
                        }
                        bool state_only = target->closure.state_capture && !target->closure.capture_count;
                        const uint32_t argument_count = target->parameter_count - state_only;
                        XrLirCallableType signature = {0};
                        bool string_step = target->result == XR_LIR_STRING && argument_count == 1 &&
                            !target->closure.capture_count && !target->consumed_parameter_count &&
                            target->parameter_types[0] == XR_LIR_STRING &&
                            c_callable_type(c, target->closure.callable, &signature) && c_string_step_signature(signature);
                        if (target->error || (!class_result && !string_step && target->result != XR_LIR_I64 &&
                            target->result != XR_LIR_U64 && target->result != XR_LIR_UNIT)) {
                            c_error(c, XR_LIR_C_UNSUPPORTED, "suspending callable requires a scalar result"); return;
                        }
                        for (uint32_t p = 0; p < argument_count; ++p)
                            if (!string_step && target->parameter_types[p] != XR_LIR_I64 && target->parameter_types[p] != XR_LIR_U64 &&
                                !((class_ref || class_result) && p == target->closure.capture_count)) {
                                c_error(c, XR_LIR_C_UNSUPPORTED, "suspending callable requires scalar captures and parameters"); return;
                            }
                        for (uint32_t t = 0; t < c->constructed_count; ++t)
                            if (!c->constructed_types[t].step_callable &&
                                xr_lir_callable_accepts(c->request->module, XR_LIR_TYPE_COUNT + t, target->closure.callable)) {
                                c->constructed_types[t].step_callable = true;
                                c->step_callables = true;
                                changed = true;
                            }
                        continue;
                    }
                    if ((v->op == XR_LIR_GO || v->op == XR_LIR_SCOPED_GO) && (v->bits & XR_LIR_GO_MAY_SUSPEND)) continue;
                    /* An Iterator drives its body synchronously; the creator never waits on it. */
                    if (v->op == XR_LIR_GENERATOR_NEW) continue;
                    if (v->op == XR_LIR_INVOKE && c_timeout_root_invoke(c,id,v->callee)) {
                        c->seen[v->callee - 1] |= LIR_C_TIMEOUT_ROOT_STEP;
                        continue;
                    }
                    if (v->op == XR_LIR_INVOKE && !c_step_invoke_callee(c, v->callee)) {
                        c->function = (XrLirFunction){c->request->module, id};
                        c->block = b + 1;
                        c->instruction = i + 1;
                        c->source = v->source;
                        c_error(c, XR_LIR_C_UNSUPPORTED, "suspending call has an unsupported result or error payload");
                        return;
                    }
                    if (v->op != XR_LIR_CALL && v->op != XR_LIR_CALL_INDIRECT &&
                        !xr_lir_guarded_call(v->op) && v->op != XR_LIR_INVOKE) {
                        c_error(c, XR_LIR_C_UNSUPPORTED, "suspending callable requires ordinary direct step transport");
                        return;
                    }
                    if (c_direct_step_result_call(c, v) || c_indirect_class_step(c, f, v)) {
                        if (block->cleanup && block->cleanup->frontier) {
                            c_error(c, XR_LIR_C_UNSUPPORTED, "direct result call with a live cleanup before caller-frame allocation");
                            return;
                        }
                        if (v->callee) {
                            c->seen[v->callee - 1] |= LIR_C_DIRECT_RESULT_TARGET;
                            c->step_staged_results |= c_step_staged_value(c, c->request->module->functions[v->callee - 1].result);
                        }
                        c->direct_step_results = true;
                    }
                    /* The initializer stays on the synchronous startup stack.
                     * A direct invoke with its own result slot can drive the
                     * child here and return through the normal typed error ABI. */
                    if (root_initializer && v->op == XR_LIR_INVOKE && c_direct_step_result_call(c,v)) continue;
                    if (root_driver || (id == c->request->entry.id && !(c->seen[id - 1] & LIR_C_TASK_BODY))) continue;
                    if (!c_task_step(c, id)) {
                        bool forward = v->op == XR_LIR_CALL && !c_direct_step_result_call(c, v) &&
                            !f->parameter_count && f->block_count == 1 &&
                            block->instruction_count == 2 && c_task_tail_call(block, i);
                        c->seen[id - 1] |= forward ? LIR_C_TASK_FORWARD : LIR_C_TASK_BODY;
                        changed = true;
                    }
                    if (c->seen[id - 1] & LIR_C_TASK_BODY) c->seen[id - 1] |= LIR_C_TASK_CALLER;
                }
            }
        }
    } while (changed && c->status == XR_LIR_C_OK);
    if (c->direct_step_results) c_direct_step_result_pending_paths(c);
    if (c->status != XR_LIR_C_OK) return;
    /* Call locations depend on the transitive step convention, which is
     * known only after visiting the entire selected call graph. */
    for (uint32_t n = 0; n < c->closure_count && c_request_poll(c); ++n) {
        uint32_t id = c->closure[n];
        const XrLirFunctionData *f = &c->request->module->functions[id - 1];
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
                if ((c->seen[id - 1] & LIR_C_TASK_BODY) && c_unit_step_site(c, f, v)) {
                    if (v->result) c->guarded_i64_step_callers = true;
                    else c->unit_step_callers = true;
                }
                if (v->op == XR_LIR_INVOKE_INDIRECT && c_task_step(c, id)) {
                    c_error(c, XR_LIR_C_UNSUPPORTED, "throwing callable requires a synchronous native caller");
                    return;
                }
                if ((v->op != XR_LIR_CALL && !c_step_invoke(c, id, v)) || !c_task_step(c, v->callee) ||
                    !c_located(&v->source)) continue;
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
    if (v->op == XR_LIR_CALL_INDIRECT || xr_lir_guarded_call(v->op)) {
        const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
        return c_callable_can_step(c, f->values[v->operands[0] - 1].type);
    }
    return (v->op == XR_LIR_CALL && c_task_step(c, v->callee)) || c_step_invoke(c, c->function.id, v);
}

static bool c_task_boundary(const LirC *c, const XrLirInstructionView *v) {
    return xr_lir_internal_suspend_point(v->op) || c_task_call_site(c, v);
}

/* A caller-frame allocation can fail before the child belongs to the
 * scheduler. The ordinary spill then drops its pending frame. Require all
 * possible pending members to need only frame retirement at that boundary. */
static void c_direct_step_result_pending_paths(LirC *c) {
    const XrLirModule *module = c->request->module;
    XrLirFunction saved = c->function;
    void *storage = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, module->function_count,
            sizeof(uint32_t), &storage))) return;
    uint32_t *pending = storage, count = 0;
    for (uint32_t n = 0; n < c->closure_count; ++n) {
        uint32_t id = c->closure[n];
        if (!(c->seen[id - 1] & LIR_C_DIRECT_RESULT_TARGET) || c_typed_pair_step(c,id)) continue;
        c->seen[id - 1] |= LIR_C_DIRECT_RESULT_PENDING;
        pending[count++] = id;
    }
    while (count && c_request_poll(c) && c->status == XR_LIR_C_OK) {
        uint32_t id = pending[--count];
        c->function = (XrLirFunction){module, id};
        const XrLirFunctionData *f = &module->functions[id - 1];
        for (uint32_t b = 0; b < f->block_count && c->status == XR_LIR_C_OK; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if (!c_task_boundary(c, v)) continue;
                if ((block->cleanup && block->cleanup->frontier) || v->op == XR_LIR_CALL_INDIRECT) {
                    c_error(c, XR_LIR_C_UNSUPPORTED, "direct result call can park before caller allocation with live cleanup or an indirect target");
                    break;
                }
                if (!v->callee || !c_task_call_site(c, v) || (c->seen[v->callee - 1] & LIR_C_DIRECT_RESULT_PENDING))
                    continue;
                c->seen[v->callee - 1] |= LIR_C_DIRECT_RESULT_PENDING;
                pending[count++] = v->callee;
            }
        }
    }
    c->function = saved;
    xr_compile_resources_free(storage);
}

/* A pending call or wait inside a loop resumes by jumping back into the loop
 * body. That second way into the loop keeps the C compiler from rotating it
 * or hoisting what does not change, on the fresh path too. Such a body of
 * moderate size is emitted once and inlined behind two entries: the resume
 * entry passes the saved frame and the fresh entry passes none, so the fresh
 * copy loses the resume dispatch and its loops have one entry. Address-taken
 * bodies already have the two entries; compact steps and generators resume
 * their own way. */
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
    if (c->guarded_i64_step_callers)
        c_text(c, "typedef struct { XrlStepValue (*entry)(uintptr_t, int64_t, XrlColdStep *); uintptr_t environment; int64_t argument; } XrlFirstI64Call;\n"
            "static XrtTaskStep xrl_first_i64_call(void *context) {\n"
            "    const XrlFirstI64Call *call = context;\n"
            "    XrlColdStep cold; XRL_STEP_ARM(cold);\n"
            "    XrlStepValue got = call->entry(call->environment, call->argument, &cold);\n"
            "    if (XRL_STEP_SLOW(got, cold)) return cold.step;\n"
            "    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE,.value=XRL_STEP_VALUE(got)}};\n"
            "}\n");
    if (c->unit_step_callers)
        c_text(c, "typedef struct { XrlStepValue (*entry)(uintptr_t, XrlColdStep *); uintptr_t environment; } XrlFirstUnitCall;\n"
            "static XrtTaskStep xrl_first_unit_call(void *context) {\n"
            "    const XrlFirstUnitCall *call = context;\n"
            "    XrlColdStep cold; XRL_STEP_ARM(cold);\n"
            "    XrlStepValue got = call->entry(call->environment, &cold);\n"
            "    if (XRL_STEP_SLOW(got, cold)) return cold.step;\n"
            "    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE,.value=XRL_STEP_VALUE(got)}};\n"
            "}\n");
}

/* Inline step bodies are forced where the host compiler allows it. */
static void c_step_body_macro(LirC *c) {
    c_text(c, "#if defined(_MSC_VER)\n#define XRL_STEP_BODY static __forceinline\n"
        "#elif defined(__GNUC__)\n#define XRL_STEP_BODY static inline __attribute__((always_inline))\n"
        "#else\n#define XRL_STEP_BODY static inline\n#endif\n");
}

/* The resume entry, and for a split body its fresh entry, around the one
 * inlined body. The scheduler and recursive resumes keep the ordinary ABI. */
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
    c_format(c, "static XrtTaskStep xrl_f%" PRIu32 "(void *saved, XrtTaskResult dependency%s%s) {\n"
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

enum { C_TASK_CELL_PIPE_CAPTURE = 1, C_TASK_CELL_OTHER_ADDRESS_USE = 2, C_TASK_CELL_TURN_BORROW = 4 };

/* Final LIR admits I64_REF only as an entry parameter. Scan a target once:
 * a scalar read or write never stores the caller's address for a later turn. */
static bool c_task_scalar_ref_leaf(const XrLirFunctionData *f) {
    if (f->block_count != 1 || f->error || f->has_cleanups || f->cleanup_owner ||
        f->closure.callable || f->blocks[0].cleanup)
        return false;
    const XrLirBlockData *block = f->blocks;
    for (uint32_t i = 0; i < block->instruction_count; ++i) {
        const XrLirInstructionView *use = &block->instructions[i].view;
        for (uint32_t a = 0; a < use->operand_count; ++a) {
            if (f->values[use->operands[a] - 1].type != XR_LIR_I64_REF) continue;
            if (a || (use->op != XR_LIR_CELL_READ && use->op != XR_LIR_CELL_WRITE)) return false;
        }
    }
    return true;
}

/* Preserve the synchronous Pipe closer admitted by final LIR. Every other
 * admitted address use must end before the enclosing task can suspend. */
static uint8_t c_task_cell_use(LirC *c, const XrLirInstructionView *v, uint32_t argument) {
    if (!argument && (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE)) return 0;
    if (v->op == XR_LIR_CALL && v->callee) {
        const XrLirFunctionData *callback = &c->request->module->functions[v->callee - 1];
        if (argument < callback->parameter_count && callback->parameter_types[argument] == XR_LIR_I64_REF &&
            !c_task_step(c, v->callee)) {
            uint32_t *flags = &c->seen[v->callee - 1];
            if (!(*flags & LIR_C_SCALAR_REF_SCANNED)) {
                *flags |= LIR_C_SCALAR_REF_SCANNED;
                if (c_task_scalar_ref_leaf(callback)) *flags |= LIR_C_SCALAR_REF_LEAF;
            }
            if (*flags & LIR_C_SCALAR_REF_LEAF) return C_TASK_CELL_TURN_BORROW;
        }
        if (callback->cleanup_owner == c->function.id && argument < callback->parameter_count &&
            callback->parameter_types[argument] == XR_LIR_I64_REF && !c_task_step(c, v->callee) &&
            xr_lir_internal_pipe_closer(callback)) return C_TASK_CELL_PIPE_CAPTURE;
    }
    return C_TASK_CELL_OTHER_ADDRESS_USE;
}

static bool c_task_spilled(const LirC *c, uint32_t id, uint32_t pc) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    if (xr_lir_task_handle(f->values[id - 1].type) && xr_lir_internal_task_owner_slot(f,id)) return false;
    if (c->task_spills) return (c->task_spills[(size_t)(pc - 1) * c->task_row_bytes + id / 8] &
        (1u << (id % 8))) != 0;
    return c->task_live[id].birth < pc && pc <= c->task_live[id].last;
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

static bool c_direct_read_step(const LirC *c, uint32_t function) {
    const XrLirFunctionData *f = &c->request->module->functions[function - 1];
    return !f->generator && !f->closure.callable && !f->consumed_parameter_count &&
        !(c->seen[function - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER)) &&
        !(c->callable_used && c->callable_used[function - 1]);
}

static bool c_step_struct_arguments(LirC *c, uint32_t function) {
    const XrLirFunctionData *f = &c->request->module->functions[function - 1];
    uint32_t count = xr_lir_worker_arguments(f->parameter_count, f->parameter_types);
    if (c_typed_class_step(c, function) || c_typed_pair_step(c,function) || c_step_implicit_result_arg(c, function) ||
        c_step_class_receiver(c, function) || c_class_callback_target(c, function) ||
        xr_lir_scoped_class_ref_target(c->request->module, f) ||
        c_step_typed_arguments(c, count, f->parameter_types)) return true;
    if (!c_direct_read_step(c, function)) return false;
    for (uint32_t p = 0; p < count; ++p)
        if (xr_lir_optional_class_reference(c->request->module, f->parameter_types[p])) return true;
    return false;
}

static bool c_task_local_class_ref(const LirC *c, uint32_t value) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    return xr_lir_class_ref_payload(c->request->module, f->values[value - 1].type) && f->values[value - 1].parameter &&
        xr_lir_scoped_class_ref_target(c->request->module, f);
}

static bool c_task_class_formal(const LirC *c, uint32_t value) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    if (!f->parameter_count || !c->homes) return false;
    const XrLirValueHome *home = &c->homes->values[value];
    if (!home->parameter || home->owner_count != 1 || home->first_owner != SIZE_MAX) return false;
    if (home->parameter == 1 && f->parameters[0] == value && c_step_class_receiver(c, c->function.id)) return true;
    if (c_direct_payload_error_step(c, c->function.id) &&
        home->parameter <= f->parameter_count && f->parameters[home->parameter - 1] == value) {
        XrLirType type = f->parameter_types[home->parameter - 1];
        if (xr_lir_class_payload(c->request->module, type, NULL) && !xr_lir_class_storage(c->request->module, type))
            return true;
    }
    if (home->parameter == f->closure.capture_count + 1 && home->parameter <= f->parameter_count &&
        f->parameters[home->parameter - 1] == value && c_class_callback_target(c, c->function.id)) return true;
    /* Ordered connections in a direct copy step use the same retain/restore
     * contract as its first Class formal. There is no worker/callable ABI. */
    return !f->generator && !f->closure.callable && !f->consumed_parameter_count &&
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
    return c_managed_leaf(type);
}

static bool c_task_owned_leaf(const LirC *c, uint32_t id) {
    return c->homes && c->homes->values[id].owner_count == 1 &&
        !c->homes->values[id].literal_borrow &&
        c_task_managed_leaf(c,id);
}

static uint32_t c_task_channel_owners(const LirC *c, XrLirType type) {
    if (xr_lir_channel_pair(c->request->module, type)) return 2;
    XrLirChannelArm kind = xr_lir_channel_select_arm(c->request->module, type);
    if (kind == XR_LIR_SELECT_STRING_SEND) return 2;
    return kind == XR_LIR_SELECT_SEND || kind == XR_LIR_SELECT_CLOSED || kind == XR_LIR_SELECT_STRING_CLOSED ? 1 : 0;
}

static bool c_generator_string_parameters(uint32_t count, const XrLirType *types) {
    for (uint32_t p = 0; p < count; ++p)
        if (types[p] == XR_LIR_STRING) return true;
    return false;
}

static bool c_task_borrowed_parameter(LirC *c, uint32_t id) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    const XrLirValueData *value = &f->values[id - 1];
    uint32_t count = xr_lir_worker_arguments(f->parameter_count, f->parameter_types);
    if (!value->parameter || value->block) return false;
    if (xr_lir_channel_endpoint(value->type) || xr_lir_task_atomic_argument(value->type) ||
        xr_lir_task_class_argument(c->request->module,value->type) || c_task_class_formal(c, id)) return true;
    if (value->type != XR_LIR_ARRAY && value->type != XR_LIR_STRING) return false;
    bool typed = c_direct_read_step(c, c->function.id) ? c_step_struct_arguments(c, c->function.id) :
        c_step_typed_arguments(c, count, f->parameter_types);
    return typed ||
        (value->type == XR_LIR_STRING && (f->generator ||
            xr_lir_task_mixed_parameters(c->request->module, count, f->parameter_types)));
}

/* A managed leaf a resumed step reloads from its frame field: a borrowed
 * parameter always, since the frame retained it, and any other leaf that no
 * frame home owns. Every resume path uses this one rule. */
static bool c_task_reloaded_leaf(LirC *c, uint32_t id) {
    return c_task_managed_leaf(c, id) && (c_task_borrowed_parameter(c, id) || !c_task_owned_leaf(c, id));
}

/* Weakening a captureless function may create one borrowed alias for a
 * synchronous use. Both its constructor and alias must have no owner home. */
static bool c_task_static_callable_alias(const LirC *c, const XrLirFunctionData *f,
    const XrLirInstructionView *op) {
    if (!c->homes || op->op != XR_LIR_FUNCTION_WEAKEN || op->operand_count != 1) return false;
    uint32_t input = op->operands[0];
    const XrLirInstructionView *origin = xr_lir_internal_value_definition(f, input);
    return origin && origin->op == XR_LIR_FUNCTION_REF && !origin->operand_count &&
        !c->homes->values[input].owner_count && !c->homes->values[op->result].owner_count &&
        c->homes->values[input].transport == XR_LIR_CALLABLE_TRANSPORT_FRAME &&
        c->homes->values[op->result].transport == XR_LIR_CALLABLE_TRANSPORT_FRAME;
}

static bool c_task_callable_parameter(LirC *c, uint32_t id) {
    const XrLirValueData *v = &c->request->module->functions[c->function.id - 1].values[id - 1];
    return v->parameter && !v->block && c_callable_type(c, v->type, NULL);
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
                    if (v->op == XR_LIR_CHANNEL_RECV_OR) c_task_live_operand(current, v->operands[1], true);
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

static bool c_task_exec_pipe_row(const XrLirModule *module, XrLirType type) {
    XrLirTypeView optional, pair;
    const XrLirRecordField *fields;
    uint32_t count;
    return xr_lir_type_view(module, type, &optional) == XR_LIR_OK && optional.kind == XR_LIR_TYPE_NULLABLE &&
        xr_lir_type_view(module, optional.element, &pair) == XR_LIR_OK && pair.kind == XR_LIR_TYPE_TUPLE &&
        xr_lir_aggregate_fields(module, optional.element, &fields, &count) == XR_LIR_OK &&
        count == 2 && fields[0].type == XR_LIR_I64 && fields[1].type == XR_LIR_I64;
}

/* Rebuild a local borrow from its cell after reattaching this activation.
 * A parameter or State place may belong to another frame and cannot be saved. */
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
    case XR_LIR_SET_I64_REF: cell = XR_LIR_SET_I64_CELL; break;
    default: return 0;
    }
    return c_value_type(c, source) == cell ? source : 0;
}

static void c_task_frame(LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c->task_parks_frame = false;
    bool direct_result = c_direct_step_result_target(c, c->function.id);
    bool exec_result = xr_lir_exec_result_optional(c->request->module, f->result);
    bool direct_nullable_class = !f->error && !f->generator && !f->initializer_module &&
        !(c->seen[c->function.id - 1] & LIR_C_TASK_WORKER) &&
        !(c->callable_used && c->callable_used[c->function.id - 1]) &&
        (xr_lir_capture_result_type(c->request->module, f->result) ||
            (!(c->seen[c->function.id - 1] & LIR_C_STEP_WORKER) && exec_result));
    bool result_calls = false, staged_calls = false, capture_await = false;
    c->task_parks_aggregates = false;
    c->task_owner_slots = 0;
    if (!(c->seen[c->function.id - 1] & LIR_C_TASK_BODY)) return;
    bool accepts_array_ref = !f->generator &&
        !(c->seen[c->function.id - 1] & (LIR_C_TASK_WORKER | LIR_C_STEP_WORKER));
    bool direct_read = c_direct_read_step(c, c->function.id);
    uint32_t argument_count = xr_lir_worker_arguments(f->parameter_count, f->parameter_types);
    bool mixed_parameters = xr_lir_task_mixed_parameters(c->request->module, argument_count, f->parameter_types);
    bool typed_direct_arguments = direct_read && c_step_struct_arguments(c, c->function.id);
    bool net_step = false;
    for (uint32_t p = 0; p < f->parameter_count && !net_step; ++p)
        net_step = c_net_conn_wrapper(c->request->module, f->parameter_types[p]) &&
            c_task_class_formal(c, f->parameters[p]);
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (f->parameter_types[p] != XR_LIR_I64 && f->parameter_types[p] != XR_LIR_U64 &&
            !(accepts_array_ref && f->parameter_types[p] == XR_LIR_ARRAY_REF) && !c_task_local_class_ref(c, f->parameters[p]) &&
            !(direct_read && xr_lir_optional_class_reference(c->request->module, f->parameter_types[p])) &&
            !(typed_direct_arguments && xr_lir_internal_enum_tag_count(c->request->module, f->parameter_types[p])) &&
            !((f->generator || net_step || mixed_parameters || typed_direct_arguments) && f->parameter_types[p] == XR_LIR_I1) && !c_task_callable_parameter(c, f->parameters[p]) &&
            !c_task_borrowed_parameter(c, f->parameters[p]) && !xr_lir_task_handle(f->parameter_types[p]) &&
            !(p + 1 == f->parameter_count && f->parameter_types[p] == XR_LIR_STATE)) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation parameter type"); return;
        }
    if ((f->error && !(c->seen[c->function.id - 1] & LIR_C_TIMEOUT_ROOT_STEP) &&
            !xr_lir_fieldless_error(c->request->module, f->error, NULL) && !c_direct_payload_error_step(c, c->function.id)) ||
        (!xr_lir_task_continuation_result(f->result, f->array_result) &&
            !direct_result && !direct_nullable_class &&
            xr_lir_nullable_array_element(c->request->module, f->result) != XR_LIR_U8 &&
            xr_lir_class_storage(c->request->module, f->result) != XR_NATIVE_DECLARATION_NET_CONN_STORAGE &&
            !(f->result == XR_LIR_ARRAY && f->array_result == XR_LIR_STRING))) {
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
    bool branched = false, select = false, managed_select = false, sleep = false, group = false, timeout = false;
    bool yields = false;
    bool parks_sleep_failure = false, resolver = false, connector = false, acceptor = false;
    bool tls_handshake = false, tls_read = false, tcp_read = false, stream_read = false, read_into = false;
    bool tcp_write = false, stream_write = false, udp_send = false, udp_receive = false;
    bool pipe_read = false, pipe_write = false, once_acquire = false;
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
            if (v->op == XR_LIR_SCOPE_AWAIT_RESULT ||
                (v->op == XR_LIR_TASK_AWAIT && xr_lir_capture_result_type(c->request->module, v->type))) capture_await = true;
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
            if (v->op == XR_LIR_NET_RESOLVE) resolver = true;
            if (v->op == XR_LIR_NET_CONNECT) connector = true;
            if (v->op == XR_LIR_NET_ACCEPT) acceptor = true;
            if (v->op == XR_LIR_NET_TLS_HANDSHAKE) tls_handshake = true;
            if (v->op == XR_LIR_NET_TLS_READ_OWNED) tls_read = true;
            if (v->op == XR_LIR_NET_TCP_READ_OWNED) tcp_read = true;
            if (v->op == XR_LIR_NET_UDP_SEND) udp_send = true;
            if (v->op == XR_LIR_NET_WRITE) {
#ifdef XR_PRODUCT_NET_TLS
                if (v->bits == XR_NATIVE_CALLABLE_NET_STREAM_WRITE) stream_write = true;
                else
#endif
                    tcp_write = true;
            }
            if (v->op == XR_LIR_NET_READ_INTO) read_into = true;
            if (v->op == XR_LIR_NET_READ_INTO && v->bits == XR_NATIVE_CALLABLE_NET_UDP_RECEIVE) udp_receive = true;
            else if (v->op == XR_LIR_NET_STREAM_READ_OWNED || v->op == XR_LIR_NET_READ_INTO) {
#ifdef XR_PRODUCT_NET_TLS
                stream_read = true;
#else
                tcp_read = true;
#endif
            }
            if (v->op == XR_LIR_HOST_PIPE_READ || v->op == XR_LIR_CHECKED_PIPE_READ) pipe_read = true;
            if (v->op == XR_LIR_HOST_PIPE_WRITE) pipe_write = true;
            if (v->op == XR_LIR_HOST_ONCE_ACQUIRE) once_acquire = true;
            if (v->op == XR_LIR_SLEEP || v->op == XR_LIR_SLEEP_GUARD || v->op == XR_LIR_CHECKED_PROCESS_WAIT)
                sleep = true;
            if (xr_lir_task_timeout(v->op)) timeout = true;
            if (v->op == XR_LIR_TASK_YIELD) yields = true;
            if (v->op == XR_LIR_TASK_TRACK && v->bits >= c->task_owner_slots)
                c->task_owner_slots = (uint32_t)v->bits + 1;
            result_calls |= c_direct_step_result_call(c, v) || c_indirect_class_step(c, f, v);
            staged_calls |= c_direct_step_result_call(c, v) &&
                c_step_staged_value(c, c->request->module->functions[v->callee - 1].result);
            if (v->op == XR_LIR_CALL && c_task_call_site(c, v) &&
                block->instructions[block->instruction_count - 1].view.op == XR_LIR_SLEEP_RAISE)
                parks_sleep_failure = true;
            if (v->op == XR_LIR_SCOPE_JOIN || v->op == XR_LIR_SCOPE_JOIN_CHECK) group = true;
            if (v->op == XR_LIR_STRING_DROP || (v->op == XR_LIR_STATE_READ && xr_lir_channel_endpoint(v->type)) ||
                (v->op == XR_LIR_VALUE_DROP && xr_lir_channel_endpoint(f->values[v->operands[0] - 1].type))) {
                uint32_t capability = c_block_group(c, f, b);
                uint32_t id = v->result ? v->result : v->operands[0];
                if (capability && c_task_owned_leaf(c,id) && c->task_live[id].scope_drop &&
                    c->task_live[id].scope_drop != capability) {
                    c_error(c,XR_LIR_C_UNSUPPORTED,"managed value retirement shared by distinct abrupt scope exits"); return;
                }
                if (capability && c_task_owned_leaf(c,id) && !c->task_live[id].scope_drop) {
                    c->task_live[id].scope_drop = capability;
                    c->task_live[id].next_drop = c->task_live[capability].next_drop;
                    c->task_live[capability].next_drop = id;
                }
            }
            if (c_task_boundary(c, v)) ++epoch;
            if (v->op == XR_LIR_CHANNEL_RECV_OR) c_task_use(c, v->operands[1], epoch);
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
                if (!c_direct_step_result_call(c, call)) continue;
                XrLirType type = c->request->module->functions[call->callee - 1].result;
                if (c_step_staged_value(c, type)) c_format(c, "        %s b%u_i%u;\n", c_type(c, type), b, i);
            }
        c_text(c,"    } staged_result;\n");
    }
    bool managed = c->homes && c->homes->owned_frame_needed;
    c->task_parks_frame = managed && (sleep || resolver || connector || acceptor || tls_handshake || tls_read ||
        tcp_read || stream_read || tcp_write || stream_write || udp_send || udp_receive ||
        pipe_read || timeout || yields || managed_select || once_acquire || capture_await ||
        (c->seen[c->function.id - 1] & (LIR_C_CHANNEL_WAIT | LIR_C_GUARDED_AWAIT)));
    if (group) c_text(c, "    XrtTaskScope *group; bool departing;\n");
    if (sleep) c_text(c, "    XrtSleepWait sleep;\n");
    if (resolver) c_text(c, "    XrtResolveWait resolver;\n");
    if (connector) c_text(c, "    XrtConnectWait connector;\n");
    if (acceptor) c_text(c, "    XrtAcceptWait acceptor;\n");
    if (read_into) c_text(c, "    XrtNetReadInto read_into;\n");
    if (tls_handshake) c_text(c, "    XrtNativeTlsWait tls_handshake; XrtNativeTlsCall tls_input; XrtNativeTlsServerCall tls_server_input;\n");
    if (tls_read) c_text(c, "    XrtNativeTlsReadWait tls_read; XrtNativeTlsReadCall tls_read_input;\n");
    if (tcp_read) c_text(c, "    XrtNativeTcpReadWait tcp_read; XrtNativeTcpReadCall tcp_read_input;\n");
    if (udp_receive) c_text(c, "    XrtNativeUdpReceiveWait udp_receive; XrtNativeTcpReadCall udp_receive_input;\n");
    if (udp_send) c_text(c, "    XrtNativeUdpSendWait udp_send; XrtNativeUdpSendCall udp_send_input;\n");
    if (tcp_write) c_text(c, "    XrtNativeTcpWriteWait tcp_write; XrtNativeTcpWriteCall tcp_write_input;\n");
    if (stream_write) c_text(c, "    XrtNativeStreamWriteWait stream_write; XrtNativeTcpWriteCall stream_write_input;\n");
    if (stream_read) c_text(c, "    XrtNativeStreamReadWait stream_read; XrtNativeTcpReadCall stream_read_input;\n");
    if (once_acquire) c_text(c, "    XrtOnceGateWait once_wait;\n");
    if (pipe_read || pipe_write) c_text(c, "    XrtPipeWait pipe_wait; int64_t pipe_token;\n");
    if (pipe_read) c_text(c, "    int64_t pipe_length;\n");
    if (pipe_write) c_text(c, "    XrtManagedHeader *pipe_input;\n");
    if (timeout) c_text(c, "    XrtTaskHandle timeout_wait;\n");
    if (c->task_owner_slots) c_format(c, "    XrtTaskHandle task_owners[%u];\n", c->task_owner_slots);
    if (parks_sleep_failure) c_text(c, "    XrtSleepFailure sleep_failure;\n");
    if (select) c_text(c, "    XrtChannelI64Select selection;\n");
    if (c->seen[c->function.id - 1] & LIR_C_CHANNEL_WAIT)
        c_text(c, "    XrtChannelI64Wait wait;\n    XrtScheduler *tasks;\n");
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        if (!c->task_spills) c->task_live[id].spilled = c->task_live[id].birth < c->task_live[id].last;
        XrLirType type = f->values[id - 1].type;
        if (xr_lir_task_handle(type) && xr_lir_internal_task_owner_slot(f,id)) c->task_live[id].spilled = false;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
        XrLirTypeView shape;
        bool inline_aggregate = xr_lir_type_view(c->request->module, type, &shape) == XR_LIR_OK &&
            (shape.kind == XR_LIR_TYPE_RECORD || shape.kind == XR_LIR_TYPE_TUPLE ||
             shape.kind == XR_LIR_TYPE_SUM || shape.kind == XR_LIR_TYPE_NULLABLE);
        bool state_context = definition && definition->op == XR_LIR_FUNCTION_REF &&
            c_callable_state_context(c, definition);
        if (c->step_callables && definition && definition->op == XR_LIR_FUNCTION_REF &&
            definition->operand_count && !state_context) {
            const XrLirHomeEvent *event = c_callable_event(c, id);
            if (event && event->callable_transport == XR_LIR_CALLABLE_TRANSPORT_FRAME) {
                c_error(c,XR_LIR_C_UNSUPPORTED,"borrowed stack captures in a resumable caller"); return;
            }
        }
        /* A fieldless business error is just its tag. It may outlive a
         * suspending cleanup before the original throw is delivered. */
        bool error_value = xr_lir_fieldless_error(c->request->module,type,NULL) ||
            (!c->task_live[id].spilled && (c_timeout_enum(c,type) || xr_lir_timeout_union(c->request->module,type,NULL)));
        bool local_only = !c->task_live[id].spilled && definition &&
            (type == XR_LIR_ARRAY || type == XR_LIR_ARRAY_CELL || type == XR_LIR_STATE_REF ||
             inline_aggregate || definition->op == XR_LIR_CLASS_REF_STATE ||
             (definition->op == XR_LIR_FUNCTION_REF && (!definition->operand_count || state_context)) ||
             c_task_static_callable_alias(c, f, definition));
        bool managed_leaf = c_task_managed_leaf(c,id) && (!c->task_live[id].spilled ||
            c_task_borrowed_parameter(c, id) || c_task_owned_leaf(c, id) || (c->homes && c->homes->values[id].literal_borrow));
        /* The driver keeps both the root capability and its read-only worker view alive. */
        bool state = type == XR_LIR_STATE && f->parameter_count && id == f->parameters[f->parameter_count - 1];
        bool turn_cell = type == XR_LIR_I64_CELL && definition && definition->op == XR_LIR_CELL_NEW &&
            c->task_live[id].cell_use && !(c->task_live[id].cell_use & C_TASK_CELL_OTHER_ADDRESS_USE);
        bool optional_i64 = xr_lir_type_view(c->request->module, type, &shape) == XR_LIR_OK &&
            shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_I64;
        bool channel_result = definition && (definition->op == XR_LIR_CHANNEL_RECV ||
            definition->op == XR_LIR_CHANNEL_SEND_TIMEOUT || definition->op == XR_LIR_CHANNEL_RECV_TIMEOUT ||
            definition->op == XR_LIR_CHANNEL_TRY_RECV || definition->op == XR_LIR_CHANNEL_TRY_SEND ||
            definition->op == XR_LIR_CHANNEL_SELECT);
        uint32_t owners = c_task_channel_owners(c, type);
        bool channel_record = owners && c->homes && c->homes->values[id].owner_count == owners &&
            !c->homes->values[id].parameter;
        /* The local home holds both the payload and its registered owners.
         * Reattach that same home after suspension, including for class handles. */
        bool aggregate = type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(c->request->module, type, &shape) == XR_LIR_OK &&
            (shape.kind == XR_LIR_TYPE_NULLABLE || shape.kind == XR_LIR_TYPE_SUM ||
             shape.kind == XR_LIR_TYPE_TUPLE || shape.kind == XR_LIR_TYPE_RECORD ||
             shape.kind == XR_LIR_TYPE_CALLABLE || shape.kind == XR_LIR_TYPE_CLASS);
        const XrLirHomeBindingKind binding = c->homes && c->homes->bindings ?
            c->homes->bindings[id].kind : XR_LIR_HOME_BINDING_NONE;
        /* A local cell has a real slot in this activation, which can be
         * reconstructed from the same frame after reattaching it. */
        bool local_cell = (type == XR_LIR_ARRAY_CELL || type == XR_LIR_STRING_CELL ||
            type == XR_LIR_SET_I64_CELL || xr_lir_map_local_cell(c->request->module, type)) &&
            binding == XR_LIR_HOME_BINDING_LOCAL;
        bool local_class_cell = binding == XR_LIR_HOME_BINDING_LOCAL && xr_lir_class_ref_payload(c->request->module, type);
        bool owned_callable = c->homes && c_callable_type(c, type, NULL) &&
            c->homes->values[id].transport == XR_LIR_CALLABLE_TRANSPORT_OWNED;
        bool aggregate_home = (aggregate || owned_callable) && !owners && c->homes &&
            (c->homes->values[id].owner_count || c->homes->values[id].value_home) &&
            !c->homes->values[id].parameter && !c->homes->values[id].landing && c->homes->values[id].offset != SIZE_MAX;
        /* A local readonly Slice names a window and keeper in the same
         * managed frame. Park the bundle, never a bare window or a loan
         * from the caller's activation. */
        bool local_view = c->homes && c->homes->values[id].view_storage == XR_LIR_SLICE_STORAGE_LOCAL_KEEPER &&
            c_slice_type(c, type) && c_view_value_valid(c, c->homes, id);
        if (c_task_local_class_ref(c, id)) {
            if (c->task_live[id].spilled) c_format(c, "    XrtScopedFrameSlot v%u;\n", id);
            continue;
        }
        if (c->task_live[id].spilled && (local_cell || local_class_cell || aggregate_home || local_view ||
            c_task_local_borrow(c, id, type))) {
            c->task_live[id].parked_aggregate = true;
            c->task_parks_aggregates = true;
            continue;
        }
        bool local_home = !c->task_live[id].spilled && c->homes &&
            (c->homes->values[id].value_home || c->homes->values[id].owner_count);
        /* A scalar Pipe-open row can be an ordinary block argument. It stays
         * in the local C activation until the read and write tokens are split. */
        bool local_pipe_row = exec_result && !c->task_live[id].spilled && !definition && f->values[id - 1].parameter &&
            c_task_exec_pipe_row(c->request->module, type) && c->homes &&
            !c->homes->values[id].parameter && !c->homes->values[id].landing;
        /* A continuation only reconstructs places from its own frame. */
        bool active_ref = !c->task_live[id].spilled &&
            (((type == XR_LIR_ARRAY_REF || type == XR_LIR_STRING_REF) &&
              (binding == XR_LIR_HOME_BINDING_PARAMETER || binding == XR_LIR_HOME_BINDING_CELL_BORROW)) ||
             c_task_local_borrow(c, id, type));
        /* The incoming tagged handle belongs to the direct call. Only an
         * ordinary activation-owned copy can be live after suspension. */
        bool entry_optional = direct_read && !c->task_live[id].spilled && f->values[id - 1].parameter &&
            !f->values[id - 1].block && xr_lir_optional_class_reference(c->request->module, type);
        bool scalar = (type >= XR_LIR_I1 && type <= XR_LIR_F64) || type == XR_LIR_RUNE ||
            xr_lir_internal_enum_tag_count(c->request->module,type) != 0;
        if (type != XR_LIR_FUNCTION_SCOPE && !c_task_callable_parameter(c,id) && !local_class_cell && !local_cell && !local_home && !local_pipe_row && !optional_i64 &&
            !c_step_i64_pair(c->request->module,type) &&
            !c_direct_step_tuple(c->request->module, type) && !channel_result && !channel_record && !local_only &&
            !error_value && !state && !managed_leaf && !active_ref && !entry_optional && type != XR_LIR_TASK_GROUP &&
            !xr_lir_task_handle(type) && !scalar && !turn_cell && !local_view) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation with managed or borrowed local storage");
            return;
        }
        if (c->task_live[id].spilled)
            c_format(c, "    %s v%" PRIu32 ";\n", turn_cell ? "int64_t" : c_type(c, type), id);
    }
    c->task_parks_frame |= c->task_parks_aggregates;
    if (managed && (group || c->task_parks_frame)) c_text(c, "    XrtManagedFrame *owned; XrtManagedRoot *root;\n");
    c_format(c, "} XrlTaskFrame%" PRIu32 ";\nstatic void xrl_task_drop%" PRIu32 "(void *saved) {\n"
        "    XrlTaskFrame%" PRIu32 " *frame = saved;\n", c->function.id, c->function.id, c->function.id);
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        if (!c->task_live[id].spilled) continue;
        uint32_t owners = c_task_channel_owners(c, f->values[id - 1].type);
        if (owners) {
            for (uint32_t end = 0; end < owners; ++end)
                c_format(c, "    if (frame->v%" PRIu32 ".f%u) xrt_managed_drop(frame->v%" PRIu32 ".f%u);\n", id, end, id, end);
        } else if (c_task_callable_parameter(c,id))
            c_format(c, "    if (frame->v%" PRIu32 ".owner) xrt_managed_drop(frame->v%" PRIu32 ".owner);\n",id,id);
        else if (c_task_owned_leaf(c, id) || c_task_borrowed_parameter(c, id))
            c_format(c, "    if (frame->v%" PRIu32 ") xrt_managed_drop(frame->v%" PRIu32 ");\n", id, id);
        else if (xr_lir_task_handle(f->values[id - 1].type))
            c_format(c, "    if (frame->v%" PRIu32 ") xrt_native_task_release(frame->v%" PRIu32 ", 0);\n", id, id);
    }
    if (connector) c_text(c, "    xrt_native_connect_drop(&frame->connector);\n");
    if (acceptor) c_text(c, "    xrt_native_accept_drop(&frame->acceptor);\n");
    if (read_into) c_text(c, "    xrt_net_read_into_drop(&frame->read_into);\n");
    if (tls_read) c_text(c, "    xrt_native_net_tls_read_drop(&frame->tls_read);\n"
        "    xrt_managed_drop(frame->tls_read_input.connection);\n");
    if (tcp_read) c_text(c, "    xrt_native_net_tcp_read_drop(&frame->tcp_read);\n"
        "    xrt_managed_drop(frame->tcp_read_input.connection);\n");
    if (udp_receive) c_text(c, "    xrt_native_net_udp_receive_drop(&frame->udp_receive);\n"
        "    xrt_managed_drop(frame->udp_receive_input.connection);\n");
    if (udp_send) c_text(c, "    xrt_native_net_udp_send_drop(&frame->udp_send);\n"
        "    xrt_managed_drop(frame->udp_send_input.connection);\n"
        "    xrt_managed_drop(frame->udp_send_input.bytes);\n"
        "    xrt_managed_drop((XrtManagedHeader *)frame->udp_send_input.address);\n");
    if (tcp_write) c_text(c, "    xrt_native_net_tcp_write_drop(&frame->tcp_write);\n"
        "    xrt_managed_drop(frame->tcp_write_input.connection);\n"
        "    xrt_managed_drop(frame->tcp_write_input.bytes);\n");
    if (stream_write) c_text(c, "    xrt_native_net_stream_write_drop(&frame->stream_write);\n"
        "    xrt_managed_drop(frame->stream_write_input.connection);\n"
        "    xrt_managed_drop(frame->stream_write_input.bytes);\n");
    if (stream_read) c_text(c, "    xrt_native_net_stream_read_drop(&frame->stream_read);\n"
        "    xrt_managed_drop(frame->stream_read_input.connection);\n");
    if (tls_handshake) {
        c_text(c, "    xrt_native_net_tls_handshake_drop(&frame->tls_handshake);\n");
        c_tls_input_drop(c);
        c_tls_server_input_drop(c);
    }
    if (once_acquire) c_text(c, "    xrt_native_once_gate_drop(&frame->once_wait);\n");
    if (pipe_read || pipe_write) c_text(c, "    xrt_native_pipe_drop(&frame->pipe_wait);\n");
    if (pipe_write) c_text(c, "    xrt_managed_drop(frame->pipe_input);\n");
    if (managed && (group || c->task_parks_frame))
        c_text(c,"    if (frame->owned) (void)xrt_managed_frame_discard(&frame->owned);\n");
    if (group) c_text(c, "    xrt_native_scope_drop(frame->group);\n");
    if (sleep) c_text(c, "    xrt_native_sleep_drop(&frame->sleep);\n");
    if (resolver) c_text(c, "    xrt_native_resolve_drop(&frame->resolver);\n");
    if (timeout) c_text(c, "    if (frame->timeout_wait) xrt_native_task_unwind_release(frame->timeout_wait, 0);\n");
    if (c->task_owner_slots) c_format(c,
        "    xrt_native_task_local_owners_drop(&(XrtTaskLocalOwners){frame->task_owners, %u, false});\n",
        c->task_owner_slots);
    if (result_calls) c_text(c, "    xrt_managed_drop(frame->step_result.owner);\n");
    if (staged_calls)
        c_text(c,"    if (frame->step_result.staged_drop) frame->step_result.staged_drop(&frame->staged_result);\n");
    if (select) c_text(c, "    xrt_native_channel_i64_select_drop(&frame->selection);\n");
    if (c->seen[c->function.id - 1] & LIR_C_CHANNEL_WAIT) c_text(c, "    xrt_native_channel_i64_wait_drop(&frame->wait);\n");
    c_text(c, f->generator ? "    xrt_native_generator_frame_free(frame);\n}\n" : "    xrt_native_task_frame_free(frame);\n}\n");
}

/* The recovery count of each block of a function with panic handlers,
 * relative to the count at entry: zero at entry, then as each RECOVERY_SET
 * sets it. Returns NULL for a function without handlers or out of memory;
 * the caller frees it. */
static uint32_t *c_recovery_levels(LirC *c, const XrLirFunctionData *f) {
    if (!c_recovery_function(c) || !f->block_count) return NULL;
    uint32_t count = f->block_count;
    void *memory = NULL;
    uint32_t *level = NULL, *stack = NULL;
    uint8_t *seen = NULL;
    if (c_resource(c, xr_compile_resources_calloc(c->request->resources, count, sizeof(*level), &memory)))
        level = memory;
    memory = NULL;
    if (level && c_resource(c, xr_compile_resources_calloc(c->request->resources, count, sizeof(*stack), &memory)))
        stack = memory;
    memory = NULL;
    if (stack && c_resource(c, xr_compile_resources_calloc(c->request->resources, count, 1, &memory)))
        seen = memory;
    if (!seen) {
        xr_compile_resources_free(level);
        xr_compile_resources_free(stack);
        return NULL;
    }
    uint32_t depth = 0;
    if (f->entry && f->entry <= count) level[f->entry - 1] = 0, seen[f->entry - 1] = 1, stack[depth++] = f->entry - 1;
    while (depth) {
        uint32_t b = stack[--depth], current = level[b];
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *op = &f->blocks[b].instructions[i].view;
            if (op->op == XR_LIR_RECOVERY_SET) current = (uint32_t)op->bits;
            for (uint32_t e = 0; e < op->edge_count && e < 2; ++e) {
                uint32_t target = op->edges[e].target;
                if (!target || target > count || seen[target - 1]) continue;
                seen[target - 1] = 1;
                level[target - 1] = current;
                stack[depth++] = target - 1;
            }
        }
    }
    xr_compile_resources_free(seen);
    xr_compile_resources_free(stack);
    return level;
}

static void c_task_dispatch(LirC *c) {
    if (!c->task_live) return;
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c_format(c, "    XrlTaskFrame%" PRIu32 " *frame = saved;\n", c->function.id);
    if (c->task_owner_slots)
        c_format(c, "    XrtTaskHandle xrl_inline[XRT_TASK_LOCAL_OWNER_INLINE];\n"
            "    XrtTaskLocalOwners xrl_owners = frame ? (XrtTaskLocalOwners){frame->task_owners, %u, false}"
            " : (XrtTaskLocalOwners){0};\n", c->task_owner_slots);
    if (xr_lir_scoped_class_ref_target(c->request->module, f)) {
        uint32_t p = f->closure.capture_count;
        c_text(c, "    XrtScopedFrameSlot xrl_class_ref = {0}; XrtExternalOwner xrl_ref_turn;\n");
        c_format(c, "    if (!saved) { XrtManagedStatus s = xrt_native_local_class_ref(&xrl_value_image, %u, p%u, &xrl_class_ref);\n",
            c->homes->bindings[f->parameters[p]].type, p);
        c_format(c, "        if (s == XRT_MANAGED_OK) s = xrt_native_local_class_ref_place(&xrl_class_ref, &xrl_ref_turn, &p%u);\n", p);
        c_text(c, "        if (s != XRT_MANAGED_OK)");
        c_managed_leave(c, "s", 0);
        c_text(c, "    }\n");
    }
    if (c_direct_step_result_target(c, c->function.id))
        c_text(c, "    XrlDirectStepResult *xrl_result_out = frame ? frame->result_out : args ? args->result_out : NULL;\n"
            "    XrlDirectStepResult ***xrl_result_pending = !frame && args ? args->result_pending : NULL;\n");
    if (c->seen[c->function.id - 1] & LIR_C_GUARDED_SLEEP)
        c_text(c, "    XrtSleepFailure xrl_sleep_failure = {0};\n");
    if (c->seen[c->function.id - 1] & LIR_C_GUARDED_AWAIT)
        c_text(c, "    XrtManagedStatus xrl_await_status = XRT_MANAGED_OK;\n");
    if (c->seen[c->function.id - 1] & LIR_C_GUARDED_SEND)
        c_text(c, "    XrtChannelSendFailure xrl_send_failure = {0};\n");
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirInstructionView *first = &f->blocks[b].instructions[0].view;
        if (first->op == XR_LIR_SCOPE_BEGIN && first->bits == XR_LIR_SCOPE_CHECKED) {
            c_text(c,"    XrtManagedStatus xrl_scope_status = XRT_MANAGED_OK;\n");
            break;
        }
    }
    /* Channel waits pass the scheduler; the frame keeps it across suspensions. */
    if (c->seen[c->function.id - 1] & LIR_C_CHANNEL_WAIT)
        c_text(c, "    XrtScheduler *xrl_tasks = frame ? frame->tasks : NULL;\n    (void)xrl_tasks;\n");
    c_text(c, "    if (frame) {\n");
    for (uint32_t id=0; id<f->value_count; ++id) {
        if (f->values[id].type != XR_LIR_TASK_GROUP) continue;
        c_text(c,"        if (frame->departing) { XrtTaskScope *scope = frame->group; frame->group = NULL;\n"
            "            if (xrt_native_scope_finish_status(scope, dependency, 0)) return (XrtTaskStep){.failed=true};\n"
            "            return (XrtTaskStep){.result=dependency}; }\n");
        break;
    }
    uint32_t pc = 0;
    uint32_t *levels = c_recovery_levels(c, f);
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        uint32_t level = levels ? levels[b] : 0;
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            if (block->instructions[i].view.op == XR_LIR_RECOVERY_SET) level = (uint32_t)block->instructions[i].view.bits;
            if (!c_task_boundary(c, &block->instructions[i].view)) continue;
            ++pc;
            c_format(c, "        if (frame->pc == %" PRIu32 ") {\n", pc);
            if (level) c_format(c, "            xrl_recovery -= UINT32_C(%" PRIu32 ");\n", level);
            for (uint32_t id = 1; id <= f->value_count; ++id)
                if (c_task_spilled(c, id, pc) && !c->task_live[id].parked_aggregate && !c_task_managed_leaf(c,id) &&
                    !c_task_channel_owners(c, f->values[id - 1].type)) {
                    if (c_task_local_class_ref(c, id)) {
                        c_format(c, "            xrl_class_ref = frame->v%u;\n"
                            "            XrtManagedStatus placed = xrt_native_local_class_ref_place(&xrl_class_ref, &xrl_ref_turn, &p%u);\n"
                            "            if (placed != XRT_MANAGED_OK)", id, f->closure.capture_count);
                        c_managed_leave(c, "placed", 0);
                    } else if (f->values[id - 1].type == XR_LIR_I64_CELL) {
                        c_format(c, "            xrl_cell_%u = frame->v%u; v%u = &xrl_cell_%u;\n", id, id, id, id);
                    } else {
                        c_text(c, "            ");
                        c_value(c, id);
                        c_format(c, " = frame->v%" PRIu32 ";\n", id);
                    }
                }
            c_format(c, "            goto xrl_resume%" PRIu32 ";\n        }\n", pc);
        }
    }
    xr_compile_resources_free(levels);
    c->task_pc = 0;
    c_text(c, "    }\n");
}

/* The function a task of this body starts from: its arguments arrive mixed,
 * as one owned value, or as scalars, and a scalar start may suspend. */
static const char *c_task_worker_prefix(const LirC *c, const XrLirFunctionView *view, bool may_suspend) {
    uint32_t count = xr_lir_worker_arguments(view->parameter_count, view->parameter_types);
    if ((view->generator && c_generator_string_parameters(count, view->parameter_types)) ||
        xr_lir_task_mixed_parameters(c->request->module, count, view->parameter_types)) return "xrl_mixed_start";
    if (count == 1 && (view->parameter_types[0] == XR_LIR_ARRAY || xr_lir_channel_endpoint(view->parameter_types[0])))
        return "xrl_owned_start";
    return may_suspend ? "xrl_start" : "xrl_worker";
}

static const char *c_task_argument_member(XrLirType type) {
    if (type == XR_LIR_I64 || type == XR_LIR_I1) return "scalar";
    return xr_lir_task_handle(type) ? "task" : "managed";
}

static void c_task_read_mixed_argument(LirC *c, uint32_t index) {
    XrLirType type = c->view.parameter_types[index];
    if (xr_lir_task_callable_argument(c->request->module, type))
        c_format(c, "*xrt_task_argument_function(&args[%u])", index);
    else c_format(c, "args[%u].as.%s", index, c_task_argument_member(type));
}

static void c_task_worker(LirC *c, bool may_suspend) {
    uint32_t count = xr_lir_worker_arguments(c->view.parameter_count, c->view.parameter_types);
    bool has_state = count != c->view.parameter_count;
    const char *prefix = c_task_worker_prefix(c, &c->view, may_suspend);
    bool mixed = strcmp(prefix, "xrl_mixed_start") == 0;
    bool owned = strcmp(prefix, "xrl_owned_start") == 0;
    if (mixed || owned) {
        c_format(c, "static XrtTaskStep %s%" PRIu32 "(void *context) {\n%s", prefix, c->function.id,
            mixed ? "    const XrtTaskArgument *args = context;\n" : "");
    } else {
        c_format(c, "static %s %s%" PRIu32 "(const int64_t *args, uint32_t count) {\n"
            "    (void)args; (void)count;\n", may_suspend ? "XrtTaskStep" : "XrtTaskResult", prefix, c->function.id);
    }
    if (c_task_step(c, c->function.id)) {
        c_text(c, "    return "); c_fresh_step_call(c, c->function.id);
        if (mixed && c_step_struct_arguments(c, c->function.id)) {
            c_format(c, ", &(XrlStepArgs%u){", c->function.id);
            for (uint32_t p = 0; p < count; ++p) {
                c_format(c, "%s.p%u=", p ? ", " : "", p);
                c_task_read_mixed_argument(c, p);
            }
            c_text(c, "}");
        } else c_text(c, owned ? ", context" : count ? ", args" : "");
        c_format(c, "%s);\n}\n", has_state ? ", xrt_native_worker_state()" : "");
        return;
    }
    /* A typed body reports its business error through a separate receiver.
     * The task result carries the variant ordinal; the observer rebuilds E. */
    uint32_t variants = 0;
    bool typed = c->view.error != XR_LIR_TYPE_INVALID;
    if (typed && !xr_lir_fieldless_error(c->request->module, c->view.error, &variants)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "typed worker lost its fieldless error receiver");
        return;
    }
    const char *error_tag = variants == 1 ? "0" : "worker_error.tag";
    const char *owner_kind = c_task_owner_kind(c->view.result);
    bool step = may_suspend || owned || mixed;
    const char *failed = step ? "return (XrtTaskStep){.failed=true};" : "return (XrtTaskResult){0};";
    if (typed) c_format(c, "    %s worker_error = {0};\n", c_type(c, c->view.error));
    if (owner_kind) {
        c_text(c, "    static const size_t offsets[] = {0};\n"
            "    static const XrtManagedFrameSpec spec = {.slot_count=1, .payload_size=sizeof(XrtManagedHeader *),"
            " .payload_alignment=_Alignof(XrtManagedHeader *), .owned_offsets=offsets};\n"
            "    XrtManagedRoot *root = xrt_native_managed_root(0); XrtManagedFrame *landing = NULL; void *storage = NULL;\n");
        c_format(c, "    if (!root) %s\n", failed);
        c_text(c, "    XrtManagedStatus status = xrt_managed_frame_enter_payload(root, &spec, &landing, &storage);\n");
        c_format(c, "    if (status != XRT_MANAGED_OK) { (void)xrt_fail_managed(xrt_exec_current(), status, 0); %s }\n", failed);
        c_text(c, "    XrtManagedHeader **slots = storage;\n    ");
    } else if (typed) {
        if (c->view.result != XR_LIR_UNIT) c_text(c, "    int64_t value = 0;\n");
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
    if (owned) {
        c_text(c, separated ? ", context" : "context");
        separated = true;
    } else for (uint32_t a = 0; a < count; ++a) {
        if (separated) c_text(c, ", ");
        if (mixed) c_task_read_mixed_argument(c, a);
        else c_format(c, "args[%" PRIu32 "]", a);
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
        c_format(c, ");\n    if (xrt_exec_current()->status != XRT_STATUS_OK) {\n"
            "        (void)xrt_managed_frame_leave(root, landing); %s\n"
            "    }\n    XrtManagedHeader *value = NULL;\n", failed);
        if (typed) c_text(c, "    if (!worker_failed) value = xrt_managed_home_take(slots);\n");
        else c_text(c, "    value = xrt_managed_home_take(slots);\n");
        c_format(c, "    status = xrt_managed_frame_leave(root, landing);\n"
            "    if (status != XRT_MANAGED_OK) { xrt_managed_drop(value); "
            "(void)xrt_fail_managed(xrt_exec_current(), status, 0); %s }\n", failed);
        if (typed)
            c_format(c, step ? "    if (worker_failed) return (XrtTaskStep){.result={.kind=XRT_TASK_ERROR, .value=%s}};\n" :
                "    if (worker_failed) return (XrtTaskResult){.kind=XRT_TASK_ERROR, .value=%s};\n", error_tag);
        c_format(c, step ? "    return (XrtTaskStep){.result={.kind=%s, .managed=value}};\n}\n" :
            "    return (XrtTaskResult){.kind=%s, .managed=value};\n}\n", owner_kind);
        return;
    }
    c_text(c, ");\n");
    if (typed)
        c_format(c, step ? "    if (worker_failed) return (XrtTaskStep){.result={.kind=XRT_TASK_ERROR, .value=%s}};\n" :
            "    if (worker_failed) return (XrtTaskResult){.kind=XRT_TASK_ERROR, .value=%s};\n", error_tag);
    c_text(c, "    return ");
    c_text(c, step ? "(XrtTaskStep){.result={.kind=XRT_TASK_VALUE" : "(XrtTaskResult){.kind=XRT_TASK_VALUE");
    if (c->view.result != XR_LIR_UNIT) c_text(c, ", .value=value");
    c_text(c, step ? "}};\n}\n" : "};\n}\n");
}

static void c_task_mixed_arguments(LirC *c, const XrLirInstructionView *v, const XrLirType *types) {
    c_text(c, "(const XrtTaskArgument[]){");
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        if (a) c_text(c, ", ");
        if (xr_lir_task_callable_argument(c->request->module, types[a])) {
            bool forwarded = c->homes->values[v->operands[a]].transport == XR_LIR_CALLABLE_TRANSPORT_BORROW;
            c_format(c, "{.kind=%s, .as.function=(const XrtFunction[]){", forwarded ?
                "XRT_TASK_ARGUMENT_FORWARDED_FUNCTION" : "XRT_TASK_ARGUMENT_FUNCTION");
            c_value(c, v->operands[a]);
            c_text(c, "}}");
            continue;
        }
        const char *kind;
        switch (types[a]) {
        case XR_LIR_SENDER_I64: kind = "SENDER_I64"; break;
        case XR_LIR_RECEIVER_I64: kind = "RECEIVER_I64"; break;
        case XR_LIR_SENDER_STRING: kind = "SENDER_STRING"; break;
        case XR_LIR_RECEIVER_STRING: kind = "RECEIVER_STRING"; break;
        case XR_LIR_STRING: kind = "STRING"; break;
        case XR_LIR_ATOMIC_I64: kind = "ATOMIC_I64"; break;
        case XR_LIR_ATOMIC_BOOL: kind = "ATOMIC_BOOL"; break;
        case XR_LIR_I1: kind = "BOOL"; break;
        default:
            kind = xr_lir_task_handle(types[a]) ? "TASK" :
                xr_lir_task_key_argument(c->request->module,types[a]) ||
                xr_lir_context_class(c->request->module,types[a]) ? "PRELUDE_CLASS" :
                xr_lir_net_argument_storage(c->request->module, types[a]) == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE ? "NET_LISTENER" :
                xr_lir_net_argument_storage(c->request->module, types[a]) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE ? "NET_CONN" : "I64";
            break;
        }
        c_format(c, "{.kind=XRT_TASK_ARGUMENT_%s, .as.%s=", kind, c_task_argument_member(types[a]));
        c_value(c, v->operands[a]);
        c_text(c, "}");
    }
    c_text(c, "}");
}

/* A task operand names its local, or the parameter it borrows. */
typedef struct { char text[16]; } CTaskName;
static CTaskName c_task_name(const LirC *c, uint32_t id) {
    CTaskName name;
    for (uint32_t p = 0; p < c->view.parameter_count; ++p)
        if (c->view.parameters[p] == id) {
            snprintf(name.text, sizeof(name.text), "p%" PRIu32, p);
            return name;
        }
    snprintf(name.text, sizeof(name.text), "v%" PRIu32, id);
    return name;
}

static void c_task_arguments(LirC *c, const XrLirInstructionView *v) {
    if (!v->operand_count) { c_text(c, "NULL"); return; }
    c_text(c, "(const int64_t[]){");
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        if (a) c_text(c, ", ");
        c_value(c, v->operands[a]);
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

static bool c_task_owned_handle(const LirC *c, uint32_t id) {
    const XrLirValueData *v = &c->request->module->functions[c->function.id - 1].values[id - 1];
    return xr_lir_task_handle(v->type) && !xr_lir_internal_task_borrowed(v);
}

/* Assign first, then clear the old field before another capture can fail. */
static void c_task_save_field(LirC *c, uint32_t id, const char *previous) {
    c_format(c, "        frame->v%" PRIu32 " = ", id);
    if (c_task_local_class_ref(c, id)) c_text(c, "xrl_class_ref");
    else if (c_value_type(c, id) == XR_LIR_I64_CELL) c_format(c, "xrl_cell_%u", id);
    else c_value(c, id);
    c_text(c, ";\n");
    if (previous && c_task_owned_handle(c, id))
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
        if (!c_task_spilled(c, id, c->task_pc)) continue;
        uint32_t owners = c_task_channel_owners(c, f->values[id - 1].type);
        if (owners) {
            if (xr_lir_channel_select_arm(c->request->module, f->values[id - 1].type) == XR_LIR_SELECT_SEND) {
                c_format(c, "        frame->v%" PRIu32 ".f1 = ", id);
                c_value(c, id);
                c_text(c, ".f1;\n");
            }
            for (uint32_t end = 0; end < owners; ++end) {
                c_format(c, "        frame->v%" PRIu32 ".f%u = xrt_managed_home_take(", id, end);
                c_frame_owner(c, c->homes->values[id].first_owner + end); c_text(c, ");\n");
            }
        } else if (c_task_callable_parameter(c, id) || c_task_borrowed_parameter(c, id) ||
            xr_lir_internal_task_borrowed(&f->values[id - 1])) {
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
        uint32_t owners = c_task_channel_owners(c, f->values[id - 1].type);
        if (!c_task_spilled(c, id, c->task_pc) || (!owners && !c_task_managed_leaf(c,id))) continue;
        if (owners || (c_task_owned_leaf(c, id) && !c_task_borrowed_parameter(c, id))) {
            if (!restored_frame) {
                c->array_frame_block = 0;
                c_values_ensure(c, site);
                restored_frame = true;
            }
            if (xr_lir_channel_select_arm(c->request->module, f->values[id - 1].type) == XR_LIR_SELECT_SEND) {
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
static void c_task_restore_as(LirC *c, uint32_t site, bool status) {
    c_format(c, "xrl_resume%" PRIu32 ": ;\n", c->task_pc);
    /* A failed child can enter a caller-local cleanup block. Its drops
     * require the caller's homes even when there is no result to publish. */
    if (c->leave_edge) c_task_restore_values(c, site);
    if (status) c_format(c, "    (void)xrt_native_task_result_status(dependency, %" PRIu32 ");\n", site);
    else c_result_check(c, "    ", NULL, "dependency", site);
    if (!c->leave_edge) c_task_restore_values(c, site);
}
static void c_task_restore(LirC *c, uint32_t site) {
    c_task_restore_as(c, site, false);
}

/* A generator body yields through the step ABI: the element travels as the
 * step's value and its frame continues the body. A resumed body is never
 * asked to close, because releasing an Iterator runs none of its code. */
static void c_generator_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
    const char *lane = v->operand_count && c_value_type(c, v->operands[0]) == XR_LIR_ITERATOR_RUNE ? "rune" : "i64";
    switch (v->op) {
    case XR_LIR_STRING_RUNES:
        c->leave_edge = c_failure_status(c);
        c_values_ensure(c, site);
        c_text(c, "    { XrtManagedHeader *iterator = xrt_native_iterator_rune_new((const struct XrtStringBacking *)");
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
        c_status_leave(c, "    ");
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "iterator); }\n");
        return;
    case XR_LIR_GENERATOR_NEW: {
        const XrLirFunctionData *body = &c->request->module->functions[v->callee - 1];
        bool typed = c_generator_string_parameters(v->operand_count, body->parameter_types);
        c_values_ensure(c, site);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_format(c, "xrt_native_generator_%s_new(%s, %s%" PRIu32 ", ",
            typed ? "arguments" : "scalars", body->generator == XR_LIR_RUNE ? "true" : "false",
            typed ? "xrl_mixed_start" : "xrl_start", v->callee);
        if (typed) c_task_mixed_arguments(c, v, body->parameter_types);
        else if (v->operand_count) {
            c_text(c, "(const int64_t[]){");
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                c_text(c, a ? ", (int64_t)" : "(int64_t)");
                c_value(c, v->operands[a]);
            }
            c_text(c, "}");
        } else c_text(c, "NULL");
        c_format(c, ", UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")));\n", v->operand_count, site);
        c_status_leave(c, "    ");
        return;
    }
    case XR_LIR_GENERATOR_YIELD:
        ++c->task_pc;
        /* Before the first park the running frame still owns every leaf.
         * On resume the parked frame owns them until restoration succeeds. */
        c->leave_edge = c_failure_status(c);
        c_format(c, "    if (!frame) frame = xrt_native_generator_frame_allocate(sizeof(*frame), %" PRIu32 ");\n", site);
        c_text(c, "    if (!frame) {\n");
        c_leave_pending(c, "        ");
        c_text(c, "    }\n");
        c->leave_edge = 0;
        c_task_save(c, site);
        c_text(c, "    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE, .value=");
        c_value(c, v->operands[0]);
        c_format(c, "}, .resume=%s%" PRIu32 ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 "};\n",
            c_step_resume_symbol(c), c->function.id, c->function.id);
        c_task_restore(c, site);
        c_format(c, "    v%" PRIu32 " = false;\n", v->result);
        return;
    case XR_LIR_ITERATOR_HAS_NEXT: case XR_LIR_ITERATOR_NEXT: case XR_LIR_ITERATOR_NTH:
        c->leave_edge = c_failure_status(c);
        c_format(c, "    v%" PRIu32 " = xrt_native_iterator_%s_%s(", v->result, lane,
            v->op == XR_LIR_ITERATOR_NEXT ? "next" : v->op == XR_LIR_ITERATOR_NTH ? "nth" : "has_next");
        c_value(c, v->operands[0]);
        if (v->op == XR_LIR_ITERATOR_NTH) {
            c_text(c, ", ");
            c_value(c, v->operands[1]);
        }
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
        /* A false has_next is the only answer that can carry a failure. */
        if (v->op == XR_LIR_ITERATOR_HAS_NEXT) {
            c_format(c, "    if (!v%" PRIu32 ") {\n", v->result);
            c_status_leave(c, "        ");
            c_text(c, "    }\n");
        } else c_status_leave(c, "    ");
        return;
    default:
        c_format(c, "    xrt_native_iterator_%s_close(", lane);
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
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
        if (c_task_channel_owners(c, f->values[id - 1].type)) {
            if (xr_lir_channel_select_arm(c->request->module, f->values[id - 1].type) == XR_LIR_SELECT_SEND) {
                c_format(c, "        frame->v%" PRIu32 ".f1 = ", id);
                c_value(c, id);
                c_text(c, ".f1;\n");
            }
        } else if (xr_lir_internal_task_borrowed(&f->values[id - 1]) ||
            c_task_callable_parameter(c, id) || c_task_borrowed_parameter(c, id)) {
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

static void c_task_resume_homes(LirC *c) {
    c_text(c, "    if (frame->owned) { XrtManagedFrameLocations homes = {0};\n"
        "        xrl_root = frame->root;\n");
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
        "      answer = xrt_native_channel_i64_resume_status(&frame->wait, dependency, frame->root, &frame->owned, &homes, %" PRIu32 ");\n",
        c->task_pc, site);
    c_text(c, "      if (homes.frame) { xrl_root = frame->root; xrl_frame = homes.frame; xrl_payload = homes.payload;");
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
        } else if (c_task_channel_owners(c, type)) {
            if (xr_lir_channel_select_arm(c->request->module, type) == XR_LIR_SELECT_SEND) {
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
static void c_task_park_leaf(LirC *c, uint32_t site, const char *member, const char *spill, const char *masked,
    bool scheduler) {
    if (spill) {
        c_format(c, "        if (!frame) { frame = %s(sizeof(*frame), &pending, %" PRIu32 ");\n",spill,site);
        c_status_leave(c, "          ");
        c_text(c, "        }\n");
    }
    c_format(c,"        frame->%s = pending;\n",member);
    if (scheduler) c_text(c, "        frame->tasks = xrl_tasks;\n");
    if (c->task_parks_frame) c_task_save_frame(c, site);
    else c_task_save(c, site);
    c_format(c, "        return (XrtTaskStep){.wait_for=frame->%s.ready, .resume=%s%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 ", .cancel_masked=%s, .wait_source=%" PRIu32 "};\n",
        member, c_step_resume_symbol(c), c->function.id, c->function.id, masked, site);
}

/* Prepare all fallible work before the scheduler owns the continuation. Its
 * old fields and the active homes stay intact if a later capture fails. */
typedef enum NetCapture {
    NET_CAPTURE_NONE, NET_CAPTURE_CONNECTION, NET_CAPTURE_WRITE, NET_CAPTURE_HANDSHAKE, NET_CAPTURE_SERVER, NET_CAPTURE_DATAGRAM
} NetCapture;

static uint32_t c_task_frame_captures(LirC *c, NetCapture net_inputs) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    uint32_t captures = 0;
    if (net_inputs) {
        c_text(c, "        const XrtManagedFrameCapture captures[] = {\n"
            "            {NULL, input.connection},\n");
        if (net_inputs == NET_CAPTURE_WRITE || net_inputs == NET_CAPTURE_DATAGRAM) c_text(c, "            {NULL, input.bytes},\n");
        if (net_inputs == NET_CAPTURE_DATAGRAM) c_text(c, "            {NULL, (XrtManagedHeader *)input.address},\n");
        if (net_inputs == NET_CAPTURE_HANDSHAKE)
            c_text(c, "            {NULL, (XrtManagedHeader *)input.hostname},\n"
                "            {NULL, (XrtManagedHeader *)input.alpn},\n");
        if (net_inputs == NET_CAPTURE_SERVER) c_text(c, "            {NULL, (XrtManagedHeader *)input.context},\n");
        captures = net_inputs == NET_CAPTURE_CONNECTION ? 1u :
            net_inputs == NET_CAPTURE_WRITE || net_inputs == NET_CAPTURE_SERVER ? 2u : 3u;
    }
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        uint32_t id = f->parameters[p];
        bool callable = c_task_callable_parameter(c, id);
        if (!c_task_spilled(c, id, c->task_pc) || (!callable && !c_task_borrowed_parameter(c, id))) continue;
        if (!captures) c_text(c, "        const XrtManagedFrameCapture captures[] = {\n");
        ++captures;
        c_format(c, "            {frame->v%u%s, ", id, callable ? ".owner" : "");
        c_value(c, id);
        c_text(c, callable ? ".owner},\n" : "},\n");
    }
    if (captures) c_text(c, "        };\n");
    return captures;
}

static uint32_t c_task_handle_captures(LirC *c) {
    const XrLirFunctionData *body = &c->request->module->functions[c->function.id - 1];
    uint32_t tasks = 0;
    for (uint32_t p = 0; p < body->parameter_count; ++p) {
        uint32_t id = body->parameters[p];
        if (!c_task_spilled(c, id, c->task_pc) || !xr_lir_internal_task_borrowed(&body->values[id - 1])) continue;
        if (!tasks) c_text(c, "      const XrtTaskFrameCapture tasks[] = {\n");
        ++tasks;
        c_format(c, "        {frame->v%u, ", id);
        c_value(c, id);
        c_text(c, "},\n");
    }
    if (tasks) c_text(c, "      };\n");
    return tasks;
}

/* Acquire borrowed owners before transferring a single owned field. A failed
 * park keeps all active homes and the previously published caller intact. */
static bool c_task_capture_status(LirC *c, bool managed, const char *status) {
    uint32_t captures = c_task_frame_captures(c, NET_CAPTURE_NONE);
    uint32_t tasks = c_task_handle_captures(c);
    if (captures || tasks) {
        c_format(c, "        %s = xrt_native_task_park_captures(%s, &(XrtTaskFrameCaptures){%s, %u, %s, %u});\n",
            status, managed ? "xrl_frame ? xrl_root : NULL, xrl_frame, xrl_frame ? &frame->owned : NULL" : "NULL, NULL, NULL",
            captures ? "captures" : "NULL", captures, tasks ? "tasks" : "NULL", tasks);
    } else if (managed) {
        c_format(c, "        %s = xrl_frame ? xrt_managed_frame_park(xrl_root, xrl_frame, &frame->owned) : XRT_MANAGED_OK;\n", status);
    } else return false;
    return true;
}

static void c_task_prepare_captures(LirC *c, uint32_t site, bool managed, const char *previous) {
    if (!c_task_capture_status(c, managed, "XrtManagedStatus capture_status")) return;
    c_text(c, "        if (capture_status != XRT_MANAGED_OK) {\n");
    if (previous) c_format(c, "            frame = %s; child.drop_frame(child.frame);\n", previous);
    else c_format(c, "            if (!saved) { xrl_task_drop%u(frame); frame = NULL; }\n", c->function.id);
    c_format(c, "            (void)xrt_fail_managed(%s, capture_status, %u);\n", c_exec(c), site);
    c_leave_pending(c, "            ");
    c_text(c, "        }\n");
    if (managed) c_text(c, "        if (xrl_frame) frame->root = xrl_root;\n");
}

static bool c_guarded_sleep_park(LirC *c, uint32_t site, uint32_t result) {
    uint32_t captures = c_task_frame_captures(c, NET_CAPTURE_NONE);
    uint32_t tasks = c_task_handle_captures(c);
    c_task_held_views(c, false);
    if (c->task_parks_frame || captures || tasks) {
        c_format(c, "        if (xrt_native_sleep_guard_park(&pending, &xrl_sleep_failure, %s, "
            "&(XrtTaskFrameCaptures){%s, %u, %s, %u}, %u)) {\n",
            c->task_parks_frame ? "xrl_frame ? xrl_root : NULL, xrl_frame, xrl_frame ? &frame->owned : NULL" : "NULL, NULL, NULL",
            captures ? "captures" : "NULL", captures, tasks ? "tasks" : "NULL", tasks, site);
        c_text(c, "            if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }\n");
        c_format(c, "            v%u = 1; goto xrl_sleep_done%u;\n        }\n", result, c->task_pc);
    }
    if (c->task_parks_frame) c_text(c, "        if (xrl_frame) frame->root = xrl_root;\n");
    c_task_frame_fields(c, NULL);
    uint32_t group = c_current_group(c);
    if (group) c_format(c,"        frame->group = v%u;\n",group);
    c_format(c, "        frame->sleep = pending;\n"
        "        return (XrtTaskStep){.wait_for=pending.ready, .resume=%s%u, .frame=frame, .drop_frame=xrl_task_drop%u,"
        " .cancel_masked=xrt_native_task_cancel_masked(), .wait_source=%u};\n",
        c_step_resume_symbol(c), c->function.id, c->function.id, site);
    return c->task_parks_frame || captures || tasks;
}

/* Keep the caller's exact live values together with the pending I/O. Captures
 * and the managed activation are transferred together or stay with the caller. */
static void c_task_park_io_captures(LirC *c) {
    uint32_t captures = c_task_frame_captures(c, NET_CAPTURE_NONE);
    uint32_t tasks = c_task_handle_captures(c);
    c_task_held_views(c, false);
    c_format(c, "      status = xrt_native_task_park_captures(xrl_root, xrl_frame, &frame->owned,"
        " &(XrtTaskFrameCaptures){%s, %u, %s, %u});\n",
        captures ? "captures" : "NULL", captures, tasks ? "tasks" : "NULL", tasks);
}

/* A failed prepare retains the active homes. Drop any pending request or
 * local frame allocation before taking the verified failure edge. */
static void c_net_prepare_check(LirC *c, uint32_t site, const char *cleanup) {
    c_format(c, "      if (status != XRT_MANAGED_OK) { %s\n"
        "        (void)xrt_fail_managed(xrt_exec_current(), status, %u);\n", cleanup, site);
    c_leave_pending(c, "        ");
    c_text(c, "      }\n");
}
/* On cancellation the request is still owned by the frame. Resume its
 * homes, release the request and only then enter the recovery edge. */
static void c_net_restore_wait(LirC *c, uint32_t site, const char *cleanup) {
    c_task_restore_wait(c, site, true, cleanup);
}
static void c_net_resolve_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    ++c->task_pc;
    const XrLirValueHome *home=&c->homes->values[v->result];
    c_values_ensure(c,site);
    c_format(c, "    { XrtResolveWait pending = {0};\n"
        "      XrtManagedHeader *xrl_resolved = NULL;\n");
    c_checkpoint(c, "      ", site);
    c_text(c, "      XrtManagedStatus status = xrt_native_resolve_begin((const struct XrtStringBacking *)");
    c_value(c,v->operands[0]);
    c_text(c,", &pending, &xrl_resolved);\n      if (xrl_resolved) ");
    c_frame_home_store(c,home->first_owner);
    c_text(c,"xrl_resolved);\n");
    c_net_prepare_check(c, site, "xrt_native_resolve_drop(&pending);");
    c_format(c,"      if (!pending.ready) goto xrl_dns_done%u;\n",c->task_pc);
    c_text(c,"      bool fresh = !frame;\n"
        "      if (fresh) { void *storage = NULL; status = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n");
    c_net_prepare_check(c, site, "xrt_native_resolve_drop(&pending);");
    c_text(c,"          frame = storage; }\n");
    c_task_park_io_captures(c);
    c_net_prepare_check(c, site, "xrt_native_resolve_drop(&pending); "
        "if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }");
    c_task_frame_fields(c, NULL);
    c_text(c,"      frame->root = xrl_root; frame->resolver = pending;\n");
    c_format(c,"      return (XrtTaskStep){.wait_for=frame->resolver.ready,.resume=xrl_restore%u,.frame=frame,"
        ".drop_frame=xrl_task_drop%u,.cancel_masked=xrt_native_task_cancel_masked(),.wait_source=%u};\n",
        c->function.id,c->function.id,site);
    c_net_restore_wait(c, site, "xrt_native_resolve_drop(&frame->resolver);");
    c_text(c,"      { XrtManagedHeader *xrl_resolved_late = NULL;\n"
        "        status = xrt_native_resolve_finish(&frame->resolver, &xrl_resolved_late);\n"
        "        if (xrl_resolved_late) ");
    c_frame_home_store(c,home->first_owner);
    c_text(c,"xrl_resolved_late); }\n");
    c_net_prepare_check(c, site, "");
    c_format(c,"xrl_dns_done%u: ;\n    }\n",c->task_pc);
}

static void c_net_connect_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    ++c->task_pc;
    const XrLirValueHome *home=&c->homes->values[v->result];
    c_values_ensure(c,site);
    c_format(c, "    { XrtConnectWait pending = {0};\n"
        "      XrtManagedHeader *xrl_connected = NULL;\n");
    c_checkpoint(c, "      ", site);
    c_format(c, "      XrtManagedStatus status = xrt_native_net_connect_begin(&pending, &(XrtNativeConnectCall){"
        ".image=&xrl_value_image,.type=%u,.address=(const struct XrtStringBacking *)", home->type);
    c_value(c, v->operands[0]);
    c_text(c, ",.port="); c_value(c, v->operands[1]);
    c_text(c, ",.deadline="); c_value(c, v->operands[2]);
    c_format(c, "}, &xrl_connected, %u);\n", site);
    c_net_prepare_check(c, site, "xrt_native_connect_drop(&pending);");
    c_text(c, "      if (xrl_connected) ");
    c_frame_home_store(c,home->first_owner);
    c_text(c,"xrl_connected);\n");
    c_format(c,"      if (!pending.ready) goto xrl_connect_done%u;\n",c->task_pc);
    c_text(c,"      bool fresh = !frame;\n"
        "      if (fresh) { void *storage = NULL; status = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n");
    c_net_prepare_check(c, site, "xrt_native_connect_drop(&pending);");
    c_text(c, "          frame = storage; }\n");
    c_task_park_io_captures(c);
    c_net_prepare_check(c, site, "xrt_native_connect_drop(&pending); "
        "if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }");
    c_task_frame_fields(c, NULL);
    c_text(c,"      frame->root = xrl_root; frame->connector = pending;\n");
    c_format(c,"      return (XrtTaskStep){.wait_for=frame->connector.ready,.resume=xrl_restore%u,.frame=frame,"
        ".drop_frame=xrl_task_drop%u,.cancel_masked=xrt_native_task_cancel_masked(),.wait_source=%u};\n",
        c->function.id,c->function.id,site);
    c_net_restore_wait(c, site, "xrt_native_connect_drop(&frame->connector);");
    c_text(c,"      { XrtManagedHeader *xrl_connected_late = NULL;\n"
        "        status = xrt_native_net_connect_finish(&frame->connector, &xrl_connected_late);\n");
    c_net_prepare_check(c, site, "xrt_native_connect_drop(&frame->connector);");
    c_text(c,"        if (xrl_connected_late) ");
    c_frame_home_store(c,home->first_owner);
    c_text(c,"xrl_connected_late); }\n");
    c_format(c,"xrl_connect_done%u: ;\n    }\n",c->task_pc);
}

/* A completed accept hands over the accepted connection, or NULL for None. */
static void c_net_accept_store(LirC *c, uint32_t value, const char *made) {
    c_frame_home_replace(c, c->homes->values[value].first_owner);
    c_format(c, "%s);\n      ", made);
    c_value(c, value);
    c_format(c, ".tag = %s != NULL;\n", made);
}

static void c_net_accept_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    ++c->task_pc;
    const XrLirValueHome *home=&c->homes->values[v->result];
    c_values_ensure(c,site);
    c_format(c, "    { XrtAcceptWait pending = {0};\n"
        "      XrtManagedHeader *xrl_accepted = NULL;\n");
    c_checkpoint(c, "      ", site);
    const XrtValueImageType *optional = &xr_lir_value_image_view(c->value_image)->types[home->type - 1];
    XR_CHECK(optional->kind == XRT_VALUE_NULLABLE, "verified accept result is nullable");
    c_format(c, "      XrtManagedStatus status = xrt_native_net_accept_begin(&pending, &(XrtNativeNetAcceptCall){"
        ".image=&xrl_value_image,.listener_type=%u,.result_type=%u,.listener=",
        c->homes->values[v->operands[0]].type, home->type);
    c_value(c, v->operands[0]);
    c_format(c, "}, &xrl_accepted, %u);\n", site);
    c_net_prepare_check(c, site, "xrt_native_accept_drop(&pending);");
    c_text(c, "      if (!pending.ready) {\n  ");
    c_net_accept_store(c, v->result, "xrl_accepted");
    c_format(c, "        goto xrl_accept_done%u;\n      }\n", c->task_pc);
    c_text(c,"      bool fresh = !frame;\n"
        "      if (fresh) { void *storage = NULL; status = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n");
    c_net_prepare_check(c, site, "xrt_native_accept_drop(&pending);");
    c_text(c, "          frame = storage; }\n");
    uint32_t captures = c_task_frame_captures(c, NET_CAPTURE_NONE);
    uint32_t tasks = c_task_handle_captures(c);
    c_task_held_views(c, false);
    c_format(c,"      status = xrt_native_net_accept_park(&pending, xrl_root, xrl_frame, &frame->owned, %s, %u, %s, %u);\n",
        captures ? "captures" : "NULL", captures, tasks ? "tasks" : "NULL", tasks);
    c_net_prepare_check(c, site, "xrt_native_accept_drop(&pending); "
        "if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }");
    c_task_frame_fields(c, NULL);
    c_text(c,"      frame->root = xrl_root; frame->acceptor = pending;\n");
    c_format(c,"      return (XrtTaskStep){.wait_for=frame->acceptor.ready,.resume=%s%u,.frame=frame,"
        ".drop_frame=xrl_task_drop%u,.cancel_masked=xrt_native_task_cancel_masked(),.wait_source=%u};\n",
        c_step_resume_symbol(c),c->function.id,c->function.id,site);
    c_net_restore_wait(c, site, "xrt_native_accept_drop(&frame->acceptor);");
    c_text(c,"      { XrtManagedHeader *xrl_accepted_late = NULL;\n"
        "        status = xrt_native_net_accept_finish(&frame->acceptor, &xrl_accepted_late);\n");
    c_net_prepare_check(c, site, "xrt_native_accept_drop(&frame->acceptor);");
    c_net_accept_store(c, v->result, "xrl_accepted_late");
    c_text(c, "      }\n");
    c_format(c,"xrl_accept_done%u: ;\n    }\n",c->task_pc);
}

static void c_task_park_handle(LirC *c, const char *wait, uint32_t site) {
    c_format(c, "      return (XrtTaskStep){.wait_for=%s,.resume=%s%u,.frame=frame,\n",
        wait, c_step_resume_symbol(c), c->function.id);
    c_format(c, "          .drop_frame=xrl_task_drop%u,.cancel_masked=xrt_native_task_cancel_masked(),.wait_source=%u};\n",
        c->function.id, site);
}

/* Keep the specialized wait responsible for the token until every
 * fallible allocation and later home restoration has succeeded. */
static void c_once_acquire_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    if (!c->task_parks_frame) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "Once acquisition needs an owning continuation frame");
        return;
    }
    ++c->task_pc;
    /* A cancellation leaves on the acquisition's failure edge, if it has one. */
    c->leave_edge = c_failure_status(c);
    uint32_t done = c->task_pc;
    c_values_ensure(c, site);
    c_text(c, "    { XrtOnceGateWait pending = {0};\n"
        "      if (xrt_native_once_gate_acquire(");
    c_value(c, v->operands[0]);
    c_format(c, ", &pending, %u)) {\n        if (%s->status) {\n", site, c_exec(c));
    c_leave_pending(c, "            ");
    c_format(c, "        }\n        goto xrl_once_done%u;\n      }\n", done);
    c_text(c, "      bool fresh = !frame;\n"
        "      XrtManagedStatus status = XRT_MANAGED_OK;\n"
        "      if (fresh) { void *storage = NULL;\n"
        "          status = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n");
    c_net_prepare_check(c, site, "xrt_native_once_gate_drop(&pending);");
    c_text(c, "          frame = storage; }\n");
    uint32_t captures = c_task_frame_captures(c, NET_CAPTURE_NONE);
    uint32_t tasks = c_task_handle_captures(c);
    c_task_held_views(c, false);
    c_format(c, "      status = xrt_native_task_park_captures(xrl_root, xrl_frame, &frame->owned,"
        " &(XrtTaskFrameCaptures){%s, %u, %s, %u});\n",
        captures ? "captures" : "NULL", captures, tasks ? "tasks" : "NULL", tasks);
    c_net_prepare_check(c, site, "xrt_native_once_gate_drop(&pending);"
        " if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }");
    c_task_frame_fields(c, NULL);
    c_text(c, "      frame->root = xrl_root; frame->once_wait = pending;\n");
    c_task_park_handle(c, "frame->once_wait.channel.ready", site);
    c_text(c, "    }\n");
    c_format(c, "xrl_resume%u: ;\n", c->task_pc);
    c_task_resume_homes(c);
    c_format(c, "    if (xrt_native_once_gate_finish(&frame->once_wait, dependency, %u)) {\n", site);
    c_leave_pending(c, "        ");
    c_format(c, "    }\nxrl_once_done%u: ;\n", done);
}

/* Reserve the caller chain before handing the live connection to a provider. */
static void c_net_wait_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const bool into = v->op == XR_LIR_NET_READ_INTO;
    const bool udp_receive = into && v->bits == XR_NATIVE_CALLABLE_NET_UDP_RECEIVE;
    const bool server = v->op == XR_LIR_NET_TLS_HANDSHAKE && v->bits == XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT;
    const bool stream = v->op == XR_LIR_NET_STREAM_READ_OWNED || (into && !udp_receive);
    const bool datagram = v->op == XR_LIR_NET_UDP_SEND;
    const bool write = datagram || v->op == XR_LIR_NET_WRITE;
    const bool checked = into || write || stream || v->op == XR_LIR_NET_TCP_READ_OWNED || v->op == XR_LIR_NET_TLS_READ_OWNED;
#ifdef XR_PRODUCT_NET_TLS
    const bool secure_dispatch = stream;
    const bool stream_write = write && v->bits == XR_NATIVE_CALLABLE_NET_STREAM_WRITE;
#else
    const bool secure_dispatch = false;
    const bool stream_write = false;
#endif
    const bool plain = v->op == XR_LIR_NET_TCP_READ_OWNED || stream || udp_receive;
    const bool read = plain || v->op == XR_LIR_NET_TLS_READ_OWNED;
    const char *operation = udp_receive ? "udp_receive" : datagram ? "udp_send" : stream_write ? "stream_write" : write ? "tcp_write" :
        secure_dispatch ? "stream_read" : plain ? "tcp_read" : read ? "tls_read" : "tls_handshake";
    const char *call_type = datagram ? "XrtNativeUdpSendCall" : write ? "XrtNativeTcpWriteCall" : plain ? "XrtNativeTcpReadCall" :
        read ? "XrtNativeTlsReadCall" : server ? "XrtNativeTlsServerCall" : "XrtNativeTlsCall";
    const char *input = udp_receive ? "udp_receive_input" : datagram ? "udp_send_input" : stream_write ? "stream_write_input" : write ? "tcp_write_input" :
        secure_dispatch ? "stream_read_input" : plain ? "tcp_read_input" : read ? "tls_read_input" : server ? "tls_server_input" : "tls_input";
    const char *ready = udp_receive ? "frame->udp_receive.ready" : datagram ? "frame->udp_send.ready" : stream_write ? "frame->stream_write.ready" : write ? "frame->tcp_write.ready" :
        secure_dispatch ? "frame->stream_read.ready" : plain ? "frame->tcp_read.ready" :
        read ? "frame->tls_read.ready" : "frame->tls_handshake.ready";
    const XrLirHomeBinding *binding = into ? &c->homes->bindings[v->operands[1]] : NULL;
    if (into && (binding->kind != XR_LIR_HOME_BINDING_LOCAL ||
        binding->first_owner >= c->homes->frame.slot_count ||
        binding->offset != c->homes->frame.owned_offsets[binding->first_owner] ||
        binding->first_owner == c->homes->values[v->operands[0]].first_owner)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Net readInto lost its verified caller homes");
        return;
    }
    ++c->task_pc;
    XR_CHECK(c->task_parks_frame, "the Net wait has an owning continuation frame");
    c_values_ensure(c, site);
    c_checkpoint(c, "    ", site);
    c_format(c, "    { const %s input = {.image=&xrl_value_image,.connection_type=%u,"
        ".connection=(XrtManagedHeader *)", call_type, c->homes->values[v->operands[0]].type);
    c_value(c, v->operands[0]);
    if (server) {
        c_format(c, ",.context_type=%u,.context=(const XrtManagedHeader *)", c->homes->values[v->operands[1]].type);
        c_value(c, v->operands[1]);
    } else if (!into) {
        c_text(c, write ? ",.bytes=" : read ? ",.maximum=" : ",.hostname=(const XrtManagedHeader *)");
        c_value(c, v->operands[1]);
    }
    if (datagram) {
        c_text(c, ",.address=(const struct XrtStringBacking *)");
        c_value(c, v->operands[2]);
        c_text(c, ",.port=");
        c_value(c, v->operands[3]);
        c_text(c, ",.deadline_ms=");
        c_value(c, v->operands[4]);
    } else if (udp_receive || (!write && !into)) {
        c_text(c, ",.deadline_ms=");
        c_value(c, v->operands[2]);
    }
    if (!read && !write && !server) {
        c_text(c, ",.alpn=(const XrtManagedHeader *)");
        c_value(c, v->operands[3]);
    }
    c_text(c, "};\n      bool fresh = !frame;\n");
    c_text(c, "      if (fresh) { void *storage = NULL;\n"
        "        XrtManagedStatus status = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n");
    c_net_prepare_check(c, site, "");
    c_text(c, "        frame = storage; }\n");
    const NetCapture net_inputs = datagram ? NET_CAPTURE_DATAGRAM : write ? NET_CAPTURE_WRITE :
        read ? NET_CAPTURE_CONNECTION : server ? NET_CAPTURE_SERVER : NET_CAPTURE_HANDSHAKE;
    uint32_t captures = c_task_frame_captures(c, net_inputs);
    uint32_t tasks = c_task_handle_captures(c);
    c_task_held_views(c, false);
    c_text(c, "      XrtManagedStatus status = XRT_MANAGED_OK;\n");
    if (into) {
        c_format(c, "      status = xrt_net_read_into_prepare(&frame->read_into, "
            "(XrtPlace){.frame=xrl_frame,.slot=%zu,.nulls=XRT_PLACE_NONNULL}, ", binding->first_owner);
        if (udp_receive) c_text(c, "INT64_MAX");
        else c_value(c, v->operands[2]);
        c_text(c, ");\n");
    }
    c_format(c, "      if (status == XRT_MANAGED_OK) status = xrt_native_task_park_captures(xrl_root, xrl_frame, &frame->owned,"
        " &(XrtTaskFrameCaptures){captures, %u, %s, %u});\n", captures, tasks ? "tasks" : "NULL", tasks);
    c_net_prepare_check(c, site, into ?
        "xrt_net_read_into_drop(&frame->read_into); if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }" :
        "if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }");
    c_task_frame_fields(c, NULL);
    c_format(c, "      frame->root = xrl_root; frame->%s = input;\n", input);
    c_task_park_handle(c, "XRT_TASK_YIELD", site);
    c_text(c, "    }\n");
    c_format(c, "xrl_resume%u: ;\n", c->task_pc);
    c_format(c, "    if (frame->%s.%s) xrt_native_net_%s_resume(&frame->%s, dependency);\n"
        "    else {\n", operation, udp_receive || (write && !stream_write) ? "operation" : "request", operation, operation);
    /* The input owners and a parked frame precede the first wake. A
     * cancellation there must retire the captures and resume the homes
     * even though the operation itself never started. */
    if (checked) c_format(c, "      XrtManagedStatus status = XRT_MANAGED_OK;\n"
        "      if (!xrt_native_task_result_status(dependency, %u)) status = ", site);
    else {
        c_result_check(c, "      ", NULL, "dependency", site);
        c_text(c, "      XrtManagedStatus status = ");
    }
    c_format(c, "xrt_native_net_%s%s_begin(&frame->%s, %s&frame->%s, %u);\n",
        operation, into ? "_into" : server ? "_server" : "", operation, into ? "&frame->read_into, " : "", input, site);
    if (read || write) c_format(c, "      xrt_managed_drop(frame->%s.connection);\n", input);
    else if (server) c_tls_server_input_drop(c);
    else c_tls_input_drop(c);
    if (write) c_format(c, "      xrt_managed_drop(frame->%s.bytes);\n", input);
    if (datagram) c_format(c, "      xrt_managed_drop((XrtManagedHeader *)frame->%s.address);\n", input);
    c_format(c, "      frame->%s = (%s){0};\n", input, call_type);
    if (checked) c_format(c, "      if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, %u);\n", site);
    else c_array_require(c, site);
    c_format(c, "    }\n    if (%s)\n", ready);
    c_task_park_handle(c, ready, site);
    if (write || into || read) {
        c_task_resume_homes(c);
        if (checked) {
            c_text(c, "    if (xrt_exec_current()->status != XRT_STATUS_OK) {\n");
            if (into) c_text(c, "      xrt_net_read_into_drop(&frame->read_into);\n");
            c_leave_pending(c, "      ");
            c_text(c, "    }\n");
        }
    }
    if (write) {
        c_text(c, "    ");
        c_value(c, v->result);
        c_format(c, " = xrt_native_net_%s_finish(&frame->%s, %u);\n", operation, operation, site);
        if (!c_failure_status(c)) c_status_leave(c, "    ");
        return;
    }
    if (into) {
        c_text(c, "    ");
        c_value(c, v->result);
        c_format(c, " = xrt_native_net_%s_into_finish(&frame->%s, &frame->read_into, "
            "(XrtPlace){.frame=xrl_frame,.slot=%zu,.nulls=XRT_PLACE_NONNULL}, %u);\n",
            operation, operation, binding->first_owner, site);
        if (!c_failure_status(c)) c_status_leave(c, "    ");
        return;
    }
    if (read) {
        c_nullable_home_open(c);
        c_format(c, "xrt_native_net_%s_finish(&frame->%s, %u);\n", operation, operation, site);
        c_status_leave(c, "      ");
        c_nullable_home_close(c, v->result);
        return;
    }
    c_text(c, "    { XrtNativeTlsResult result = {0};\n"
        "      XrtManagedStatus status = xrt_native_net_tls_handshake_finish(&frame->tls_handshake, &result);\n");
    c_array_require(c, site);
    c_result_check(c, "      ", NULL, "result.cancellation", site);
    c_task_resume_homes(c);
    c_text(c, "      ");
    c_value(c, v->result);
    c_text(c, " = result.code;\n    }\n");
}

/* A direct caller may still fail to allocate its own continuation after this
 * leaf first returns. Yield the reserved frame before any OS transfer starts.
 * Once the scheduler grants the first resume, the whole caller chain owns
 * its frames and a cancelled transfer can retire its worker before unwinding. */
static void c_pipe_transfer_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const bool write = v->op == XR_LIR_HOST_PIPE_WRITE;
    c->leave_edge = c_failure_status(c);
    ++c->task_pc;
    if (!write) c_values_ensure(c, site);
    c_checkpoint(c, "    ", site);
    c_text(c, "    { bool fresh = !frame;\n"
        "      if (fresh) { void *storage = NULL;\n"
        "        XrtManagedStatus status = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n");
    c_net_prepare_check(c, site, "");
    c_text(c, "        frame = storage; }\n");
    c_text(c, "      frame->pipe_token = ");
    c_value(c, v->operands[0]);
    if (write) {
        c_text(c, ";\n      XrtManagedHeader *input = (XrtManagedHeader *)");
        c_value(c, v->operands[1]);
        c_text(c, ";\n      XrtManagedStatus status = xrt_managed_retain(input) ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT;\n");
        c_net_prepare_check(c, site, "if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }");
        c_text(c, "      frame->pipe_input = input;\n");
    } else {
        c_text(c, "; frame->pipe_length = ");
        c_value(c, v->operands[1]);
        c_text(c, ";\n"
            "      XrtManagedStatus status = xrt_managed_frame_park(xrl_root, xrl_frame, &frame->owned);\n");
        c_net_prepare_check(c, site, "if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }");
        c_text(c, "      frame->root = xrl_root;\n");
    }
    c_format(c, "      frame->pc = %u;\n", c->task_pc);
    c_task_park_handle(c, "XRT_TASK_YIELD", site);
    c_text(c, "    }\n");
    c_format(c, "xrl_resume%u: ;\n", c->task_pc);
    c_text(c, "    if (frame->pipe_wait.request) xrt_native_pipe_resume(&frame->pipe_wait, dependency);\n"
        "    else {\n");
    /* A rejected start owns no request. Retire the input or resume the
     * parked homes before transferring its pending status. */
    c_format(c, "      if (!xrt_native_task_result_status(dependency, %u) && !xrt_native_task_checkpoint_status(%u)) {\n",
        site, site);
    c_format(c, "        XrtManagedStatus status = xrt_native_pipe_%s_begin(&frame->pipe_wait, frame->pipe_token,"
        " frame->pipe_%s, %u);\n", write ? "write" : "read", write ? "input" : "length", site);
    c_format(c, "        if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, %u);\n"
        "      }\n", site);
    if (write)
        c_text(c, "      xrt_managed_drop(frame->pipe_input); frame->pipe_input = NULL;\n");
    c_text(c, "    }\n    if (frame->pipe_wait.ready)\n");
    c_task_park_handle(c, "frame->pipe_wait.ready", site);
    if (!write) c_task_resume_homes(c);
    c_status_leave(c, "    ");
    if (write) {
        c_text(c, "    ");
        c_value(c, v->result);
        c_format(c, " = xrt_native_pipe_write_finish(&frame->pipe_wait, %u);\n", site);
        c_status_leave(c, "    ");
    } else {
        c_nullable_home_open(c);
        c_format(c, "xrt_native_pipe_read_finish(&frame->pipe_wait, %u);\n", site);
        c_status_leave(c, "      ");
        c_nullable_home_close(c, v->result);
    }
}

static void c_checked_pipe_read(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const XrLirModule *m = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(m, (XrLirBlock){m,c->function.id,v->edges[0].target}, &normal);
    xr_lir_block_view(m, (XrLirBlock){m,c->function.id,v->edges[1].target}, &failure);
    ++c->task_pc;
    c_values_ensure(c, site);
    c_text(c, "    { XrtPipeWait empty; XrtPipeWait *wait; bool completed;\n"
        "      const int64_t token = ");
    c_value(c, v->operands[0]);
    c_text(c, ", length = ");
    c_value(c, v->operands[1]);
    c_format(c, ";\n      if (token < 0 || length < 0) {\n"
        "        empty = (XrtPipeWait){0}; wait = &empty; goto xrl_pipe_read_publish%u; }\n",
        c->task_pc);
    c_text(c, "      bool fresh = !frame; XrtManagedStatus pipe_stage = XRT_MANAGED_OK;\n"
        "      if (fresh) { void *storage = NULL;\n"
        "        pipe_stage = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n"
        "        frame = storage; }\n"
        "      if (pipe_stage == XRT_MANAGED_OK) {\n"
        "        frame->pipe_token = token; frame->pipe_length = length;\n");
    (void)c_task_capture_status(c, true, "pipe_stage");
    c_text(c, "        if (pipe_stage == XRT_MANAGED_OK) { frame->root = xrl_root;\n");
    c_task_frame_fields(c, NULL);
    c_text(c, "        }\n"
        "      }\n"
        "      if (pipe_stage != XRT_MANAGED_OK) {\n"
        "        if (fresh && frame) { xrt_native_task_frame_free(frame); frame = NULL; }\n");
    c_format(c, "        xrt_native_pipe_managed_pending(pipe_stage, %u); goto xrl_pipe_read_failure%u; }\n",
        site, c->task_pc);
    c_task_park_handle(c, "XRT_TASK_YIELD", site);
    c_format(c, "xrl_resume%u: ;\n", c->task_pc);
    c_text(c, "      if (frame->pipe_wait.request) { xrt_native_pipe_resume(&frame->pipe_wait, dependency); completed = true; }\n");
    c_format(c, "      else completed = xrt_native_pipe_read_begin_checked(&frame->pipe_wait, frame->pipe_token,"
        " frame->pipe_length, dependency, %u);\n      if (frame->pipe_wait.ready)\n", site);
    c_task_park_handle(c, "frame->pipe_wait.ready", site);
    c_task_resume_homes(c);
    c_format(c, "      if (!completed) goto xrl_pipe_read_failure%u;\n"
        "      wait = &frame->pipe_wait;\nxrl_pipe_read_publish%u: ;\n"
        "      { XrtManagedHeader *xrl_made = xrt_native_pipe_read_finish_checked(wait, &completed, %u);\n"
        "        if (completed) {\n", c->task_pc, c->task_pc, site);
    c_nullable_home_close(c, normal.parameters[0]);
    c_text(c, "      }\n      if (completed) {\n");
    c_edge(c, &v->edges[0], 1, site, 1);
    c_format(c, "      }\nxrl_pipe_read_failure%u: ;\n      v%u = UINT64_C(1);\n",
        c->task_pc, failure.parameters[0]);
    c_status_leave(c, "      ");
    c_edge(c, &v->edges[1], 2, site, 1);
    c_text(c, "    }\n");
}

static void c_checked_process_wait(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const XrLirModule *m = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(m, (XrLirBlock){m,c->function.id,v->edges[0].target}, &normal);
    xr_lir_block_view(m, (XrLirBlock){m,c->function.id,v->edges[1].target}, &failure);
    uint32_t step = ++c->task_pc, result = normal.parameters[0], fault = failure.parameters[0];
    if (c->homes->owned_frame_needed) c_values_ensure(c, site);
    c_format(c, "    { XrtSleepWait pending = {0};\n"
        "      goto xrl_process_poll%u;\nxrl_resume%u: ;\n", step, step);
    if (c->task_parks_frame) c_task_resume_homes(c);
    else c_task_restore_values(c, site);
    c_format(c, "      pending = frame->sleep; frame->sleep = (XrtSleepWait){0};\n"
        "xrl_process_poll%u: ;\n"
        "      const XrtNativeClassField process = {", step);
    c_value(c, v->operands[0]);
    c_format(c, ", &xrl_value_image, UINT32_C(%u), 0};\n"
        "      if (xrt_native_process_wait_checked(&process, &pending, dependency, &v%u, %u)) {\n",
        c->homes->values[v->operands[0]].type, result, site);
    c_edge(c, &v->edges[0], 1, site, 1);
    c_text(c, "      }\n      if (pending.ready) {\n");
    uint32_t group = c_current_group(c);
    if (group) {
        c_format(c, "        if (!frame) frame = xrt_native_scope_take_frame(v%u);\n"
            "        const bool fresh = false; (void)fresh;\n", group);
    } else {
        c_format(c, "        bool fresh = !frame;\n"
            "        if (fresh) frame = xrt_native_sleep_guard_spill(sizeof(*frame), &pending, &xrl_sleep_failure, %u);\n", site);
        c_status_leave(c, "        ");
        c_format(c, "        if (!frame) goto xrl_sleep_done%u;\n", step);
    }
    bool sleep_landing = c_guarded_sleep_park(c, site, fault);
    c_format(c, "      }\n      goto xrl_process_failed%u;\n", step);
    if (!group || sleep_landing)
        c_format(c, "xrl_sleep_done%u: ;\n      xrt_native_process_wait_capture_sleep_failure(xrl_sleep_failure, %u);\n",
            step, site);
    c_format(c, "xrl_process_failed%u: ;\n      v%u = UINT64_C(1);\n", step, fault);
    c_status_leave(c, "      ");
    c_edge(c, &v->edges[1], 2, site, 1);
    c_text(c, "    }\n");
}

/* A sleep that fails leaves: on its failure edge, if it has one. */
static void c_sleep_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    ++c->task_pc;
    c->leave_edge = c_failure_status(c);
    c_text(c, "    { XrtSleepWait pending = {0};\n      if (");
    if (v->operand_count) {
        c_text(c, "xrt_native_sleep_park_begin(");
        c_value(c, v->operands[0]);
        c_text(c, ", ");
    } else {
        c_text(c, "xrt_native_yield_begin(");
    }
    c_format(c, "&pending, %" PRIu32 ")) {\n", site);
    c_leave_pending(c, "        ");
    c_format(c, "      }\n      if (!pending.ready) goto xrl_sleep_done%" PRIu32 ";\n", c->task_pc);
    c_task_park_leaf(c, site, "sleep", "xrt_native_sleep_spill", "xrt_native_task_cancel_masked()", false);
    c_task_restore_wait(c, site, c->task_parks_frame, "xrt_native_sleep_drop(&frame->sleep);");
    c_format(c, "      if (xrt_native_sleep_finish(&frame->sleep, %" PRIu32 ")) {\n", site);
    c_leave_pending(c, "        ");
    c_format(c, "      }\nxrl_sleep_done%" PRIu32 ": ;\n    }\n", c->task_pc);
}

static void c_channel_wait_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    bool send = v->op == XR_LIR_CHANNEL_SEND || v->op == XR_LIR_CHANNEL_SEND_TIMEOUT;
    bool timed = v->op == XR_LIR_CHANNEL_SEND_TIMEOUT || v->op == XR_LIR_CHANNEL_RECV_TIMEOUT;
    ++c->task_pc;
    XrLirType endpoint = c_value_type(c, v->operands[0]);
    bool text = endpoint == XR_LIR_SENDER_STRING || endpoint == XR_LIR_RECEIVER_STRING;
    bool bytes = endpoint == XR_LIR_RECEIVER_ARRAY_U8;
    bool owned = text || bytes;
    const char *family = bytes ? "array_u8" : text ? "string" : "i64";
    /* The operation leaves its failure in the status: a failure edge reads
     * it, and without one the step leaves with it. */
    uint32_t failure = c_failure_status(c);
    c->leave_edge = failure;
    if (owned && !send) c_values_ensure(c, site);
    c_format(c, "    { XrtChannelI64Wait pending; %s answer;\n      pending = (XrtChannelI64Wait){0};\n",
        bytes ? "XrtChannelArrayU8Result" : text ? "XrtChannelStringResult" : "XrtChannelI64Result");
    if (!timed) c_text(c, "      if (!xrl_tasks) xrl_tasks = xrt_native_task_scheduler();\n");
    c_format(c, "      answer = xrt_native_channel_%s_%s%s_begin_status(%s", family, send ? "send" : "recv",
        timed ? "_timeout" : "", timed ? "" : "xrl_tasks, ");
    c_value(c, v->operands[0]);
    if (send) { c_text(c, ", "); c_value(c, v->operands[1]); }
    if (timed) { c_text(c, ", "); c_value(c, v->operands[v->operand_count - 1]); }
    c_format(c, ", &pending, %" PRIu32 ");\n", site);
    if (!failure) {
        c_text(c, "      if (xrt_exec_current()->status != XRT_STATUS_OK) {\n");
        c_leave_pending(c, "        ");
        c_text(c, "      }\n");
    }
    c_text(c, "      if (pending.ready) {\n");
    bool checked = c_channel_checked(v->op);
    c_task_park_leaf(c, site, "wait", "xrt_native_channel_i64_spill",
        checked ? "frame->wait.masked" : "xrt_native_task_cancel_masked()", true);
    c_format(c, "      }\n      goto xrl_channel_ready%" PRIu32 ";\n", c->task_pc);
    if (checked && c->task_parks_frame && !owned) {
        c_channel_restore_frame(c, site);
        if (!failure) {
            c_text(c, "      if (xrt_exec_current()->status != XRT_STATUS_OK) {\n");
            c_leave_pending(c, "        ");
            c_text(c, "      }\n");
        }
    } else {
        c_task_restore_wait(c, site, c->task_parks_frame, "xrt_native_channel_i64_wait_drop(&frame->wait);");
        c_format(c, "      answer = xrt_native_channel_%s_%sfinish_status(&frame->wait, %" PRIu32 ");\n",
            family, timed ? "timed_" : "", site);
        if (!failure) {
            c_text(c, "      if (xrt_exec_current()->status != XRT_STATUS_OK) {\n");
            c_leave_pending(c, "        ");
            c_text(c, "      }\n");
        }
    }
    c_format(c, "xrl_channel_ready%" PRIu32 ": ;\n", c->task_pc);
    if (failure) c_format(c, "      v%" PRIu32 " = xrt_exec_current()->status;\n", failure);
    if (v->op == XR_LIR_CHANNEL_RECV_OR) {
        c_format(c, "      v%" PRIu32 " = answer.tag == 3 ? ", v->result);
        c_value(c, v->operands[1]);
        c_text(c, " : answer.value;\n");
    } else if (send && timed) {
        c_format(c, "      v%" PRIu32 " = (%s){0}; v%" PRIu32 ".tag = (uint8_t)answer.tag;\n",
            v->result, c_type(c, v->type), v->result);
    } else if (text && send) c_format(c, "      (void)answer; v%" PRIu32 " = 0;\n", v->result);
    else if (owned) {
        c_text(c, "      "); c_value(c, v->result);
        c_format(c, " = (%s){0};\n      ", c_type(c, v->type)); c_value(c, v->result);
        c_text(c, ".tag = (uint8_t)answer.tag;\n      "); c_value(c, v->result);
        c_text(c, ".payload.variant0.f0 = answer.value;\n");
    } else if (send) c_format(c, "      v%" PRIu32 " = answer.value;\n", v->result);
    else c_format(c, "      v%" PRIu32 " = (%s){0};\n      v%" PRIu32 ".tag = (uint8_t)answer.tag;\n"
        "      v%" PRIu32 ".payload.variant0.f0 = answer.value;\n", v->result, c_type(c, v->type), v->result, v->result);
    c_text(c, "    }\n");
}

#include "xlir_c_channel_select.inc.c"

/* The worker's static name, the last two arguments of every spawn: the task
 * carries it from submission on. */
static void c_task_name_arguments(LirC *c, const XrLirInstructionView *v) {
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
    if (f->kind==XR_LIR_FUNCTION_EXTERNAL || f->result!=XR_LIR_I64 || f->has_cleanups || f->error) return false;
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
            case XR_LIR_ATOMIC_FETCH_ADD: case XR_LIR_ATOMIC_FETCH_SUB: case XR_LIR_ATOMIC_SWAP:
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
static void c_task_error_edge(LirC *, const XrLirEdgeView *, const char *, uint32_t);
/* A guarded body failure normally stays in the group until all children
 * drain. A pending execution failure instead abandons the group now. */
static void c_scope_pending(LirC *c, uint32_t group) {
    c_format(c, "    if (%s->status != XRT_STATUS_OK) {\n"
        "        if (frame && frame->group == v%u) frame->group = NULL;\n"
        "        xrt_native_scope_drop(v%u);\n", c_exec(c), group, group);
    c_leave_pending(c, "        ");
    c_text(c, "    }\n");
}

static void c_scope_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    if (v->op == XR_LIR_SCOPE_BEGIN) {
        /* Establish the activation before the group can own any children. A
         * body send parks this same frame and resumes without allocation. */
        bool checked = v->bits == XR_LIR_SCOPE_CHECKED;
        if (checked) {
            c_format(c,"    v%u = NULL;\n",v->result);
            if (c->homes && c->homes->owned_frame_needed) {
                c_checked_managed_frame(c);
                c_format(c,"        xrl_checked_status = xrt_native_scope_open_checked(frame ? 0 : sizeof(*frame), &v%u);\n"
                    "      xrl_scope_status = xrl_checked_status; }\n",v->result);
            } else c_format(c,"    xrl_scope_status = xrt_native_scope_open_checked(frame ? 0 : sizeof(*frame), &v%u);\n",v->result);
        } else {
            if (c->homes && c->homes->owned_frame_needed) c_values_ensure(c,site);
            c_format(c,"    v%u = xrt_native_scope_open_reserved(frame ? 0 : sizeof(*frame), %u);\n",v->result,site);
            c_status_leave(c, "    ");
        }
        const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
        bool borrowing = false;
        for (uint32_t p=0; p<f->parameter_count; ++p) {
            uint32_t id = f->parameters[p];
            if (!c->task_live[id].spilled || !c_task_borrowed_parameter(c,id)) continue;
            if (!borrowing) {
                if (checked) c_text(c,"    if (xrl_scope_status == XRT_MANAGED_OK)\n");
                c_format(c,"    { XrlTaskFrame%u *storage = frame ? frame : xrt_native_scope_reserved(v%u, xrl_task_drop%u);\n",
                    c->function.id,v->result,c->function.id);
                borrowing = true;
            }
            c_format(c,"      if (!storage->v%u) { if (!xrt_managed_retain(",id);
            c_value(c,id);
            if (checked) c_format(c,")) { xrt_native_scope_drop_unopened(v%u); v%u = NULL; "
                "xrl_scope_status = XRT_MANAGED_REFCOUNT; goto xrl_scope_prepared%u; } storage->v%u = ",v->result,v->result,v->result,id);
            else {
                c_format(c,")) { xrt_native_scope_drop_unopened(v%u);\n", v->result);
                c_format(c,"        (void)xrt_fail_managed(%s, XRT_MANAGED_REFCOUNT, %u);\n", c_exec(c),site);
                c_leave_pending(c, "        ");
                c_format(c,"      } storage->v%u = ",id);
            }
            c_value(c,id); c_text(c,"; }\n");
        }
        if (borrowing) {
            c_text(c,"    }\n");
            if (checked) c_format(c,"xrl_scope_prepared%u: ;\n",v->result);
        }
        return;
    }
    uint32_t group = v->operands[0];
    if (v->op == XR_LIR_SCOPED_GO) {
        const XrLirFunctionData *function = &c->request->module->functions[c->function.id - 1];
        bool checked = xr_lir_internal_value_definition(function,group)->bits == XR_LIR_SCOPE_CHECKED;
        const char *affinity = (v->bits & XR_LIR_GO_MAIN) ? "_main" : "";
        /* The scheduler reads a pinned member's mark from its source. */
        const char *mark = (v->bits & XR_LIR_GO_PINNED) ? " | XRT_TASK_SITE_PINNED" : "";
        XrLirInstructionView worker = *v;
        ++worker.operands;
        --worker.operand_count;
        const XrLirFunctionData *target = &c->request->module->functions[v->callee - 1];
        if (worker.operand_count == 1 && xr_lir_channel_endpoint(target->parameter_types[0])) {
            c_format(c,"    v%u = xrt_native_scope_submit%s_endpoint(v%u, xrl_owned_start%u, ",v->result,affinity,group,v->callee);
            c_value(c,worker.operands[0]);
            c_format(c,", %u%s);\n",site,mark);
            if (!checked) c_format(c,"    if (!v%u) goto xrl_scope_abort%u;\n",v->result,group);
            return;
        }
        if (xr_lir_task_mixed_parameters(c->request->module, worker.operand_count,target->parameter_types)) {
            c_format(c,"    v%" PRIu32 " = xrt_native_scope_submit%s_arguments(v%" PRIu32 ", xrl_mixed_start%" PRIu32 ", ",
                v->result,affinity,group,v->callee);
            c_task_mixed_arguments(c,&worker,target->parameter_types);
            c_format(c,", %u, %u%s);\n",worker.operand_count,site,mark);
            if (!checked) c_format(c,"    if (!v%u) goto xrl_scope_abort%u;\n",v->result,group);
            return;
        }
        if (v->bits == XR_LIR_GO_SYNC && c_scalar_worker(target,false)) {
            c_format(c, "    v%u = xrt_native_scope_submit_scalar(v%u, xrl_worker%u, ",
                v->result, group, v->callee);
        } else {
            c_format(c, "    v%" PRIu32 " = xrt_native_scope_submit%s(v%" PRIu32 ", ", v->result, affinity, group);
            if (v->bits & XR_LIR_GO_MAY_SUSPEND) c_format(c, "0, xrl_start%" PRIu32 ", ", v->callee);
            else c_format(c, "xrl_worker%" PRIu32 ", 0, ", v->callee);
        }
        c_task_arguments(c, &worker);
        c_format(c, ", %u, %u%s);\n", worker.operand_count,site,mark);
        if (!checked) c_format(c,"    if (!v%u) goto xrl_scope_abort%u;\n",v->result,group);
        return;
    }
    ++c->task_pc;
    /* A landed join reads the group's failure as a status; a failed body
     * operation drains the group through that same join. */
    bool landed = xr_lir_await_landed(v);
    bool dispatch = c->view.recovered && xr_lir_await_error(v);
    uint32_t status = 0;
    if (landed || dispatch) {
        if (landed) {
            XrLirBlockView failure;
            const XrLirModule *module = c->request->module;
            xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[v->edge_count - 1].target}, &failure);
            status = failure.parameters[0];
        }
        c_format(c,"    goto xrl_scope_leave%u;\nxrl_scope_abort%u: ;\n",group,group);
        goto leave;
    }
    c_format(c,"    goto xrl_scope_leave%u;\nxrl_scope_abort%u: ;\n",group,group);
    for (uint32_t id = c->task_live[group].next_drop; id; id = c->task_live[id].next_drop)
        { c_text(c,"    if (xrl_frame) "); c_frame_owner_clear(c,"",c->homes->values[id].first_owner); }
    c_format(c,"    { void *storage = frame; XrtTaskHandle join = xrt_native_scope_poll(v%u,&storage,&dependency,%u);\n",
        group,site);
    c_scope_pending(c, group);
    c_format(c,"      if (join) { frame = storage; frame->group = v%u; frame->departing = true;\n",group);
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    for (uint32_t id=1; id<=f->value_count; ++id)
        if (c_task_spilled(c,id,c->task_pc) && xr_lir_task_handle(f->values[id-1].type))
            c_format(c,"        frame->v%u = v%u;\n",id,id);
    if (c->homes && c->homes->owned_frame_needed) {
        c_text(c,"        { XrtManagedStatus status = xrt_managed_frame_suspend(xrl_root,xrl_frame,&frame->owned); "
            "if (status != XRT_MANAGED_OK)");
        c_managed_leave(c, "status", site);
        c_text(c,"        }\n");
    }
    c_format(c,"        return (XrtTaskStep){.wait_for=join,.frame=frame,.resume=%s%u,.drop_frame=xrl_task_drop%u,"
        ".cancel_masked=true,.wait_source=%u}; } }\n",c_step_resume_symbol(c),c->function.id,
        c->function.id,site);
    for (uint32_t id=1; id<=f->value_count; ++id)
        if (c_task_spilled(c,id,c->task_pc) && xr_lir_task_handle(f->values[id-1].type) &&
            !xr_lir_internal_task_borrowed(&f->values[id-1]))
            c_format(c,"    if (frame) frame->v%u = 0;\n    xrt_native_task_release(v%u,%u);\n",id,id,site);
    c_values_leave(c,site);
    c_format(c,"    if (xrt_native_scope_finish_status(v%u,dependency,%u)) {\n",group,site);
    c_leave_pending(c,"      ");
    c_text(c,"    }\n    return (XrtTaskStep){.result=dependency};\n");
leave:
    c_format(c,"xrl_scope_leave%u: ;\n",group);
    c_format(c, "    { void *scope_frame = frame; XrtTaskHandle wait = xrt_native_scope_poll(v%" PRIu32
        ", &scope_frame, &dependency, %" PRIu32 ");\n", group, site);
    c_scope_pending(c, group);
    c_format(c, "      if (wait) { frame = scope_frame; frame->group = v%" PRIu32 ";\n", group);
    c_task_save(c, site);
    c_format(c, "        return (XrtTaskStep){.wait_for=wait, .resume=%s%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 ", .cancel_masked=true, .wait_source=%" PRIu32 "};\n      } }\n",
        c_step_resume_symbol(c), c->function.id, c->function.id, site);
    char finish[32] = "";
    if (landed) snprintf(finish, sizeof(finish), "v%" PRIu32 " = ", status);
    c_format(c, "    %sxrt_native_scope_finish_status(v%" PRIu32 ", dependency, %" PRIu32 ");\n",
        finish, group, site);
    if (!landed && !dispatch) c_status_leave(c, "    ");
    c_format(c, "    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
    c_format(c, "xrl_resume%" PRIu32 ": ;\n    { XrtTaskScope *done = frame->group; frame->group = 0; "
        "%sxrt_native_scope_finish_status(done, dependency, %" PRIu32 "); }\n",
        c->task_pc, finish, site);
    if (!landed && !dispatch) c_status_leave(c, "    ");
    c_task_restore_values(c, site);
    c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
    if (landed) {
        c_format(c, "    if (v%" PRIu32 " != 0) {\n", status);
        c_edge(c, &v->edges[v->edge_count - 1], v->edge_count, 0, 1);
        c_text(c, "    }\n");
    }
    /* The finished group passed on its first member business error. */
    if (v->edge_count - landed == 2) c_task_error_edge(c, &v->edges[1], "dependency", site);
    c_edge(c, &v->edges[0], 1, site, 0);
}

static void c_scope_send(LirC *c, const XrLirInstructionView *v, uint32_t group, uint32_t site) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    ++c->task_pc;
    bool text = c_value_type(c, v->operands[0]) == XR_LIR_SENDER_STRING;
    c_format(c,"    { XrtChannelI64Wait pending = {0};\n      if (!xrt_native_scope_%ssend(v%u, ",text ? "string_" : "",group);
    c_value(c,v->operands[0]); c_text(c,", "); c_value(c,v->operands[1]);
    c_format(c,", &pending, %u)) goto xrl_scope_abort%u;\n"
        "      if (!pending.ready) goto xrl_send_done%u;\n"
        "      if (!frame) frame = xrt_native_scope_take_frame(v%u);\n"
        "      frame->wait = pending; frame->pc = %u;\n",site,group,c->task_pc,group,c->task_pc);
    for (uint32_t id=1; id <= f->value_count; ++id) {
        if (!c_task_spilled(c,id,c->task_pc)) continue;
        XrLirType type=f->values[id-1].type;
        if (!c->task_live[id].parked_aggregate && !c_task_channel_owners(c,type) && !c_task_owned_leaf(c,id) && !c_task_borrowed_parameter(c,id))
            c_task_save_field(c, id, NULL);
    }
    c_task_held_views(c, false);
    bool managed = c->homes && c->homes->owned_frame_needed;
    if (managed) c_format(c,"      frame->root = xrl_root; "
        "if (!xrt_native_scope_status(v%u, xrt_managed_frame_suspend(xrl_root,xrl_frame,&frame->owned),%u)) "
        "{ xrt_native_channel_i64_wait_drop(&frame->wait); goto xrl_scope_abort%u; }\n",group,site,group);
    c_format(c,"      frame->group = v%u;\n",group);
    c_format(c,"      return (XrtTaskStep){.wait_for=frame->wait.ready,.frame=frame,.drop_frame=xrl_task_drop%u,"
        ".resume=%s%u,.cancel_masked=xrt_native_task_cancel_masked(),.wait_source=%u};\n",
        c->function.id,c_step_resume_symbol(c),c->function.id,site);
    c_format(c,"xrl_resume%u: ;\n      frame->group = NULL;\n",c->task_pc);
    if (managed) {
        c_text(c,"      { XrtManagedFrameLocations homes = {0}; xrl_root = frame->root;\n");
        c_text(c,"        xrt_managed_frame_resume(xrl_root,&frame->owned,&homes);\n");
        c_text(c,"        xrl_frame = homes.frame; xrl_payload = homes.payload;\n");
        if (c->binding_forwarding) c_text(c,"        xrl_frame_locations = homes;\n");
        c_text(c,"      }\n");
    }
    for (uint32_t id=1; id<=f->value_count; ++id)
        if (c_task_spilled(c,id,c->task_pc) && !c_task_channel_owners(c,f->values[id-1].type) && c_task_reloaded_leaf(c,id)) {
            c_text(c,"      "); c_value(c,id); c_format(c," = frame->v%u;\n",id);
        }
    c_task_held_views(c, true);
    c_format(c,"      if (!xrt_native_scope_%ssend_resume(v%u,&frame->wait,dependency,%u)) goto xrl_scope_abort%u;\n"
        "xrl_send_done%u: v%u = 0; }\n",text ? "string_" : "",group,site,group,c->task_pc,v->result);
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
    if (c->view.recovered) c_format(c, "%s->status != XRT_STATUS_OK || ", c_exec(c));
    c_format(c, "(%s.kind == XRT_TASK_ERROR && !%s.failure)) {\n", result, result);
    if (c->homes && c->homes->values[failed.parameters[0]].value_home) c_values_ensure(c, site);
    c_text(c, "        ");
    c_value(c, failed.parameters[0]);
    c_format(c, " = (%s){0};\n", c_type(c, type));
    if (variants > 1) {
        unsigned width = variants <= 256 ? 8 : variants <= 65536 ? 16 : 32;
        c_text(c, "        ");
        if (c->view.recovered) c_format(c, "if (%s->status == XRT_STATUS_OK) ", c_exec(c));
        c_value(c, failed.parameters[0]);
        c_format(c, ".tag = (uint%u_t)%s.value;\n", width, result);
    }
    c_edge(c, edge, 2, site, 1);
    c_text(c, "    }\n");
}

static void c_checked_string_recv(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const XrLirModule *m = c->request->module;
    XrLirBlockView normal, failed;
    xr_lir_block_view(m, (XrLirBlock){m,c->function.id,v->edges[0].target}, &normal);
    xr_lir_block_view(m, (XrLirBlock){m,c->function.id,v->edges[1].target}, &failed);
    uint32_t result = normal.parameters[0];
    bool timed = v->operand_count == 2;
    ++c->task_pc;
    c_values_ensure(c, site);
    c_format(c, "    { XrtChannelI64Wait pending = {0}; XrtChannelStringResult answer; bool failed;\n"
        "      failed = xrt_native_channel_string_recv%s_guard(", timed ? "_timeout" : "");
    c_value(c, v->operands[0]);
    if (timed) {
        c_text(c, ", ");
        c_value(c, v->operands[1]);
    }
    c_format(c, ", &pending, &answer, &xrl_send_failure, %u);\n      if (pending.ready) {\n", site);
    c_task_park_leaf(c, site, "wait", "xrt_native_channel_i64_spill", "xrt_native_task_cancel_masked()", true);
    c_format(c, "      }\n      goto xrl_channel_ready%u;\nxrl_resume%u: ;\n", c->task_pc, c->task_pc);
    if (c->task_parks_frame) c_task_resume_homes(c);
    else c_task_restore_values(c, site);
    c_format(c, "      failed = xrt_native_channel_string_recv%s_guard_resume(&frame->wait, dependency, "
        "&answer, &xrl_send_failure, %u);\nxrl_channel_ready%u: ;\n", timed ? "_timeout" : "", site, c->task_pc);
    c_status_leave(c, "      ");
    c_text(c, "      if (!failed) { ");
    c_value(c, result);
    c_format(c, " = (%s){0};\n      ", c_type(c, v->type));
    c_value(c, result);
    c_text(c, ".tag = (uint8_t)answer.tag;\n      ");
    c_value(c, result);
    c_text(c, ".payload.variant0.f0 = answer.value;\n");
    c_edge(c, &v->edges[0], 1, site, 1);
    c_format(c, "      } else { v%u = 1;\n", failed.parameters[0]);
    c_edge(c, &v->edges[1], 2, site, 1);
    c_text(c, "      }\n    }\n");
}

_Static_assert((unsigned)XR_LIR_SCOPE_CAPTURE_SLOTS == (unsigned)XRT_SCOPE_CAPTURE_SLOTS,
    "the capture continuation and runtime have the same observation slots");

static void c_scope_await_result(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const XrLirModule *m = c->request->module;
    const XrLirFunctionData *f = &m->functions[c->function.id - 1];
    uint32_t normal = f->blocks[v->edges[0].target - 1].parameters[0];
    uint32_t failure = f->blocks[v->edges[1].target - 1].parameters[0];
    uint32_t group = v->operands[0];
    ++c->task_pc;
    bool managed = c->homes && c->homes->owned_frame_needed;
    if (managed) c_values_ensure(c,site);
    uint32_t slot = (uint32_t)v->bits;
    c_format(c,"    { XrtTaskHandle task = xrt_native_scope_await_result(v%u, %u, &dependency, %u);\n"
        "      if (task) { if (!frame) frame = xrt_native_scope_take_frame(v%u); frame->group = v%u;\n",
        group,slot,site,group,group);
    c_task_held_views(c,false);
    bool staged = c_task_capture_status(c, managed, "XrtManagedStatus stage");
    if (staged) c_format(c,"        if (!xrt_native_scope_status(v%u, stage, %u)) goto xrl_capture_wait_failure%u;\n",
        group,site,c->task_pc);
    if (managed) c_text(c, "        frame->root = xrl_root;\n");
    c_task_frame_fields(c, NULL);
    c_task_park_handle(c,"task",site);
    c_format(c,"      } }\n    goto xrl_ready%u;\nxrl_resume%u: ;\n",c->task_pc,c->task_pc);
    if (managed) c_task_resume_homes(c);
    if (v->type == XR_LIR_I64) {
        c_format(c,"xrl_ready%u: ;\n    int64_t xrl_observed%u;\n"
            "    bool xrl_capture_published%u = xrt_native_scope_finish_i64(v%u, %u, dependency, &xrl_observed%u, %u);\n",
            c->task_pc,c->task_pc,c->task_pc,group,slot,c->task_pc,site);
    } else {
        c_format(c,"xrl_ready%u: ;\n    XrtManagedHeader *xrl_observed%u = NULL;\n"
            "    bool xrl_capture_published%u = xrt_native_scope_finish_capture(v%u, %u, dependency, "
            "&xrl_value_image, %u, *",c->task_pc,c->task_pc,c->task_pc,group,slot,c->homes->values[normal].type);
        c_frame_owner(c, c->homes->values[normal].first_owner);
        c_format(c, ", &xrl_observed%u, %u);\n", c->task_pc, site);
    }
    c_scope_pending(c, group);
    c_format(c,"    if (xrl_capture_published%u) {\n",c->task_pc);
    if (v->type == XR_LIR_I64) c_format(c,"        v%u = xrl_observed%u;\n",normal,c->task_pc);
    else {
        c_nullable_home_open(c);
        c_format(c, "xrl_observed%u;\n", c->task_pc);
        c_nullable_home_close(c, normal);
    }
    c_edge(c,&v->edges[0],1,site,1);
    c_text(c,"    }\n");
    if (staged) c_format(c,"xrl_capture_wait_failure%u: ",c->task_pc);
    c_format(c,"    v%u = UINT64_C(1);\n",failure);
    c_edge(c,&v->edges[1],2,site,1);
}
/* A landed scope failure hands the pending status to its landing. */
static void c_scope_landed(LirC *c, const XrLirInstructionView *v) {
    XrLirBlockView landing;
    const XrLirModule *module = c->request->module;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &landing);
    c_format(c, "    v%" PRIu32 " = (uint8_t)%s->status;\n", landing.parameters[0], c_exec(c));
    c_edge(c, &v->edges[0], 1, 0, 1);
}

static void c_task_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
    if (v->op == XR_LIR_SCOPE_OPEN_FAILED) {
        c_format(c,"    v%u = xrl_scope_status != XRT_MANAGED_OK;\n",v->result);
        return;
    }
    if (v->op == XR_LIR_SCOPE_RAISE_OPEN) {
        c_format(c,"    xrt_native_scope_open_fail((XrtManagedStatus)v%u, %u);\n",v->operands[1],site);
        if (xr_lir_failure_landed(v)) c_scope_landed(c, v);
        else c_leave_pending(c, "    ");
        return;
    }
    if (v->op == XR_LIR_SCOPE_CAPTURE_OPEN) {
        c_format(c,"    xrt_native_scope_capture_open((XrtManagedStatus)v%u, %u);\n",v->operands[1],site);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_SCOPE_PROPAGATE_PENDING) {
        c_text(c,"    xrt_fail_pipe_call(1);\n");
        c_leave_pending(c, "    ");
        return;
    }
    if (v->op == XR_LIR_SCOPE_OPEN_STATUS) {
        c_format(c,"    v%u = xrl_scope_status;\n    xrl_scope_status = XRT_MANAGED_OK;\n",v->result);
        return;
    }
    if (v->op == XR_LIR_SCOPE_WATCH_UNIT) {
        c_format(c,"    xrt_native_scope_watch_unit(v%u, v%u); v%u = 0;\n",
            v->operands[0],v->operands[1],v->operands[1]);
        return;
    }
    if (v->op == XR_LIR_SCOPE_WATCH_RESULT) {
        c_format(c,"    xrt_native_scope_watch_result(v%u, %u, v%u); v%u = 0;\n",
            v->operands[0],(uint32_t)v->bits,v->operands[1],v->operands[1]);
        return;
    }
    if (v->op == XR_LIR_SCOPE_AWAIT_RESULT) { c_scope_await_result(c,v,site); return; }
    if (v->op == XR_LIR_SCOPE_AWAIT_UNIT) {
        uint32_t group = v->operands[0];
        ++c->task_pc;
        c_format(c,"    { XrtTaskHandle task = xrt_native_scope_await_unit(v%u, &dependency, %u);\n"
            "      if (task) { if (!frame) frame = xrt_native_scope_take_frame(v%u); frame->group = v%u;\n",
            group,site,group,group);
        c_task_save(c,site);
        c_format(c,"        return (XrtTaskStep){.wait_for=task,.frame=frame,.resume=%s%u,.drop_frame=xrl_task_drop%u,"
            ".cancel_masked=xrt_native_task_cancel_masked(),.wait_source=%u}; } }\n"
            "    goto xrl_ready%u;\nxrl_resume%u: ;\n",
            c_step_resume_symbol(c),c->function.id,c->function.id,site,c->task_pc,c->task_pc);
        c_task_restore_values(c,site);
        c_format(c,"xrl_ready%u: v%u = !xrt_native_scope_finish_unit(v%u, dependency, %u);\n",
            c->task_pc,v->result,group,site);
        c_scope_pending(c, group);
        return;
    }
    if (v->op == XR_LIR_SCOPE_SUBMIT_FAILED) {
        c_format(c,"    v%u = xrt_native_scope_body_failed(v%u);\n",v->result,v->operands[0]);
        return;
    }
    if (v->op == XR_LIR_SCOPE_DRAIN_SLEEP || v->op == XR_LIR_SCOPE_DRAIN_SUBMIT ||
        v->op == XR_LIR_SCOPE_DRAIN_PENDING || v->op == XR_LIR_SCOPE_JOIN_CHECK) {
        uint32_t group = v->operands[0];
        bool checking = v->op == XR_LIR_SCOPE_JOIN_CHECK;
        ++c->task_pc;
        if (v->op == XR_LIR_SCOPE_DRAIN_SLEEP)
            c_format(c,"    xrt_native_scope_sleep_failure(v%u, xrl_sleep_failure);\n",group);
        if (v->op == XR_LIR_SCOPE_DRAIN_PENDING) {
            c_format(c,"    if (!xrt_native_scope_accept_pipe_failure(v%u))",group);
            c_managed_leave(c, "XRT_MANAGED_ARGUMENT", site);
        }
        c_format(c,"    { void *storage = frame; XrtTaskHandle join = xrt_native_scope_poll(v%u,&storage,&dependency,%u);\n",
            group,site);
        c_scope_pending(c, group);
        c_format(c,"      if (join) { frame = storage; frame->group = v%u;\n",group);
        c_task_save(c, site);
        c_format(c,"        return (XrtTaskStep){.wait_for=join,.frame=frame,.resume=%s%u,.drop_frame=xrl_task_drop%u,"
            ".cancel_masked=true,.wait_source=%u}; } }\n    goto xrl_ready%u;\nxrl_resume%u: ;\n",
            c_step_resume_symbol(c),c->function.id,c->function.id,site,c->task_pc,c->task_pc);
        c_task_restore_values(c,site);
        c_format(c,"xrl_ready%u: ;\n",c->task_pc);
        if (checking) c_format(c,"    v%u = dependency.kind != XRT_TASK_VALUE || dependency.failure;\n",v->result);
        return;
    }
    if (v->op == XR_LIR_SCOPE_CAPTURE_DRAINED || v->op == XR_LIR_SCOPE_RAISE_DRAINED ||
        v->op == XR_LIR_SCOPE_FINISH_OK) {
        const char *finish = v->op == XR_LIR_SCOPE_CAPTURE_DRAINED ? "xrt_native_scope_capture_drained" :
            v->op == XR_LIR_SCOPE_FINISH_OK ? "xrt_native_scope_finish_ready" : "xrt_native_scope_drained_fail";
        c_format(c,"    if (frame) frame->group = NULL;\n    %s(v%u, %u);\n",
            finish,v->operands[0],site);
        if (v->op == XR_LIR_SCOPE_FINISH_OK || v->op == XR_LIR_SCOPE_CAPTURE_DRAINED) c_status_leave(c, "    ");
        else if (xr_lir_failure_landed(v)) c_scope_landed(c, v);
        else c_leave_pending(c, "    ");
        return;
    }
    if (v->op == XR_LIR_SLEEP_RAISE) {
        c_text(c,"    xrt_native_sleep_fail(xrl_sleep_failure);\n");
        c_leave_pending(c, "    ");
        return;
    }
    if (v->op == XR_LIR_SLEEP_GUARD) {
        ++c->task_pc;
        c_format(c,"    { XrtSleepWait pending = {0};\n      v%u = ",v->result);
        if (v->operand_count) {
            c_text(c, "xrt_native_sleep_guard_park_begin(");
            c_value(c,v->operands[0]);
            c_text(c, ", ");
        } else {
            c_text(c, "xrt_native_yield_guard_begin(");
        }
        c_format(c,"&pending, &xrl_sleep_failure, xrt_native_task_cancel_masked(), %u);\n",site);
        c_status_leave(c, "      ");
        c_text(c, "      if (pending.ready) {\n");
        c_format(c,"        bool fresh = !frame;\n        if (fresh) frame = xrt_native_sleep_guard_spill(sizeof(*frame), &pending, &xrl_sleep_failure, %u);\n",site);
        c_status_leave(c, "        ");
        c_format(c,"        if (!frame) { v%u = 1; goto xrl_sleep_done%u; }\n",v->result,c->task_pc);
        c_guarded_sleep_park(c, site, v->result);
        c_format(c,"      }\n      goto xrl_sleep_done%u;\nxrl_resume%u: ;\n",c->task_pc,c->task_pc);
        if (c->task_parks_frame) c_task_resume_homes(c);
        else c_task_restore_values(c,site);
        c_format(c,"      v%u = xrt_native_sleep_guard_resume(&frame->sleep, dependency, &xrl_sleep_failure, %u);\nxrl_sleep_done%u: ; }\n",
            v->result,site,c->task_pc);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_CHECKED_STRING_RECV) { c_checked_string_recv(c, v, site); return; }
    if (v->op == XR_LIR_CHANNEL_SEND_RAISE) {
        c_text(c, "    xrt_native_channel_send_fail(xrl_send_failure);\n");
        c_leave_pending(c, "    ");
        return;
    }
    if (xr_lir_channel_wait_guard(v->op)) {
        ++c->task_pc;
        bool receive = v->op == XR_LIR_CHANNEL_RECV_DISCARD_GUARD;
        XrLirType endpoint = c_value_type(c, v->operands[0]);
        const char *payload = xr_lir_channel_element(endpoint, !receive) == XR_LIR_STRING ? "string" : "i64";
        c_format(c, "    { XrtChannelI64Wait pending = {0};\n      v%u = xrt_native_channel_%s_%s_guard(",
            v->result, payload, receive ? "recv_discard" : "send");
        c_value(c, v->operands[0]);
        if (!receive) { c_text(c, ", "); c_value(c, v->operands[1]); }
        c_format(c, ", &pending, &xrl_send_failure, %u);\n      if (pending.ready) {\n", site);
        c_task_park_leaf(c, site, "wait", "xrt_native_channel_i64_spill", "xrt_native_task_cancel_masked()", true);
        c_format(c, "      }\n      goto xrl_channel_ready%u;\nxrl_resume%u: ;\n", c->task_pc, c->task_pc);
        if (c->task_parks_frame) c_task_resume_homes(c);
        else c_task_restore_values(c, site);
        c_format(c, "      v%u = xrt_native_channel_%s_send_guard_resume(&frame->wait, dependency, "
            "&xrl_send_failure, %u);\nxrl_channel_ready%u: ;\n", v->result, payload, site, c->task_pc);
        c_status_leave(c, "      ");
        c_text(c, "    }\n");
        return;
    }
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
        c_runtime_open(c);
        c_text(c, "    xrt_native_task_local_push(");
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
        c_runtime_close(c);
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
        c_runtime_open(c);
        c_text(c, "    xrt_native_context_spread(");
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
        c_runtime_close(c);
        return;
    }
    if (v->op == XR_LIR_CHANNEL_SEND && c_current_group(c)) {
        c_scope_send(c,v,c_current_group(c),site);
        return;
    }
    if (xr_lir_task_timeout(v->op) || v->op == XR_LIR_TASK_YIELD) {
        bool yield = v->op == XR_LIR_TASK_YIELD;
        ++c->task_pc;
        c->leave_edge = c_failure_status(c);
        c_checkpoint(c, "    ", site);
        /* Register while homes still belong to the caller. A failed start
         * retires only the fresh, empty allocation. A rejected capture
         * retires the observation before taking the same failure edge. */
        c_text(c, "    { bool fresh = !frame;\n"
            "      if (fresh) { void *storage = NULL;\n"
            "        XrtManagedStatus status = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n");
        c_net_prepare_check(c, site, "");
        c_text(c, "        frame = storage; }\n");
        if (!yield) {
            c_format(c, "      XrtTaskHandle pending = xrt_native_task_timeout_start(%s, %s, %u, "
                "fresh ? frame : NULL, xrt_native_task_frame_free);\n",
                c_task_name(c,v->operands[0]).text, c_task_name(c,v->operands[1]).text, site);
            c_text(c, "      if (!pending) { if (fresh) frame = NULL;\n");
            c_leave_pending(c, "        ");
            c_text(c, "      }\n");
        }
        uint32_t captures = c_task_frame_captures(c, NET_CAPTURE_NONE);
        uint32_t tasks = c_task_handle_captures(c);
        c_task_held_views(c, false);
        if (captures || tasks || c->task_parks_frame) {
            if (captures || tasks) {
                const char *homes = c->task_parks_frame ?
                    "xrl_frame ? xrl_root : NULL, xrl_frame, xrl_frame ? &frame->owned : NULL" : "NULL, NULL, NULL";
                c_format(c, "      XrtManagedStatus status = xrt_native_task_park_captures(%s, "
                    "&(XrtTaskFrameCaptures){%s, %u, %s, %u});\n",
                    homes, captures ? "captures" : "NULL", captures, tasks ? "tasks" : "NULL", tasks);
            } else c_text(c, "      XrtManagedStatus status = xrl_frame ? "
                "xrt_managed_frame_park(xrl_root, xrl_frame, &frame->owned) : XRT_MANAGED_OK;\n");
            c_net_prepare_check(c, site, yield ? "if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }" :
                "xrt_native_task_unwind_release(pending, 0); "
                "if (fresh) { xrt_native_task_frame_free(frame); frame = NULL; }");
        }
        if (c->task_parks_frame) c_text(c, "      if (xrl_frame) frame->root = xrl_root;\n");
        c_task_frame_fields(c, NULL);
        if (yield) {
            c_text(c, "    }\n");
            c_task_park_handle(c, "XRT_TASK_YIELD", site);
            c_format(c, "xrl_resume%u: ;\n    (void)xrt_native_task_result_status(dependency, %u);\n", c->task_pc, site);
            if (c->task_parks_frame) c_task_resume_homes(c);
            else c_task_restore_values(c, site);
            c_status_leave(c, "    ");
            return;
        }
        c_text(c, "      frame->timeout_wait = pending; }\n");
        c_format(c,"    return (XrtTaskStep){.wait_for=frame->timeout_wait, .resume=%s%u, .frame=frame,"
            " .drop_frame=xrl_task_drop%u, .cancel_masked=xrt_native_task_cancel_masked(), .wait_source=%u};\n",
            c_step_resume_symbol(c),c->function.id,c->function.id,site);
        c_format(c,"xrl_resume%u: ;\n"
            "    { XrtTaskHandle timeout_wait = frame->timeout_wait; frame->timeout_wait = 0;\n",c->task_pc);
        bool scalar = v->op == XR_LIR_TASK_TIMEOUT_I64;
        bool typed = v->op == XR_LIR_TASK_TIMEOUT_ERROR;
        uint32_t arm=0, variants=0;
        if (typed) {
            uint32_t field_count=0;
            const XrLirRecordField *fields=NULL;
            const XrLirModule *module=c->request->module;
            const XrLirFunctionData *f=&module->functions[c->function.id-1];
            if (!xr_lir_typed_timeout_shape(module,f,v,&arm) ||
                xr_lir_aggregate_fields(module,v->type,&fields,&field_count)!=XR_LIR_OK) {
                c_error(c,XR_LIR_C_INVALID_LIR,"typed timeout lost its error union receiver");
                return;
            }
            const XrLirTypeData *bound=xr_lir_internal_constructed_data(module,fields[0].type);
            const XrLirTypeData *member=xr_lir_internal_constructed_data(module,bound->fields[arm].type);
            variants=member->variant_count;
        }
        if (scalar) c_format(c,"      int64_t timeout_value;\n"
            "      uint8_t timeout_expired = xrt_native_task_timeout_i64_finish(timeout_wait, dependency, &timeout_value, %u);\n",site);
        else if (typed) c_format(c,"      uint32_t task_error_ordinal;\n"
            "      unsigned timeout_outcome = xrt_native_task_timeout_error_finish(timeout_wait, dependency, %u, &task_error_ordinal, %u);\n",variants,site);
        else c_format(c,"      uint8_t timeout_expired = xrt_native_task_timeout_unit_finish(timeout_wait, dependency, %u);\n",site);
        if (c->task_parks_frame) c_task_resume_homes(c);
        else c_task_restore_values(c,site);
        c_status_leave(c,"      ");
        if (typed) {
            c_text(c,"      "); c_value(c,v->result);
            c_format(c," = (%s){0};\n      ",c_type(c,v->type)); c_value(c,v->result);
            c_text(c,".f1 = timeout_outcome != XRT_TASK_TIMEOUT_VALUE;\n      "); c_value(c,v->result);
            c_format(c,".f0.tag = timeout_outcome == XRT_TASK_TIMEOUT_EXPIRED ? %u : %u;\n",1-arm,arm);
            if (variants > 1) {
                unsigned width=variants <= 256 ? 8 : variants <= 65536 ? 16 : 32;
                c_text(c,"      if (timeout_outcome == XRT_TASK_TIMEOUT_ERROR) "); c_value(c,v->result);
                c_format(c,".f0.payload.variant%u.f0.tag = (uint%u_t)task_error_ordinal;\n",arm,width);
            }
            c_text(c,"    }\n");
            return;
        }
        c_text(c,"      "); c_value(c,v->result);
        if (scalar) {
            c_text(c,".f0 = timeout_value;\n      "); c_value(c,v->result); c_text(c,".f1");
        }
        c_text(c," = timeout_expired; }\n");
        return;
    }
    bool consuming_await = v->op == XR_LIR_TASK_AWAIT && v->bits == XR_LIR_AWAIT_CONSUME;
    /* A landed await reads its cancellation as a status instead. */
    bool dispatch = c->view.recovered && xr_lir_await_error(v);
    if (xr_lir_await_landed(v) || dispatch) {
        if (v->op == XR_LIR_TASK_WAIT_RESULT) c_await_failure(c, v, site, NULL);
    } else if ((v->op == XR_LIR_TASK_AWAIT && !consuming_await) || v->op == XR_LIR_TASK_WAIT_RESULT ||
        v->op == XR_LIR_SLEEP || v->op == XR_LIR_CHANNEL_SELECT ||
        (c_channel_wait(v->op) && !c_channel_checked(v->op))) {
        /* A cancellation due here takes the operation's failure edge. */
        if (v->op == XR_LIR_SLEEP || v->op == XR_LIR_CHANNEL_SELECT ||
            v->op == XR_LIR_CHANNEL_RECV_TIMEOUT || v->op == XR_LIR_CHANNEL_SEND_TIMEOUT)
            c->leave_edge = c_failure_status(c);
        c_checkpoint(c, "    ", site);
    }
    if (v->op == XR_LIR_SCOPE_BEGIN || v->op == XR_LIR_SCOPED_GO || v->op == XR_LIR_SCOPE_JOIN) {
        c_scope_instruction(c, v, site);
        return;
    }
    if (v->op == XR_LIR_NET_TCP_READ_OWNED || v->op == XR_LIR_NET_STREAM_READ_OWNED ||
        v->op == XR_LIR_NET_TLS_READ_OWNED ||
        v->op == XR_LIR_NET_RESOLVE || v->op == XR_LIR_NET_READ_INTO || v->op == XR_LIR_NET_UDP_SEND ||
        v->op == XR_LIR_NET_CONNECT || v->op == XR_LIR_NET_ACCEPT || v->op == XR_LIR_NET_WRITE)
        c->leave_edge = c_failure_status(c);
    if (v->op == XR_LIR_NET_RESOLVE) { c_net_resolve_instruction(c, v, site); return; }
    if (v->op == XR_LIR_NET_CONNECT) { c_net_connect_instruction(c, v, site); return; }
    if (v->op == XR_LIR_NET_ACCEPT) { c_net_accept_instruction(c, v, site); return; }
    if (v->op == XR_LIR_NET_TLS_HANDSHAKE || v->op == XR_LIR_NET_TLS_READ_OWNED ||
        v->op == XR_LIR_NET_TCP_READ_OWNED || v->op == XR_LIR_NET_STREAM_READ_OWNED || v->op == XR_LIR_NET_WRITE || v->op == XR_LIR_NET_UDP_SEND ||
        v->op == XR_LIR_NET_READ_INTO) {
        c_net_wait_instruction(c, v, site); return;
    }
    if (v->op == XR_LIR_HOST_ONCE_ACQUIRE) { c_once_acquire_instruction(c, v, site); return; }
    if (v->op == XR_LIR_CHECKED_PIPE_READ) { c_checked_pipe_read(c, v, site); return; }
    if (v->op == XR_LIR_CHECKED_PROCESS_WAIT) { c_checked_process_wait(c, v, site); return; }
    if (v->op == XR_LIR_HOST_PIPE_READ || v->op == XR_LIR_HOST_PIPE_WRITE) {
        c_pipe_transfer_instruction(c, v, site);
        return;
    }
    if (v->op == XR_LIR_SLEEP) { c_sleep_instruction(c, v, site); return; }
    if (v->op == XR_LIR_CHANNEL_SELECT) { c_channel_select_instruction(c, v, site); return; }
    if (c_channel_wait(v->op)) { c_channel_wait_instruction(c, v, site); return; }
    if (v->op == XR_LIR_GO) {
        const XrLirFunctionData *current = &c->request->module->functions[c->function.id - 1];
        if (xr_lir_internal_task_owner_slot(current,v->result)) {
            c->leave_edge = c_failure_status(c);
            c_format(c, "    if (!frame) { XrtManagedStatus status = xrt_native_task_local_owners_reserve(&xrl_owners, xrl_inline, %u);\n",
                c->task_owner_slots);
            c_net_prepare_check(c, site, "");
            c_text(c, "    }\n");
        }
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
        c_runtime_open(c);
        if (xr_lir_task_mixed_parameters(c->request->module, v->operand_count, worker->parameter_types)) {
            const char *route = v->bits == XR_LIR_GO_SYNC && c_scalar_worker(worker,true) ? "_atomic" : affinity;
            c_format(c, "    v%" PRIu32 " = xrt_native_task_spawn%s_arguments_status(xrl_mixed_start%" PRIu32 ", ",
                v->result, route, v->callee);
            c_task_mixed_arguments(c, v, worker->parameter_types);
            c_format(c, ", %" PRIu32 ", %" PRIu32 "%s", v->operand_count, site, mark);
            c_task_name_arguments(c, v);
            c_text(c, ");\n");
        } else if (v->operand_count == 1 && (c_value_type(c, v->operands[0]) == XR_LIR_ARRAY ||
            xr_lir_channel_endpoint(c_value_type(c, v->operands[0])))) {
            c_text(c, "    { XrtManagedHeader *argument = ");
            c_value(c, v->operands[0]);
            c_format(c, ";\n      v%" PRIu32 " = 0;\n      if (!xrt_managed_retain(argument)) "
                "(void)xrt_fail_managed(xrl_x, XRT_MANAGED_REFCOUNT, %" PRIu32 ");\n      else ", v->result, site);
            c_format(c, "v%" PRIu32 " = xrt_native_task_spawn%s_owned_status(xrl_owned_start%" PRIu32
                ", argument, xrt_native_task_drop_managed_argument, %" PRIu32 "%s", v->result,
                affinity, v->callee, site, mark);
            c_task_name_arguments(c, v);
            c_text(c, "); }\n");
        } else {
            bool step = (v->bits & XR_LIR_GO_MAY_SUSPEND) != 0;
            const char *kind = step ? "_step" : !main && !pinned && c_scalar_worker(worker,false) ? "_scalar" : "";
            c_format(c, "    v%" PRIu32 " = xrt_native_task_spawn%s%s_status(%s%" PRIu32 ", ", v->result,
                affinity, kind, step ? "xrl_start" : "xrl_worker", v->callee);
            c_task_arguments(c, v);
            c_format(c, ", %" PRIu32 ", %" PRIu32 "%s", v->operand_count, site, mark);
            c_task_name_arguments(c, v);
            c_text(c, ");\n");
        }
        c_runtime_close(c);
        return;
    }
    if (v->op == XR_LIR_TASK_BEGIN_CANCEL_UNWIND) {
        const char *probe = c_test_deadline_guard(c, v)
            ? "xrt_test_action_deadline_begin_unwind" : "xrt_native_task_begin_cancel_unwind";
        c_format(c, "    v%" PRIu32 " = %s(%" PRIu32 ");\n", v->result, probe, site);
        return;
    }
    if (v->op == XR_LIR_TASK_RAISE_CANCEL) {
        if (c_test_deadline_guard(c, v))
            c_format(c, "    (void)xrt_test_action_deadline_fail(%s);\n", c_exec(c));
        else
            c_format(c, "    xrt_native_task_cancel_fail(%" PRIu32 ");\n", site);
        c_leave_pending(c, "    ");
        return;
    }
    if (v->op == XR_LIR_TASK_CHECK_CANCELLED) {
        c->leave_edge = c_failure_status(c);
        c_checkpoint(c, "    ", site);
        return;
    }
    if (v->op == XR_LIR_TASK_IS_MAIN) {
        c_format(c, "    v%" PRIu32 " = xrt_native_task_is_main();\n", v->result);
        return;
    }
    uint32_t arg = v->operands[0];
    if (v->op == XR_LIR_TASK_TRACK) {
        c_format(c, "    xrt_native_task_local_owner_store(xrl_owners, %u, %s);\n",
            (uint32_t)v->bits, c_task_name(c,arg).text);
        return;
    }
    if (v->op == XR_LIR_TASK_AWAIT_RAISE && v->bits == XR_LIR_AWAIT_BORROWED) {
        c_format(c, "    if (xrl_await_status != XRT_MANAGED_OK) (void)xrt_fail_managed(%s, xrl_await_status, %u);\n"
            "    else xrt_native_task_await_fail_borrowed(dependency, %u);\n", c_exec(c), site, site);
        c_leave_pending(c, "    ");
        return;
    }
    if (v->op == XR_LIR_TASK_AWAIT_RAISE) {
        if (c->task_live && c->task_live[arg].spilled)
            c_format(c, "    if (frame) frame->v%u = 0;\n", arg);
        c_format(c, "    if (xrl_await_status != XRT_MANAGED_OK) {\n"
            "        xrt_native_task_unwind_release(v%u, %u);\n"
            "        (void)xrt_fail_managed(%s, xrl_await_status, %u);\n"
            "    } else xrt_native_task_await_fail(v%u, dependency, %u);\n", arg, site, c_exec(c), site, arg, site);
        c_leave_pending(c, "    ");
        return;
    }
    if (v->op == XR_LIR_TASK_GUARDED_I64) {
        c_format(c, "    v%" PRIu32 " = dependency.value;\n", v->result);
        return;
    }
    if (v->op == XR_LIR_TASK_AWAIT_DISCARD_GUARD) {
        ++c->task_pc;
        c_format(c, "    { bool ready = false;\n"
            "      xrl_await_status = xrt_native_task_probe(%s, true, &ready, &dependency, %u);\n"
            "      if (xrl_await_status != XRT_MANAGED_OK) { v%u = 1; goto xrl_await_done%u; }\n"
            "      if (!ready) {\n", c_task_name(c, arg).text, site, v->result, c->task_pc);
        c_text(c, "        if (!frame) {\n"
            "            void *storage = NULL;\n"
            "            xrl_await_status = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n");
        c_format(c, "            if (xrl_await_status != XRT_MANAGED_OK) { v%u = 1; goto xrl_await_done%u; }\n",
            v->result, c->task_pc);
        c_text(c, "            frame = storage;\n        }\n");
        if (c->task_parks_frame) c_task_save_frame(c, site);
        else c_task_save(c, site);
        c_format(c, "        return (XrtTaskStep){.wait_for=%s, .resume=%s%u, .frame=frame, .drop_frame=xrl_task_drop%u,"
            " .cancel_masked=xrt_native_task_cancel_masked(), .wait_source=%u};\n      } }\n    goto xrl_ready%u;\n"
            "xrl_resume%u: ;\n", c_task_name(c, arg).text, c_step_resume_symbol(c), c->function.id, c->function.id,
            site, c->task_pc, c->task_pc);
        if (c->task_parks_frame) c_task_resume_homes(c);
        else c_task_restore_values(c, site);
        XrLirType task = c_value_type(c, arg);
        const char *kind = task == XR_LIR_TASK_CAPTURE ? "XRT_TASK_NULLABLE_CAPTURE" :
            c_task_owner_kind(xr_lir_task_payload(task));
        c_format(c, "xrl_ready%u: v%u = dependency.kind != %s || dependency.failure;\nxrl_await_done%u: ;\n",
            c->task_pc, v->result, kind ? kind : "XRT_TASK_VALUE", c->task_pc);
        return;
    }
    if (v->op == XR_LIR_PANIC_INFO_REPLACED_ERROR) {
        c_values_ensure(c, site);
        c_text(c, "    { XrtManagedHeader *xrl_saved = xrt_native_panic_info_replaced_error(");
        c_value(c, arg);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n      ", site);
        c_status_leave(c, "      ");
        c_frame_home_replace(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrl_saved);\n      ");
        c_value(c, v->result);
        c_text(c, ".tag = xrl_saved != NULL;\n    }\n");
        return;
    }
    if (v->op == XR_LIR_PANIC_INFO_MESSAGE) {
        c_values_ensure(c, site);
        c_checked_owner_open(c);
        c_text(c, "xrt_native_panic_info_message("); c_value(c, arg);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
        c_checked_owner_close(c, c->homes->values[v->result].first_owner);
        return;
    }
    if (v->op == XR_LIR_ERROR_IS || v->op == XR_LIR_ERROR_NARROW) {
        bool test = v->op == XR_LIR_ERROR_IS;
        uint32_t literal = (uint32_t)v->bits;
        const XrLirValueHome *home = test ? NULL : &c->homes->values[v->result];
        if (home && home->value_home) c_values_ensure(c, site);
        c_text(c, "    { const void *xrl_error = xrt_native_error_payload(");
        c_value(c, arg);
        c_format(c, ", xrl_error_metadata%" PRIu32 ", sizeof(xrl_error_metadata%" PRIu32 "), ", literal, literal);
        if (test) c_format(c, "0, UINT32_C(%" PRIu32 "));\n      v%" PRIu32 " = xrl_error != NULL;\n", site, v->result);
        else {
            c_text(c, "sizeof(");
            c_value(c, v->result);
            c_format(c, "), UINT32_C(%" PRIu32 "));\n", site);
            c_status_leave(c, "      ");
            if (home->value_home) {
                c_record_value_copy_begin(c, home);
                c_text(c, "xrl_error");
                c_record_value_copy_end(c, home, site);
            } else c_format(c, "      memcpy(&v%" PRIu32 ", xrl_error, sizeof(v%" PRIu32 "));\n", v->result, v->result);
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
    if (v->op == XR_LIR_PANIC_INFO_CODE) {
        c_format(c, "    v%" PRIu32 " = xrt_native_panic_info_code(", v->result); c_value(c, arg);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", site);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_THREAD_DONE) {
        c_runtime_open(c);
        c_format(c, "    v%" PRIu32 " = xrt_native_thread_done(%s, UINT32_C(%" PRIu32 "));\n",
            v->result, c_task_name(c, arg).text, site);
        c_runtime_close(c);
        return;
    }
    if (v->op == XR_LIR_THREAD_JOIN) {
        /* The handle keeps the result's owner; the receiver takes a copy. */
        const char *owner_kind = c_task_owner_kind(v->type);
        if (owner_kind) {
            c->array_frame_block = 0;
            c_values_ensure(c, site);
        }
        c_runtime_open(c);
        c_format(c, "      XrtTaskResult joined = xrt_native_thread_join(%s, UINT32_C(%" PRIu32 "));\n",
            c_task_name(c, arg).text, site);
        if (owner_kind) {
            c_text(c, "      if (xrl_x->status == XRT_STATUS_OK)\n");
            c_frame_home_store(c, c->homes->values[v->result].first_owner);
            c_text(c, "joined.managed);\n");
        } else if (v->result && v->type != XR_LIR_UNIT)
            c_format(c, "      v%" PRIu32 " = joined.value;\n", v->result);
        else
            c_text(c, "      (void)joined;\n");
        c_runtime_close(c);
        return;
    }
    if (v->op == XR_LIR_TASK_POLL) {
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_values_ensure(c, site);
        c_runtime_open(c);
        c_format(c, "    xrt_native_task_poll_into_status(%s, &xrl_value_image, UINT32_C(%" PRIu32 "), ",
            c_task_name(c, arg).text, home->type);
        c_format(c, "(unsigned char *)xrl_payload + %zu, UINT32_C(%" PRIu32 "));\n", home->offset, site);
        c_runtime_close(c);
        return;
    }
    if (v->op == XR_LIR_TASK_CANCEL) {
        c_format(c, "    xrt_native_task_cancel(%s, %" PRIu32 ");\n", c_task_name(c, arg).text, site);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_TASK_RELEASE || v->op == XR_LIR_TASK_UNWIND_RELEASE) {
        if (c->task_live && c->task_live[arg].spilled)
            c_format(c, "    if (frame) frame->v%" PRIu32 " = 0;\n", arg);
        const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
        const XrLirInstructionView *producer = xr_lir_internal_value_definition(f, arg);
        if (producer && producer->op == XR_LIR_SCOPED_GO) c_format(c, "    if (v%" PRIu32 ")", arg);
        c_format(c, "    %s(v%" PRIu32 ", %" PRIu32 ");\n", v->op == XR_LIR_TASK_RELEASE ?
            "xrt_native_task_release" : "xrt_native_task_unwind_release", arg, site);
        if (v->op == XR_LIR_TASK_RELEASE) c_status_leave(c, "    ");
        return;
    }
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    ++c->task_pc;
    bool observing = v->op == XR_LIR_TASK_WAIT_RESULT;
    bool landed = xr_lir_await_landed(v);
    bool capture = v->op == XR_LIR_TASK_AWAIT && xr_lir_capture_result_type(c->request->module, v->type);
    CTaskName handle = c_task_name(c, arg);
    uint32_t slot = consuming_await ? xr_lir_internal_task_owner_slot(f,arg) - 1 : 0;
    const char *wait_for = consuming_await ? "awaited_task" : handle.text;
    if (consuming_await) c_format(c, "    { XrtTaskHandle awaited_task = xrl_owners.slots[%u];\n", slot);
    c_format(c, "    { bool ready = false;\n"
        "      XrtManagedStatus probe = xrt_native_task_probe(%s, %s, &ready, &dependency, %u);\n",
        wait_for, consuming_await || dispatch || (landed && !observing) ? "true" : "false", site);
    c_text(c, "      if (probe == XRT_MANAGED_OK && !ready && !frame) { void *storage = NULL;\n"
        "        probe = xrt_native_task_frame_allocate_checked(sizeof(*frame), &storage);\n"
        "        frame = storage; }\n");
    c_format(c, "      if (probe != XRT_MANAGED_OK) {\n"
        "        (void)xrt_fail_managed(%s, probe, %u);\n", c_exec(c), site);
    if (landed) {
        const XrLirEdgeView *failed = &v->edges[v->edge_count - 1];
        uint32_t status = f->blocks[failed->target - 1].parameters[0];
        c_format(c, "        v%u = %s->status;\n", status, c_exec(c));
        c_edge(c, failed, v->edge_count, 0, 1);
    } else if (dispatch && c->view.recovered) c_task_error_edge(c, &v->edges[1], "dependency", site);
    else c_leave_pending(c, "        ");
    c_text(c, "      }\n      if (!ready) {\n");
    if (capture && c->task_parks_frame) c_task_save_frame(c, site);
    else c_task_save(c, site);
    if (consuming_await) c_format(c, "        if (xrl_owners.temporary) "
        "xrt_native_task_local_owners_move(&xrl_owners, (XrtTaskLocalOwners){frame->task_owners, %u, false});\n",
        c->task_owner_slots);
    c_format(c, "        return (XrtTaskStep){.wait_for=%s, .resume=%s%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 ", .cancel_masked=xrt_native_task_cancel_masked()%s"
        ", .wait_source=%" PRIu32 "};\n      } }\n",
        wait_for, c_step_resume_symbol(c), c->function.id, c->function.id,
        observing ? ", .completion_only=true" : "", site);
    if (consuming_await && !capture) {
        c_format(c, "    if (xrt_native_task_await_complete_owned("
            "xrt_native_task_local_owner_take(&xrl_owners, %u), dependency, %u)) {\n", slot, site);
        c_leave_pending(c, "      ");
        c_text(c, "    } }\n");
    } else if (consuming_await) c_text(c, "    }\n");
    /* A result that was ready at once leaves with its failure here; a
     * resumed one does where it is restored. */
    else if (!landed && !dispatch && !observing) c_result_check(c, "    ", NULL, "dependency", site);
    c_format(c, "    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
    if (capture) {
        c_format(c, "xrl_resume%u: ;\n", c->task_pc);
        if (c->task_parks_frame) c_task_resume_homes(c);
        else c_task_restore_values(c, site);
    } else if (consuming_await) {
        c_format(c, "xrl_resume%u: ;\n    if (xrt_native_task_await_complete_owned("
            "xrt_native_task_local_owner_take(&xrl_owners, %u), dependency, %u)) {\n",
            c->task_pc, slot, site);
        c_leave_pending(c, "      ");
        c_text(c, "    }\n");
        c_task_restore_values(c, site);
    } else if (landed || dispatch) {
        c_format(c, "xrl_resume%" PRIu32 ": ;\n", c->task_pc);
        c_task_restore_values(c, site);
        if (observing) c_await_failure(c, v, site, "dependency");
    } else c_task_restore(c, site);
    uint32_t target = v->edges[0].target;
    c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
    if (landed && !observing) c_await_failure(c, v, site, "dependency");
    if (dispatch) c_format(c, "    (void)xrt_native_task_result_status(dependency, %u);\n", site);
    if (v->op == XR_LIR_TASK_AWAIT && v->edge_count - landed == 2)
        c_task_error_edge(c, &v->edges[1], "dependency", site);
    uint32_t produced = xr_lir_edge_parameter_offset(v, 0);
    if (capture) {
        c->array_frame_block = 0;
        c_values_ensure(c, site);
        uint32_t value = f->blocks[target - 1].parameters[0];
        c_task_nullable_receive(c, value, "xrt_native_task_receive_nullable_capture", "dependency", true, true, site);
        if (consuming_await) {
            c_format(c, "    if (xrt_native_task_await_complete_capture(xrt_native_task_local_owner_take("
                "&xrl_owners, %u), dependency, %u)) {\n", slot, site);
            c_text(c, "      xrt_managed_drop(xrl_made);\n");
            c_leave_pending(c, "      ");
            c_text(c, "    }\n");
        } else c_status_leave(c, "    ");
        c_nullable_home_close(c, value);
    } else if (produced && !c_task_owner_kind(v->type))
        c_format(c, "    v%" PRIu32 " = dependency.value;\n", f->blocks[target - 1].parameters[0]);
    c_edge(c, &v->edges[0], 1, site, produced);
}
