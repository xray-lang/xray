/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_held_facts.h - What a backend may assume about held Array operations
 */
#ifndef XLIR_HELD_FACTS_H
#define XLIR_HELD_FACTS_H
#include "xlir_cfg.h"

/* Facts about the held Arrays of one function, each optional for a backend
 * to use.
 *
 * In bounds: a held element read or write whose index is proven
 * non-negative and below a length of the same view that a branch on the way
 * to it compared against that index. A held view's length never shrinks, so
 * a length read earlier still bounds the index.
 *
 * Unshared on loop entry: a natural loop whose only exit is the branch in
 * its header, whose header computes nothing but integers, comparisons and
 * held lengths, and which writes a held parameter of that header on every
 * iteration, since the block of one such write dominates every back edge.
 * A backend may make that parameter's owner unshared on each edge entering
 * the loop when the header's branch, evaluated there, enters the body: the
 * body then runs only after that check, a held view has no other aliases,
 * and a zero-trip loop copies nothing, just as a first write would. Every
 * write and push to the same view inside the loop may then skip the
 * shared-owner test. */
typedef enum XrLirHeldFact {
    XR_LIR_HELD_IN_BOUNDS = 1,
    XR_LIR_HELD_UNSHARED = 2  /* a held set or push whose owner a loop entry made unshared */
} XrLirHeldFact;
typedef struct XrLirHeldFacts {
    uint32_t block_count;
    size_t *first;           /* flat offset of each one-based block's instructions */
    uint8_t *facts;          /* flat instruction -> XrLirHeldFact bits */
    uint32_t *entry_first;   /* block -> [entry_first[b], entry_first[b + 1]) in entry_view */
    uint32_t *entry_view;    /* held parameters of a loop header to make unshared on entry */
    uint8_t *entry_body;     /* loop header -> which edge of its branch enters the body */
    XrLirCfg cfg;            /* dominators, to tell entering edges from back edges */
} XrLirHeldFacts;

/* Analyse one defined function of a verified module. Output starts zeroed;
 * free it with xr_lir_held_facts_free even after a failure. */
XR_FUNC XrLirStatus xr_lir_held_facts(const XrLirModule *, XrLirFunction, XrLirHeldFacts *);
XR_FUNC void xr_lir_held_facts_free(XrLirHeldFacts *);

static inline bool xr_lir_held_fact(const XrLirHeldFacts *facts, uint32_t block, uint32_t ordinal, XrLirHeldFact fact) {
    return facts->facts && block && block <= facts->block_count && (facts->facts[facts->first[block] + ordinal] & fact);
}
/* How many held parameters the edge from one block to another must make
 * unshared: nonzero only for an edge entering a loop with that fact. */
static inline uint32_t xr_lir_held_entry_count(const XrLirHeldFacts *facts, uint32_t from, uint32_t to) {
    if (!facts->entry_first || !to || to > facts->block_count || xr_lir_cfg_dominates(&facts->cfg, to, from)) return 0;
    return facts->entry_first[to + 1] - facts->entry_first[to];
}
#endif // XLIR_HELD_FACTS_H
