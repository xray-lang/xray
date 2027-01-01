/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_slot_needs.h - Which slots of the script each function uses
 *
 * KEY CONCEPT:
 *   A function that names another one can run it, so it needs what that one
 *   uses. No other module can name a function of the script.
 */
#ifndef XXIR_SLOT_NEEDS_H
#define XXIR_SLOT_NEEDS_H
#include "xxir.h"
#include "../types/xcompile_memory.h"
#include <string.h>

typedef struct XrXirSlotNeeds {
    uint32_t *bits; /* By function: one bit for each slot of the module. */
    uint32_t words;
} XrXirSlotNeeds;

/* WANTED tells for each slot whether it counts. */
XR_FUNC XrXirStatus xr_xir_compile_slot_needs(const XrXirCompileContext *context, const XrXirModule *module,
    const bool *wanted, XrXirSlotNeeds *output);
XR_FUNC void xr_xir_slot_needs_free(XrXirSlotNeeds *needs);

static inline uint32_t *xr_xir_slot_needs_of(const XrXirSlotNeeds *needs, uint32_t function) {
    return &needs->bits[(size_t)function * needs->words];
}
static inline bool xr_xir_slot_needed(const XrXirSlotNeeds *needs, uint32_t function, uint32_t slot) {
    return xr_xir_slot_needs_of(needs, function)[slot / 32] >> (slot % 32) & 1;
}
static inline bool xr_xir_slot_needs_same(const XrXirSlotNeeds *needs, uint32_t left, uint32_t right) {
    return !memcmp(xr_xir_slot_needs_of(needs, left), xr_xir_slot_needs_of(needs, right), needs->words * sizeof(*needs->bits));
}

#endif // XXIR_SLOT_NEEDS_H
