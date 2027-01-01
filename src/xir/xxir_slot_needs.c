/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_slot_needs.c - Which slots of the script each function uses
 */
#include "xxir_slot_needs.h"
#include "xxir_defaults_internal.h"
#include "../base/xchecks.h"

/* The next place in the same list that names a function. */
typedef struct SlotNamed {
    uint32_t caller, next;
} SlotNamed;

XR_FUNC void xr_xir_slot_needs_free(XrXirSlotNeeds *needs) {
    xr_compile_resources_free(needs->bits);
    *needs = (XrXirSlotNeeds){0};
}

/* Hands the needs of each function on to those that name it. */
static XrXirStatus slot_needs_spread(const XrXirCompileContext *context, uint32_t count, const uint32_t *first,
    const SlotNamed *named, const XrXirSlotNeeds *needs) {
    XrXirStatus status = XR_XIR_OK;
    uint32_t *queue = xir_compile_calloc(context, count, sizeof(*queue), &status), queued = count;
    bool *waiting = status == XR_XIR_OK ? xir_compile_calloc(context, count, sizeof(*waiting), &status) : NULL;
    for (uint32_t f = 0; status == XR_XIR_OK && f < count; ++f) {
        queue[f] = f;
        waiting[f] = true;
    }
    while (status == XR_XIR_OK && queued) {
        const uint32_t f = queue[--queued], *from = xr_xir_slot_needs_of(needs, f);
        waiting[f] = false;
        for (uint32_t n = first[f]; n != UINT32_MAX; n = named[n].next) {
            const uint32_t caller = named[n].caller;
            uint32_t *to = xr_xir_slot_needs_of(needs, caller), added = 0;
            for (uint32_t w = 0; w < needs->words; ++w) {
                added |= from[w] & ~to[w];
                to[w] |= from[w];
            }
            if (!added || waiting[caller]) continue;
            waiting[caller] = true;
            queue[queued++] = caller;
        }
    }
    xr_compile_resources_free(queue);
    xr_compile_resources_free(waiting);
    return status;
}

XR_FUNC XrXirStatus xr_xir_compile_slot_needs(const XrXirCompileContext *context, const XrXirModule *module,
    const bool *wanted, XrXirSlotNeeds *output) {
    const XrXirDeclarations *d = module->declarations;
    const uint32_t count = module->function_count;
    XrXirSlotNeeds needs = {.words = d->slot_count / 32 + 1};
    SlotNamed *named = NULL;
    uint32_t total = 0;
    XrXirStatus status = count > SIZE_MAX / needs.words ? XR_XIR_BUDGET : XR_XIR_OK;
    uint32_t *first = status == XR_XIR_OK ? xir_compile_calloc(context, count, sizeof(*first), &status) : NULL;
    if (status == XR_XIR_OK) needs.bits = xir_compile_calloc(context, (size_t)count * needs.words, sizeof(*needs.bits), &status);
    for (uint32_t pass = 0; status == XR_XIR_OK && pass < 2; ++pass) {
        if (pass && total) named = xir_compile_calloc(context, total, sizeof(*named), &status);
        total = 0;
        for (uint32_t f = 0; status == XR_XIR_OK && f < count; ++f) {
            if (!pass) first[f] = UINT32_MAX;
            if (d->functions[f].module != d->root_module) continue;
            for (uint32_t i = 0; i < module->functions[f].instruction_count; ++i) {
                const XrXirInstruction *op = &module->functions[f].instructions[i];
                if (op->op == XR_XIR_SLOT_PLACE && wanted[op->immediate])
                    xr_xir_slot_needs_of(&needs, f)[op->immediate / 32] |= UINT32_C(1) << (op->immediate % 32);
                const uint32_t target = xr_xir_op_function(module, op);
                if (target == UINT32_MAX) continue;
                if (pass) {
                    named[total] = (SlotNamed){f, first[target]};
                    first[target] = total;
                }
                ++total;
            }
        }
    }
    if (status == XR_XIR_OK) status = slot_needs_spread(context, count, first, named, &needs);
    xr_compile_resources_free(named);
    xr_compile_resources_free(first);
    if (status == XR_XIR_OK) *output = needs;
    else xr_xir_slot_needs_free(&needs);
    return status;
}
