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
 * In bounds: a held element read or write, or an element read of a plain
 * Array value, whose index is proven non-negative and below a length of the
 * same view or value that a branch on the way to it compared against that
 * index. A held view's length never shrinks, so a length read earlier still
 * bounds the index. A plain Array value never changes while it is live: an
 * instruction result owns a reference and a parameter borrows its caller's
 * live one, while a Cell or module binding writes in place only through the
 * one reference left. Calls between the length and the read cannot change it.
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
 * shared-owner test.
 *
 * The check moves out to an enclosing loop when that loop could take the
 * same fact for its header, keeps the view held, and reaches the inner
 * loop's one entering edge from its header through blocks that only
 * compute, without branching, while every branch the check evaluates
 * inside it comes out the same on each of its iterations. The check then
 * evaluates the enclosing header, those blocks and each inner header in
 * turn: when all enter, the first iteration reaches the writes, and when
 * one does not, no iteration ever does. The enclosing loop then holds no
 * runtime call at all for a C compiler to reason about. */
typedef enum XrLirHeldFact {
    XR_LIR_HELD_IN_BOUNDS = 1,
    XR_LIR_HELD_UNSHARED = 2  /* a held set or push whose owner a loop entry made unshared */
} XrLirHeldFact;
typedef struct XrLirHeldFacts {
    uint32_t block_count;
    size_t *first;           /* flat offset of each one-based block's instructions */
    uint8_t *facts;          /* flat instruction -> XrLirHeldFact bits */
    uint32_t *entry_first;   /* block -> [entry_first[b], entry_first[b + 1]) in entry_view and entry_step */
    uint32_t *entry_view;    /* held parameter of a loop header to make unshared on entry */
    uint32_t *entry_step;    /* entry -> [entry_step[e], entry_step[e + 1]) in step_block and step_edge */
    uint32_t *step_block;    /* blocks the check evaluates after the header, each entered from the one before */
    uint8_t *step_edge;      /* the edge of each such block's terminator that leads on to the next */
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
/* How many entry checks the edge from one block to another carries:
 * nonzero only for an edge entering a loop with that fact. */
static inline uint32_t xr_lir_held_entry_count(const XrLirHeldFacts *facts, uint32_t from, uint32_t to) {
    if (!facts->entry_first || !to || to > facts->block_count || xr_lir_cfg_dominates(&facts->cfg, to, from)) return 0;
    return facts->entry_first[to + 1] - facts->entry_first[to];
}
#endif // XLIR_HELD_FACTS_H
