/*
 * xray - Lightweight typed scripting with native concurrency
 * https://xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_fail_facts.inc.c - Which instructions and functions can fail
 *
 * A failure point is an instruction whose meaning includes a failure exit:
 * a guest panic, a business error leaving the function, or a physical
 * failure (allocation, reference count, size or memory limit) reported by
 * the runtime. Releasing, borrowing and wrapping scalar arithmetic are not
 * failure points. The table is closed over the operations known not to
 * fail; every other operation counts as a failure point, which only costs a
 * status test.
 *
 * A function may fail when its body has a failure point or calls a function
 * that may fail. The least fixpoint over the direct call graph gives the
 * same answer as visiting its strongly connected components bottom-up. A
 * function without a body takes the fact its declaration claims.
 *
 * A function that runs only outside every recovery boundary never fails in
 * this sense: a panic there ends the program where it happens, and a
 * business error leaves through its caller's INVOKE.
 */

static bool lir_fail_quiet_op(XrLirOp op) {
    switch (op) {
    case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL: case XR_LIR_NEG:
    case XR_LIR_FADD: case XR_LIR_FSUB: case XR_LIR_FMUL: case XR_LIR_FDIV: case XR_LIR_FNEG:
    case XR_LIR_ICMP: case XR_LIR_FCMP: case XR_LIR_INTCAST: case XR_LIR_ITOF: case XR_LIR_FCAST:
    case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR: case XR_LIR_SHL: case XR_LIR_SHR:
    case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET:
    /* A rejected scalar parse produces None. All three parsers borrow
     * the input bytes and write their scalar output only on success. */
    case XR_LIR_I64_TRY_PARSE: case XR_LIR_F64_TRY_PARSE: case XR_LIR_BOOL_TRY_PARSE:
    /* Property lookup borrows the validated text. Unknown properties and
     * out-of-domain code points have ordinary sentinel and false results. */
    case XR_LIR_UNICODE_PROPERTY_ID: case XR_LIR_UNICODE_HAS_PROPERTY:
    case XR_LIR_FIXED_ARRAY_NEW:
    case XR_LIR_STATE_REFERENCE:
    case XR_LIR_STRING_DROP: case XR_LIR_STRING_CELL_DROP: case XR_LIR_ARRAY_DROP: case XR_LIR_ARRAY_CELL_DROP:
    case XR_LIR_MAP_DROP: case XR_LIR_MAP_CELL_DROP: case XR_LIR_SET_DROP: case XR_LIR_SET_CELL_DROP:
    case XR_LIR_CLASS_CELL_DROP:
    case XR_LIR_VALUE_DROP: case XR_LIR_SLICE_CLEANUP: case XR_LIR_SLICE_FORMAL_CLEANUP:
    case XR_LIR_TASK_RELEASE: case XR_LIR_TASK_UNWIND_RELEASE:
    case XR_LIR_ARRAY_BORROW: case XR_LIR_MAP_BORROW: case XR_LIR_SET_BORROW:
    case XR_LIR_STRING_LEN: case XR_LIR_STRING_BYTE_LEN: case XR_LIR_STRING_EQUAL:
    case XR_LIR_ARRAY_HELD_DROP: case XR_LIR_STRING_HELD_DROP:
    case XR_LIR_STRING_HOLD: case XR_LIR_STRING_UNHOLD:
    case XR_LIR_ARRAY_HELD_LEN: case XR_LIR_STRING_HELD_LEN: case XR_LIR_SET_LEN:
    case XR_LIR_NULLABLE_NONE: case XR_LIR_NULLABLE_IS_SOME: case XR_LIR_SUM_TAG: case XR_LIR_CLASS_IS:
    case XR_LIR_ATOMIC_LOAD: case XR_LIR_ATOMIC_STORE: case XR_LIR_ATOMIC_FETCH_ADD: case XR_LIR_ATOMIC_FETCH_SUB:
    case XR_LIR_ATOMIC_SWAP: case XR_LIR_ATOMIC_TOGGLE: case XR_LIR_ATOMIC_COMPARE_EXCHANGE:
    case XR_LIR_MEM_FENCE: case XR_LIR_TASK_IS_MAIN: case XR_LIR_RUNE_ORDINAL:
    /* The capture reads the current chain head without retaining it.
     * The Context constructor owns the subsequent retain. */
    case XR_LIR_CONTEXT_CAPTURE:
    /* A task's business error is read after its Error variant matched. */
    case XR_LIR_TASK_ERROR_EXACT: case XR_LIR_ERROR_IS:
    /* Closing a channel, reading its state and requesting a task's
     * cancellation always succeed. */
    case XR_LIR_CHANNEL_CLOSE: case XR_LIR_CHANNEL_CAPACITY: case XR_LIR_CHANNEL_IS_CLOSED: case XR_LIR_TASK_CANCEL:
    /* This probe only selects the unwind path. Its terminator reports cancellation. */
    case XR_LIR_TASK_BEGIN_CANCEL_UNWIND:
    case XR_LIR_FAIL_STATUS: case XR_LIR_FAIL_BR: case XR_LIR_FAIL_DOUBLE: case XR_LIR_FUNCTION_WEAKEN:
    /* Moving the recovery count and setting a failure aside run no guest
     * code. A handler's PanicInfo is allocated or the process ends. */
    case XR_LIR_RECOVERY_SET: case XR_LIR_UNWIND_BEGIN: case XR_LIR_UNWIND_END: case XR_LIR_PANIC_TAKE:
    /* It passes on a status that its failure edge's point already counted. */
    case XR_LIR_FAIL_RETURN:
    /* A business error leaves through the caller's INVOKE, not as a failure. */
    case XR_LIR_RETURN_ERROR:
    /* A timed scope's guarded steps keep their failure in the scope or the
     * guard; the scope's failure exit, a failure point, reports it. */
    case XR_LIR_SCOPE_OPEN_FAILED: case XR_LIR_SCOPE_OPEN_STATUS: case XR_LIR_SCOPE_SUBMIT_FAILED:
    /* The group's observer takes the just-submitted handle by transfer. */
    case XR_LIR_SCOPE_WATCH_UNIT: case XR_LIR_SCOPE_WATCH_RESULT:
    case XR_LIR_SCOPE_JOIN_CHECK: case XR_LIR_SCOPE_DRAIN_SLEEP: case XR_LIR_SCOPE_DRAIN_SUBMIT:
    case XR_LIR_SCOPE_FINISH_OK: case XR_LIR_SLEEP_GUARD:
        return true;
    default:
        return false;
    }
}

/* Whether this instruction fails by itself. A direct call is judged by its
 * callee's fact instead; the caller propagates it. */
static bool lir_fail_point(const XrLirModule *m, const XrLirFunctionData *f, uint32_t block,
    const XrLirInstructionView *op) {
    if (f->fast || lir_fail_quiet_op(op->op)) return false;
    /* A verified one-shot frame binding is just an initialized scalar
     * slot in both backends. A formal ref can also denote module State
     * and must check publication before each read or write. */
    if ((op->op == XR_LIR_CELL_NEW && op->type == XR_LIR_I64_CELL) ||
        ((op->op == XR_LIR_CELL_READ || op->op == XR_LIR_CELL_WRITE) &&
            f->values[op->operands[0] - 1].type == XR_LIR_I64_CELL)) return false;
    /* A lexical scope token is a local ordinal. Leaving without a value
     * only retires the scope. A promoted result may still need a copy. */
    if (op->op == XR_LIR_FUNCTION_SCOPE_ENTER || (op->op == XR_LIR_FUNCTION_SCOPE_LEAVE && !op->result))
        return false;
    if (op->op == XR_LIR_FUNCTION_BIND) return xr_lir_internal_identity_status(m, f, op);
    /* A callable leaving a scope moves its owner or remains borrowed. */
    if (op->op == XR_LIR_FUNCTION_SCOPE_LEAVE) {
        XrLirCallableType signature;
        if (xr_lir_callable_type_view(m, op->type, &signature) == XR_LIR_OK) return false;
    }
    /* A function value without captures is a code address; nothing is allocated. */
    if (op->op == XR_LIR_FUNCTION_REF && !op->operand_count) return false;
    if (op->op == XR_LIR_SUM_NEW && lir_sum_scalar_inline(m, op->type)) return false;
    /* Building a tagged sum fails only to retain a field, which is fatal,
     * or to range-check a Rune field. */
    if (op->op == XR_LIR_SUM_NEW) {
        bool rune = false;
        for (uint32_t a = 0; a < op->operand_count; ++a) rune |= f->values[op->operands[a] - 1].type == XR_LIR_RUNE;
        if (!rune) return false;
    }
    /* A collection length or capacity reads its header. */
    if (op->op == XR_LIR_CALL_INTRINSIC) {
        /* A String reference borrows a location. Readiness is checked by
         * the first access and each subsequent access, not by the borrow. */
        uint32_t role = xr_lir_string_role(m, op);
        if (role == XR_LIR_STRING_OP_BORROW_CELL || role == XR_LIR_STRING_OP_BORROW_STATE) return false;
        if (xr_lir_internal_map_role(m, op) == XR_LIR_MAP_OP_LEN) return false;
        const XrLirArrayIntrinsic *array = xr_lir_internal_array_intrinsic(m, op->intrinsic);
        if (array && (array->operation == XR_LIR_ARRAY_OP_LEN || array->operation == XR_LIR_ARRAY_OP_CAPACITY))
            return false;
    }
    if (op->op == XR_LIR_NULLABLE_UNWRAP && op->bits == XR_LIR_UNWRAP_PRESENT) return false;
    /* A scoped channel operation transfers its failure to the join. */
    if (xr_lir_scope_channel_point(op) && f->blocks[block - 1].cleanup &&
        lir_task_scope_frontier(m, f, (uint32_t)(f - m->functions) + 1, f->blocks[block - 1].cleanup->frontier))
        return false;
    /* A timed scope keeps a failed open for its guard to read. */
    if (op->op == XR_LIR_SCOPE_BEGIN && op->bits == XR_LIR_SCOPE_CHECKED) return false;
    /* A field is read only where a tag test proved its variant: a match
     * arm, a narrowed union or a PanicInfo's variant. A check the C backend
     * keeps on a union's tag guards that invariant; it is not a panic. */
    /* The elided form moves a String field into its owner slot. */
    if (op->op == XR_LIR_SUM_GET || op->op == XR_LIR_SUM_TAKE) return false;
    /* Widening transfers the verified active member into preallocated
     * result storage. The tag map is total and no reference is acquired. */
    if (op->op == XR_LIR_SUM_WIDEN) return false;
    /* A division whose divisor is proved nonzero cannot fault. */
    if ((op->op == XR_LIR_DIV || op->op == XR_LIR_REM) && op->type == XR_LIR_I64 &&
        lir_cleanup_nonzero(f, block, op->operands[1])) return false;
    /* Recovered channel constructors pass their status through the same
     * edge for all capacities, even when inlining makes one constant. A
     * constant in range can otherwise fail only to allocate, which is fatal. */
    /* So does a stream: its pumps fail to spawn only as allocation does, and
     * a merged stream is unbuffered. */
    if (op->op == XR_LIR_CHANNEL_MERGE) return false;
    if (!f->recovered && (op->op == XR_LIR_CHANNEL_NEW || op->op == XR_LIR_CHANNEL_PRODUCE) &&
        op->operand_count == (op->op == XR_LIR_CHANNEL_NEW ? 1u : 2u)) {
        const XrLirInstructionView *capacity = xr_lir_internal_value_definition(f, op->operands[0]);
        if (capacity && capacity->op == XR_LIR_CONST && capacity->type == XR_LIR_I64 &&
            (uint64_t)capacity->bits <= UINT32_MAX) return false;
    }
    if ((op->op == XR_LIR_CALL || op->op == XR_LIR_INVOKE) && op->callee && op->callee <= m->function_count) {
        const XrLirFunctionData *callee = &m->functions[op->callee - 1];
        if (callee->kind == XR_LIR_FUNCTION_DEFINITION) return false;
        return !callee->cannot_fail;
    }
    if (op->op == XR_LIR_CALL_INDIRECT && op->operand_count) {
        XrLirCallableType signature;
        return xr_lir_callable_type_view(m, f->values[op->operands[0] - 1].type, &signature) != XR_LIR_OK ||
            !(signature.flags & XR_LIR_CALLABLE_NO_FAIL);
    }
    return true;
}

static bool lir_fail_call_edge(const XrLirModule *m, const XrLirFunctionData *f, uint32_t block,
    const XrLirInstructionView *op) {
    return !f->fast && (op->op == XR_LIR_CALL || op->op == XR_LIR_INVOKE) && op->callee && op->callee <= m->function_count &&
        m->functions[op->callee - 1].kind == XR_LIR_FUNCTION_DEFINITION && !lir_fail_point(m, f, block, op);
}

/* Whether a function a panic handler can be active in leaves this failure
 * point without an edge. Only a failure that cannot be a panic may: at its
 * root it ends the process as a fatal status would, and no Xray code runs
 * on that way either. */
static bool lir_fail_unlanded(const XrLirModule *m, const XrLirFunctionData *f, uint32_t block,
    const uint32_t *fails, uint32_t i) {
    const XrLirBlockData *data = &f->blocks[block - 1];
    const XrLirInstructionView *op = &data->instructions[i].view;
    /* Scoped observations leave the failure in the group. The Unit guard
     * branches on failure, the result terminator on success. Both must
     * drain that same group and pass its status on to a landing. */
    if (op->op == XR_LIR_SCOPE_DRAIN_PENDING) {
        const XrLirInstructionView *raise = &data->instructions[data->instruction_count - 1].view;
        return i || raise->op != XR_LIR_SCOPE_RAISE_DRAINED || raise->operands[0] != op->operands[0] ||
            !xr_lir_failure_landed(raise);
    }
    if (op->op == XR_LIR_SCOPE_AWAIT_RESULT || op->op == XR_LIR_SCOPE_AWAIT_UNIT ||
        op->op == XR_LIR_CHECKED_PROCESS_WAIT) {
        const XrLirInstructionView *branch = &data->instructions[data->instruction_count - 1].view;
        bool unit = op->op == XR_LIR_SCOPE_AWAIT_UNIT;
        if (branch->edge_count != 2 || (unit ? branch->op != XR_LIR_CONDBR ||
                branch->operands[0] != op->result : branch != op)) return true;
        uint32_t target = branch->edges[unit ? 0 : 1].target;
        if (!target || target > f->block_count) return true;
        const XrLirBlockData *failure = &f->blocks[target - 1];
        if (failure->instruction_count < 2) return true;
        const XrLirInstructionView *drain = &failure->instructions[0].view;
        const XrLirInstructionView *raise = &failure->instructions[failure->instruction_count - 1].view;
        bool process = op->op == XR_LIR_CHECKED_PROCESS_WAIT;
        return drain->op != (process ? XR_LIR_SCOPE_DRAIN_PENDING : XR_LIR_SCOPE_DRAIN_SUBMIT) ||
            (!process && drain->operands[0] != op->operands[0]) ||
            raise->op != XR_LIR_SCOPE_RAISE_DRAINED || raise->operands[0] != drain->operands[0] ||
            !xr_lir_failure_landed(raise);
    }
    if (i + 1 >= data->instruction_count) {
        if (xr_lir_failure_landed(op)) return false;
        /* An explicit cancellation or test deadline leaves after its
         * paired guard drained the frontier. The cleanup verifier checks
         * the sole predecessor, probe, source and unwind order. */
        if (op->op == XR_LIR_TASK_RAISE_CANCEL &&
            (f->has_cleanups || xr_lir_test_deadline_guard(op->op, op->bits))) return false;
        if (xr_lir_await_error(op)) return !xr_lir_invoke_dispatch(f, op->edges[1].target);
        switch (op->op) {
        case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET: case XR_LIR_RETURN_ERROR:
        case XR_LIR_FAIL_BR: case XR_LIR_FAIL_RETURN:
            return false;
        /* A call with a business error checks the status on its error edge. */
        case XR_LIR_INVOKE: case XR_LIR_INVOKE_INDIRECT:
            break;
        default:
            return true;
        }
        if (op->op == XR_LIR_INVOKE && op->callee && op->callee <= m->function_count &&
            m->functions[op->callee - 1].kind == XR_LIR_FUNCTION_DEFINITION && !fails[op->callee - 1]) return false;
        const XrLirBlockData *handler = &f->blocks[op->edges[1].target - 1];
        return !handler->instruction_count || handler->instructions[0].view.op != XR_LIR_FAIL_STATUS;
    }
    /* A literal fails only to allocate, which is fatal. A field of a
     * PanicInfo fails only for a host failure, which ends the execution, and
     * output fails only as the host does, which is fatal. */
    if (op->op == XR_LIR_STRING_LITERAL || op->op == XR_LIR_PANIC_INFO_CODE ||
        op->op == XR_LIR_ERROR_NARROW ||
        op->op == XR_LIR_PANIC_INFO_MESSAGE || op->op == XR_LIR_PANIC_INFO_REPLACED_ERROR ||
        op->op == XR_LIR_PRINT) return false;
    /* Building a record or a Class instance, or copying a field out of a
     * record, fails only to allocate or to retain an owner, which is fatal. */
    if (op->op == XR_LIR_RECORD_NEW || op->op == XR_LIR_RECORD_FIELD || op->op == XR_LIR_CLASS_NEW) return false;
    /* A Class field read fails only past the field row, which the verifier
     * rules out, or to retain the owner a field copy shares, which is fatal.
     * No Xray code runs while a field is replaced, so its guard is never
     * found busy. */
    if (op->op == XR_LIR_CLASS_FIELD) return false;
    /* The verified entry prefix moves each consumed owner exactly once
     * into a fresh home. Only frame setup can fail, which is fatal. */
    if (op->op == XR_LIR_PARAMETER_ADOPT) return false;
    /* Nominal Maps and PanicInfo have checked value-home copies. */
    if ((op->op == XR_LIR_VALUE_RETAIN && op->type != XR_LIR_PANIC_INFO &&
            !xr_lir_map_value_type(m, op->type)) ||
        op->op == XR_LIR_STRING_RETAIN) return false;
    /* Holding or releasing a local Array moves it between slots of the
     * function's own frame, whose aliases the hold pass proved exclusive. */
    if (op->op == XR_LIR_ARRAY_HOLD || op->op == XR_LIR_ARRAY_UNHOLD) return false;
    /* Wrapping a present value copies its payload, and a new Atomic or
     * generator only allocates its cell and retains its arguments: they fail
     * only to allocate or retain, which is fatal. */
    if (op->op == XR_LIR_NULLABLE_SOME || op->op == XR_LIR_ATOMIC_NEW || op->op == XR_LIR_GENERATOR_NEW) return false;
    /* Opening a task scope fails only to allocate or past a limit. */
    if (op->op == XR_LIR_SCOPE_BEGIN && op->bits != XR_LIR_SCOPE_CHECKED) return false;
    /* A member that fails to start is recorded in its group, whose join
     * reports it. */
    if (op->op == XR_LIR_SCOPED_GO) return false;
    /* A closure's environment fails only to allocate or retain a capture. */
    if (op->op == XR_LIR_FUNCTION_REF) return false;
    /* The cleanup verifier proves that cleanup code cannot panic, unless the
     * body lands its own failures. A landing runs such a body between
     * UNWIND_BEGIN and UNWIND_END, where the runtime ends the process for any
     * failure it raises as a double fault. */
    if (op->op == XR_LIR_CALL && op->callee && op->callee <= m->function_count &&
        m->functions[op->callee - 1].cleanup_owner) {
        if (!m->functions[op->callee - 1].recovered || !fails[op->callee - 1]) return false;
        for (uint32_t j = i; j-- > 0;) {
            XrLirOp prior = data->instructions[j].view.op;
            if (prior == XR_LIR_UNWIND_END) break;
            if (prior == XR_LIR_UNWIND_BEGIN) return false;
        }
        return i + 3 != data->instruction_count || data->instructions[i + 1].view.op != XR_LIR_FAIL_STATUS;
    }
    bool point = lir_fail_point(m, f, block, op) || (lir_fail_call_edge(m, f, block, op) && fails[op->callee - 1]);
    if (!point) return false;
    return i + 3 != data->instruction_count || data->instructions[i + 1].view.op != XR_LIR_FAIL_STATUS;
}

/* Computes whether each function may fail and, when OUTPUT is given, writes
 * one byte per function into it. A definition that claims it cannot fail but
 * reaches a failure point is rejected. One workspace holds the facts, the
 * reverse call edges and the queue. */
/* Computes, for each function, whether it can reach a failure point, in the
 * first function_count words of a workspace the caller frees. */
static uint32_t *lir_fail_compute(const XrLirModule *m, XrLirDiagnostic *d, XrLirStatus *status) {
    uint32_t count = m->function_count;
    size_t edges = 0;
    for (uint32_t id = 1; id <= count; ++id) {
        const XrLirFunctionData *f = &m->functions[id - 1];
        if (f->kind != XR_LIR_FUNCTION_DEFINITION) continue;
        for (uint32_t b = 0; b < f->block_count; ++b)
            for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i)
                edges += lir_fail_call_edge(m, f, b + 1, &f->blocks[b].instructions[i].view);
    }
    /* fails[count], first[count + 1], cursor[count + 1], queue[count], callers[edges] */
    size_t words = (size_t)count * 4u + 2u + edges;
    uint32_t *workspace = xr_calloc(words, sizeof(*workspace));
    if (!workspace) {
        *status = lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "cannot own the failure fact workspace");
        return NULL;
    }
    uint32_t *fails = workspace, *first = fails + count, *cursor = first + count + 1;
    uint32_t *queue = cursor + count + 1, *callers = queue + count;
    uint32_t pending = 0;
    for (uint32_t id = 1; id <= count; ++id) {
        const XrLirFunctionData *f = &m->functions[id - 1];
        if (f->kind != XR_LIR_FUNCTION_DEFINITION) fails[id - 1] = !f->cannot_fail;
        else
            for (uint32_t b = 0; b < f->block_count; ++b)
                for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
                    const XrLirInstructionView *op = &f->blocks[b].instructions[i].view;
                    if (lir_fail_point(m, f, b + 1, op)) fails[id - 1] = 1;
                    else if (lir_fail_call_edge(m, f, b + 1, op)) ++first[op->callee];
                }
        if (fails[id - 1]) queue[pending++] = id;
    }
    for (uint32_t id = 1; id <= count; ++id) first[id] += first[id - 1];
    memcpy(cursor, first, ((size_t)count + 1) * sizeof(*cursor));
    for (uint32_t id = 1; id <= count; ++id) {
        const XrLirFunctionData *f = &m->functions[id - 1];
        if (f->kind != XR_LIR_FUNCTION_DEFINITION) continue;
        for (uint32_t b = 0; b < f->block_count; ++b)
            for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
                const XrLirInstructionView *op = &f->blocks[b].instructions[i].view;
                if (lir_fail_call_edge(m, f, b + 1, op)) callers[cursor[op->callee - 1]++] = id;
            }
    }
    /* Each function enters the queue at most once, when it first may fail. */
    for (uint32_t head = 0; head < pending; ++head) {
        uint32_t callee = queue[head];
        for (uint32_t e = first[callee - 1]; e < first[callee]; ++e) {
            uint32_t caller = callers[e];
            if (fails[caller - 1]) continue;
            fails[caller - 1] = 1;
            queue[pending++] = caller;
        }
    }
    *status = XR_LIR_OK;
    return workspace;
}

/* Finds a failure point where a panic handler can be active that leaves
 * without a failure edge: code that lowering cannot yet land. */
XR_FUNC bool xr_lir_internal_recovery_unlanded(const XrLirModule *m, XrLirSource *source, XrLirStatus *status) {
    *status = XR_LIR_OK;
    if (!m->function_count) return false;
    uint32_t *fails = lir_fail_compute(m, NULL, status);
    if (!fails) return false;
    bool found = false;
    for (uint32_t id = 1; id <= m->function_count && !found; ++id) {
        const XrLirFunctionData *f = &m->functions[id - 1];
        if (f->kind != XR_LIR_FUNCTION_DEFINITION || !f->recovered) continue;
        for (uint32_t b = 0; b < f->block_count && !found; ++b)
            for (uint32_t i = 0; i < f->blocks[b].instruction_count && !found; ++i)
                if (lir_fail_unlanded(m, f, b + 1, fails, i)) {
                    *source = f->blocks[b].instructions[i].view.source;
                    found = true;
                }
    }
    xr_free(fails);
    return found;
}

/* For a rooted function, which blocks begin with no handler of its own
 * active: the recovery count is zero at entry and each RECOVERY_SET gives the
 * count relative to it. Per block: 0 zero, 1 nonzero or disagreeing, 2 not
 * reached. Returns NULL when out of memory. */
static uint8_t *lir_fail_root_levels(const XrLirFunctionData *f) {
    uint32_t count = f->block_count;
    uint8_t *level = xr_malloc(count ? count : 1);
    uint32_t *stack = xr_malloc((count ? count : 1) * sizeof(*stack) * 2);
    if (!level || !stack) {
        xr_free(level);
        xr_free(stack);
        return NULL;
    }
    memset(level, 2, count);
    uint32_t depth = 0;
    if (f->entry && f->entry <= count) level[f->entry - 1] = 0, stack[depth++] = f->entry - 1;
    while (depth) {
        uint32_t b = stack[--depth];
        uint8_t current = level[b];
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *op = &f->blocks[b].instructions[i].view;
            if (op->op == XR_LIR_RECOVERY_SET) current = op->bits != 0;
            for (uint32_t e = 0; e < op->edge_count && e < 2; ++e) {
                uint32_t target = op->edges[e].target;
                if (!target || target > count) continue;
                uint8_t *next = &level[target - 1];
                if (*next == 2 || (*next == 0 && current)) {
                    *next = current;
                    /* Each block enters the stack at most twice. */
                    stack[depth++] = target - 1;
                }
            }
        }
    }
    xr_free(stack);
    return level;
}

static XrLirStatus lir_fail_facts(const XrLirModule *m, uint8_t *output, XrLirDiagnostic *d) {
    uint32_t count = m->function_count;
    if (!count) return XR_LIR_OK;
    XrLirStatus status = XR_LIR_OK;
    uint32_t *workspace = lir_fail_compute(m, d, &status);
    if (!workspace) return status;
    uint32_t *fails = workspace;
    for (uint32_t id = 1; id <= count && status == XR_LIR_OK; ++id) {
        const XrLirFunctionData *f = &m->functions[id - 1];
        XrLirCallableType own;
        if (f->kind == XR_LIR_FUNCTION_DEFINITION && fails[id - 1] && (f->cannot_fail ||
            (f->closure.callable && xr_lir_callable_type_view(m, f->closure.callable, &own) == XR_LIR_OK &&
                (own.flags & XR_LIR_CALLABLE_NO_FAIL)))) {
            status = lir_status_error(d, XR_LIR_VERIFY_ERROR,
                "function claims it cannot fail but can reach a failure point");
            if (d) d->function = id;
        }
        uint8_t *levels = NULL;
        if (status == XR_LIR_OK && f->kind == XR_LIR_FUNCTION_DEFINITION && f->rooted &&
            !(levels = lir_fail_root_levels(f)))
            status = lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "cannot own the recovery count workspace");
        if (status == XR_LIR_OK && f->rooted && (f->fast || !f->recovered)) {
            status = lir_status_error(d, XR_LIR_VERIFY_ERROR, "a rooted function is not a recovered one");
            if (d) d->function = id;
        }
        for (uint32_t b = 0; status == XR_LIR_OK && f->kind == XR_LIR_FUNCTION_DEFINITION && b < f->block_count; ++b) {
            uint8_t level = levels ? levels[b] : 1;
            for (uint32_t i = 0; status == XR_LIR_OK && i < f->blocks[b].instruction_count; ++i) {
                const XrLirInstructionView *op = &f->blocks[b].instructions[i].view;
                XrLirCallableType signature;
                const char *message = NULL;
                if (op->op == XR_LIR_RECOVERY_SET && levels) level = op->bits != 0;
                if (op->op == XR_LIR_FAIL_STATUS && i) {
                    /* Only an operation that can fail has a failure edge; a
                     * business error leaves through INVOKE instead. */
                    const XrLirInstructionView *point = &f->blocks[b].instructions[i - 1].view;
                    bool call = (point->op == XR_LIR_CALL) && point->callee && point->callee <= count;
                    if (call && m->functions[point->callee - 1].error)
                        message = "failure edge follows a call that can return a business error";
                    /* A divisor may become provably nonzero only after a
                     * transform such as inlining a constant argument, and a
                     * callee's fact is known only once the module is
                     * finished; the edge then stays and is never taken. */
                    else if (!lir_fail_point(m, f, b + 1, point) &&
                        !(call && m->functions[point->callee - 1].kind == XR_LIR_FUNCTION_DEFINITION) &&
                        !((point->op == XR_LIR_DIV || point->op == XR_LIR_REM) && point->type == XR_LIR_I64))
                        message = "failure edge follows an operation that cannot fail";
                } else if (op->op == XR_LIR_FUNCTION_REF && op->callee && op->callee <= count &&
                    xr_lir_callable_type_view(m, op->type, &signature) == XR_LIR_OK &&
                    (signature.flags & XR_LIR_CALLABLE_NO_FAIL) && fails[op->callee - 1])
                    message = "function value claims it cannot fail but its target can";
                /* Code outside every recovery boundary has no panic landing;
                 * code inside one reaches only code that has them. */
                if (!message && f->fast && (op->op == XR_LIR_FAIL_STATUS || op->op == XR_LIR_FAIL_BR ||
                        op->op == XR_LIR_FAIL_RETURN || op->op == XR_LIR_FAIL_DOUBLE ||
                        op->op == XR_LIR_RECOVERY_SET || op->op == XR_LIR_UNWIND_BEGIN ||
                        op->op == XR_LIR_UNWIND_END || op->op == XR_LIR_PANIC_TAKE))
                    message = "a function outside every recovery boundary has a failure edge";
                /* Inside a boundary a panic unwinds the frames of the error
                 * it would replace, so only code outside names that error. */
                if (!message && !f->fast &&
                        (op->op == XR_LIR_REPLACED_ERROR_ENTER || op->op == XR_LIR_REPLACED_ERROR_LEAVE))
                    message = "a function inside a recovery boundary names a replaced error";
                if (!message && f->recovered && lir_fail_unlanded(m, f, b + 1, fails, i))
                    message = "a failure point a panic handler can be active at has no failure edge";
                /* A rooted function calls such code only where none of its
                 * own handlers is active, and is itself such code. */
                if (!message && !f->fast && op->callee && op->callee <= count &&
                    m->functions[op->callee - 1].kind == XR_LIR_FUNCTION_DEFINITION &&
                    (m->functions[op->callee - 1].fast || m->functions[op->callee - 1].rooted) &&
                    !(f->rooted && op->op == XR_LIR_CALL && level == 0))
                    message = "code inside a recovery boundary reaches a function outside every boundary";
                if (message) {
                    status = xr_lir_internal_error(d, message, id, b + 1, i + 1, &op->source);
                }
            }
        }
        xr_free(levels);
        if (output) output[id - 1] = fails[id - 1] != 0;
    }
    xr_free(workspace);
    return status;
}

/* Whether VALUE is a failure status: a FAIL_DOUBLE result, or a block
 * parameter every incoming edge fills with a status. The status a failure
 * edge delivers seeds the greatest fixpoint over u8 block parameters. */
static XrLirStatus lir_fail_statuses(const XrLirFunctionData *f, uint8_t *status) {
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
        status[id - 1] = definition ? definition->op == XR_LIR_FAIL_DOUBLE :
            f->values[id - 1].block && f->values[id - 1].type == XR_LIR_U8;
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
                invoke = e == 1 && (xr_lir_typed_invoke(term->op) || (f->recovered && xr_lir_await_error(term)));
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
