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

/* Process-wide live storage from synchronization objects. Only their exact
 * producers and retirement paths record requested object or backing bytes. */
XR_FUNC uint64_t xrt_runtime_shared_sync_bytes(void);
XR_FUNC void xrt_runtime_shared_sync_add(size_t bytes);
XR_FUNC void xrt_runtime_shared_sync_remove(size_t bytes);

/* The caller holds a real owner throughout this immutable metadata borrow.
 * Both callbacks identify the exact producer before its private context can be
 * interpreted: the result is the owner's spec when that pair produced it, and
 * NULL for any other owner. The result borrows the owner's Ops and grants no
 * invocation or mutation permission; no reference, allocation or provider
 * callback occurs. */
XR_FUNC const XrtRuntimeTypeSpec *xrt_managed_producer_spec(const XrtManagedHeader *,
    bool (*retain)(void *), void (*drop)(void *));
/* A prepared factory already owns its Ops before it has any live payload. */
XR_FUNC const XrtRuntimeTypeSpec *xrt_managed_ops_producer_spec(const XrtManagedOps *,
    bool (*retain)(void *), void (*drop)(void *));
/* Compare immutable physical schemas of a real live owner. This neither proves
 * a producer identity nor grants a borrow or mutation permission. */
/* Runtime-internal object kinds that every owner may allocate. */
typedef enum XrtOwnerKind {
    XRT_OWNER_KIND_ROOT, XRT_OWNER_KIND_FRAME, XRT_OWNER_KIND_BUFFER_BYTES,
    XRT_OWNER_KIND_WINDOW_LOAN, XRT_OWNER_KIND_COUNT
} XrtOwnerKind;
/* The owner's own descriptor for a runtime kind: immortal and unbilled, it
 * lives as long as the owner, so objects of the kind need no descriptor
 * lookup or count. Every user passes the same spec with static storage
 * duration, which may have no children and no code lease. */
XR_FUNC XrtManagedOps *xrt_billing_kind_ops(XrtBillingOwner *, XrtOwnerKind, const XrtRuntimeTypeSpec *);
/* The execution chooses tracking before its first allocation. The counters
 * describe committed managed backings and exclude allocator metadata and the
 * runtime's immortal Root/Frame descriptors. Each scalar is an atomic read. */
typedef struct XrtManagedLiveValues { size_t bytes, objects; } XrtManagedLiveValues;
XR_FUNC void xrt_billing_track_live_values(XrtBillingOwner *);
XR_FUNC bool xrt_billing_tracks_live_values(const XrtBillingOwner *);
/* Classify the String registry's actual pending literal before commit. */
XR_FUNC void xrt_managed_mark_literal_pending(XrtManagedHeader *);
XR_FUNC bool xrt_billing_live_values(const XrtBillingOwner *, XrtManagedLiveValues *);

/* Billing credit: held bytes taken ahead of the blocks that use them. A
 * batch is granted only while no injected failure is armed and the owner
 * has room for many; otherwise exactly bytes. Blocks allocated from credit
 * go to and from the provider without the owner's counters. */
XR_FUNC bool xrt_billing_credit_batched(const XrtBillingOwner *);
XR_FUNC XrtManagedStatus xrt_billing_credit_take(XrtBillingOwner *, size_t bytes, size_t batch, size_t *taken);
XR_FUNC void xrt_billing_credit_return(XrtBillingOwner *, size_t bytes);
XR_FUNC void *xrt_billing_block_allocate(XrtBillingOwner *, size_t bytes);
XR_FUNC void xrt_billing_block_free(XrtBillingOwner *, void *, size_t bytes);
/* A processor's share of one billing owner, so that threads making and
 * freeing objects in parallel do not count on the owner's shared lines:
 * credit already charged to the owner, block and allocation counts not
 * yet added to it (wrapping deltas), and references to a few descriptors
 * taken ahead for the objects made here. Only the thread that runs with
 * the processor uses it; the owner's counts are exact once every ledger
 * is settled. */
enum { XRT_LEDGER_STOCKS = 8 };
typedef struct XrtLedgerStock {
    XrtManagedOps *ops;
    uint32_t held;
} XrtLedgerStock;
typedef struct XrtBillingLedger {
    XrtBillingOwner *owner;
    /* Where the owner appears once it is made: the holder binds the ledger
     * the first time it bills that owner. */
    XrtBillingOwner *const *home;
    size_t credit, blocks, allocations;
    /* Owner references taken ahead for objects of the owner's kinds. */
    uint32_t owner_refs;
    unsigned next_stock;
    XrtLedgerStock stocks[XRT_LEDGER_STOCKS];
} XrtBillingLedger;
/* The ledger this thread bills through is the one its source names at the
 * time, or none; the scheduler keeps the source current as the thread's
 * processor changes. Returns the previous source. */
XR_FUNC XrtBillingLedger **xrt_billing_ledger_source(XrtBillingLedger **);
/* Single-threaded, or by the thread that bills through it: returns the
 * credit, adds the counts and gives back the descriptor references. The
 * ledger stays bound. */
XR_FUNC void xrt_billing_ledger_settle(XrtBillingLedger *);
/* A provider registers when the execution takes a host resource with a
 * finalization obligation, and unregisters when its final close consumes it.
 * Ownership transfers within the execution leave the count untouched. */
XR_FUNC void xrt_billing_finalizer_register(XrtBillingOwner *);
XR_FUNC void xrt_billing_finalizer_unregister(XrtBillingOwner *);
XR_FUNC size_t xrt_billing_finalizer_count(const XrtBillingOwner *);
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
/* These children are owned by drop_payload. The same slots must be visible
 * to graph publication and thaw, in the order selected by the value plan. */
typedef XrtManagedStatus (*XrtManagedOwnerVisitor)(void *, XrtManagedHeader **);
typedef XrtManagedStatus (*XrtManagedPayloadOwners)(XrtManagedHeader *, void *, XrtManagedOwnerVisitor, void *);
XR_FUNC XrtManagedOps *xrt_billing_kind_ops_dynamic(XrtBillingOwner *, XrtOwnerKind,
    const XrtRuntimeTypeSpec *, XrtManagedPayloadOwners);
XR_FUNC bool xrt_managed_owner_kind(const XrtManagedHeader *, XrtOwnerKind);
XR_FUNC XrtManagedStatus xrt_runtime_type_plan_new_dynamic(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, XrtManagedPayloadOwners, XrtRuntimeTypePlan **);
/* This infallible callback makes a local payload safe for foreign retirement.
 * It runs at publication commit, before its reference count is shared. */
typedef void (*XrtManagedSharePayload)(void *);
/* The destructor retires a resource outside the managed graph, such as a host
 * file, and owns no managed object. */
XR_FUNC XrtManagedStatus xrt_runtime_type_plan_new_handle(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, XrtRuntimeTypePlan **);
/* An object that names another one at TARGET_OFFSET without keeping it alive.
 * It holds a weak reference to that one, which drop_payload gives back.
 * Publication and thaw reach the named object while it is alive. */
XR_FUNC XrtManagedStatus xrt_runtime_type_plan_new_weak(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, size_t target_offset, XrtRuntimeTypePlan **);
/* A weak reference keeps the block of an object allocated, not the object: the
 * last owner drops its contents, and its count stays zero from then on. The
 * caller of RETAIN owns the object. UPGRADE adds an owner unless there is none. */
XR_FUNC bool xrt_managed_weak_retain(XrtManagedHeader *);
XR_FUNC void xrt_managed_weak_drop(XrtManagedHeader *);
XR_FUNC XrtManagedStatus xrt_managed_weak_upgrade(XrtManagedHeader *, bool *alive);
XR_FUNC XrtManagedStatus xrt_runtime_type_plan_new_shared_payload(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, XrtManagedPayloadOwners, XrtManagedSharePayload, XrtRuntimeTypePlan **);
/* Potential pointer lanes occupy the ordinary physical slots. The predicate
 * reads only a separate, initialized discriminator at a trusted layout
 * offset. Inactive lanes may contain scalar bits and never own a reference.
 * Last release may overwrite any of the lanes for its iterative cursor. */
typedef bool (*XrtManagedChildActive)(const XrtManagedHeader *, size_t offset);
XR_FUNC XrtManagedStatus xrt_runtime_type_plan_new_tagged(XrtBillingOwner *,
    const XrtRuntimeTypeSpec *, XrtManagedChildActive, XrtRuntimeTypePlan **);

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
/* The same collection as a walk over everything that an owner reaches, shared
 * and immortal objects included. A synchronized object is not entered. The
 * walk is only ever discarded, and its nodes serve until then. */
XR_FUNC XrtManagedStatus xrt_managed_reach_slot(void *publication, XrtManagedHeader **slot);
XR_FUNC XrtManagedHeader **xrt_managed_reach_nodes(XrtManagedPublication *);
XR_FUNC XrtManagedStatus xrt_managed_publish(XrtBillingOwner *, XrtManagedHeader *);

/* What an object holds is published whenever the object is. Storage with one
 * holder normally becomes local again before a change, and the next
 * publication then visits all of it. Code that holds the lock of a shared
 * object leaves the containers in there published instead, and publishes each
 * value before it stores one, so an unlock visits only new storage.
 *
 * ENTER runs when the value of a guarded field is taken out, and LEAVE when
 * OBJECT has one there again. The code between them does not suspend. */
XR_FUNC void xrt_managed_guard_enter(void);
XR_FUNC XrtManagedStatus xrt_managed_guard_leave(XrtManagedHeader *object);
XR_FUNC bool xrt_managed_guard_idle(void);
/* Whether a change of the container leaves it published. A value that enters
 * it is published first. */
XR_FUNC bool xrt_managed_guarded(const XrtManagedHeader *);
/* Whether the caller is the only holder of storage it may change. */
XR_FUNC bool xrt_managed_sole_shared(XrtManagedHeader *);
static inline bool xrt_managed_sole(XrtManagedHeader *owner) {
    const int32_t count = xr_signed_rc_read(&owner->references);
    return count == 1 || (count == -1 && xrt_managed_sole_shared(owner));
}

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
/* Thaw on the last execution thread and publish the resulting graph to an
 * independent owner. The same walk visits already-shared containing objects
 * whose newly copied descendants also need publication. */
XR_FUNC XrtManagedStatus xrt_managed_thaw_shared(XrtManagedHeader **slot);

/* Prepare a private replacement whose scalar tail is written before its
 * logical length is published. Only the fixed prefix is initialized here.
 * An owned field or a payload callback makes this preparation invalid. */
XR_FUNC XrtManagedStatus xrt_managed_prepare_scalar_tail(XrtManagedOps *, size_t bytes, XrtManagedPending *);
XR_FUNC void xrt_metadata_park(XrtBillingOwner *, size_t bytes);
XR_FUNC XrtManagedStatus xrt_metadata_unpark(XrtBillingOwner *, size_t bytes);
/* Parked from the start: a block whose parts are charged one by one while
 * in use, through unpark and park. */
XR_FUNC XrtManagedStatus xrt_metadata_parked_allocate(XrtBillingOwner *, size_t bytes, void **);
XR_FUNC void xrt_metadata_parked_free_aligned(XrtBillingOwner *, void *, size_t bytes, size_t alignment);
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

/* Visits each owner that the object holds, in the place that holds it. */
XR_FUNC XrtManagedStatus xrt_managed_owners_traverse(XrtManagedHeader *, XrtManagedOwnerVisitor, void *context);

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
