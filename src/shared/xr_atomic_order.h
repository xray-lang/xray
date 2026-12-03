/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_atomic_order.h - Checked language memory orders for atomic cells
 */
#ifndef XR_ATOMIC_ORDER_H
#define XR_ATOMIC_ORDER_H
#include "xr_atomic_compat.h"
#include <stdbool.h>
#include <stdint.h>

enum { XR_ORDER_RELAXED, XR_ORDER_ACQUIRE, XR_ORDER_RELEASE, XR_ORDER_ACQUIRE_RELEASE, XR_ORDER_SEQ_CST };

static inline bool xr_atomic_read_order(uint64_t order) {
    return order == XR_ORDER_RELAXED || order == XR_ORDER_ACQUIRE || order == XR_ORDER_SEQ_CST;
}
static inline bool xr_atomic_write_order(uint64_t order) {
    return order == XR_ORDER_RELAXED || order == XR_ORDER_RELEASE || order == XR_ORDER_SEQ_CST;
}
static inline memory_order xr_atomic_success_order(uint32_t order) {
    switch (order) {
    case XR_ORDER_RELAXED: return memory_order_relaxed;
    case XR_ORDER_ACQUIRE: return memory_order_acquire;
    case XR_ORDER_RELEASE: return memory_order_release;
    case XR_ORDER_ACQUIRE_RELEASE: return memory_order_acq_rel;
    default: return memory_order_seq_cst;
    }
}
/* A failed comparison only reads. Strip the write component of Release and AcqRel. */
static inline memory_order xr_atomic_failure_order(uint32_t order) {
    if (order == XR_ORDER_RELEASE) return memory_order_relaxed;
    if (order == XR_ORDER_ACQUIRE_RELEASE) return memory_order_acquire;
    return xr_atomic_success_order(order);
}
static inline bool xr_atomic_i64_lock_free(void) {
    _Atomic(uint64_t) bits;
    atomic_init(&bits, 0);
    return atomic_is_lock_free(&bits);
}
#endif // XR_ATOMIC_ORDER_H
