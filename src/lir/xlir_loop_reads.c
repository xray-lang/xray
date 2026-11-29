/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_loop_reads.c - Map reads that repeat unchanged across a loop
 *
 * KEY CONCEPT:
 *   A natural loop is the set of blocks that reach a back edge without
 *   passing its header, the block that dominates them all. A value threads
 *   through the loop when every edge into each parameter carrying it passes
 *   either that value, defined before the loop, or another parameter that
 *   carries it. SSA values never change, so a Map index whose Map and key
 *   thread through the loop, and whose Map and key nothing inside the loop
 *   uses except to read or to carry them on, finds the same entry on every
 *   iteration of one entry into the loop. A String literal the loop makes
 *   itself is a key with the same bytes on every iteration. Likewise a held
 *   append whose suffix threads through the loop copies the same String;
 *   when every path makes that String from one literal, directly or as a
 *   retained copy, its bytes are known while compiling.
 */
#include "xlir_loop_reads.h"
#include "xlir_map.h"
#include "xlir_string.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include <string.h>

#define LOOP_TOP UINT32_C(0)
#define LOOP_BOTTOM UINT32_MAX

typedef struct {
    const XrLirModule *m;
    XrLirFunction f;
    XrLirFunctionView view;
    uint32_t n;
    uint32_t *succ_first, *succ, *pred_first, *pred;
    uint32_t *rpo, *order, *idom;
    uint32_t *def_block;      /* value -> defining block, zero for formals */
    uint32_t *def_literal;    /* value -> String literal ordinal it was made from, or zero */
    uint32_t *carried;        /* value -> String literal ordinal it carries unchanged, TOP or BOTTOM */
    uint32_t *lattice;        /* value -> threaded value for the current loop */
    uint8_t *bad;             /* value -> used inside the current loop other than to read or carry */
    uint8_t *in_loop;         /* loop ordinal * (n + 1) + block */
    uint32_t *headers, *sizes;
    uint32_t loop_count;
    uint8_t *assigned;        /* flat instruction -> already given a read */
} Loops;

static XrLirInstructionView loop_view(const Loops *c, uint32_t block, uint32_t ordinal) {
    XrLirInstructionView view;
    xr_lir_instruction_view(c->m, (XrLirBlock){c->m, c->f.id, block}, ordinal, &view);
    return view;
}
static XrLirBlockView loop_block(const Loops *c, uint32_t block) {
    XrLirBlockView view;
    xr_lir_block_view(c->m, (XrLirBlock){c->m, c->f.id, block}, &view);
    return view;
}
static void *loop_storage(uint64_t count, size_t size) {
    return count && count <= SIZE_MAX / size ? xr_calloc((size_t)count, size) : NULL;
}
static void loops_free(Loops *c) {
    xr_free(c->succ_first); xr_free(c->succ); xr_free(c->pred_first); xr_free(c->pred);
    xr_free(c->rpo); xr_free(c->order); xr_free(c->idom); xr_free(c->def_block); xr_free(c->def_literal);
    xr_free(c->carried); xr_free(c->lattice);
    xr_free(c->bad); xr_free(c->in_loop); xr_free(c->headers); xr_free(c->sizes); xr_free(c->assigned);
}

static XrLirStatus loop_graph(Loops *c) {
    uint32_t n = c->n;
    size_t edges = 0;
    for (uint32_t b = 1; b <= n; ++b) {
        XrLirBlockView block = loop_block(c, b);
        edges += loop_view(c, b, block.instruction_count - 1).edge_count;
    }
    c->succ_first = loop_storage((uint64_t)n + 2, sizeof(*c->succ_first));
    c->pred_first = loop_storage((uint64_t)n + 2, sizeof(*c->pred_first));
    c->succ = loop_storage(edges + 1, sizeof(*c->succ));
    c->pred = loop_storage(edges + 1, sizeof(*c->pred));
    if (!c->succ_first || !c->pred_first || !c->succ || !c->pred) return XR_LIR_OUT_OF_MEMORY;
    size_t at = 0;
    for (uint32_t b = 1; b <= n; ++b) {
        c->succ_first[b] = (uint32_t)at;
        XrLirBlockView block = loop_block(c, b);
        XrLirInstructionView term = loop_view(c, b, block.instruction_count - 1);
        for (uint32_t e = 0; e < term.edge_count; ++e) {
            c->succ[at++] = term.edges[e].target;
            ++c->pred_first[term.edges[e].target + 1];
        }
    }
    c->succ_first[n + 1] = (uint32_t)at;
    for (uint32_t b = 1; b <= n + 1; ++b) c->pred_first[b] += c->pred_first[b - 1];
    uint32_t *fill = loop_storage((uint64_t)n + 2, sizeof(*fill));
    if (!fill) return XR_LIR_OUT_OF_MEMORY;
    memcpy(fill, c->pred_first, ((size_t)n + 2) * sizeof(*fill));
    for (uint32_t b = 1; b <= n; ++b)
        for (uint32_t s = c->succ_first[b]; s < c->succ_first[b + 1]; ++s) c->pred[fill[c->succ[s]]++] = b;
    xr_free(fill);
    return XR_LIR_OK;
}

/* Reverse postorder from the entry, then dominators by the iterative
 * intersection of predecessors' dominator chains. */
static XrLirStatus loop_dominators(Loops *c) {
    uint32_t n = c->n;
    c->rpo = loop_storage((uint64_t)n + 1, sizeof(*c->rpo));
    c->order = loop_storage((uint64_t)n + 1, sizeof(*c->order));
    c->idom = loop_storage((uint64_t)n + 1, sizeof(*c->idom));
    uint32_t *stack = loop_storage((uint64_t)n + 1, sizeof(*stack));
    uint32_t *next = loop_storage((uint64_t)n + 1, sizeof(*next));
    uint8_t *seen = loop_storage((uint64_t)n + 1, sizeof(*seen));
    XrLirStatus status = c->rpo && c->order && c->idom && stack && next && seen ? XR_LIR_OK : XR_LIR_OUT_OF_MEMORY;
    uint32_t post = 0, depth = 0;
    if (status == XR_LIR_OK) {
        stack[depth++] = c->view.entry; seen[c->view.entry] = 1;
        while (depth) {
            uint32_t b = stack[depth - 1];
            uint32_t s = c->succ_first[b] + next[b];
            if (s < c->succ_first[b + 1]) {
                ++next[b];
                uint32_t t = c->succ[s];
                if (!seen[t]) { seen[t] = 1; stack[depth++] = t; }
                continue;
            }
            --depth;
            c->rpo[post++] = b;
        }
        for (uint32_t i = 0; i < post / 2; ++i) {
            uint32_t swap = c->rpo[i]; c->rpo[i] = c->rpo[post - 1 - i]; c->rpo[post - 1 - i] = swap;
        }
        for (uint32_t i = 0; i < post; ++i) c->order[c->rpo[i]] = i + 1;
        c->idom[c->view.entry] = c->view.entry;
        for (bool changed = true; changed;) {
            changed = false;
            for (uint32_t i = 1; i < post; ++i) {
                uint32_t b = c->rpo[i], chosen = 0;
                for (uint32_t p = c->pred_first[b]; p < c->pred_first[b + 1]; ++p) {
                    uint32_t q = c->pred[p];
                    if (!c->idom[q]) continue;
                    if (!chosen) { chosen = q; continue; }
                    uint32_t x = q, y = chosen;
                    while (x != y) {
                        while (c->order[x] > c->order[y]) x = c->idom[x];
                        while (c->order[y] > c->order[x]) y = c->idom[y];
                    }
                    chosen = x;
                }
                if (chosen && c->idom[b] != chosen) { c->idom[b] = chosen; changed = true; }
            }
        }
    }
    xr_free(stack); xr_free(next); xr_free(seen);
    return status;
}
static bool loop_dominates(const Loops *c, uint32_t a, uint32_t b) {
    if (!c->idom[b]) return false;
    for (;;) {
        if (b == a) return true;
        if (b == c->view.entry) return false;
        b = c->idom[b];
    }
}

/* One natural loop per header: the blocks that reach a back edge into it
 * without passing it. */
static XrLirStatus loop_find(Loops *c) {
    uint32_t n = c->n;
    c->headers = loop_storage((uint64_t)n + 1, sizeof(*c->headers));
    c->sizes = loop_storage((uint64_t)n + 1, sizeof(*c->sizes));
    c->in_loop = loop_storage(((uint64_t)n + 1) * ((uint64_t)n + 1), sizeof(*c->in_loop));
    uint32_t *work = loop_storage((uint64_t)n + 1, sizeof(*work));
    uint32_t *slot = loop_storage((uint64_t)n + 1, sizeof(*slot));
    XrLirStatus status = c->headers && c->sizes && c->in_loop && work && slot ? XR_LIR_OK : XR_LIR_OUT_OF_MEMORY;
    for (uint32_t u = 1; status == XR_LIR_OK && u <= n; ++u) {
        if (!c->idom[u]) continue;
        for (uint32_t s = c->succ_first[u]; s < c->succ_first[u + 1]; ++s) {
            uint32_t h = c->succ[s];
            if (!loop_dominates(c, h, u)) continue;
            if (!slot[h]) { slot[h] = ++c->loop_count; c->headers[c->loop_count - 1] = h; }
            uint8_t *inside = c->in_loop + (size_t)(slot[h] - 1) * (n + 1);
            if (!inside[h]) { inside[h] = 1; ++c->sizes[slot[h] - 1]; }
            size_t pending = 0;
            if (!inside[u]) { inside[u] = 1; ++c->sizes[slot[h] - 1]; work[pending++] = u; }
            while (pending) {
                uint32_t b = work[--pending];
                for (uint32_t p = c->pred_first[b]; p < c->pred_first[b + 1]; ++p) {
                    uint32_t q = c->pred[p];
                    if (inside[q] || !c->idom[q]) continue;
                    inside[q] = 1; ++c->sizes[slot[h] - 1]; work[pending++] = q;
                }
            }
        }
    }
    xr_free(work); xr_free(slot);
    return status;
}

/* A String literal made inside the loop has the same bytes on every
 * iteration; its class names the literal rather than a value. */
#define LOOP_LITERAL UINT32_C(0x80000000)
static uint32_t loop_class(const Loops *c, const uint8_t *inside, uint32_t value) {
    if (!value || value > c->view.value_count) return LOOP_BOTTOM;
    if (!inside[c->def_block[value]]) return value;
    if (c->lattice[value] == LOOP_BOTTOM && c->def_literal[value]) return LOOP_LITERAL | c->def_literal[value];
    return c->lattice[value];
}
static bool loop_value_class(uint32_t cls) {
    return cls != LOOP_TOP && cls != LOOP_BOTTOM && !(cls & LOOP_LITERAL);
}
static uint32_t loop_meet(uint32_t a, uint32_t b) {
    if (a == LOOP_TOP) return b;
    if (b == LOOP_TOP) return a;
    return a == b ? a : LOOP_BOTTOM;
}
static uint32_t loop_map_role(const Loops *c, const XrLirInstructionView *v) {
    XrLirIntrinsic entry;
    return v->op == XR_LIR_CALL_INTRINSIC && xr_lir_intrinsic_view(c->m, v->intrinsic, &entry) == XR_LIR_OK &&
        xr_lir_map_intrinsic_valid(c->m, &entry) ? entry.operation : 0;
}
/* Reading the Map or the key, or carrying it to a parameter that carries
 * the same value, leaves it as it was. */
static bool loop_use_reads(const Loops *c, const XrLirInstructionView *v, uint32_t operand) {
    uint32_t role = loop_map_role(c, v);
    if (role && xr_lir_map_reads_key(role) && operand < 2) return true;
    if (role == XR_LIR_MAP_OP_LEN && !operand) return true;
    if (v->op == XR_LIR_STRING_HELD_APPEND && operand == 1) return true;
    return xr_lir_string_read_operand(c->m, v, operand);
}

/* Threaded values and their uses for one loop, then its reads. */
static void loop_reads_in(Loops *c, uint32_t loop, XrLirLoopReads *out, const size_t *first, uint32_t *pending_reads) {
    uint32_t n = c->n;
    const uint8_t *inside = c->in_loop + (size_t)loop * (n + 1);
    uint32_t values = c->view.value_count;
    /* Every edge entering the loop is a plain or conditional branch, which a
     * backend emits through its ordinary edge path. */
    uint32_t header = c->headers[loop];
    for (uint32_t p = c->pred_first[header]; p < c->pred_first[header + 1]; ++p) {
        uint32_t from = c->pred[p];
        if (inside[from]) continue;
        XrLirBlockView block = loop_block(c, from);
        XrLirOp op = loop_view(c, from, block.instruction_count - 1).op;
        if (op != XR_LIR_BR && op != XR_LIR_CONDBR) return;
    }
    for (uint32_t v = 1; v <= values; ++v) {
        c->lattice[v] = LOOP_BOTTOM;
        c->bad[v] = 0;
    }
    for (uint32_t b = 1; b <= n; ++b) {
        if (!inside[b]) continue;
        XrLirBlockView block = loop_block(c, b);
        for (uint32_t p = 0; p < block.parameter_count; ++p) c->lattice[block.parameters[p]] = LOOP_TOP;
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 1; b <= n; ++b) {
            if (!c->idom[b]) continue;
            XrLirBlockView block = loop_block(c, b);
            XrLirInstructionView term = loop_view(c, b, block.instruction_count - 1);
            for (uint32_t e = 0; e < term.edge_count; ++e) {
                uint32_t target = term.edges[e].target;
                if (!inside[target]) continue;
                XrLirBlockView into = loop_block(c, target);
                uint32_t offset = xr_lir_edge_parameter_offset(&term, e);
                for (uint32_t p = 0; p < offset && p < into.parameter_count; ++p)
                    if (c->lattice[into.parameters[p]] != LOOP_BOTTOM) {
                        c->lattice[into.parameters[p]] = LOOP_BOTTOM; changed = true;
                    }
                for (uint32_t a = 0; a < term.edges[e].argument_count && a + offset < into.parameter_count; ++a) {
                    uint32_t parameter = into.parameters[a + offset];
                    uint32_t met = loop_meet(c->lattice[parameter], loop_class(c, inside, term.edges[e].arguments[a]));
                    if (met != c->lattice[parameter]) { c->lattice[parameter] = met; changed = true; }
                }
            }
        }
    }
    for (uint32_t b = 1; b <= n; ++b) {
        if (!inside[b]) continue;
        XrLirBlockView block = loop_block(c, b);
        for (uint32_t i = 0; i < block.instruction_count; ++i) {
            XrLirInstructionView v = loop_view(c, b, i);
            for (uint32_t a = 0; a < v.operand_count; ++a) {
                uint32_t cls = loop_class(c, inside, v.operands[a]);
                if (loop_value_class(cls) && !loop_use_reads(c, &v, a)) c->bad[cls] = 1;
            }
            for (uint32_t e = 0; e < v.edge_count; ++e) {
                XrLirBlockView into = loop_block(c, v.edges[e].target);
                uint32_t offset = xr_lir_edge_parameter_offset(&v, e);
                for (uint32_t a = 0; a < v.edges[e].argument_count; ++a) {
                    uint32_t cls = loop_class(c, inside, v.edges[e].arguments[a]);
                    if (!loop_value_class(cls)) continue;
                    /* Leaving the loop ends what it read; a later entry starts anew. */
                    bool carried = !inside[v.edges[e].target] || (a + offset < into.parameter_count &&
                        c->lattice[into.parameters[a + offset]] == cls);
                    if (!carried) c->bad[cls] = 1;
                }
            }
        }
    }
    for (uint32_t b = 1; b <= n; ++b) {
        if (!inside[b]) continue;
        XrLirBlockView block = loop_block(c, b);
        for (uint32_t i = 0; i + 1 < block.instruction_count; ++i) {
            XrLirInstructionView v = loop_view(c, b, i);
            if (c->assigned[first[b] + i]) continue;
            if (v.op == XR_LIR_STRING_HELD_APPEND && v.operand_count == 2) {
                uint32_t suffix = loop_class(c, inside, v.operands[1]);
                if (!loop_value_class(suffix) || c->bad[suffix]) continue;
                c->assigned[first[b] + i] = 1;
                uint32_t read = (*pending_reads)++;
                out->read[first[b] + i] = read + 1;
                out->loop[read] = loop;
                out->kind[read] = XR_LIR_LOOP_READ_APPEND_SUFFIX;
                out->source[read] = suffix;
                uint32_t carried = c->carried[suffix];
                out->literal[read] = carried != LOOP_TOP && carried != LOOP_BOTTOM ? carried : 0;
                continue;
            }
            if (loop_map_role(c, &v) != XR_LIR_MAP_OP_INDEX || v.type != XR_LIR_I64 || v.operand_count != 2) continue;
            uint32_t map = loop_class(c, inside, v.operands[0]), key = loop_class(c, inside, v.operands[1]);
            if (!loop_value_class(map) || c->bad[map] || key == LOOP_TOP || key == LOOP_BOTTOM ||
                (loop_value_class(key) && c->bad[key])) continue;
            c->assigned[first[b] + i] = 1;
            uint32_t read = (*pending_reads)++;
            out->read[first[b] + i] = read + 1;
            out->loop[read] = loop;
            out->kind[read] = XR_LIR_LOOP_READ_MAP_INDEX;
        }
    }
}

/* The String literal each value carries unchanged: a literal itself, a
 * retained copy of one, or a block parameter that every reachable edge into
 * its block passes the same literal. Parameters and copies start unknown, so
 * one carried around a loop keeps the literal that enters it. */
static void loop_carried(Loops *c) {
    uint32_t values = c->view.value_count;
    for (uint32_t v = 1; v <= values; ++v) c->carried[v] = c->def_literal[v] ? c->def_literal[v] : LOOP_BOTTOM;
    for (uint32_t b = 1; b <= c->n; ++b) {
        if (!c->idom[b]) continue;
        XrLirBlockView block = loop_block(c, b);
        for (uint32_t p = 0; p < block.parameter_count && b != c->view.entry; ++p)
            c->carried[block.parameters[p]] = LOOP_TOP;
        for (uint32_t i = 0; i < block.instruction_count; ++i) {
            XrLirInstructionView v = loop_view(c, b, i);
            if (v.op == XR_LIR_STRING_RETAIN && v.result && v.result <= values) c->carried[v.result] = LOOP_TOP;
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 1; b <= c->n; ++b) {
            if (!c->idom[b]) continue;
            XrLirBlockView block = loop_block(c, b);
            for (uint32_t i = 0; i < block.instruction_count; ++i) {
                XrLirInstructionView v = loop_view(c, b, i);
                if (v.op == XR_LIR_STRING_RETAIN && v.result && v.result <= values && v.operand_count == 1) {
                    uint32_t from = v.operands[0] && v.operands[0] <= values ? c->carried[v.operands[0]] : LOOP_BOTTOM;
                    if (from != c->carried[v.result]) { c->carried[v.result] = from; changed = true; }
                }
                for (uint32_t e = 0; e < v.edge_count; ++e) {
                    if (v.edges[e].target == c->view.entry) continue;
                    XrLirBlockView into = loop_block(c, v.edges[e].target);
                    uint32_t offset = xr_lir_edge_parameter_offset(&v, e);
                    for (uint32_t p = 0; p < into.parameter_count; ++p) {
                        uint32_t parameter = into.parameters[p], argument = p >= offset &&
                            p - offset < v.edges[e].argument_count ? v.edges[e].arguments[p - offset] : 0;
                        uint32_t met = loop_meet(c->carried[parameter], argument && argument <= values ?
                            c->carried[argument] : LOOP_BOTTOM);
                        if (met != c->carried[parameter]) { c->carried[parameter] = met; changed = true; }
                    }
                }
            }
        }
    }
}

XR_FUNC XrLirStatus xr_lir_loop_reads(const XrLirModule *module, XrLirFunction function, XrLirLoopReads *out) {
    if (!module || !out || out->first || out->read) return XR_LIR_INVALID_ARGUMENT;
    Loops c = {.m = module, .f = function};
    xr_lir_function_view(module, function, &c.view);
    c.n = c.view.block_count;
    if (!c.n || !c.view.entry) return XR_LIR_OK;
    XrLirStatus status = loop_graph(&c);
    if (status == XR_LIR_OK) status = loop_dominators(&c);
    if (status == XR_LIR_OK) status = loop_find(&c);
    if (status != XR_LIR_OK || !c.loop_count) { loops_free(&c); return status; }
    uint64_t values = (uint64_t)c.view.value_count + 1;
    c.def_block = loop_storage(values, sizeof(*c.def_block));
    c.def_literal = loop_storage(values, sizeof(*c.def_literal));
    c.carried = loop_storage(values, sizeof(*c.carried));
    c.lattice = loop_storage(values, sizeof(*c.lattice));
    c.bad = loop_storage(values, sizeof(*c.bad));
    out->first = loop_storage((uint64_t)c.n + 2, sizeof(*out->first));
    if (!c.def_block || !c.def_literal || !c.carried || !c.lattice || !c.bad || !out->first) {
        loops_free(&c); return XR_LIR_OUT_OF_MEMORY;
    }
    size_t total = 0;
    for (uint32_t b = 1; b <= c.n; ++b) {
        out->first[b] = total;
        XrLirBlockView block = loop_block(&c, b);
        for (uint32_t p = 0; p < block.parameter_count; ++p) c.def_block[block.parameters[p]] = b;
        for (uint32_t i = 0; i < block.instruction_count; ++i) {
            XrLirInstructionView v = loop_view(&c, b, i);
            if (v.result && v.result <= c.view.value_count) {
                c.def_block[v.result] = b;
                if (v.op == XR_LIR_STRING_LITERAL && v.bits && v.bits < LOOP_LITERAL)
                    c.def_literal[v.result] = (uint32_t)v.bits;
            }
        }
        total += block.instruction_count;
    }
    loop_carried(&c);
    out->read = loop_storage(total + 1, sizeof(*out->read));
    out->loop = loop_storage(total + 1, sizeof(*out->loop));
    out->kind = loop_storage(total + 1, sizeof(*out->kind));
    out->source = loop_storage(total + 1, sizeof(*out->source));
    out->literal = loop_storage(total + 1, sizeof(*out->literal));
    out->header = loop_storage(c.loop_count, sizeof(*out->header));
    out->inside = loop_storage((uint64_t)c.loop_count * ((uint64_t)c.n + 1), sizeof(*out->inside));
    c.assigned = loop_storage(total + 1, sizeof(*c.assigned));
    if (!out->read || !out->loop || !out->kind || !out->source || !out->literal || !out->header || !out->inside ||
        !c.assigned) {
        loops_free(&c); return XR_LIR_OUT_OF_MEMORY;
    }
    out->block_count = c.n;
    out->loop_count = c.loop_count;
    memcpy(out->header, c.headers, (size_t)c.loop_count * sizeof(*out->header));
    memcpy(out->inside, c.in_loop, (size_t)c.loop_count * ((size_t)c.n + 1));
    /* Innermost loops first: a read keeps the smallest loop it repeats in. */
    for (uint32_t done = 0; done < c.loop_count; ++done) {
        uint32_t smallest = UINT32_MAX, pick = 0;
        for (uint32_t l = 0; l < c.loop_count; ++l)
            if (c.sizes[l] && c.sizes[l] < smallest) { smallest = c.sizes[l]; pick = l; }
        if (smallest == UINT32_MAX) break;
        uint32_t count = out->count;
        loop_reads_in(&c, pick, out, out->first, &count);
        out->count = count;
        c.sizes[pick] = 0;
    }
    loops_free(&c);
    return XR_LIR_OK;
}
XR_FUNC void xr_lir_loop_reads_free(XrLirLoopReads *reads) {
    if (!reads) return;
    xr_free(reads->first); xr_free(reads->read); xr_free(reads->loop); xr_free(reads->kind); xr_free(reads->source);
    xr_free(reads->literal);
    xr_free(reads->header); xr_free(reads->inside);
    *reads = (XrLirLoopReads){0};
}
