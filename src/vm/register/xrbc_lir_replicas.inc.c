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
 *   alternate, so each occurrence runs on its own copy of the handler. Loops
 *   are the natural loops of the control-flow graph, not address ranges: an
 *   inlined callee's body is emitted after its caller's loop yet runs inside
 *   it. Inner loops choose first; an outer loop keeps their choices and fills
 *   in the rest. Words outside every loop, and words the preceding handler
 *   executes itself, keep the base handler.
 */

typedef struct {
    size_t header, latch, size;
} RbcLirLoop;

typedef struct {
    size_t *offsets, *predecessors, *stack, *next, *members, *stamp;
    RbcLirLoop *loops;
    uint8_t *state, *copy;
    size_t loop_count;
} RbcLirReplicaWork;

static bool rbc_lir_float_comparison(uint32_t op) {
    return op == XR_RBC_FEQ || op == XR_RBC_FNE || op == XR_RBC_FLT || op == XR_RBC_FLE ||
        op == XR_RBC_FLEK || op == XR_RBC_FGT || op == XR_RBC_FGE ||
        (op >= XR_RBC_F32_EQ && op <= XR_RBC_F32_LE);
}

/* The preceding handler executes these words without dispatching them: the
 * jump pair of a comparison, and an `EQI A, 0` that a float comparison of A
 * folds into its own branch. A copy would never run, so none is spent. */
static bool rbc_lir_word_consumed(const uint32_t *code, size_t pc) {
    if (!pc) return false;
    uint32_t previous = xr_rbc_word_op(code[pc - 1]), op = xr_rbc_word_op(code[pc]);
    if (op == XR_RBC_JMP && xr_rbc_op_is_branch(previous)) return true;
    return op == XR_RBC_EQI && rbc_lir_float_comparison(previous) &&
        (code[pc] >> 8) == ((code[pc - 1] >> 8) & 255u);
}

static int rbc_lir_loop_order(const void *left, const void *right) {
    const RbcLirLoop *a = left, *b = right;
    if (a->size != b->size) return a->size < b->size ? -1 : 1;
    return a->header < b->header ? -1 : a->header > b->header;
}

static int rbc_lir_position_order(const void *left, const void *right) {
    size_t a = *(const size_t *)left, b = *(const size_t *)right;
    return a < b ? -1 : a > b;
}

/* Depth-first from the entry: an edge into a word still on the stack closes a
 * loop. Predecessors are recorded for the reachable words only. */
static void rbc_lir_replica_graph(const RbcLirCompiler *c, RbcLirReplicaWork *w) {
    size_t count = c->code_count, depth = 1, successors[2];
    w->stack[0] = 0;
    w->next[0] = 0;
    w->state[0] = 1;
    while (depth) {
        size_t pc = w->stack[depth - 1], n = rbc_lir_successors(c, pc, successors);
        if (w->next[depth - 1] == n) {
            w->state[pc] = 2;
            --depth;
            continue;
        }
        size_t target = successors[w->next[depth - 1]++];
        if (w->state[target] == 1) {
            w->loops[w->loop_count++] = (RbcLirLoop){target, pc, 0};
        } else if (!w->state[target]) {
            w->state[target] = 1;
            w->stack[depth] = target;
            w->next[depth++] = 0;
        }
    }
    for (size_t pc = 0; pc < count; ++pc) {
        if (w->state[pc] != 2) continue;
        size_t n = rbc_lir_successors(c, pc, successors);
        for (size_t s = 0; s < n; ++s) ++w->offsets[successors[s] + 1];
    }
    for (size_t pc = 0; pc < count; ++pc) w->offsets[pc + 1] += w->offsets[pc];
    memset(w->next, 0, count * sizeof(*w->next));
    for (size_t pc = 0; pc < count; ++pc) {
        if (w->state[pc] != 2) continue;
        size_t n = rbc_lir_successors(c, pc, successors);
        for (size_t s = 0; s < n; ++s) w->predecessors[w->next[successors[s]]++ + w->offsets[successors[s]]] = pc;
    }
}

/* The natural loop of one back edge: the header and every word that reaches
 * the latch without passing the header, left in members in position order. */
static size_t rbc_lir_loop_members(RbcLirReplicaWork *w, RbcLirLoop loop, size_t stamp) {
    size_t found = 0, pending = 0;
    w->stamp[loop.header] = stamp;
    w->members[found++] = loop.header;
    if (w->stamp[loop.latch] != stamp) {
        w->stamp[loop.latch] = stamp;
        w->members[found++] = loop.latch;
        w->stack[pending++] = loop.latch;
    }
    while (pending) {
        size_t pc = w->stack[--pending];
        for (size_t p = w->offsets[pc]; p < w->offsets[pc + 1]; ++p) {
            size_t from = w->predecessors[p];
            if (w->stamp[from] == stamp) continue;
            w->stamp[from] = stamp;
            w->members[found++] = from;
            w->stack[pending++] = from;
        }
    }
    qsort(w->members, found, sizeof(*w->members), rbc_lir_position_order);
    return found;
}

/* Pick copies for the unassigned occurrences in one loop body, avoiding the
 * copies its inner loops already gave the same opcode. When too few are left
 * for one each, all of them share one handler: spread over several, every copy
 * would still jump to several successors and learn from fewer jumps. */
static void rbc_lir_loop_replicas(const RbcLirCompiler *c, const size_t *members, size_t count, uint8_t *copy) {
    size_t wanted[XR_RBC_OP_COUNT] = {0};
    uint8_t used[XR_RBC_OP_COUNT] = {0};
    for (size_t pass = 0; pass < 2; ++pass) {
        for (size_t m = 0; m < count; ++m) {
            size_t pc = members[m];
            uint32_t op = xr_rbc_word_op(c->code[pc]);
            if (!xr_rbc_op_replicated(op) || rbc_lir_word_consumed(c->code, pc)) continue;
            if (!pass) {
                bool taken = copy[pc] != UINT8_MAX;
                if (!taken || !(used[op] >> copy[pc] & 1u)) ++wanted[op];
                if (taken) used[op] |= (uint8_t)(1u << copy[pc]);
                continue;
            }
            if (copy[pc] != UINT8_MAX) continue;
            uint32_t pick = 0;
            while (pick <= XR_RBC_REPLICAS && (used[op] >> pick & 1u)) ++pick;
            if (pick > XR_RBC_REPLICAS) pick = 0;
            copy[pc] = (uint8_t)pick;
            if (wanted[op] <= XR_RBC_REPLICAS + 1u) used[op] |= (uint8_t)(1u << pick);
        }
    }
}

/* Runs after every pass that moves or rewrites words, so copies never change
 * a jump target or a position. Analyses read base opcodes and are unaffected.
 * A function with invoke edges keeps its base handlers: its error successors
 * live in access metadata the successor graph does not model, which is also
 * why jump compaction leaves such a function alone. */
static bool rbc_lir_assign_replicas(RbcLirCompiler *c) {
    if (c->invoke_edges) return true;
    size_t count = c->code_count;
    bool backward = false;
    // Fallthrough only moves forward, so a cycle needs a backward jump.
    for (size_t pc = 0; pc < count && !backward; ++pc)
        backward = xr_rbc_word_op(c->code[pc]) == XR_RBC_JMP && rbc_lir_jump_target(c, pc) <= pc;
    if (!backward) return true;
    // Seven word arrays, two loops per word, and two byte arrays.
    if (count > SIZE_MAX / (8 * sizeof(size_t) + 2 * sizeof(RbcLirLoop) + 2))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "dispatch copy workspace exceeds address space");
    size_t words = 7 * count + 1;
    size_t bytes = words * sizeof(size_t) + 2 * count * sizeof(RbcLirLoop) + 2 * count;
    size_t *block = xr_malloc(bytes);
    if (!block) return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate dispatch copy workspace");
    memset(block, 0, bytes);
    // Every word has at most two successors, so two loops and two edges each.
    RbcLirReplicaWork w = {.offsets = block, .predecessors = block + count + 1,
        .stack = block + 3 * count + 1, .next = block + 4 * count + 1, .members = block + 5 * count + 1,
        .stamp = block + 6 * count + 1};
    w.loops = (RbcLirLoop *)(void *)(block + words);
    w.state = (uint8_t *)(w.loops + 2 * count);
    w.copy = w.state + count;
    memset(w.copy, UINT8_MAX, count);
    rbc_lir_replica_graph(c, &w);
    XR_DCHECK(w.loop_count <= 2 * count, "each word closes at most two loops");
    for (size_t l = 0; l < w.loop_count; ++l) w.loops[l].size = rbc_lir_loop_members(&w, w.loops[l], l + 1);
    qsort(w.loops, w.loop_count, sizeof(*w.loops), rbc_lir_loop_order);
    for (size_t l = 0; l < w.loop_count; ++l) {
        size_t members = rbc_lir_loop_members(&w, w.loops[l], w.loop_count + l + 1);
        rbc_lir_loop_replicas(c, w.members, members, w.copy);
    }
    for (size_t pc = 0; pc < count; ++pc)
        if (w.copy[pc] != UINT8_MAX && w.copy[pc]) c->code[pc] = xr_rbc_word_on_replica(c->code[pc], w.copy[pc]);
    xr_free(block);
    return true;
}
