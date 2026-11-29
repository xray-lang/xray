/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_held_facts.h - Held Array accesses proven in bounds
 */
#ifndef XLIR_HELD_FACTS_H
#define XLIR_HELD_FACTS_H
#include "xlir.h"

/* Held element reads and writes of one function that need no bounds check,
 * which a backend may use or ignore. An access is in bounds when its index
 * is proven non-negative and below a length of the same view that a branch
 * on the way to it compared against that index. A held view's length never
 * shrinks, so a length read earlier still bounds the index. */
typedef struct XrLirHeldFacts {
    uint32_t block_count;
    size_t *first;        /* flat offset of each one-based block's instructions */
    uint8_t *in_bounds;   /* flat instruction -> held get or set proven in bounds */
} XrLirHeldFacts;

/* Analyse one defined function of a verified module. Output starts zeroed;
 * free it with xr_lir_held_facts_free even after a failure. */
XR_FUNC XrLirStatus xr_lir_held_facts(const XrLirModule *, XrLirFunction, XrLirHeldFacts *);
XR_FUNC void xr_lir_held_facts_free(XrLirHeldFacts *);

static inline bool xr_lir_held_in_bounds(const XrLirHeldFacts *facts, uint32_t block, uint32_t ordinal) {
    return facts->in_bounds && block && block <= facts->block_count && facts->in_bounds[facts->first[block] + ordinal];
}
#endif // XLIR_HELD_FACTS_H
