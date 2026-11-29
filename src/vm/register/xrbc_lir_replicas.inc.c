/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_lir_replicas.inc.c - Dispatch copies for opcodes repeated in a loop.
 *
 * KEY CONCEPT:
 *   A handler's indirect jump predicts the next handler. Two occurrences of
 *   one opcode inside a loop body with different successors make that jump
 *   alternate, so each occurrence runs on its own copy of the handler. Inner
 *   loops choose first; an outer loop keeps their choices and fills in the
 *   rest. Words outside every loop, and words the preceding handler executes
 *   itself, keep the base handler.
 */

typedef struct {
    size_t first, last;
} RbcLirLoop;

static bool rbc_lir_float_comparison(uint32_t op) {
    return op == XR_RBC_FEQ || op == XR_RBC_FNE || op == XR_RBC_FLT || op == XR_RBC_FLE ||
        op == XR_RBC_FLEK || op == XR_RBC_FGT || op == XR_RBC_FGE;
}

/* The preceding handler executes these words without dispatching them: the
 * jump pair of a comparison, and an `EQI A, 0` that a float comparison of A
 * folds into its own branch. A copy would never run, so none is spent. */
static bool rbc_lir_word_consumed(const uint32_t *code, size_t pc) {
    if (!pc) return false;
    uint32_t previous = xr_rbc_word_op(code[pc - 1]), op = xr_rbc_word_op(code[pc]);
    if (op == XR_RBC_JMP && xr_rbc_op_is_comparison(previous)) return true;
    return op == XR_RBC_EQI && rbc_lir_float_comparison(previous) &&
        (code[pc] >> 8) == ((code[pc - 1] >> 8) & 255u);
}

static int rbc_lir_loop_order(const void *left, const void *right) {
    const RbcLirLoop *a = left, *b = right;
    size_t length_a = a->last - a->first, length_b = b->last - b->first;
    if (length_a != length_b) return length_a < length_b ? -1 : 1;
    return a->first < b->first ? -1 : a->first > b->first;
}

/* Pick copies for the unassigned occurrences in one loop body, avoiding the
 * copies its inner loops already gave the same opcode. */
static void rbc_lir_loop_replicas(const RbcLirCompiler *c, RbcLirLoop loop, uint8_t *copy) {
    uint8_t used[XR_RBC_OP_COUNT] = {0};
    XR_DCHECK(loop.first <= loop.last && loop.last < c->code_count, "loop body stays inside its function");
    for (size_t pass = 0; pass < 2; ++pass) {
        for (size_t pc = loop.first; pc <= loop.last; ++pc) {
            uint32_t op = xr_rbc_word_op(c->code[pc]);
            if (!xr_rbc_op_replicated(op) || rbc_lir_word_consumed(c->code, pc)) continue;
            if (!pass) {
                if (copy[pc] != UINT8_MAX) used[op] |= (uint8_t)(1u << copy[pc]);
                continue;
            }
            if (copy[pc] != UINT8_MAX) continue;
            uint32_t pick = 0;
            while (pick <= XR_RBC_REPLICAS && (used[op] >> pick & 1u)) ++pick;
            // More occurrences than copies: spread the rest by position.
            if (pick > XR_RBC_REPLICAS) pick = (uint32_t)((pc - loop.first) % (XR_RBC_REPLICAS + 1u));
            copy[pc] = (uint8_t)pick;
            used[op] |= (uint8_t)(1u << pick);
        }
    }
}

/* Runs after every pass that moves or rewrites words, so copies never change
 * a jump target or a position. Analyses read base opcodes and are unaffected. */
static bool rbc_lir_assign_replicas(RbcLirCompiler *c) {
    size_t count = c->code_count, loops = 0;
    for (size_t pc = 0; pc < count; ++pc)
        loops += xr_rbc_word_op(c->code[pc]) == XR_RBC_JMP && rbc_lir_jump_target(c, pc) <= pc;
    if (!loops) return true;
    if (loops > (SIZE_MAX - count) / sizeof(RbcLirLoop))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "dispatch copy workspace exceeds address space");
    RbcLirLoop *loop = xr_malloc(loops * sizeof(*loop) + count);
    if (!loop)
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate dispatch copy workspace");
    uint8_t *copy = (uint8_t *)(loop + loops);
    memset(copy, UINT8_MAX, count);
    size_t found = 0;
    for (size_t pc = 0; pc < count; ++pc) {
        if (xr_rbc_word_op(c->code[pc]) != XR_RBC_JMP) continue;
        size_t target = rbc_lir_jump_target(c, pc);
        if (target <= pc) loop[found++] = (RbcLirLoop){target, pc};
    }
    XR_DCHECK(found == loops, "every backward jump closes one loop");
    qsort(loop, loops, sizeof(*loop), rbc_lir_loop_order);
    for (size_t l = 0; l < loops; ++l) rbc_lir_loop_replicas(c, loop[l], copy);
    for (size_t pc = 0; pc < count; ++pc)
        if (copy[pc] != UINT8_MAX && copy[pc]) c->code[pc] = xr_rbc_word_on_replica(c->code[pc], copy[pc]);
    xr_free(loop);
    return true;
}
