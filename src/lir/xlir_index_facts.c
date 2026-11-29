/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_index_facts.c - Index accesses proven in bounds and additions that cannot wrap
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
 */
#include "xlir_index_facts.h"
#include "xlir_cfg.h"
#include "base/xmalloc.h"
#include <string.h>

typedef struct {
    const XrLirModule *m;
    XrLirFunction f;
    XrLirFunctionView view;
    XrLirCfg g;
    uint32_t *def_block;    /* value -> defining block */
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
 * below another i64, and, given a view, below a length of that view. */
static bool held_below(Held *c, uint32_t block, uint32_t value, uint32_t view) {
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
        if (held_definition(c, held_find(c->same, greater), &length) && length.op == XR_LIR_ARRAY_HELD_LEN &&
            length.operand_count == 1 && held_find(c->same, length.operands[0]) == want_view)
            return true;
    }
    return false;
}

/* An i64 addition of zero, or of one to a value a branch found below
 * another i64, cannot wrap; with an output, the other operand must also be
 * proven non-negative. */
static bool held_add_bounded(Held *c, uint32_t block, const XrLirInstructionView *v, const uint8_t *nonnegative) {
    if (v->type != XR_LIR_I64 || v->operand_count != 2) return false;
    for (uint32_t side = 0; side < 2; ++side) {
        int64_t step = 0;
        uint32_t other = v->operands[1 - side];
        if (!held_constant(c, v->operands[side], &step) || (nonnegative && !nonnegative[other])) continue;
        if (step == 0 || (step == 1 && held_below(c, block, other, 0))) return true;
    }
    return false;
}
/* Parameters start proven and lose it when an edge passes something that
 * is not; an addition keeps it only when it cannot wrap and adds to a value
 * already proven. */
static bool held_add_nonnegative(Held *c, uint32_t block, const XrLirInstructionView *v) {
    return held_add_bounded(c, block, v, c->nonnegative);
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

static void held_free(Held *c) {
    xr_lir_cfg_free(&c->g);
    xr_free(c->def_block); xr_free(c->def_ordinal); xr_free(c->same); xr_free(c->nonnegative);
}

XR_FUNC XrLirStatus xr_lir_index_facts(const XrLirModule *module, XrLirFunction function, XrLirIndexFacts *out) {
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
            if (v.op == XR_LIR_ADD && held_add_bounded(&c, b, &v, NULL))
                out->facts[out->first[b] + k] |= XR_LIR_INDEX_NO_WRAP;
            if ((v.op != XR_LIR_ARRAY_HELD_GET && v.op != XR_LIR_ARRAY_HELD_SET) || v.operand_count < 2) continue;
            if (c.nonnegative[v.operands[1]] && held_below(&c, b, v.operands[1], v.operands[0]))
                out->facts[out->first[b] + k] |= XR_LIR_INDEX_IN_BOUNDS;
        }
    }
    held_free(&c);
    return XR_LIR_OK;
}
XR_FUNC void xr_lir_index_facts_free(XrLirIndexFacts *facts) {
    if (!facts) return;
    xr_free(facts->first); xr_free(facts->facts);
    *facts = (XrLirIndexFacts){0};
}
