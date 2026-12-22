/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_held_facts.c - Held Array accesses proven in bounds or unshared
 *
 * KEY CONCEPT:
 *   A block parameter that every edge into its block fills with one value,
 *   or with itself, always holds that value, so both name one thing. A
 *   conditional branch whose taken edge is the only way into a block proves
 *   its comparison for everything that block dominates: the latest
 *   comparison before any point there was taken, on the current values of
 *   its operands. An i64 below another i64 is at most INT64_MAX - 1, so
 *   adding one to it cannot wrap; an index that starts at a non-negative
 *   constant and only grows that way stays non-negative.
 *   A loop entered at most once per iteration of an enclosing loop, whose
 *   entry branch reads only what that enclosing loop never changes, either
 *   runs on every such iteration or on none, so its entry check can be
 *   decided once, on entry to the enclosing loop.
 */
#include "xlir_held_facts.h"
#include "xlir_array.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include <string.h>

typedef struct {
    const XrLirModule *m;
    XrLirFunction f;
    XrLirFunctionView view;
    XrLirCfg g;
    uint32_t *def_block;    /* value -> defining block, zero for a function parameter */
    uint32_t *def_ordinal;  /* value -> defining instruction + 1, zero for a parameter */
    uint32_t *same;         /* value -> parent among values that always hold one value */
    uint8_t *nonnegative;   /* value -> proven at least zero; optimistic until settled */
} Held;

static XrLirInstructionView held_view(const Held *c, uint32_t block, uint32_t ordinal) {
    XrLirInstructionView view;
    xr_lir_instruction_view(c->m, (XrLirBlock){c->m, c->f.id, block}, ordinal, &view);
    return view;
}
static XrLirBlockView held_block(const Held *c, uint32_t block) {
    XrLirBlockView view;
    xr_lir_block_view(c->m, (XrLirBlock){c->m, c->f.id, block}, &view);
    return view;
}
static XrLirInstructionView held_terminator(const Held *c, uint32_t block) {
    return held_view(c, block, held_block(c, block).instruction_count - 1);
}
static void *held_storage(uint64_t count, size_t size) {
    return count && count <= SIZE_MAX / size ? xr_calloc((size_t)count, size) : NULL;
}
static uint32_t held_find(uint32_t *parent, uint32_t value) {
    while (parent[value] != value) {
        parent[value] = parent[parent[value]];
        value = parent[value];
    }
    return value;
}
static bool held_definition(const Held *c, uint32_t value, XrLirInstructionView *out) {
    if (!value || value > c->view.value_count || !c->def_ordinal[value]) return false;
    *out = held_view(c, c->def_block[value], c->def_ordinal[value] - 1);
    return true;
}
static bool held_i64(const Held *c, uint32_t value) {
    XrLirType type = XR_LIR_TYPE_INVALID;
    return xr_lir_value_type(c->m, (XrLirValue){c->m, c->f.id, value}, &type) == XR_LIR_OK && type == XR_LIR_I64;
}
/* The constant an i64 value is, if it is one. */
static bool held_constant(const Held *c, uint32_t value, int64_t *out) {
    XrLirInstructionView v;
    if (!held_definition(c, value, &v) || v.op != XR_LIR_CONST || v.type != XR_LIR_I64) return false;
    memcpy(out, &v.bits, sizeof(*out));
    return true;
}

/* The operation of a plain Array intrinsic, or zero for anything else. */
static int held_plain(const Held *c, const XrLirInstructionView *v) {
    if (v->op != XR_LIR_CALL_INTRINSIC) return 0;
    XrLirArrayIntrinsic shape = {0};
    return xr_lir_array_intrinsic_view(c->m, v->intrinsic, &shape) == XR_LIR_OK && shape.id ?
        (int)shape.operation : 0;
}

/* The value every edge into a parameter passes, ignoring the parameter
 * itself, or zero when the edges disagree or the terminator supplies it. */
static uint32_t held_incoming(Held *c, uint32_t block, uint32_t index, uint32_t self) {
    uint32_t only = 0;
    for (uint32_t p = c->g.pred_first[block]; p < c->g.pred_first[block + 1]; ++p) {
        uint32_t from = c->g.pred[p];
        if (!c->g.idom[from]) continue;
        XrLirInstructionView term = held_terminator(c, from);
        for (uint32_t e = 0; e < term.edge_count; ++e) {
            if (term.edges[e].target != block) continue;
            uint32_t offset = xr_lir_edge_parameter_offset(&term, e);
            if (index < offset || index - offset >= term.edges[e].argument_count) return 0;
            uint32_t argument = held_find(c->same, term.edges[e].arguments[index - offset]);
            if (argument == self) continue;
            if (only && only != argument) return 0;
            only = argument;
        }
    }
    return only;
}
static void held_same(Held *c) {
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t i = 0; i < c->g.reachable; ++i) {
            uint32_t b = c->g.rpo[i];
            if (b == c->g.entry) continue;
            XrLirBlockView block = held_block(c, b);
            for (uint32_t p = 0; p < block.parameter_count; ++p) {
                uint32_t self = held_find(c->same, block.parameters[p]);
                uint32_t only = held_incoming(c, b, p, self);
                if (only && only != self) { c->same[self] = only; changed = true; }
            }
        }
    }
}

/* Whether the latest branch on every path to the block found the value
 * below another i64, and, given a view, below a length of that view: a held
 * length, or for a plain Array value a plain one. */
static bool held_below(Held *c, uint32_t block, uint32_t value, uint32_t view, bool plain) {
    uint32_t want = held_find(c->same, value), want_view = view ? held_find(c->same, view) : 0;
    for (uint32_t d = block; d && d != c->g.entry; d = c->g.idom[d]) {
        if (c->g.pred_first[d + 1] - c->g.pred_first[d] != 1) continue;
        XrLirInstructionView term = held_terminator(c, c->g.pred[c->g.pred_first[d]]), compare;
        if (term.op != XR_LIR_CONDBR || term.edge_count != 2 || term.edges[0].target == term.edges[1].target) continue;
        if (!held_definition(c, held_find(c->same, term.operands[0]), &compare) || compare.op != XR_LIR_ICMP ||
            compare.operand_count != 2 || !held_i64(c, compare.operands[0])) continue;
        bool taken = term.edges[0].target == d;
        uint32_t lesser = 0, greater = 0;
        XrLirPredicate predicate = compare.predicate;
        if ((taken && predicate == XR_LIR_LT) || (!taken && predicate == XR_LIR_GE)) {
            lesser = compare.operands[0]; greater = compare.operands[1];
        } else if ((taken && predicate == XR_LIR_GT) || (!taken && predicate == XR_LIR_LE)) {
            lesser = compare.operands[1]; greater = compare.operands[0];
        } else continue;
        if (held_find(c->same, lesser) != want) continue;
        if (!view) return true;
        XrLirInstructionView length;
        if (held_definition(c, held_find(c->same, greater), &length) && length.operand_count == 1 &&
            (plain ? held_plain(c, &length) == XR_LIR_ARRAY_OP_LEN : length.op == XR_LIR_ARRAY_HELD_LEN) &&
            held_find(c->same, length.operands[0]) == want_view)
            return true;
    }
    return false;
}

/* Parameters start proven and lose it when an edge passes something that
 * is not; an addition keeps it only for zero, or for one under a guard. */
static bool held_add_nonnegative(Held *c, uint32_t block, const XrLirInstructionView *v) {
    if (v->type != XR_LIR_I64 || v->operand_count != 2) return false;
    for (uint32_t side = 0; side < 2; ++side) {
        int64_t step = 0;
        uint32_t other = v->operands[1 - side];
        if (!held_constant(c, v->operands[side], &step) || !c->nonnegative[other]) continue;
        if (step == 0 || (step == 1 && held_below(c, block, other, 0, false))) return true;
    }
    return false;
}
static void held_nonnegative(Held *c) {
    for (uint32_t i = 0; i < c->g.reachable; ++i) {
        uint32_t b = c->g.rpo[i];
        XrLirBlockView block = held_block(c, b);
        for (uint32_t p = 0; p < block.parameter_count && b != c->g.entry; ++p)
            c->nonnegative[block.parameters[p]] = held_i64(c, block.parameters[p]);
        for (uint32_t k = 0; k < block.instruction_count; ++k) {
            XrLirInstructionView v = held_view(c, b, k);
            int64_t constant = 0;
            if (!v.result || v.result > c->view.value_count) continue;
            if (v.op == XR_LIR_ADD) c->nonnegative[v.result] = v.type == XR_LIR_I64;
            else if (v.op == XR_LIR_ARRAY_HELD_LEN || v.op == XR_LIR_STRING_HELD_LEN) c->nonnegative[v.result] = 1;
            else if (held_constant(c, v.result, &constant)) c->nonnegative[v.result] = constant >= 0;
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t i = 0; i < c->g.reachable; ++i) {
            uint32_t b = c->g.rpo[i];
            XrLirBlockView block = held_block(c, b);
            for (uint32_t p = 0; p < block.parameter_count && b != c->g.entry; ++p) {
                uint32_t parameter = block.parameters[p];
                if (!c->nonnegative[parameter]) continue;
                bool kept = true;
                for (uint32_t q = c->g.pred_first[b]; q < c->g.pred_first[b + 1] && kept; ++q) {
                    uint32_t from = c->g.pred[q];
                    if (!c->g.idom[from]) continue;
                    XrLirInstructionView term = held_terminator(c, from);
                    for (uint32_t e = 0; e < term.edge_count && kept; ++e) {
                        if (term.edges[e].target != b) continue;
                        uint32_t offset = xr_lir_edge_parameter_offset(&term, e);
                        kept = p >= offset && p - offset < term.edges[e].argument_count &&
                            c->nonnegative[term.edges[e].arguments[p - offset]];
                    }
                }
                if (!kept) { c->nonnegative[parameter] = 0; changed = true; }
            }
            for (uint32_t k = 0; k < block.instruction_count; ++k) {
                XrLirInstructionView v = held_view(c, b, k);
                if (v.op != XR_LIR_ADD || !v.result || v.result > c->view.value_count || !c->nonnegative[v.result]) continue;
                if (!held_add_nonnegative(c, b, &v)) { c->nonnegative[v.result] = 0; changed = true; }
            }
        }
    }
}

/* What a loop header may compute and still be evaluated again on an edge
 * entering the loop: integers, comparisons and held lengths. */
static bool held_header_instruction(const XrLirInstructionView *v) {
    switch (v->op) {
    case XR_LIR_CONST: return v->type >= XR_LIR_I1 && v->type <= XR_LIR_U64;
    case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL: case XR_LIR_NEG:
    case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR: case XR_LIR_ICMP:
    case XR_LIR_ARRAY_HELD_LEN: case XR_LIR_STRING_HELD_LEN:
        return true;
    default:
        return false;
    }
}
static bool held_array(const Held *c, uint32_t value) {
    XrLirType type = XR_LIR_TYPE_INVALID;
    return xr_lir_value_held(c->m, (XrLirValue){c->m, c->f.id, value}) &&
        xr_lir_value_type(c->m, (XrLirValue){c->m, c->f.id, value}, &type) == XR_LIR_OK && type == XR_LIR_ARRAY;
}
/* Whether a block dominates every back edge into a header: it then runs on
 * every iteration that returns to the header. */
static bool held_every_iteration(const Held *c, uint32_t header, uint32_t block) {
    for (uint32_t p = c->g.pred_first[header]; p < c->g.pred_first[header + 1]; ++p) {
        uint32_t latch = c->g.pred[p];
        if (c->g.idom[latch] && xr_lir_cfg_dominates(&c->g, header, latch) &&
            !xr_lir_cfg_dominates(&c->g, block, latch)) return false;
    }
    return true;
}
/* The natural loop of a header, marked in inside; false when no back edge
 * enters it. */
static bool held_loop(const Held *c, uint32_t header, uint8_t *inside, uint32_t *stack) {
    uint32_t n = c->view.block_count;
    size_t depth = 0;
    memset(inside, 0, (size_t)n + 1);
    inside[header] = 1;
    for (uint32_t p = c->g.pred_first[header]; p < c->g.pred_first[header + 1]; ++p) {
        uint32_t latch = c->g.pred[p];
        if (!c->g.idom[latch] || !xr_lir_cfg_dominates(&c->g, header, latch) || inside[latch]) continue;
        inside[latch] = 1;
        stack[depth++] = latch;
    }
    bool any = depth != 0;
    while (depth) {
        uint32_t b = stack[--depth];
        for (uint32_t p = c->g.pred_first[b]; p < c->g.pred_first[b + 1]; ++p) {
            uint32_t q = c->g.pred[p];
            if (inside[q] || !c->g.idom[q]) continue;
            inside[q] = 1;
            stack[depth++] = q;
        }
    }
    return any;
}
static bool held_pure(const Held *c, uint32_t block) {
    XrLirBlockView view = held_block(c, block);
    for (uint32_t i = 0; i + 1 < view.instruction_count; ++i) {
        XrLirInstructionView v = held_view(c, block, i);
        if (!held_header_instruction(&v)) return false;
    }
    return true;
}
/* Whether a header's loop, marked in inside, leaves only through the
 * header's branch, so that entering the body means at least one complete
 * iteration, and whether the header computes only what an entering edge may
 * compute again. Body is the edge of that branch into the loop. */
static bool held_qualifies(const Held *c, uint32_t h, uint8_t *inside, uint32_t *stack, uint8_t *body) {
    uint32_t n = c->view.block_count;
    XR_DCHECK(h >= 1 && h <= n, "a loop header is a block of the function");
    if (!c->g.idom[h] || !held_loop(c, h, inside, stack)) return false;
    for (uint32_t b = 1; b <= n; ++b) {
        if (!inside[b] || b == h) continue;
        for (uint32_t s = c->g.succ_first[b]; s < c->g.succ_first[b + 1]; ++s)
            if (!inside[c->g.succ[s]]) return false;
    }
    XrLirInstructionView term = held_terminator(c, h);
    if (term.op != XR_LIR_CONDBR || term.edge_count != 2 ||
        inside[term.edges[0].target] == inside[term.edges[1].target] || !held_pure(c, h)) return false;
    *body = inside[term.edges[0].target] ? 0 : 1;
    return true;
}
/* Whether a loop unholds a chain, or with pushes, changes its length. */
static bool held_changes(Held *c, const uint8_t *inside, uint32_t chain, bool pushes) {
    for (uint32_t b = 1; b <= c->view.block_count; ++b) {
        if (!inside[b]) continue;
        XrLirBlockView block = held_block(c, b);
        for (uint32_t k = 0; k < block.instruction_count; ++k) {
            XrLirInstructionView v = held_view(c, b, k);
            if (v.operand_count && (v.op == XR_LIR_ARRAY_UNHOLD || (pushes && v.op == XR_LIR_ARRAY_HELD_PUSH)) &&
                held_find(c->same, v.operands[0]) == chain) return true;
        }
    }
    return false;
}
/* An entry check being moved out of loops: the loop it now enters, and the
 * blocks it evaluates after that loop's header, stored last first. Each such
 * block is entered through one edge of the block before it, the first
 * through the header's edge into the body. */
typedef struct {
    const uint8_t *inside;  /* the loop the check enters */
    uint32_t header;
    uint8_t body;
    uint32_t *block;
    uint8_t *edge;          /* the edge each block continues through */
    uint32_t *at;           /* block -> its position + 1, zero for none */
    uint32_t count;
} HeldLift;
/* Whether a value the check evaluates comes out the same on every iteration
 * of the loop it enters: defined before that loop, a constant, a length of a
 * chain the loop never changes, or computed from such values by the blocks
 * the check evaluates. The header's own parameters change every iteration.
 * The evaluated edges only go forward, so the walk ends. */
static bool held_invariant(Held *c, const HeldLift *l, uint32_t value, uint32_t depth) {
    if (depth > 64 || !value || value > c->view.value_count) return false;
    uint32_t b = c->def_block[value];
    if (!b) return true; /* A function parameter has no block and never changes. */
    XR_DCHECK(b <= c->view.block_count, "a defining block belongs to the function");
    if (!l->inside[b]) return true;
    if (!c->def_ordinal[value]) {
        uint32_t r = l->at[b];
        if (!r--) return false;
        bool first = r + 1 == l->count;
        XrLirInstructionView term = held_terminator(c, first ? l->header : l->block[r + 1]);
        uint8_t taken = first ? l->body : l->edge[r + 1];
        XrLirBlockView block = held_block(c, b);
        uint32_t index = 0;
        while (index < block.parameter_count && block.parameters[index] != value) ++index;
        uint32_t offset = xr_lir_edge_parameter_offset(&term, taken);
        if (index < offset || index - offset >= term.edges[taken].argument_count) return false;
        return held_invariant(c, l, term.edges[taken].arguments[index - offset], depth + 1);
    }
    if (b != l->header && !l->at[b]) return false;
    XrLirInstructionView v = held_view(c, b, c->def_ordinal[value] - 1);
    if (!held_header_instruction(&v) || v.op == XR_LIR_STRING_HELD_LEN) return false;
    if (v.op == XR_LIR_CONST) return true;
    if (v.op == XR_LIR_ARRAY_HELD_LEN)
        return v.operand_count == 1 && !held_changes(c, l->inside, held_find(c->same, v.operands[0]), true);
    for (uint32_t i = 0; i < v.operand_count; ++i)
        if (!held_invariant(c, l, v.operands[i], depth + 1)) return false;
    return true;
}
static void held_step(HeldLift *l, uint32_t block, uint8_t edge) {
    XR_DCHECK(!l->at[block], "the check evaluates each block once");
    l->block[l->count] = block;
    l->edge[l->count] = edge;
    l->at[block] = ++l->count;
}
/* Move the check one loop out, into the loop whose header reaches the
 * current loop's one entering edge through blocks that only compute and
 * jump. On failure the check stays where it was. */
static bool held_lift(Held *c, HeldLift *l, uint8_t *inside, uint32_t *stack, uint32_t chain, uint32_t *view) {
    uint32_t inner = l->header, n = c->view.block_count, start = l->count, from = 0;
    for (uint32_t p = c->g.pred_first[inner]; p < c->g.pred_first[inner + 1]; ++p) {
        uint32_t q = c->g.pred[p];
        if (!c->g.idom[q] || xr_lir_cfg_dominates(&c->g, inner, q)) continue;
        if (from) return false;
        from = q;
    }
    if (!from) return false;
    held_step(l, inner, l->body);
    uint32_t x = from, next = inner;
    bool found = false;
    for (uint32_t guard = 0; guard <= n; ++guard) {
        XrLirInstructionView term = held_terminator(c, x);
        if (term.op == XR_LIR_CONDBR) { found = true; break; }
        uint32_t only = 0, preds = 0;
        for (uint32_t p = c->g.pred_first[x]; p < c->g.pred_first[x + 1]; ++p)
            if (c->g.idom[c->g.pred[p]]) { only = c->g.pred[p]; ++preds; }
        if (term.op != XR_LIR_BR || term.edge_count != 1 || x == c->g.entry || preds != 1 || l->at[x] ||
            !held_pure(c, x)) break;
        held_step(l, x, 0);
        next = x;
        x = only;
    }
    XR_DCHECK(l->count <= n, "the evaluated blocks are distinct blocks of the function");
    XrLirInstructionView term = held_terminator(c, x);
    uint8_t body = 2, qualified = 2;
    if (found && term.edge_count == 2 && term.edges[0].target != term.edges[1].target)
        body = term.edges[0].target == next ? 0 : term.edges[1].target == next ? 1 : 2;
    uint32_t outer = 0;
    if (body != 2 && !l->at[x] && held_qualifies(c, x, inside, stack, &qualified) && qualified == body &&
        inside[inner] && !held_changes(c, inside, chain, false)) {
        XrLirBlockView header = held_block(c, x);
        for (uint32_t p = 0; p < header.parameter_count && !outer; ++p)
            if (held_array(c, header.parameters[p]) && held_find(c->same, header.parameters[p]) == chain)
                outer = header.parameters[p];
    }
    /* A held length the check reads after the header is one of the chain's,
     * so it reads the view the check makes unshared. */
    for (uint32_t r = start; r < l->count && outer; ++r) {
        XrLirBlockView block = held_block(c, l->block[r]);
        for (uint32_t k = 0; k + 1 < block.instruction_count && outer; ++k) {
            XrLirInstructionView v = held_view(c, l->block[r], k);
            if (v.op == XR_LIR_STRING_HELD_LEN ||
                (v.op == XR_LIR_ARRAY_HELD_LEN && held_find(c->same, v.operands[0]) != chain)) outer = 0;
        }
    }
    HeldLift kept = *l;
    if (outer) {
        l->inside = inside; l->header = x; l->body = body;
        for (uint32_t r = 0; r < l->count && outer; ++r) {
            XrLirInstructionView branch = held_terminator(c, l->block[r]);
            if (branch.op == XR_LIR_CONDBR && !held_invariant(c, l, branch.operands[0], 0)) outer = 0;
        }
    }
    if (outer) { *view = outer; return true; }
    for (uint32_t r = start; r < l->count; ++r) l->at[l->block[r]] = 0;
    kept.count = start;
    *l = kept;
    return false;
}
static bool held_grow(void **storage, uint32_t *capacity, uint32_t needed, size_t size) {
    if (needed <= *capacity) return true;
    uint32_t grown = *capacity ? *capacity : 16;
    while (grown < needed && grown <= UINT32_MAX / 2) grown *= 2;
    if (grown < needed || grown > SIZE_MAX / size) return false;
    void *moved = xr_realloc(*storage, (size_t)grown * size);
    if (!moved) return false;
    *storage = moved;
    *capacity = grown;
    return true;
}
/* The loops whose entering edges may make a written view unshared, and the
 * writes inside them that may then skip the shared-owner test. */
static XrLirStatus held_entries(Held *c, XrLirHeldFacts *out) {
    uint32_t n = c->view.block_count, values = c->view.value_count;
    uint8_t *inside = held_storage((uint64_t)n + 1, sizeof(*inside));
    uint8_t *outer = held_storage((uint64_t)n + 1, sizeof(*outer));
    uint32_t *stack = held_storage((uint64_t)n + 1, sizeof(*stack));
    uint32_t *at = held_storage((uint64_t)n + 1, sizeof(*at));
    uint32_t *lifted = held_storage((uint64_t)n + 1, sizeof(*lifted));
    uint8_t *lifted_edge = held_storage((uint64_t)n + 1, sizeof(*lifted_edge));
    uint32_t *found_header = held_storage((uint64_t)values + 1, sizeof(*found_header));
    uint32_t *found_view = held_storage((uint64_t)values + 1, sizeof(*found_view));
    uint32_t *found_step = held_storage((uint64_t)values + 2, sizeof(*found_step));
    void *steps = NULL, *edges = NULL;
    uint32_t step_capacity = 0, edge_capacity = 0, found = 0, total = 0;
    out->entry_first = held_storage((uint64_t)n + 2, sizeof(*out->entry_first));
    out->entry_body = held_storage((uint64_t)n + 1, sizeof(*out->entry_body));
    XrLirStatus status = inside && outer && stack && at && lifted && lifted_edge && found_header && found_view &&
        found_step && out->entry_first && out->entry_body ? XR_LIR_OK : XR_LIR_OUT_OF_MEMORY;
    for (uint32_t h = 1; status == XR_LIR_OK && h <= n; ++h) {
        uint8_t body = 0;
        if (!held_qualifies(c, h, inside, stack, &body)) continue;
        XrLirBlockView header = held_block(c, h);
        for (uint32_t p = 0; p < header.parameter_count && status == XR_LIR_OK; ++p) {
            uint32_t view = header.parameters[p];
            if (!held_array(c, view)) continue;
            uint32_t chain = held_find(c->same, view);
            bool every = false, leaves = false;
            for (uint32_t b = 1; b <= n && !leaves; ++b) {
                if (!inside[b]) continue;
                XrLirBlockView block = held_block(c, b);
                for (uint32_t k = 0; k < block.instruction_count; ++k) {
                    XrLirInstructionView v = held_view(c, b, k);
                    if (!v.operand_count || held_find(c->same, v.operands[0]) != chain) continue;
                    if (v.op == XR_LIR_ARRAY_UNHOLD) leaves = true;
                    if (v.op == XR_LIR_ARRAY_HELD_SET && !every) every = held_every_iteration(c, h, b);
                }
            }
            if (!every || leaves) continue;
            for (uint32_t b = 1; b <= n; ++b) {
                if (!inside[b]) continue;
                XrLirBlockView block = held_block(c, b);
                for (uint32_t k = 0; k < block.instruction_count; ++k) {
                    XrLirInstructionView v = held_view(c, b, k);
                    if ((v.op == XR_LIR_ARRAY_HELD_SET || v.op == XR_LIR_ARRAY_HELD_PUSH) && v.operand_count &&
                        held_find(c->same, v.operands[0]) == chain)
                        out->facts[out->first[b] + k] |= XR_LIR_HELD_UNSHARED;
                }
            }
            HeldLift l = {inside, h, body, lifted, lifted_edge, at, 0};
            uint32_t top = view;
            while (held_lift(c, &l, outer, stack, chain, &top)) {}
            if (!held_grow(&steps, &step_capacity, total + l.count, sizeof(uint32_t)) ||
                !held_grow(&edges, &edge_capacity, total + l.count, sizeof(uint8_t))) {
                status = XR_LIR_OUT_OF_MEMORY;
                break;
            }
            XR_DCHECK(found < values, "each check comes from a distinct held header parameter");
            found_header[found] = l.header;
            found_view[found] = top;
            found_step[found++] = total;
            out->entry_body[l.header] = l.body;
            /* Stored last first; the check evaluates them first to last. */
            for (uint32_t r = l.count; r-- > 0;) {
                ((uint32_t *)steps)[total] = l.block[r];
                ((uint8_t *)edges)[total++] = l.edge[r];
                at[l.block[r]] = 0;
            }
        }
    }
    if (status == XR_LIR_OK) {
        found_step[found] = total;
        out->entry_view = held_storage((uint64_t)found + 1, sizeof(*out->entry_view));
        out->entry_step = held_storage((uint64_t)found + 2, sizeof(*out->entry_step));
        out->step_block = held_storage((uint64_t)total + 1, sizeof(*out->step_block));
        out->step_edge = held_storage((uint64_t)total + 1, sizeof(*out->step_edge));
        if (!out->entry_view || !out->entry_step || !out->step_block || !out->step_edge) status = XR_LIR_OUT_OF_MEMORY;
    }
    if (status == XR_LIR_OK) {
        /* Group the checks by the header whose entering edges carry them. */
        for (uint32_t e = 0; e < found; ++e) ++out->entry_first[found_header[e] + 1];
        for (uint32_t h = 1; h <= n; ++h) out->entry_first[h + 1] += out->entry_first[h];
        uint32_t placed = 0, step = 0;
        for (uint32_t h = 1; h <= n; ++h)
            for (uint32_t e = 0; e < found; ++e) {
                if (found_header[e] != h) continue;
                out->entry_view[placed] = found_view[e];
                out->entry_step[placed++] = step;
                for (uint32_t s = found_step[e]; s < found_step[e + 1]; ++s, ++step) {
                    out->step_block[step] = ((uint32_t *)steps)[s];
                    out->step_edge[step] = ((uint8_t *)edges)[s];
                }
            }
        out->entry_step[placed] = step;
        XR_DCHECK(placed == found && step == total && out->entry_first[n + 1] == found, "every check is placed once");
    }
    xr_free(inside); xr_free(outer); xr_free(stack); xr_free(at); xr_free(lifted); xr_free(lifted_edge);
    xr_free(found_header); xr_free(found_view); xr_free(found_step); xr_free(steps); xr_free(edges);
    return status;
}

static void held_free(Held *c) {
    xr_lir_cfg_free(&c->g);
    xr_free(c->def_block); xr_free(c->def_ordinal); xr_free(c->same); xr_free(c->nonnegative);
}

XR_FUNC XrLirStatus xr_lir_held_facts(const XrLirModule *module, XrLirFunction function, XrLirHeldFacts *out) {
    if (!module || !out || out->first || out->facts) return XR_LIR_INVALID_ARGUMENT;
    Held c = {.m = module, .f = function};
    xr_lir_function_view(module, function, &c.view);
    if (!c.view.block_count || !c.view.entry) return XR_LIR_OK;
    XrLirStatus status = xr_lir_cfg_build(module, function, &c.g);
    if (status != XR_LIR_OK) { held_free(&c); return status; }
    uint64_t values = (uint64_t)c.view.value_count + 1;
    c.def_block = held_storage(values, sizeof(*c.def_block));
    c.def_ordinal = held_storage(values, sizeof(*c.def_ordinal));
    c.same = held_storage(values, sizeof(*c.same));
    c.nonnegative = held_storage(values, sizeof(*c.nonnegative));
    out->first = held_storage((uint64_t)c.view.block_count + 2, sizeof(*out->first));
    if (!c.def_block || !c.def_ordinal || !c.same || !c.nonnegative || !out->first) {
        held_free(&c); return XR_LIR_OUT_OF_MEMORY;
    }
    for (uint32_t v = 0; v <= c.view.value_count; ++v) c.same[v] = v;
    size_t total = 0;
    for (uint32_t b = 1; b <= c.view.block_count; ++b) {
        out->first[b] = total;
        XrLirBlockView block = held_block(&c, b);
        for (uint32_t p = 0; p < block.parameter_count; ++p) c.def_block[block.parameters[p]] = b;
        for (uint32_t i = 0; i < block.instruction_count; ++i) {
            XrLirInstructionView v = held_view(&c, b, i);
            if (v.result && v.result <= c.view.value_count) { c.def_block[v.result] = b; c.def_ordinal[v.result] = i + 1; }
        }
        total += block.instruction_count;
    }
    out->facts = held_storage(total + 1, sizeof(*out->facts));
    if (!out->facts) { held_free(&c); return XR_LIR_OUT_OF_MEMORY; }
    out->block_count = c.view.block_count;
    held_same(&c);
    held_nonnegative(&c);
    for (uint32_t i = 0; i < c.g.reachable; ++i) {
        uint32_t b = c.g.rpo[i];
        XrLirBlockView block = held_block(&c, b);
        for (uint32_t k = 0; k < block.instruction_count; ++k) {
            XrLirInstructionView v = held_view(&c, b, k);
            bool plain = held_plain(&c, &v) == XR_LIR_ARRAY_OP_GET;
            if ((v.op != XR_LIR_ARRAY_HELD_GET && v.op != XR_LIR_ARRAY_HELD_SET && !plain) || v.operand_count < 2) continue;
            if (c.nonnegative[v.operands[1]] && held_below(&c, b, v.operands[1], v.operands[0], plain))
                out->facts[out->first[b] + k] |= XR_LIR_HELD_IN_BOUNDS;
        }
    }
    status = held_entries(&c, out);
    /* The dominator tree answers which edges enter a loop. */
    out->cfg = c.g;
    c.g = (XrLirCfg){0};
    held_free(&c);
    return status;
}
XR_FUNC void xr_lir_held_facts_free(XrLirHeldFacts *facts) {
    if (!facts) return;
    xr_free(facts->first); xr_free(facts->facts); xr_free(facts->entry_first); xr_free(facts->entry_view);
    xr_free(facts->entry_step); xr_free(facts->step_block); xr_free(facts->step_edge);
    xr_free(facts->entry_body); xr_lir_cfg_free(&facts->cfg);
    *facts = (XrLirHeldFacts){0};
}
