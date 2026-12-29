/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_call_requirements.h - Propagate a physical requirement to its callers
 */
#ifndef XXIR_CALL_REQUIREMENTS_H
#define XXIR_CALL_REQUIREMENTS_H
#include "../base/xchecks.h"
#include <stddef.h>
#include <stdint.h>

typedef struct XirCallUse { size_t caller, next; } XirCallUse;

/* A function can require module storage, a formal can take an owner and
 * an iterator can need a waiting frame. Each reaches its callers just once.
 * QUEUE holds COUNT indices and does not overlap the input or output. */
static inline void xir_require_callers(size_t count, const size_t *heads, const XirCallUse *calls,
    uint8_t *states, uint8_t required, size_t *queue) {
    size_t queued = 0;
    for (size_t i = 0; i < count; ++i)
        if (states[i] == required) queue[queued++] = i;
    for (size_t cursor = 0; cursor < queued; ++cursor)
        for (size_t edge = heads[queue[cursor]]; edge != SIZE_MAX; edge = calls[edge].next) {
            size_t caller = calls[edge].caller;
            if (states[caller] == required) continue;
            XR_DCHECK(queued < count, "each caller receives its convention once");
            states[caller] = required;
            queue[queued++] = caller;
        }
}

#endif // XXIR_CALL_REQUIREMENTS_H
