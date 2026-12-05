/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xsigned_rc.h - Counter-only local and shared ownership primitives
 *
 * KEY CONCEPT:
 *   Positive counts belong to one execution owner. Negative counts use CAS.
 *   INT32_MIN marks an execution-lifetime object that counting never touches.
 *   Graph publication, binding authority and final destruction are caller-owned.
 */
#ifndef XSIGNED_RC_H
#define XSIGNED_RC_H

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

typedef enum {
    XR_SIGNED_RC_ALIVE,
    XR_SIGNED_RC_LAST,
    XR_SIGNED_RC_INVALID
} XrSignedRcRelease;

static inline int32_t xr_signed_rc_read(const _Atomic(int32_t) *references) {
    return atomic_load_explicit(references, memory_order_relaxed);
}

/* An immortal object lives until the owner that marked it releases it in
 * bulk, once nothing of that execution can reach it. Retain and release leave
 * it untouched, it is never unique, and counting cannot reach this value:
 * the shared band stops at -INT32_MAX. */
#define XR_SIGNED_RC_IMMORTAL INT32_MIN
static inline bool xr_signed_rc_immortal(const _Atomic(int32_t) *references) {
    return xr_signed_rc_read(references) == XR_SIGNED_RC_IMMORTAL;
}
/* The marking owner holds a local count and has not yet exposed the object;
 * the release pairs with whatever later exposes it. */
static inline void xr_signed_rc_make_immortal(_Atomic(int32_t) *references) {
    atomic_store_explicit(references, XR_SIGNED_RC_IMMORTAL, memory_order_release);
}

static inline void xr_signed_rc_initialize(_Atomic(int32_t) *references) {
    atomic_init(references, 1);
}

/* The publishing owner holds a live reference and is the only thread
 * allowed to access a local count. The receiving queue or binding publishes
 * the completed graph separately. A shared count needs no transition. */
static inline bool xr_signed_rc_promote(_Atomic(int32_t) *references) {
    int32_t count = xr_signed_rc_read(references);
    if (count > 0) atomic_store_explicit(references, -count, memory_order_release);
    return count != 0;
}

static inline bool xr_signed_rc_retain_shared(_Atomic(int32_t) *references, int32_t count) {
    for (;;) {
        if (count == XR_SIGNED_RC_IMMORTAL)
            return true;
        if (count >= 0 || count <= -INT32_MAX)
            return false;
        if (atomic_compare_exchange_weak_explicit(references, &count, count - 1,
                memory_order_relaxed, memory_order_relaxed))
            return true;
    }
}
static inline bool xr_signed_rc_retain(_Atomic(int32_t) *references) {
    int32_t count = xr_signed_rc_read(references);
    if (count <= 0) return xr_signed_rc_retain_shared(references, count);
    if (count == INT32_MAX) return false;
    atomic_store_explicit(references, count + 1, memory_order_relaxed);
    return true;
}

/* The publisher's real owner pins a leaf through publication. No other
 * thread may touch a positive count. */
static inline bool xr_signed_rc_retain_published_leaf(_Atomic(int32_t) *references) {
    int32_t count = xr_signed_rc_read(references);
    if (count <= 0) return xr_signed_rc_retain_shared(references, count);
    if (count == INT32_MAX) return false;
    atomic_store_explicit(references, -count - 1, memory_order_release);
    return true;
}

/* Invalid counters are left untouched so each caller keeps its own diagnostic. */
static inline XrSignedRcRelease xr_signed_rc_release(_Atomic(int32_t) *references) {
    int32_t count = xr_signed_rc_read(references);
    if (count > 0) {
        atomic_store_explicit(references, count - 1, memory_order_relaxed);
        return count == 1 ? XR_SIGNED_RC_LAST : XR_SIGNED_RC_ALIVE;
    }
    for (;;) {
        if (count == XR_SIGNED_RC_IMMORTAL)
            return XR_SIGNED_RC_ALIVE;
        if (count >= 0)
            return XR_SIGNED_RC_INVALID;
        if (atomic_compare_exchange_weak_explicit(references, &count, count + 1,
                memory_order_acq_rel, memory_order_relaxed))
            return count == -1 ? XR_SIGNED_RC_LAST : XR_SIGNED_RC_ALIVE;
    }
}

/* Releases unless the release could be the last, which the caller then makes
 * under its own exclusion. A last or invalid count is left unchanged. */
static inline bool xr_signed_rc_release_unless_last(_Atomic(int32_t) *references) {
    int32_t count = xr_signed_rc_read(references);
    if (count > 1) {
        atomic_store_explicit(references, count - 1, memory_order_relaxed);
        return true;
    }
    for (;;) {
        if (count == XR_SIGNED_RC_IMMORTAL)
            return true;
        if (count >= -1)
            return false;
        if (atomic_compare_exchange_weak_explicit(references, &count, count + 1,
                memory_order_release, memory_order_relaxed))
            return true;
    }
}

/* Takes count references on a shared count at once, for a holder that hands
 * them out one by one; an immortal count takes none. */
static inline bool xr_signed_rc_retain_many(_Atomic(int32_t) *references, int32_t count) {
    int32_t held = xr_signed_rc_read(references);
    for (;;) {
        if (held == XR_SIGNED_RC_IMMORTAL)
            return true;
        if (held >= 0 || count <= 0 || held < -INT32_MAX + count)
            return false;
        if (atomic_compare_exchange_weak_explicit(references, &held, held - count,
                memory_order_relaxed, memory_order_relaxed))
            return true;
    }
}
/* Gives back count references of a shared count that keeps at least one
 * more; the caller releases a possibly last one on its own path. */
static inline bool xr_signed_rc_release_many(_Atomic(int32_t) *references, int32_t count) {
    int32_t held = xr_signed_rc_read(references);
    for (;;) {
        if (held == XR_SIGNED_RC_IMMORTAL)
            return true;
        if (held >= 0 || count <= 0 || held >= -count)
            return false;
        if (atomic_compare_exchange_weak_explicit(references, &held, held + count,
                memory_order_release, memory_order_relaxed))
            return true;
    }
}

/* Only value storage with separately established mutation authority uses this.
 * A publisher must finish the reachable graph before exposing a negative band. */
static inline bool xr_signed_rc_unique(_Atomic(int32_t) *references) {
    int32_t count = xr_signed_rc_read(references);
    if (count == 1)
        return true;
    if (count != -1)
        return false;
    return atomic_compare_exchange_strong_explicit(references, &count, 1,
        memory_order_acquire, memory_order_relaxed);
}

#endif // XSIGNED_RC_H
