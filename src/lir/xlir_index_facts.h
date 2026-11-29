/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_index_facts.h - Index accesses proven in bounds and additions that cannot wrap
 */
#ifndef XLIR_INDEX_FACTS_H
#define XLIR_INDEX_FACTS_H
#include "xlir.h"

/* Two facts about the instructions of one function, which a backend may use
 * or ignore. A held element read or write is in bounds when its index is
 * proven non-negative and below a length of the same view that a branch on
 * the way to it compared against that index; a held view's length never
 * shrinks, so a length read earlier still bounds the index. An i64 addition
 * cannot wrap when it adds zero, or adds one to a value that a branch on the
 * way to it found below another i64. */
typedef enum XrLirIndexFact {
    XR_LIR_INDEX_IN_BOUNDS = 1,
    XR_LIR_INDEX_NO_WRAP = 2
} XrLirIndexFact;
typedef struct XrLirIndexFacts {
    uint32_t block_count;
    size_t *first;        /* flat offset of each one-based block's instructions */
    uint8_t *facts;       /* flat instruction -> XrLirIndexFact bits */
} XrLirIndexFacts;

/* Analyse one defined function of a verified module. Output starts zeroed;
 * free it with xr_lir_index_facts_free even after a failure. */
XR_FUNC XrLirStatus xr_lir_index_facts(const XrLirModule *, XrLirFunction, XrLirIndexFacts *);
XR_FUNC void xr_lir_index_facts_free(XrLirIndexFacts *);

static inline bool xr_lir_index_fact(const XrLirIndexFacts *facts, uint32_t block, uint32_t ordinal,
    XrLirIndexFact fact) {
    return facts->facts && block && block <= facts->block_count && (facts->facts[facts->first[block] + ordinal] & fact);
}
#endif // XLIR_INDEX_FACTS_H
