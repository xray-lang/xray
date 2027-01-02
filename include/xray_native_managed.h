/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_managed.h - Typed C11 storage and independent billing lifetimes
 *
 * KEY CONCEPT:
 *   A physical object has one small header; immutable metadata owns its leases.
 */
#ifndef XRAY_NATIVE_MANAGED_H
#define XRAY_NATIVE_MANAGED_H
#include "xray_export.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdatomic.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct XrtBillingOwner XrtBillingOwner;
typedef struct XrtRuntimeTypePlan XrtRuntimeTypePlan;
typedef struct XrtManagedOps XrtManagedOps;
/* C++ borrows opaque C-owned headers; it cannot construct C atomic storage. */
#ifdef __cplusplus
typedef struct XrtManagedHeader XrtManagedHeader;
#else
typedef struct XrtManagedHeader {
    _Atomic(int32_t) references;
    /* The low bit guards a live Cell, and of other objects the low 29 bits count
     * the weak references. The high bit is dead-only continuation. An object that
     * waits for its release names in both words what comes behind it. */
    _Atomic(uint32_t) flags;
    const XrtManagedOps *ops;
} XrtManagedHeader;
_Static_assert(sizeof(XrtManagedHeader) == 16, "managed storage has a sixteen-byte header");
_Static_assert(offsetof(XrtManagedHeader, references) == 0 &&
    offsetof(XrtManagedHeader, flags) == 4 && offsetof(XrtManagedHeader, ops) == 8,
    "managed header fields have fixed offsets");

#endif

/* UNINITIALIZED: a State access reached a slot before publication.
 * TRANSFER: an owning result cannot cross a task boundary.
 * DEADLOCK: a wait that nothing can complete any more, because every task
 * left is waiting too; the scheduler keeps a report for the failure. */
typedef enum XrtManagedStatus {
    XRT_MANAGED_OK, XRT_MANAGED_ARGUMENT, XRT_MANAGED_OOM,
    XRT_MANAGED_LIMIT, XRT_MANAGED_CLOSED, XRT_MANAGED_REFCOUNT,
    XRT_MANAGED_BAD_UTF8, XRT_MANAGED_OVERFLOW, XRT_MANAGED_BOUNDS,
    XRT_MANAGED_DUPLICATE_KEY, XRT_MANAGED_UNINITIALIZED, XRT_MANAGED_TRANSFER, XRT_MANAGED_DEADLOCK
} XrtManagedStatus;

/* Every callback in this interface must return normally, without exceptions
 * or other nonlocal exits. Retain may report failure only by false;
 * drop/deallocate/payload destruction cannot report failure. */
typedef struct XrtManagedLease {
    void *context;
    bool (*retain)(void *);
    void (*drop)(void *);
} XrtManagedLease;

/* NULL selects the built-in allocator without a synthetic lease.
 * A supplied provider owns its context/code through lease and supports concurrent
 * calls to every callback. Callbacks run without an index lock. Allocate reports
 * failure only by returning NULL; it must not leave its reservation through a nonlocal exit.
 * Successful storage has malloc/max_align_t alignment and remains valid until
 * the matching deallocate call. */
typedef struct XrtManagedAllocator {
    void *context;
    void *(*allocate)(void *, size_t);
    void (*deallocate)(void *, void *, size_t);
    XrtManagedLease lease;
} XrtManagedAllocator;
typedef struct XrtBillingStats {
    size_t bytes, blocks, allocations, fail_after;
} XrtBillingStats;

/* Handles are real owned references, not validation of arbitrary pointers. Stats
 * are exact at quiescence. */
XRAY_API XrtManagedStatus xrt_billing_owner_new(const XrtManagedAllocator *, size_t limit,
    XrtBillingOwner **);
XRAY_API bool xrt_billing_owner_retain(XrtBillingOwner *);
XRAY_API void xrt_billing_owner_drop(XrtBillingOwner *);
XRAY_API void xrt_billing_owner_fail_after(XrtBillingOwner *, size_t);
XRAY_API XrtBillingStats xrt_billing_owner_stats(XrtBillingOwner *);

/* Cold immutable metadata uses the same reservation, quota and failure policy.
 * The caller owns a strong billing reference through the matching exact-size
 * free. These primitives neither retain nor release that reference. Provider
 * callbacks run outside the reservation lock and must return normally. */
XRAY_API XrtManagedStatus xrt_managed_metadata_allocate(XrtBillingOwner *, size_t, void **empty);
XRAY_API void xrt_managed_metadata_free(XrtBillingOwner *, void *, size_t);
/* An owned metadata block whose base must honour an explicit alignment above
 * the fundamental one; the release mirrors the same alignment. */
XRAY_API XrtManagedStatus xrt_managed_metadata_allocate_aligned(XrtBillingOwner *, size_t, size_t, void **empty);
XRAY_API void xrt_managed_metadata_free_aligned(XrtBillingOwner *, void *, size_t, size_t);

/* This leaf physical schema contains sorted, nonoverlapping owned child pointer
 * fields in its fixed prefix and in each capacity row after fixed_size. A row
 * uses stride bytes; its owned offsets are relative to that row. Every allocated
 * owned slot holds a real reference or NULL, including holes and unused rows.
 * Length and initialization progress never bound ownership traversal. This does
 * not express a recursive graph of type plans. A zero
 * stride selects fixed_size and requires capacity_offset=SIZE_MAX; otherwise
 * extent is fixed_size + capacity*stride,
 * with an aligned size_t capacity at capacity_offset within the fixed payload.
 * drop_payload clears additional payload only: it may not fail, exit nonlocally, free the
 * header or release its last billing owner. It must tolerate zero initialization
 * and partial construction. Ordinary static runtime callbacks need no code lease;
 * callbacks/context that can retire must supply their actual owning lease.
 * A type whose drop_payload releases values must also supply thaw_payload: a
 * value leaving its execution runs it, on that execution's last thread, to
 * replace each immortal value the payload holds with an ordinary copy. */
typedef struct XrtRuntimeTypeSpec {
    size_t fixed_size, alignment, capacity_offset, stride;
    const size_t *child_offsets;
    size_t child_count;
    void (*drop_payload)(XrtManagedHeader *, void *);
    XrtManagedLease code;
    const size_t *tail_child_offsets;
    size_t tail_child_count;
    XrtManagedStatus (*thaw_payload)(XrtManagedHeader *, void *);
} XrtRuntimeTypeSpec;
XRAY_API XrtManagedStatus xrt_runtime_type_plan_new(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, XrtRuntimeTypePlan **);
XRAY_API bool xrt_runtime_type_plan_retain(XrtRuntimeTypePlan *);
XRAY_API void xrt_runtime_type_plan_drop(XrtRuntimeTypePlan *);

/* The owner indexes Ops weakly. Lookup/retain and last-release/unlink share its
 * lock. Binding prepares outside that lock and refunds a losing candidate in
 * full. Each live owner/type pair has one stable Ops, never one per object. */
XRAY_API XrtManagedStatus xrt_managed_ops_bind(XrtBillingOwner *, XrtRuntimeTypePlan *, XrtManagedOps **);
XRAY_API bool xrt_managed_ops_retain(XrtManagedOps *);
XRAY_API void xrt_managed_ops_drop(XrtManagedOps *);

/* A pending token is a move-only owner, not persistent object metadata. Prepare
 * zeroes the payload, installs true NULL in every declared fixed/tail slot and
 * sets the checked capacity from its actual allocation.
 * A caller may move real child owners into the declared zero-initialized fields.
 * The caller keeps the payload's capacity and owned length within the prepared
 * extent; commit then publishes it. Abort uses the token's real extent whatever
 * the payload's capacity says. Retirement restores the physical capacity before
 * the payload callback, which observes cleared declared child slots.
 * Root/unwind integration is deliberately absent: callers must close this token. */
typedef struct XrtManagedPending {
    XrtManagedHeader *value;
    size_t allocation_bytes;
} XrtManagedPending;
XRAY_API XrtManagedStatus xrt_managed_prepare(XrtManagedOps *, size_t bytes, XrtManagedPending *);
XRAY_API XrtManagedStatus xrt_managed_commit(XrtManagedPending *, XrtManagedHeader **);
XRAY_API void xrt_managed_abort(XrtManagedPending *);
XRAY_API bool xrt_managed_retain(XrtManagedHeader *);
/* Declared owned edges retire iteratively in child-first order. Only LAST
 * objects reuse their child storage, restored before their payload callback.
 * Callbacks may drop independently owned values, but may not inspect or retain
 * dead ancestors. Arbitrary callback recursion is not made stack-independent. */
XRAY_API void xrt_managed_drop(XrtManagedHeader *);
#ifndef __cplusplus
/* One more reference to a value, and one less. A count that only this thread
 * changes is kept here, and the text of a program has none. The runtime counts
 * what threads share, and retires what nobody holds any more. */
static inline bool xrt_managed_hold(XrtManagedHeader *value) {
    const int32_t count = atomic_load_explicit(&value->references, memory_order_relaxed);
    if (count <= 0 || count == INT32_MAX) return count == INT32_MIN || xrt_managed_retain(value);
    atomic_store_explicit(&value->references, count + 1, memory_order_relaxed);
    return true;
}
static inline void xrt_managed_release(XrtManagedHeader *value) {
    const int32_t count = atomic_load_explicit(&value->references, memory_order_relaxed);
    if (count > 1) atomic_store_explicit(&value->references, count - 1, memory_order_relaxed);
    else if (count != INT32_MIN) xrt_managed_drop(value);
}
#endif
/* Copies the one reference at SOURCE into a home and then retires what the home
 * held. No source and an empty one both leave the home empty. A refused retain
 * changes nothing. */
XRAY_API XrtManagedStatus xrt_managed_home_copy(void *home, const void *source);
/* Moves a producer's owned result into the owner field of its home and
 * retires the field's previous owner. A producer that failed has recorded the
 * failure and returns NULL; the home then keeps its previous owner. */
static inline void xrt_managed_home_store(XrtManagedHeader **home, XrtManagedHeader *owned) {
    if (!owned) return;
    XrtManagedHeader *old = *home;
    *home = owned;
    xrt_managed_drop(old);
}
/* As above for a Nullable home, where a producer returns NULL for None: the
 * field takes the result even when it is NULL. */
static inline void xrt_managed_home_replace(XrtManagedHeader **home, XrtManagedHeader *owned) {
    XrtManagedHeader *old = *home;
    *home = owned;
    xrt_managed_drop(old);
}
/* Moves the owner out of a home and leaves the home empty. */
static inline XrtManagedHeader *xrt_managed_home_take(XrtManagedHeader **home) {
    XrtManagedHeader *owned = *home;
    *home = NULL;
    return owned;
}
/* Finish a consuming operation with distinct homes. A reused source was
 * already transferred to 'made'. On both edges clear the source before
 * retirement, and on success publish the new owner before either old one
 * retires. A rejected result leaves the destination unchanged. */
static inline void xrt_managed_home_finish_move(XrtManagedHeader **destination,
    XrtManagedHeader **source, XrtManagedHeader *made) {
    XrtManagedHeader *retired = xrt_managed_home_take(source);
    xrt_managed_home_store(destination, made);
    xrt_managed_drop(retired);
}
/* Retires the owner of a home and leaves the home empty. */
static inline void xrt_managed_home_clear(XrtManagedHeader **home) {
    xrt_managed_drop(xrt_managed_home_take(home));
}
#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_MANAGED_H
