/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_cfg.c - Successors, predecessors and dominators of one function
 *
 * KEY CONCEPT:
 *   Edges come from each block's terminator. Dominators are the iterative
 *   intersection of the predecessors' dominator chains in reverse postorder,
 *   which settles in a few passes on reducible graphs.
 */
#include "xlir_cfg.h"
#include "base/xmalloc.h"
#include <string.h>

static void *cfg_storage(uint64_t count, size_t size) {
    return count && count <= SIZE_MAX / size ? xr_calloc((size_t)count, size) : NULL;
}
static XrLirInstructionView cfg_terminator(const XrLirModule *m, XrLirFunction f, uint32_t block) {
    XrLirBlockView view;
    xr_lir_block_view(m, (XrLirBlock){m, f.id, block}, &view);
    XrLirInstructionView term;
    xr_lir_instruction_view(m, (XrLirBlock){m, f.id, block}, view.instruction_count - 1, &term);
    return term;
}

static XrLirStatus cfg_edges(const XrLirModule *m, XrLirFunction f, XrLirCfg *g) {
    uint32_t n = g->block_count;
    size_t edges = 0;
    for (uint32_t b = 1; b <= n; ++b) edges += cfg_terminator(m, f, b).edge_count;
    g->succ_first = cfg_storage((uint64_t)n + 2, sizeof(*g->succ_first));
    g->pred_first = cfg_storage((uint64_t)n + 2, sizeof(*g->pred_first));
    g->succ = cfg_storage(edges + 1, sizeof(*g->succ));
    g->pred = cfg_storage(edges + 1, sizeof(*g->pred));
    if (!g->succ_first || !g->pred_first || !g->succ || !g->pred) return XR_LIR_OUT_OF_MEMORY;
    size_t at = 0;
    for (uint32_t b = 1; b <= n; ++b) {
        g->succ_first[b] = (uint32_t)at;
        XrLirInstructionView term = cfg_terminator(m, f, b);
        for (uint32_t e = 0; e < term.edge_count; ++e) {
            g->succ[at++] = term.edges[e].target;
            ++g->pred_first[term.edges[e].target + 1];
        }
    }
    g->succ_first[n + 1] = (uint32_t)at;
    for (uint32_t b = 1; b <= n + 1; ++b) g->pred_first[b] += g->pred_first[b - 1];
    uint32_t *fill = cfg_storage((uint64_t)n + 2, sizeof(*fill));
    if (!fill) return XR_LIR_OUT_OF_MEMORY;
    memcpy(fill, g->pred_first, ((size_t)n + 2) * sizeof(*fill));
    for (uint32_t b = 1; b <= n; ++b)
        for (uint32_t s = g->succ_first[b]; s < g->succ_first[b + 1]; ++s) g->pred[fill[g->succ[s]]++] = b;
    xr_free(fill);
    return XR_LIR_OK;
}

static XrLirStatus cfg_dominators(XrLirCfg *g) {
    uint32_t n = g->block_count;
    g->rpo = cfg_storage((uint64_t)n + 1, sizeof(*g->rpo));
    g->order = cfg_storage((uint64_t)n + 1, sizeof(*g->order));
    g->idom = cfg_storage((uint64_t)n + 1, sizeof(*g->idom));
    uint32_t *stack = cfg_storage((uint64_t)n + 1, sizeof(*stack));
    uint32_t *next = cfg_storage((uint64_t)n + 1, sizeof(*next));
    uint8_t *seen = cfg_storage((uint64_t)n + 1, sizeof(*seen));
    XrLirStatus status = g->rpo && g->order && g->idom && stack && next && seen ? XR_LIR_OK : XR_LIR_OUT_OF_MEMORY;
    uint32_t post = 0, depth = 0;
    if (status == XR_LIR_OK) {
        stack[depth++] = g->entry; seen[g->entry] = 1;
        while (depth) {
            uint32_t b = stack[depth - 1];
            uint32_t s = g->succ_first[b] + next[b];
            if (s < g->succ_first[b + 1]) {
                ++next[b];
                uint32_t t = g->succ[s];
                if (!seen[t]) { seen[t] = 1; stack[depth++] = t; }
                continue;
            }
            --depth;
            g->rpo[post++] = b;
        }
        for (uint32_t i = 0; i < post / 2; ++i) {
            uint32_t swap = g->rpo[i]; g->rpo[i] = g->rpo[post - 1 - i]; g->rpo[post - 1 - i] = swap;
        }
        for (uint32_t i = 0; i < post; ++i) g->order[g->rpo[i]] = i + 1;
        g->reachable = post;
        g->idom[g->entry] = g->entry;
        for (bool changed = true; changed;) {
            changed = false;
            for (uint32_t i = 1; i < post; ++i) {
                uint32_t b = g->rpo[i], chosen = 0;
                for (uint32_t p = g->pred_first[b]; p < g->pred_first[b + 1]; ++p) {
                    uint32_t q = g->pred[p];
                    if (!g->idom[q]) continue;
                    if (!chosen) { chosen = q; continue; }
                    uint32_t x = q, y = chosen;
                    while (x != y) {
                        while (g->order[x] > g->order[y]) x = g->idom[x];
                        while (g->order[y] > g->order[x]) y = g->idom[y];
                    }
                    chosen = x;
                }
                if (chosen && g->idom[b] != chosen) { g->idom[b] = chosen; changed = true; }
            }
        }
    }
    xr_free(stack); xr_free(next); xr_free(seen);
    return status;
}

XR_FUNC XrLirStatus xr_lir_cfg_build(const XrLirModule *module, XrLirFunction function, XrLirCfg *g) {
    if (!module || !g || g->succ_first) return XR_LIR_INVALID_ARGUMENT;
    XrLirFunctionView view;
    xr_lir_function_view(module, function, &view);
    if (!view.block_count || !view.entry) return XR_LIR_INVALID_ARGUMENT;
    g->block_count = view.block_count;
    g->entry = view.entry;
    XrLirStatus status = cfg_edges(module, function, g);
    return status == XR_LIR_OK ? cfg_dominators(g) : status;
}
XR_FUNC void xr_lir_cfg_free(XrLirCfg *g) {
    if (!g) return;
    xr_free(g->succ_first); xr_free(g->succ); xr_free(g->pred_first); xr_free(g->pred);
    xr_free(g->rpo); xr_free(g->order); xr_free(g->idom);
    *g = (XrLirCfg){0};
}
