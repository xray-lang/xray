/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_managed.h - Internal support for the public managed storage ABI
 *
 * KEY CONCEPT:
 *   A physical object has one small header; immutable metadata owns its leases.
 */
#ifndef XNATIVE_MANAGED_H
#define XNATIVE_MANAGED_H
#include "base/xdefs.h"
#include "base/xsigned_rc.h"
#include "xray_native_managed.h"

/* The caller holds a real owner throughout this immutable metadata borrow.
 * Both callbacks identify the exact producer before its private context can be
 * interpreted. The result borrows the owner's Ops and grants no invocation or
 * mutation permission; no reference, allocation or provider callback occurs. */
XR_FUNC XrtManagedStatus xrt_managed_producer_borrow(const XrtManagedHeader *,
    bool (*retain)(void *), void (*drop)(void *), const XrtRuntimeTypeSpec **empty);
/* A prepared factory already owns its Ops before it has any live payload. */
XR_FUNC XrtManagedStatus xrt_managed_ops_producer_borrow(const XrtManagedOps *,
    bool (*retain)(void *), void (*drop)(void *), const XrtRuntimeTypeSpec **empty);
/* Compare immutable physical schemas of a real live owner. This neither proves
 * a producer identity nor grants a borrow or mutation permission. */
/* Billing credit: held bytes taken ahead of the blocks that use them. A
 * batch is granted only while no injected failure is armed and the owner
 * has room for many; otherwise exactly bytes. Blocks allocated from credit
 * go to and from the provider without the owner's counters. */
XR_FUNC bool xrt_billing_credit_batched(const XrtBillingOwner *);
XR_FUNC XrtManagedStatus xrt_billing_credit_take(XrtBillingOwner *, size_t bytes, size_t batch, size_t *taken);
XR_FUNC void xrt_billing_credit_return(XrtBillingOwner *, size_t bytes);
XR_FUNC void *xrt_billing_block_allocate(XrtBillingOwner *, size_t bytes);
XR_FUNC void xrt_billing_block_free(XrtBillingOwner *, void *, size_t bytes);
XR_FUNC bool xrt_managed_layout_matches(const XrtManagedHeader *, const XrtRuntimeTypeSpec *);
/* The same check for an expected layout with static storage duration. */
XR_FUNC bool xrt_managed_layout_matches_static(const XrtManagedHeader *, const XrtRuntimeTypeSpec *);
struct XrtManagedOps {
    _Atomic(int32_t) references;
    XrtBillingOwner *billing;
    XrtRuntimeTypePlan *plan;
    XrtManagedOps *next;
    /* The last static layout this descriptor's immutable plan matched. */
    _Atomic(const XrtRuntimeTypeSpec *) verified;
};
/* The answer xrt_managed_layout_matches_static has already cached: true only
 * when this owner's descriptor matched the static layout before. */
static inline bool xrt_managed_layout_known(const XrtManagedHeader *owner, const XrtRuntimeTypeSpec *expected) {
    return owner && owner->ops &&
        atomic_load_explicit(&((XrtManagedOps *)owner->ops)->verified, memory_order_relaxed) == expected;
}

/* Trusted contiguous-tail producers publish their initialized row count after
 * installing each row, even on pending objects. Only this prefix owns child
 * fields. The remaining bytes are raw capacity and are never visited. */
XR_FUNC XrtManagedStatus xrt_runtime_type_plan_new_owned_prefix(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, size_t length_offset, XrtRuntimeTypePlan **);
/* A synchronized handle publishes its private contents at their own
 * synchronization boundary. Its physical header has no declared children. */
XR_FUNC XrtManagedStatus xrt_runtime_type_plan_new_synchronized(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, XrtRuntimeTypePlan **);
/* Strings, scalar and inline Arrays, Maps and Sets: objects that change only
 * through a unique owner. length_offset is SIZE_MAX or an owned-prefix count. */
XR_FUNC XrtManagedStatus xrt_runtime_type_plan_new_value(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, size_t length_offset, XrtRuntimeTypePlan **);

/* Collect a publication without touching any counts. The caller keeps the
 * roots and their local owned fields stable through commit or discard. Both
 * calls clear the preparation and return its temporary allocation. */
typedef struct XrtManagedPublication {
    XrtBillingOwner *billing;
    XrtManagedHeader **storage;
    size_t count, capacity;
    XrtManagedStatus status;
    XrtManagedHeader *local[16];
} XrtManagedPublication;
XR_FUNC XrtManagedStatus xrt_managed_publication_add(XrtManagedPublication *, XrtManagedHeader *);
/* Apply without allocator callbacks. The caller still discards the scratch. */
XR_FUNC XrtManagedStatus xrt_managed_publication_apply(XrtManagedPublication *);
XR_FUNC XrtManagedStatus xrt_managed_publication_commit(XrtManagedPublication *);
XR_FUNC void xrt_managed_publication_discard(XrtManagedPublication *);
XR_FUNC XrtManagedStatus xrt_managed_publish(XrtBillingOwner *, XrtManagedHeader *);

/* Execution-lifetime marking of the value graph under one or more roots.
 * Marking stops at objects whose identity matters (class objects, cells,
 * channels, atomics): they and everything they reach are published with
 * ordinary shared counts instead. Both halves bill metadata to one owner. */
typedef struct XrtManagedImmortal {
    XrtManagedPublication marked, shared;
} XrtManagedImmortal;
XR_FUNC XrtManagedStatus xrt_managed_immortal_add(XrtManagedImmortal *, XrtManagedHeader *);
/* The caller reserves room for marked.count objects. Commit publishes the
 * shared half, marks the rest, writes them to room and discards the walk. */
XR_FUNC XrtManagedStatus xrt_managed_immortal_commit(XrtManagedImmortal *, XrtManagedHeader **room);
XR_FUNC void xrt_managed_immortal_discard(XrtManagedImmortal *);
/* Releases objects marked by one owner once nothing else can reach them:
 * every counted edge they hold is dropped before any storage is freed. */
XR_FUNC void xrt_managed_immortal_release(XrtManagedHeader *const *, size_t count);
/* A value about to outlive its execution: every immortal object reachable
 * from *slot is replaced with an ordinary copy, in place. Runs on the
 * execution's last thread, after every other task has finished. */
XR_FUNC XrtManagedStatus xrt_managed_thaw(XrtManagedHeader **slot);

/* Prepare a private replacement whose scalar tail is written before its
 * logical length is published. Only the fixed prefix is initialized here.
 * An owned field or a payload callback makes this preparation invalid. */
XR_FUNC XrtManagedStatus xrt_managed_prepare_scalar_tail(XrtManagedOps *, size_t bytes, XrtManagedPending *);
/* A SINGLE owner may retain one retired metadata allocation at each fixed
 * size. Parked storage is uncharged; reopening observes the full billing and
 * fault-injection rules of a fresh allocation. */
typedef struct XrtMetadataSpare {
    void *block;
    size_t bytes;
} XrtMetadataSpare;
XR_FUNC XrtManagedStatus xrt_metadata_spare_acquire(XrtBillingOwner *, XrtMetadataSpare *, size_t, void **);
XR_FUNC void xrt_metadata_spare_return(XrtBillingOwner *, XrtMetadataSpare *, void *, size_t);
XR_FUNC void xrt_metadata_park(XrtBillingOwner *, size_t bytes);
XR_FUNC XrtManagedStatus xrt_metadata_unpark(XrtBillingOwner *, size_t bytes);
/* Parked from the start: a block whose parts are charged one by one while
 * in use, through unpark and park. */
XR_FUNC XrtManagedStatus xrt_metadata_parked_allocate(XrtBillingOwner *, size_t bytes, void **);
XR_FUNC void xrt_metadata_parked_free_aligned(XrtBillingOwner *, void *, size_t bytes, size_t alignment);
XR_FUNC void xrt_metadata_spare_dispose(XrtBillingOwner *, XrtMetadataSpare *);
/* A SINGLE owner's free list of equal-sized metadata blocks. A block is
 * charged when grown and stays charged while pooled, so popping never bills
 * or fails. Pushing beyond the pool's limit releases the block instead. */
typedef struct XrtMetadataPool {
    void *head;
    size_t bytes;
    uint32_t count;
} XrtMetadataPool;
/* xrt_managed_drop for a hot path: a positive count above one, held by this
 * execution alone, is decremented in place. */
static inline void xrt_managed_release(XrtManagedHeader *value) {
    int32_t count = xr_signed_rc_read(&value->references);
    if (XR_LIKELY(count > 1)) {
        atomic_store_explicit(&value->references, count - 1, memory_order_relaxed);
        return;
    }
    xrt_managed_drop(value);
}
/* Bounded so that a burst of simultaneous waits does not pin its peak
 * metadata for the rest of the owner's life. */
enum { XRT_METADATA_POOL_LIMIT = 64 };
XR_FUNC XrtManagedStatus xrt_metadata_pool_grow(XrtBillingOwner *, XrtMetadataPool *, size_t bytes);
static inline void *xrt_metadata_pool_pop(XrtMetadataPool *pool) {
    void *block = pool->head;
    if (block) {
        pool->head = *(void **)block;
        --pool->count;
    }
    return block;
}
static inline void xrt_metadata_pool_push(XrtBillingOwner *owner, XrtMetadataPool *pool, void *block) {
    if (XR_UNLIKELY(pool->count >= XRT_METADATA_POOL_LIMIT)) {
        xrt_managed_metadata_free(owner, block, pool->bytes);
        return;
    }
    *(void **)block = pool->head;
    pool->head = block;
    ++pool->count;
}
XR_FUNC void xrt_metadata_pool_dispose(XrtBillingOwner *, XrtMetadataPool *);

/* Parking keeps a sole owner's memory for reuse by the same ops after its
 * payload was released. Its bytes and block leave the billing owner exactly
 * as a release would; unparking charges them again under the same limits
 * and failure budget as a fresh allocation, then restores one reference.
 * A parked value that is never reused returns its memory unbilled. */
XR_FUNC void xrt_managed_park(XrtManagedHeader *, size_t bytes);
XR_FUNC XrtManagedStatus xrt_managed_unpark(XrtManagedHeader *, size_t bytes);
XR_FUNC void xrt_managed_parked_free(XrtManagedHeader *, size_t bytes);
/* The caller holds the true local owner field and has ended every borrow of
 * the old allocation. Only a unique built-in scalar allocation with the
 * identical Ops can move. OK with an empty output leaves the binding intact.
 * Success lends the new allocation until the caller releases the binding. */
XR_FUNC XrtManagedStatus xrt_managed_grow_unique_scalar_tail(XrtManagedHeader **binding,
    XrtManagedOps *expected, size_t bytes, XrtManagedHeader **grown);
#endif // XNATIVE_MANAGED_H
