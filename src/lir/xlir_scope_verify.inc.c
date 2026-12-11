/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * A group capability is local to the registered body and its drain. */
/* Raw LIR must obey the same abrupt-exit contract as Checked lowering.
 * Only endpoint reads, submission and sends/close have guarded native paths. */
static bool lir_scope_operation(const XrLirModule *m, const XrLirFunctionData *f, const XrLirInstructionView *op) {
    switch (op->op) {
    case XR_LIR_SCOPE_BEGIN: case XR_LIR_SCOPED_GO: case XR_LIR_SCOPE_JOIN:
    case XR_LIR_SCOPE_WATCH_UNIT: case XR_LIR_SCOPE_AWAIT_UNIT:
    case XR_LIR_SCOPE_WATCH_RESULT: case XR_LIR_SCOPE_AWAIT_RESULT:
    case XR_LIR_CHECKED_PROCESS_WAIT: case XR_LIR_SCOPE_DRAIN_PENDING:
    case XR_LIR_STRING_DROP: case XR_LIR_TASK_RELEASE: case XR_LIR_CHANNEL_SEND: case XR_LIR_CHANNEL_CLOSE:
    case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_SLEEP_GUARD: case XR_LIR_SCOPE_DRAIN_SLEEP:
    case XR_LIR_SCOPE_JOIN_CHECK: case XR_LIR_SCOPE_FINISH_OK: case XR_LIR_SCOPE_RAISE_DRAINED: case XR_LIR_SCOPE_OPEN_FAILED:
    case XR_LIR_SCOPE_SUBMIT_FAILED: case XR_LIR_SCOPE_DRAIN_SUBMIT: case XR_LIR_SCOPE_OPEN_STATUS:
        return true;
    case XR_LIR_FUNCTION_SCOPE_ENTER: case XR_LIR_FUNCTION_SCOPE_LEAVE:
        return lir_scope_callable_marker(op);
    case XR_LIR_STATE_READ:
        return xr_lir_channel_endpoint(op->type);
    case XR_LIR_STATE_REFERENCE:
        return xr_lir_channel_endpoint(f->values[op->result - 1].state_reference.payload);
    case XR_LIR_NULLABLE_IS_SOME:
        return xr_lir_capture_result_type(m,f->values[op->operands[0] - 1].type);
    case XR_LIR_VALUE_RETAIN:
        return xr_lir_capture_result_type(m,op->type);
    case XR_LIR_CELL_READ:
        return op->type == XR_LIR_I64 && f->values[op->operands[0] - 1].type == XR_LIR_I64_CELL;
    case XR_LIR_VALUE_DROP:
        return xr_lir_net_argument_storage(m,f->values[op->operands[0] - 1].type) ||
            xr_lir_channel_endpoint(f->values[op->operands[0] - 1].type) ||
            xr_lir_capture_result_type(m,f->values[op->operands[0] - 1].type) ||
            xr_lir_sys_process_class(m,f->values[op->operands[0] - 1].type);
    case XR_LIR_CONST:
        return op->type == XR_LIR_I64 || op->type == XR_LIR_I1;
    case XR_LIR_ICMP:
        return f->values[op->operands[0] - 1].type == XR_LIR_I64 ||
            f->values[op->operands[0] - 1].type == XR_LIR_I1;
    case XR_LIR_ADD:
        return f->values[op->operands[0] - 1].type == XR_LIR_I64;
    default:
        return false;
    }
}

static bool lir_scope_body(const XrLirModule *m, const XrLirFunctionData *f, uint32_t owner,
    const LirGraph *g, uint32_t body) {
    uint32_t role = lir_cleanup_frontier(f, body + 1);
    const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, role);
    if (!registration || registration->capture_count || !lir_cleanup_one_predecessor(g, body) ||
        f->blocks[g->predecessors[g->offsets[body]]].cleanup != registration) return false;
    const XrLirFunctionData *helper = &m->functions[role - 1];
    return !helper->parameter_count && helper->block_count == 1 &&
        helper->blocks[0].instruction_count == 1 && lir_terminator(helper, 0)->op == XR_LIR_RET;
}
