/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_cfg.h - Successors, predecessors and dominators of one function
 */
#ifndef XLIR_CFG_H
#define XLIR_CFG_H
#include "xlir.h"

/* Blocks are one-based. A block's successors follow its terminator's edge
 * order; its predecessors repeat a block once per edge from it. Reverse
 * postorder and dominators cover the blocks reachable from the entry; an
 * unreachable block has no immediate dominator. */
typedef struct XrLirCfg {
    uint32_t block_count, entry, reachable;
    uint32_t *succ_first, *succ;  /* block -> [succ_first[b], succ_first[b + 1]) in succ */
    uint32_t *pred_first, *pred;  /* block -> [pred_first[b], pred_first[b + 1]) in pred */
    uint32_t *rpo;                /* reachable blocks in reverse postorder */
    uint32_t *order;              /* block -> one-based position in rpo, zero when unreachable */
    uint32_t *idom;               /* block -> immediate dominator, the entry for itself, zero when unreachable */
} XrLirCfg;

/* Build the graph of one defined function of a readable module. Output
 * starts zeroed; free it with xr_lir_cfg_free even after a failure. */
XR_FUNC XrLirStatus xr_lir_cfg_build(const XrLirModule *, XrLirFunction, XrLirCfg *);
XR_FUNC void xr_lir_cfg_free(XrLirCfg *);

/* Whether every path from the entry to b passes a; a block dominates itself.
 * Nothing dominates an unreachable block. */
static inline bool xr_lir_cfg_dominates(const XrLirCfg *g, uint32_t a, uint32_t b) {
    if (!b || b > g->block_count || !g->idom[b]) return false;
    for (;;) {
        if (b == a) return true;
        if (b == g->entry) return false;
        b = g->idom[b];
    }
}
#endif // XLIR_CFG_H
