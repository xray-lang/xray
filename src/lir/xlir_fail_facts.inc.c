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
 */

static bool lir_fail_quiet_op(XrLirOp op) {
    switch (op) {
    case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL: case XR_LIR_NEG:
    case XR_LIR_FADD: case XR_LIR_FSUB: case XR_LIR_FMUL: case XR_LIR_FDIV: case XR_LIR_FNEG:
    case XR_LIR_ICMP: case XR_LIR_FCMP: case XR_LIR_INTCAST: case XR_LIR_ITOF: case XR_LIR_FCAST:
    case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR: case XR_LIR_SHL: case XR_LIR_SHR:
    case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET:
    case XR_LIR_LITERAL_ADDR: case XR_LIR_STATE_REFERENCE:
    case XR_LIR_STRING_DROP: case XR_LIR_STRING_CELL_DROP: case XR_LIR_ARRAY_DROP: case XR_LIR_ARRAY_CELL_DROP:
    case XR_LIR_MAP_DROP: case XR_LIR_MAP_CELL_DROP: case XR_LIR_SET_DROP: case XR_LIR_SET_CELL_DROP:
    case XR_LIR_VALUE_DROP: case XR_LIR_SLICE_CLEANUP: case XR_LIR_SLICE_FORMAL_CLEANUP:
    case XR_LIR_TASK_RELEASE: case XR_LIR_TASK_UNWIND_RELEASE:
    case XR_LIR_ARRAY_BORROW: case XR_LIR_MAP_BORROW: case XR_LIR_SET_BORROW:
    case XR_LIR_STRING_LEN: case XR_LIR_STRING_BYTE_LEN: case XR_LIR_STRING_EQUAL:
    case XR_LIR_ARRAY_HELD_LEN: case XR_LIR_STRING_HELD_LEN: case XR_LIR_SET_LEN:
    case XR_LIR_NULLABLE_NONE: case XR_LIR_NULLABLE_IS_SOME: case XR_LIR_SUM_TAG: case XR_LIR_CLASS_IS:
    case XR_LIR_ATOMIC_LOAD: case XR_LIR_ATOMIC_STORE: case XR_LIR_ATOMIC_FETCH_ADD: case XR_LIR_ATOMIC_FETCH_SUB:
    case XR_LIR_ATOMIC_SWAP: case XR_LIR_ATOMIC_TOGGLE: case XR_LIR_ATOMIC_COMPARE_EXCHANGE:
    case XR_LIR_MEM_FENCE: case XR_LIR_TASK_IS_MAIN: case XR_LIR_RUNE_ORDINAL:
        return true;
    default:
        return false;
    }
}

/* Whether this instruction fails by itself. A direct call is judged by its
 * callee's fact instead; the caller propagates it. */
static bool lir_fail_point(const XrLirModule *m, const XrLirFunctionData *f, uint32_t block,
    const XrLirInstructionView *op) {
    if (lir_fail_quiet_op(op->op)) return false;
    /* A division whose divisor is proved nonzero cannot fault. */
    if ((op->op == XR_LIR_DIV || op->op == XR_LIR_REM) && op->type == XR_LIR_I64 &&
        lir_cleanup_nonzero(f, block, op->operands[1])) return false;
    if ((op->op == XR_LIR_CALL || op->op == XR_LIR_INVOKE) && op->callee && op->callee <= m->function_count) {
        const XrLirFunctionData *callee = &m->functions[op->callee - 1];
        if (callee->kind == XR_LIR_FUNCTION_DEFINITION) return false;
        return !callee->cannot_fail;
    }
    return true;
}

static bool lir_fail_call_edge(const XrLirModule *m, const XrLirFunctionData *f, uint32_t block,
    const XrLirInstructionView *op) {
    return (op->op == XR_LIR_CALL || op->op == XR_LIR_INVOKE) && op->callee && op->callee <= m->function_count &&
        m->functions[op->callee - 1].kind == XR_LIR_FUNCTION_DEFINITION && !lir_fail_point(m, f, block, op);
}

/* Computes whether each function may fail and, when OUTPUT is given, writes
 * one byte per function into it. A definition that claims it cannot fail but
 * reaches a failure point is rejected. One workspace holds the facts, the
 * reverse call edges and the queue. */
static XrLirStatus lir_fail_facts(const XrLirModule *m, uint8_t *output, XrLirDiagnostic *d) {
    uint32_t count = m->function_count;
    if (!count) return XR_LIR_OK;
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
    if (!workspace) return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "cannot own the failure fact workspace");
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
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t id = 1; id <= count && status == XR_LIR_OK; ++id) {
        const XrLirFunctionData *f = &m->functions[id - 1];
        if (f->kind == XR_LIR_FUNCTION_DEFINITION && f->cannot_fail && fails[id - 1]) {
            status = lir_status_error(d, XR_LIR_VERIFY_ERROR,
                "function claims it cannot fail but can reach a failure point");
            if (d) d->function = id;
        }
        if (output) output[id - 1] = fails[id - 1] != 0;
    }
    xr_free(workspace);
    return status;
}
