/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_managed.c - Metered metadata and failure-atomic physical ownership
 *
 * KEY CONCEPT:
 *   Weak descriptor indexes never own a cycle; final free precedes final leases.
 */
#include "xnative_managed_plan.h"
#include "xnative_status.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include "base/xmax_align.h"
#include "base/xplatform.h"
#include "shared/xr_hash_core.h"
#include <stdalign.h>
#include <string.h>
#include "os/os_lock.h"

static _Atomic(uint64_t) shared_sync_bytes;

XR_FUNCDEF uint64_t xrt_runtime_shared_sync_bytes(void) {
    return atomic_load_explicit(&shared_sync_bytes, memory_order_relaxed);
}
XR_FUNCDEF void xrt_runtime_shared_sync_add(size_t bytes) {
    atomic_fetch_add_explicit(&shared_sync_bytes, bytes, memory_order_relaxed);
}
XR_FUNCDEF void xrt_runtime_shared_sync_remove(size_t bytes) {
    uint64_t previous = atomic_fetch_sub_explicit(&shared_sync_bytes, bytes, memory_order_relaxed);
    XR_CHECK(previous >= bytes, "retired shared synchronization storage was accounted for");
}

/* A runtime kind's descriptor is part of its owner: immortal, never billed,
 * never in the weak index, built once by its first user. */
typedef struct OwnerKind {
    _Atomic(uint8_t) state;
    const XrtRuntimeTypeSpec *source;
    struct XrtRuntimeTypePlan plan;
    XrtManagedOps ops;
} OwnerKind;
enum { OWNER_KIND_EMPTY, OWNER_KIND_BUILDING, OWNER_KIND_READY };
struct XrtBillingOwner {
    _Atomic(int32_t) references;
    xr_lock_t lock;
    _Atomic(size_t) bytes, blocks, allocations, fail_after;
    bool tracks_live_values; /* Fixed before the first allocation. */
    size_t limit;
    XrtManagedAllocator allocator;
    _Atomic(size_t) finalizers;
    _Atomic(size_t) live_bytes, live_objects;
    XrtManagedOps *weak_ops;
    OwnerKind kinds[XRT_OWNER_KIND_COUNT];
};

static void billing_lock(XrtBillingOwner *owner) {
    xr_lock_acquire(&owner->lock);
}
static void billing_unlock(XrtBillingOwner *owner) {
    xr_lock_release(&owner->lock);
}
static bool lease_valid(XrtManagedLease lease) {
    return (lease.retain && lease.drop) || (!lease.context && !lease.retain && !lease.drop);
}
static bool lease_take(XrtManagedLease lease) { return !lease.retain || lease.retain(lease.context); }
static void lease_drop(XrtManagedLease lease) { if (lease.drop) lease.drop(lease.context); }
static bool metadata_last(_Atomic(int32_t) *references) {
    XrSignedRcRelease release = xr_signed_rc_release(references);
    XR_CHECK(release != XR_SIGNED_RC_INVALID, "metadata reference count underflow");
    return release == XR_SIGNED_RC_LAST;
}
/* A ledger takes credit in batches and keeps at most two; a block of a
 * batch or more is charged exactly. Descriptor and owner references are
 * taken ahead in batches as well. */
enum { LEDGER_BATCH = 16384, LEDGER_KEEP = 2 * LEDGER_BATCH, STOCK_BATCH = 64, STOCK_KEEP = 2 * STOCK_BATCH };
static XR_THREAD_LOCAL XrtBillingLedger **ledger_source;
XR_FUNCDEF XrtBillingLedger **xrt_billing_ledger_source(XrtBillingLedger **source) {
    XrtBillingLedger **previous = ledger_source;
    ledger_source = source;
    return previous;
}
/* The ledger through which this thread bills owner, if any. An execution
 * makes its owner on first use, before any other runner can bill it, so the
 * home slot is stable by the time a holder reads it. */
static XrtBillingLedger *ledger_for(const XrtBillingOwner *owner) {
    XrtBillingLedger **source = ledger_source;
    XrtBillingLedger *ledger = source ? *source : NULL;
    if (!ledger || !owner) return NULL;
    if (XR_LIKELY(ledger->owner == owner)) return ledger;
    if (ledger->owner || !ledger->home || *ledger->home != owner) return NULL;
    ledger->owner = *ledger->home;
    return ledger;
}
static void *default_allocate(void *context, size_t bytes) { (void)context; return xr_malloc(bytes); }
static void default_deallocate(void *context, void *memory, size_t bytes) {
    (void)context; (void)bytes; xr_free(memory);
}

XRAY_API XrtManagedStatus xrt_billing_owner_new(const XrtManagedAllocator *input,
    size_t limit, XrtBillingOwner **output) {
    XRT_PROVEN(output && !*output && (!input || (input->allocate && input->deallocate &&
        input->lease.retain && input->lease.drop)), "a billing owner is created from a complete provider");
    if (limit < sizeof(XrtBillingOwner)) return XRT_MANAGED_LIMIT;
    XrtManagedAllocator allocator = input ? *input :
        (XrtManagedAllocator){.allocate=default_allocate, .deallocate=default_deallocate};
    if (!lease_take(allocator.lease)) return XRT_MANAGED_REFCOUNT;
    XrtBillingOwner *owner = allocator.allocate(allocator.context, sizeof(*owner));
    if (!owner) { lease_drop(allocator.lease); return XRT_MANAGED_OOM; }
    memset(owner, 0, sizeof(*owner));
    atomic_init(&owner->references, -1);
    xr_lock_init(&owner->lock);
    atomic_init(&owner->bytes, sizeof(*owner));
    atomic_init(&owner->blocks, 1);
    atomic_init(&owner->allocations, 1);
    atomic_init(&owner->fail_after, SIZE_MAX);
    owner->limit = limit; owner->allocator = allocator; owner->weak_ops = NULL;
    atomic_init(&owner->finalizers, 0);
    atomic_init(&owner->live_bytes, 0);
    atomic_init(&owner->live_objects, 0);
    *output = owner;
    return XRT_MANAGED_OK;
}
XRAY_API bool xrt_billing_owner_retain(XrtBillingOwner *owner) {
    return owner && xr_signed_rc_retain(&owner->references);
}
XRAY_API void xrt_billing_owner_drop(XrtBillingOwner *owner) {
    if (!owner || !metadata_last(&owner->references)) return;
    XR_CHECK(!owner->weak_ops && atomic_load(&owner->bytes) == sizeof(*owner) &&
        atomic_load(&owner->blocks) == 1, "the last billing lease follows every physical free");
    XR_CHECK(!xrt_billing_finalizer_count(owner), "the last billing lease follows every host finalizer");
    XR_CHECK(!atomic_load(&owner->live_bytes) && !atomic_load(&owner->live_objects),
        "the last billing lease follows every counted backing");
    XrtManagedAllocator allocator = owner->allocator;
    allocator.deallocate(allocator.context, owner, sizeof(*owner));
    lease_drop(allocator.lease);
}
XRAY_API void xrt_billing_owner_fail_after(XrtBillingOwner *owner, size_t count) {
    billing_lock(owner);
    atomic_store_explicit(&owner->fail_after, count, memory_order_relaxed);
    billing_unlock(owner);
}
XR_FUNCDEF void xrt_billing_finalizer_register(XrtBillingOwner *owner) {
    size_t previous = atomic_fetch_add_explicit(&owner->finalizers, 1, memory_order_relaxed);
    XR_CHECK(previous < SIZE_MAX, "live allocated host owners fit the finalizer counter");
}

XR_FUNCDEF void xrt_billing_finalizer_unregister(XrtBillingOwner *owner) {
    size_t previous = atomic_fetch_sub_explicit(&owner->finalizers, 1, memory_order_relaxed);
    XR_CHECK(previous > 0, "a finalization obligation is consumed once");
}

XR_FUNCDEF size_t xrt_billing_finalizer_count(const XrtBillingOwner *owner) {
    return atomic_load_explicit(&owner->finalizers, memory_order_relaxed);
}

/* The caller's own ledger settles first, so counts are exact for work
 * done on this thread; other runners' ledgers settle when they retire. */
XRAY_API XrtBillingStats xrt_billing_owner_stats(XrtBillingOwner *owner) {
    XrtBillingLedger *ledger = ledger_for(owner);
    if (ledger) xrt_billing_ledger_settle(ledger);
    return (XrtBillingStats){atomic_load(&owner->bytes), atomic_load(&owner->blocks),
        atomic_load(&owner->allocations), atomic_load(&owner->fail_after)};
}

XR_FUNCDEF void xrt_billing_track_live_values(XrtBillingOwner *owner) {
    XRT_PROVEN(owner && !owner->tracks_live_values &&
        xr_signed_rc_read(&owner->references) == -1 && atomic_load(&owner->allocations) == 1,
        "live tracking starts on a fresh unshared billing owner");
    owner->tracks_live_values = true;
}
XR_FUNCDEF bool xrt_billing_tracks_live_values(const XrtBillingOwner *owner) {
    return owner && owner->tracks_live_values;
}
XR_FUNCDEF bool xrt_billing_live_values(const XrtBillingOwner *owner, XrtManagedLiveValues *output) {
    if (!output || !xrt_billing_tracks_live_values(owner)) return false;
    *output = (XrtManagedLiveValues){
        atomic_load_explicit(&owner->live_bytes, memory_order_relaxed),
        atomic_load_explicit(&owner->live_objects, memory_order_relaxed)};
    return true;
}
/* The literal registry caches program-owned bytes; its lazy first use is
 * not a guest heap allocation. A thawed copy has a fresh ordinary header. */
static const uint32_t literal_backing = UINT32_C(0x40000000);
/* The contents of this object are gone; its weak references still hold the
 * block. The bits below count them. */
static const uint32_t contents_gone = UINT32_C(0x20000000);
static const uint32_t weak_references = UINT32_C(0x1fffffff);
XR_FUNCDEF void xrt_managed_mark_literal_pending(XrtManagedHeader *value) {
    if (!value->ops->billing->tracks_live_values) return;
    XR_CHECK(xr_signed_rc_read(&value->references) == 1, "only the unpublished literal is classified");
    atomic_store_explicit(&value->flags, literal_backing, memory_order_relaxed);
}
/* The owner that counts this value, or NULL when nothing does. */
static XrtBillingOwner *live_value_owner(const XrtManagedHeader *value) {
    const XrtManagedOps *ops = value->ops;
    return ops->billing->tracks_live_values && (!xr_signed_rc_immortal(&ops->references) ||
        ops == &ops->billing->kinds[XRT_OWNER_KIND_BUFFER_BYTES].ops) &&
        !(atomic_load_explicit(&value->flags, memory_order_relaxed) & literal_backing) ? ops->billing : NULL;
}
static void live_value_retire(const XrtManagedHeader *value, size_t extent) {
    XrtBillingOwner *live = live_value_owner(value);
    if (!live) return;
    size_t bytes = atomic_fetch_sub_explicit(&live->live_bytes, extent, memory_order_relaxed);
    size_t objects = atomic_fetch_sub_explicit(&live->live_objects, 1, memory_order_relaxed);
    XR_CHECK(bytes >= extent && objects, "retirement consumes a counted value exactly once");
}

/* Held bytes grow only by compare-and-swap against the limit: credit is
 * taken without the lock. */
static XrtManagedStatus billing_charge(XrtBillingOwner *owner, size_t bytes) {
    size_t held = atomic_load(&owner->bytes);
    do {
        if (held > owner->limit || bytes > owner->limit - held) return XRT_MANAGED_LIMIT;
    } while (!atomic_compare_exchange_weak(&owner->bytes, &held, held + bytes));
    return XRT_MANAGED_OK;
}
/* Without an armed failure budget a reservation only updates counters; an
 * armed budget takes the lock so that each allocation spends exactly one.
 * Live blocks never outnumber allocations, so the allocation count alone
 * guards both: the owner's block count adds up with the ledgers' deltas and
 * may wrap until they settle.
 * Only the reservation holds the index lock. Provider calls can reenter binding
 * or release independently owned metadata; in-flight reservations stay charged. */
static XrtManagedStatus ledger_reserve(XrtBillingLedger *ledger, size_t bytes);
static XrtManagedStatus billing_reserve(XrtBillingOwner *owner, size_t bytes) {
    if (XR_LIKELY(atomic_load_explicit(&owner->fail_after, memory_order_relaxed) == SIZE_MAX)) {
        XrtBillingLedger *ledger = bytes < LEDGER_BATCH ? ledger_for(owner) : NULL;
        if (XR_LIKELY(ledger != NULL)) return ledger_reserve(ledger, bytes);
        XrtManagedStatus status = billing_charge(owner, bytes);
        if (status != XRT_MANAGED_OK) return status;
        atomic_fetch_add_explicit(&owner->blocks, 1, memory_order_relaxed);
        size_t allocations = atomic_fetch_add_explicit(&owner->allocations, 1, memory_order_relaxed);
        XR_CHECK(allocations < SIZE_MAX - 1, "billing counts stay representable");
        return XRT_MANAGED_OK;
    }
    billing_lock(owner);
    size_t budget = atomic_load(&owner->fail_after);
    XrtManagedStatus status = atomic_load(&owner->allocations) == SIZE_MAX ? XRT_MANAGED_LIMIT :
        !budget ? XRT_MANAGED_OOM : billing_charge(owner, bytes);
    if (status == XRT_MANAGED_OK) {
        atomic_fetch_add(&owner->blocks, 1);
        atomic_fetch_add(&owner->allocations, 1);
        if (budget != SIZE_MAX) atomic_store(&owner->fail_after, budget - 1);
    }
    billing_unlock(owner);
    return status;
}
/* Credit is held bytes that no block uses yet: a caller that allocates often
 * takes it in batches and then allocates from the provider without the
 * owner's counters. It counts as bytes, never as blocks. While an injected
 * failure is armed every take is exact and spends one allocation of the
 * budget, as an allocation would; a batch is taken only with room for
 * many more, so a nearly full owner still fails where its blocks would. */
XR_FUNC bool xrt_billing_credit_batched(const XrtBillingOwner *owner) {
    return atomic_load_explicit(&owner->fail_after, memory_order_relaxed) == SIZE_MAX;
}
XR_FUNC XrtManagedStatus xrt_billing_credit_take(XrtBillingOwner *owner, size_t bytes, size_t batch, size_t *taken) {
    XRT_PROVEN(owner && bytes && taken, "a credit take names its owner, size and output");
    if (batch > bytes && xrt_billing_credit_batched(owner)) {
        size_t held = atomic_load_explicit(&owner->bytes, memory_order_relaxed);
        while (held <= owner->limit && (owner->limit - held) / 64u >= batch) {
            if (atomic_compare_exchange_weak_explicit(&owner->bytes, &held, held + batch, memory_order_relaxed,
                    memory_order_relaxed)) {
                *taken = batch;
                return XRT_MANAGED_OK;
            }
        }
    }
    billing_lock(owner);
    size_t budget = atomic_load(&owner->fail_after);
    XrtManagedStatus status = !budget ? XRT_MANAGED_OOM : billing_charge(owner, bytes);
    if (status == XRT_MANAGED_OK) {
        if (budget != SIZE_MAX) atomic_store(&owner->fail_after, budget - 1);
        *taken = bytes;
    }
    billing_unlock(owner);
    return status;
}
XR_FUNC void xrt_billing_credit_return(XrtBillingOwner *owner, size_t bytes) {
    if (!bytes) return;
    size_t held = atomic_fetch_sub_explicit(&owner->bytes, bytes, memory_order_relaxed);
    XR_CHECK(held >= bytes + sizeof(*owner), "credit returns to the owner that granted it");
}
/* The counts go to the ledger; its credit grows in batches. */
static XrtManagedStatus ledger_reserve(XrtBillingLedger *ledger, size_t bytes) {
    if (ledger->credit < bytes) {
        size_t taken = 0;
        XrtManagedStatus status = xrt_billing_credit_take(ledger->owner, bytes, LEDGER_BATCH, &taken);
        if (status != XRT_MANAGED_OK) return status;
        ledger->credit += taken;
    }
    ledger->credit -= bytes;
    ++ledger->blocks;
    ++ledger->allocations;
    return XRT_MANAGED_OK;
}
/* The ledger a release or a failed reservation goes back through: the
 * same rule a reservation used. An armed failure budget makes every charge
 * exact. */
static XrtBillingLedger *ledger_back(XrtBillingOwner *owner, size_t bytes) {
    return bytes < LEDGER_BATCH && xrt_billing_credit_batched(owner) ? ledger_for(owner) : NULL;
}
static void ledger_keep(XrtBillingLedger *ledger, size_t bytes) {
    ledger->credit += bytes;
    if (ledger->credit > LEDGER_KEEP) {
        size_t back = ledger->credit - LEDGER_BATCH;
        ledger->credit = LEDGER_BATCH;
        xrt_billing_credit_return(ledger->owner, back);
    }
}
XR_FUNC void *xrt_billing_block_allocate(XrtBillingOwner *owner, size_t bytes) {
    return owner->allocator.allocate(owner->allocator.context, bytes);
}
XR_FUNC void xrt_billing_block_free(XrtBillingOwner *owner, void *block, size_t bytes) {
    owner->allocator.deallocate(owner->allocator.context, block, bytes);
}
/* Block counts are exact only once every ledger is settled: a block made
 * through one ledger may be released through another or exactly. Held
 * bytes include every ledger's credit, so they bound each release. */
static void billing_refund(XrtBillingOwner *owner, size_t bytes) {
    XrtBillingLedger *ledger = ledger_back(owner, bytes);
    if (ledger) {
        --ledger->blocks;
        ledger_keep(ledger, bytes);
        return;
    }
    atomic_fetch_sub_explicit(&owner->blocks, 1, memory_order_relaxed);
    size_t held = atomic_fetch_sub(&owner->bytes, bytes);
    XR_CHECK(held >= bytes + sizeof(*owner), "every allocation refunds its original billing owner");
}
static void billing_failed_allocation(XrtBillingOwner *owner, size_t bytes) {
    XrtBillingLedger *ledger = ledger_back(owner, bytes);
    if (ledger) {
        --ledger->blocks;
        --ledger->allocations;
        ledger->credit += bytes;
        return;
    }
    atomic_fetch_sub(&owner->bytes, bytes);
    atomic_fetch_sub(&owner->blocks, 1);
    atomic_fetch_sub(&owner->allocations, 1);
}
static XrtManagedStatus billing_allocate(XrtBillingOwner *owner, size_t bytes, void **out) {
    XrtManagedStatus status = billing_reserve(owner, bytes);
    if (status != XRT_MANAGED_OK) return status;
    void *memory = owner->allocator.allocate(owner->allocator.context, bytes);
    if (!memory) {
        billing_failed_allocation(owner, bytes);
        return XRT_MANAGED_OOM;
    }
    *out = memory;
    return XRT_MANAGED_OK;
}
static void billing_free(XrtBillingOwner *owner, void *memory, size_t bytes) {
    owner->allocator.deallocate(owner->allocator.context, memory, bytes);
    billing_refund(owner, bytes);
}
/* Explicit alignment above the provider's fundamental alignment reserves one
 * slack span and stores the provider pointer in the word in front of the
 * returned address. Billing still counts the requested bytes, so the physical
 * slack never changes a limit decision; only the provider sees the larger
 * block, and it gets the same length back on release. */
static bool aligned_allocation_bytes(size_t bytes, size_t alignment, size_t *physical) {
    if (bytes > SIZE_MAX - alignment - sizeof(void *)) return false;
    *physical = bytes + alignment - 1 + sizeof(void *);
    return true;
}
static XrtManagedStatus billing_allocate_aligned(XrtBillingOwner *owner, size_t bytes,
    size_t alignment, void **out) {
    XRT_PROVEN(alignment && !(alignment & (alignment - 1)) && alignment <= XR_ALIGNMENT_LIMIT,
        "an aligned allocation asks for a supported power-of-two alignment");
    if (alignment <= alignof(XrMaxAlignment)) return billing_allocate(owner, bytes, out);
    size_t physical;
    if (!aligned_allocation_bytes(bytes, alignment, &physical)) return XRT_MANAGED_OVERFLOW;
    XrtManagedStatus status = billing_reserve(owner, bytes);
    if (status != XRT_MANAGED_OK) return status;
    void *base = owner->allocator.allocate(owner->allocator.context, physical);
    if (!base) {
        billing_failed_allocation(owner, bytes);
        return XRT_MANAGED_OOM;
    }
    uintptr_t start = (uintptr_t)base + sizeof(void *);
    uintptr_t aligned = (start + alignment - 1) & ~(uintptr_t)(alignment - 1);
    ((void **)aligned)[-1] = base;
    *out = (void *)aligned;
    return XRT_MANAGED_OK;
}
static void billing_free_aligned(XrtBillingOwner *owner, void *memory, size_t bytes,
    size_t alignment) {
    if (alignment <= alignof(XrMaxAlignment)) { billing_free(owner, memory, bytes); return; }
    size_t physical;
    XR_CHECK(aligned_allocation_bytes(bytes, alignment, &physical),
        "an over-aligned release mirrors its admitted allocation");
    void *base = ((void **)memory)[-1];
    owner->allocator.deallocate(owner->allocator.context, base, physical);
    billing_refund(owner, bytes);
}

XRAY_API XrtManagedStatus xrt_managed_metadata_allocate(XrtBillingOwner *owner, size_t bytes, void **empty) {
    XRT_PROVEN(owner && bytes && empty && !*empty, "metadata is allocated into an empty home");
    return billing_allocate(owner, bytes, empty);
}
XRAY_API void xrt_managed_metadata_free(XrtBillingOwner *owner, void *memory, size_t bytes) {
    XR_CHECK(owner && memory && bytes, "metadata free consumes its exact allocation under a live billing reference");
    billing_free(owner, memory, bytes);
}
XRAY_API XrtManagedStatus xrt_managed_metadata_allocate_aligned(XrtBillingOwner *owner, size_t bytes,
    size_t alignment, void **empty) {
    XRT_PROVEN(owner && bytes && empty && !*empty, "metadata is allocated into an empty home");
    return billing_allocate_aligned(owner, bytes, alignment, empty);
}
XRAY_API void xrt_managed_metadata_free_aligned(XrtBillingOwner *owner, void *memory, size_t bytes,
    size_t alignment) {
    XR_CHECK(owner && memory && bytes, "metadata free consumes its exact allocation under a live billing reference");
    billing_free_aligned(owner, memory, bytes, alignment);
}

XR_UNUSED static bool type_spec_valid(const XrtRuntimeTypeSpec *spec) {
    if (!spec || spec->fixed_size < sizeof(XrtManagedHeader) || spec->alignment < alignof(XrtManagedHeader) ||
        spec->alignment > XR_ALIGNMENT_LIMIT || (spec->alignment & (spec->alignment - 1)) ||
        !lease_valid(spec->code) || (spec->child_count && !spec->child_offsets) ||
        (spec->tail_child_count && !spec->tail_child_offsets) ||
        spec->child_count > (SIZE_MAX - sizeof(XrtRuntimeTypePlan)) / sizeof(size_t) ||
        spec->tail_child_count > (SIZE_MAX - sizeof(XrtRuntimeTypePlan)) / sizeof(size_t) -
            spec->child_count) return false;
    if (spec->stride ? spec->capacity_offset < sizeof(XrtManagedHeader) ||
        spec->fixed_size < sizeof(size_t) || spec->capacity_offset > spec->fixed_size - sizeof(size_t) ||
        spec->capacity_offset % alignof(size_t) : spec->capacity_offset != SIZE_MAX) return false;
    for (size_t i = 0; i < spec->child_count; ++i) {
        size_t offset = spec->child_offsets[i];
        if (offset < sizeof(XrtManagedHeader) || offset % alignof(void *) ||
            offset > spec->fixed_size - sizeof(void *) ||
            (i && offset - spec->child_offsets[i - 1] < sizeof(void *)) ||
            (i && offset < spec->child_offsets[i - 1]) ||
            (spec->stride && offset < spec->capacity_offset + sizeof(size_t) &&
                spec->capacity_offset < offset + sizeof(void *))) return false;
    }
    if (spec->tail_child_count && (spec->stride < sizeof(XrtManagedHeader *) ||
        spec->fixed_size % alignof(XrtManagedHeader *) ||
        spec->stride % alignof(XrtManagedHeader *))) return false;
    for (size_t i = 0; i < spec->tail_child_count; ++i) {
        size_t offset = spec->tail_child_offsets[i];
        if (offset % alignof(XrtManagedHeader *) || offset > spec->stride - sizeof(XrtManagedHeader *) ||
            (i && offset < spec->tail_child_offsets[i - 1]) ||
            (i && offset - spec->tail_child_offsets[i - 1] < sizeof(XrtManagedHeader *))) return false;
    }
    return true;
}
XR_FUNCDEF XrtManagedOps *xrt_billing_kind_ops_dynamic(XrtBillingOwner *owner, XrtOwnerKind kind,
    const XrtRuntimeTypeSpec *spec, XrtManagedPayloadOwners owners) {
    XR_CHECK(owner && (unsigned)kind < XRT_OWNER_KIND_COUNT, "an owner kind names one of its owner's kinds");
    OwnerKind *slot = &owner->kinds[kind];
    if (XR_UNLIKELY(atomic_load_explicit(&slot->state, memory_order_acquire) != OWNER_KIND_READY)) {
        uint8_t empty = OWNER_KIND_EMPTY;
        if (atomic_compare_exchange_strong_explicit(&slot->state, &empty, OWNER_KIND_BUILDING,
                memory_order_acquire, memory_order_acquire)) {
            XR_CHECK(type_spec_valid(spec) && !spec->child_count && !spec->tail_child_count &&
                !spec->code.context && !spec->code.retain && (!owners || (spec->drop_payload && !spec->thaw_payload)),
                "an owner kind has a static schema and code");
            slot->source = spec;
            atomic_init(&slot->plan.references, XR_SIGNED_RC_IMMORTAL);
            slot->plan.billing = owner;
            slot->plan.spec = *spec;
            slot->plan.payload_owners = owners;
            slot->plan.producer = NULL;
            slot->plan.owned_tail_length_offset = SIZE_MAX;
            slot->plan.weak_offset = 0;
            slot->plan.synchronized = false;
            slot->plan.resident = false;
            slot->plan.value = false;
            atomic_init(&slot->ops.references, XR_SIGNED_RC_IMMORTAL);
            atomic_init(&slot->ops.verified, NULL);
            slot->ops.billing = owner;
            slot->ops.plan = &slot->plan;
            slot->ops.next = NULL;
            atomic_store_explicit(&slot->state, OWNER_KIND_READY, memory_order_release);
        } else {
            while (atomic_load_explicit(&slot->state, memory_order_acquire) != OWNER_KIND_READY) XR_CPU_PAUSE();
        }
    }
    XR_CHECK(slot->source == spec && slot->plan.payload_owners == owners,
        "every user describes an owner kind with the same static spec");
    return &slot->ops;
}
XR_FUNCDEF XrtManagedOps *xrt_billing_kind_ops(XrtBillingOwner *owner, XrtOwnerKind kind,
    const XrtRuntimeTypeSpec *spec) {
    return xrt_billing_kind_ops_dynamic(owner, kind, spec, NULL);
}
XR_FUNCDEF bool xrt_managed_owner_kind(const XrtManagedHeader *value, XrtOwnerKind kind) {
    return value && value->ops && (unsigned)kind < XRT_OWNER_KIND_COUNT &&
        value->ops == &value->ops->billing->kinds[kind].ops;
}
XR_UNUSED static bool prefix_count_offset_valid(const XrtRuntimeTypeSpec *spec, size_t offset) {
    if (offset == SIZE_MAX) return true;
    if (!spec->tail_child_count || offset < sizeof(XrtManagedHeader) ||
        offset > spec->fixed_size - sizeof(size_t) || offset % alignof(size_t) || offset == spec->capacity_offset)
        return false;
    for (size_t i = 0; i < spec->child_count; ++i) {
        size_t child = spec->child_offsets[i];
        if (child < offset + sizeof(size_t) && offset < child + sizeof(XrtManagedHeader *)) return false;
    }
    return true;
}
static XrtManagedStatus runtime_type_plan_new(XrtBillingOwner *owner, const XrtRuntimeTypeSpec *spec,
    size_t owned_tail_length_offset, bool synchronized, bool value,
    XrtManagedPayloadOwners payload_owners, XrtManagedChildActive child_active, XrtRuntimeTypePlan **output) {
    /* Every spec is a static layout the runtime or generated code declares. */
    XRT_PROVEN(owner && output && !*output && type_spec_valid(spec) &&
        prefix_count_offset_valid(spec, owned_tail_length_offset), "a type plan is built from a valid static layout");
    if (!xrt_billing_owner_retain(owner)) return XRT_MANAGED_REFCOUNT;
    if (!lease_take(spec->code)) { xrt_billing_owner_drop(owner); return XRT_MANAGED_REFCOUNT; }
    size_t bytes = sizeof(XrtRuntimeTypePlan) + (spec->child_count + spec->tail_child_count) * sizeof(size_t);
    void *memory = NULL;
    XrtManagedStatus status = billing_allocate(owner, bytes, &memory);
    if (status != XRT_MANAGED_OK) { lease_drop(spec->code); xrt_billing_owner_drop(owner); return status; }
    XrtRuntimeTypePlan *plan = memory;
    atomic_init(&plan->references, -1);
    plan->billing = owner; plan->spec = *spec;
    plan->payload_owners = payload_owners;
    plan->producer = NULL;
    plan->child_active = child_active;
    plan->owned_tail_length_offset = owned_tail_length_offset;
    plan->weak_offset = 0;
    plan->synchronized = synchronized;
    plan->resident = false;
    plan->value = value;
    size_t *fields = (size_t *)(plan + 1);
    if (spec->child_count) memcpy(fields, spec->child_offsets, spec->child_count * sizeof(size_t));
    plan->spec.child_offsets = fields;
    fields += spec->child_count;
    if (spec->tail_child_count) memcpy(fields, spec->tail_child_offsets, spec->tail_child_count * sizeof(size_t));
    plan->spec.tail_child_offsets = fields;
    *output = plan;
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_runtime_type_plan_new(XrtBillingOwner *owner,
    const XrtRuntimeTypeSpec *spec, XrtRuntimeTypePlan **output) {
    return runtime_type_plan_new(owner, spec, SIZE_MAX, false, false, NULL, NULL, output);
}
XR_FUNCDEF XrtManagedStatus xrt_runtime_type_plan_new_value(XrtBillingOwner *owner,
    const XrtRuntimeTypeSpec *spec, size_t length_offset, XrtRuntimeTypePlan **output) {
    /* Bulk release frees the storage directly: no destructor may own more. */
    XRT_PROVEN(spec && !spec->drop_payload, "a value type owns nothing beyond its declared fields");
    return runtime_type_plan_new(owner, spec, length_offset, false, true, NULL, NULL, output);
}
XR_FUNCDEF XrtManagedStatus xrt_runtime_type_plan_new_dynamic(XrtBillingOwner *owner,
    const XrtRuntimeTypeSpec *spec, XrtManagedPayloadOwners payload_owners, XrtRuntimeTypePlan **output) {
    XRT_PROVEN(spec && spec->drop_payload && !spec->thaw_payload && payload_owners,
        "a dynamic type drops and visits its payload owners");
    return runtime_type_plan_new(owner, spec, SIZE_MAX, false, false, payload_owners, NULL, output);
}
static XrtManagedStatus handle_owners(XrtManagedHeader *owner, void *context, XrtManagedOwnerVisitor visit,
    void *visitor) {
    (void)owner, (void)context, (void)visit, (void)visitor;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_runtime_type_plan_new_handle(XrtBillingOwner *owner,
    const XrtRuntimeTypeSpec *spec, XrtRuntimeTypePlan **output) {
    XRT_PROVEN(spec && !spec->child_count && !spec->tail_child_count, "a handle type declares no owned fields");
    return xrt_runtime_type_plan_new_dynamic(owner, spec, handle_owners, output);
}
XR_FUNCDEF XrtManagedStatus xrt_runtime_type_plan_new_weak(XrtBillingOwner *owner,
    const XrtRuntimeTypeSpec *spec, size_t target_offset, XrtRuntimeTypePlan **output) {
    XRT_PROVEN(spec && target_offset >= sizeof(XrtManagedHeader) && target_offset % alignof(XrtManagedHeader *) == 0 &&
        target_offset <= UINT32_MAX && target_offset <= spec->fixed_size - sizeof(XrtManagedHeader *),
        "a weak type names its object in its own row");
    XrtManagedStatus status = xrt_runtime_type_plan_new_handle(owner, spec, output);
    if (status == XRT_MANAGED_OK) (*output)->weak_offset = (uint32_t)target_offset;
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_runtime_type_plan_new_tagged(XrtBillingOwner *owner,
    const XrtRuntimeTypeSpec *spec, XrtManagedChildActive child_active, XrtRuntimeTypePlan **output) {
    XRT_PROVEN(spec && child_active && (spec->child_count || spec->tail_child_count) &&
        !spec->drop_payload && !spec->thaw_payload, "a tagged type selects among its declared children");
    return runtime_type_plan_new(owner, spec, SIZE_MAX, false, false, NULL, child_active, output);
}
XR_FUNCDEF XrtManagedStatus xrt_runtime_type_plan_new_synchronized(XrtBillingOwner *owner,
    const XrtRuntimeTypeSpec *spec, XrtRuntimeTypePlan **output) {
    XRT_PROVEN(spec && !spec->child_count && !spec->tail_child_count, "a synchronized type declares no owned fields");
    return runtime_type_plan_new(owner, spec, SIZE_MAX, true, false, NULL, NULL, output);
}
XR_FUNCDEF XrtManagedStatus xrt_runtime_type_plan_new_identified(XrtBillingOwner *owner,
    const XrtRuntimeTypeSpec *spec, const void *producer, XrtRuntimeTypePlan **output) {
    XRT_PROVEN(producer, "an identified synchronized plan has a private producer key");
    XrtManagedStatus status = xrt_runtime_type_plan_new_synchronized(owner, spec, output);
    if (status == XRT_MANAGED_OK) (*output)->producer = producer;
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_runtime_type_plan_new_resident(XrtBillingOwner *owner,
    const XrtRuntimeTypeSpec *spec, const void *producer, XrtRuntimeTypePlan **output) {
    XRT_PROVEN(spec && spec->drop_payload && !spec->stride, "a resident type takes back its fixed storage");
    XrtManagedStatus status = xrt_runtime_type_plan_new_identified(owner, spec, producer, output);
    if (status == XRT_MANAGED_OK) (*output)->resident = true;
    return status;
}
XRAY_API bool xrt_runtime_type_plan_retain(XrtRuntimeTypePlan *plan) {
    return plan && xr_signed_rc_retain(&plan->references);
}
XRAY_API void xrt_runtime_type_plan_drop(XrtRuntimeTypePlan *plan) {
    if (!plan || !metadata_last(&plan->references)) return;
    XrtBillingOwner *owner = plan->billing;
    XrtManagedLease code = plan->spec.code;
    size_t bytes = sizeof(*plan) + (plan->spec.child_count + plan->spec.tail_child_count) * sizeof(size_t);
    billing_free(owner, plan, bytes);
    lease_drop(code);
    xrt_billing_owner_drop(owner);
}

static XrtManagedOps *ops_find(XrtBillingOwner *owner, const XrtRuntimeTypePlan *plan) {
    for (XrtManagedOps *ops = owner->weak_ops; ops; ops = ops->next)
        if (ops->plan == plan) return ops;
    return NULL;
}
static void ops_dispose(XrtManagedOps *ops) {
    XrtBillingOwner *owner = ops->billing;
    XrtRuntimeTypePlan *plan = ops->plan;
    billing_free(owner, ops, sizeof(*ops));
    xrt_runtime_type_plan_drop(plan);
    xrt_billing_owner_drop(owner);
}
XRAY_API XrtManagedStatus xrt_managed_ops_bind(XrtBillingOwner *owner,
    XrtRuntimeTypePlan *plan, XrtManagedOps **output) {
    XRT_PROVEN(owner && plan && output && !*output, "Ops are bound into an empty home");
    billing_lock(owner);
    XrtManagedOps *existing = ops_find(owner, plan);
    XrtManagedStatus status =
        existing && !xr_signed_rc_retain(&existing->references) ? XRT_MANAGED_REFCOUNT : XRT_MANAGED_OK;
    billing_unlock(owner);
    if (status != XRT_MANAGED_OK || existing) {
        if (status == XRT_MANAGED_OK) *output = existing;
        return status;
    }
    if (!xrt_billing_owner_retain(owner)) return XRT_MANAGED_REFCOUNT;
    if (!xrt_runtime_type_plan_retain(plan)) { xrt_billing_owner_drop(owner); return XRT_MANAGED_REFCOUNT; }
    void *memory = NULL;
    status = billing_allocate(owner, sizeof(XrtManagedOps), &memory);
    if (status != XRT_MANAGED_OK) {
        xrt_runtime_type_plan_drop(plan); xrt_billing_owner_drop(owner); return status;
    }
    XrtManagedOps *candidate = memory;
    atomic_init(&candidate->references, -1);
    atomic_init(&candidate->verified, NULL);
    candidate->billing = owner; candidate->plan = plan;
    billing_lock(owner);
    existing = ops_find(owner, plan);
    status = existing && !xr_signed_rc_retain(&existing->references) ? XRT_MANAGED_REFCOUNT : XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK && !existing) {
        candidate->next = owner->weak_ops; owner->weak_ops = candidate;
    }
    billing_unlock(owner);
    if (status != XRT_MANAGED_OK || existing) ops_dispose(candidate);
    if (status == XRT_MANAGED_OK) *output = existing ? existing : candidate;
    return status;
}
XRAY_API bool xrt_managed_ops_retain(XrtManagedOps *ops) {
    return ops && xr_signed_rc_retain(&ops->references);
}
XRAY_API void xrt_managed_ops_drop(XrtManagedOps *ops) {
    if (!ops) return;
    /* A release that leaves a reference behind cannot race with a lookup that
     * revives the descriptor: only a possibly last one takes the index lock. */
    if (xr_signed_rc_release_unless_last(&ops->references)) return;
    XrtBillingOwner *owner = ops->billing;
    billing_lock(owner);
    bool last = metadata_last(&ops->references);
    if (last) {
        XrtManagedOps **slot = &owner->weak_ops;
        while (*slot && *slot != ops) slot = &(*slot)->next;
        XR_CHECK(*slot == ops, "last descriptor release unlinks the same weak index entry");
        *slot = ops->next;
    }
    billing_unlock(owner);
    if (last) ops_dispose(ops);
}
/* A ledger's stock for ops, if it has or can claim one. Claiming for a new
 * descriptor may give back the stock of another. */
static void stock_return(XrtLedgerStock *stock) {
    if (stock->held > 1)
        XR_CHECK(xr_signed_rc_release_many(&stock->ops->references, (int32_t)stock->held - 1),
            "a ledger's descriptor stock is part of the descriptor's count");
    XrtManagedOps *ops = stock->ops;
    bool held = stock->held != 0;
    *stock = (XrtLedgerStock){0};
    if (held) xrt_managed_ops_drop(ops);
}
static XrtLedgerStock *ledger_stock(XrtBillingLedger *ledger, XrtManagedOps *ops, bool claim) {
    XrtLedgerStock *empty = NULL;
    for (unsigned at = 0; at < XRT_LEDGER_STOCKS; ++at) {
        XrtLedgerStock *stock = &ledger->stocks[at];
        if (stock->ops == ops) return stock;
        if (!stock->ops && !empty) empty = stock;
    }
    if (!empty && claim) {
        empty = &ledger->stocks[ledger->next_stock++ % XRT_LEDGER_STOCKS];
        stock_return(empty);
    }
    if (empty) empty->ops = ops;
    return empty;
}
/* An object holds its descriptor, which holds the owner. An owner kind's
 * descriptor is the owner's own and holds nothing, so objects of a kind
 * hold the owner. A thread with a ledger for the owner takes either
 * reference from the ledger's stock, which it refills in batches. */
static bool object_refs_take(XrtManagedOps *ops) {
    XrtBillingOwner *owner = ops->billing;
    XrtBillingLedger *ledger = ledger_for(owner);
    if (xr_signed_rc_immortal(&ops->references)) {
        if (!ledger) return xrt_billing_owner_retain(owner);
        if (!ledger->owner_refs) {
            if (!xr_signed_rc_retain_many(&owner->references, STOCK_BATCH)) return false;
            ledger->owner_refs = STOCK_BATCH;
        }
        --ledger->owner_refs;
        return true;
    }
    XrtLedgerStock *stock = ledger ? ledger_stock(ledger, ops, true) : NULL;
    if (!stock) return xrt_managed_ops_retain(ops);
    if (!stock->held) {
        if (!xr_signed_rc_retain_many(&ops->references, STOCK_BATCH)) return false;
        stock->held = STOCK_BATCH;
    }
    --stock->held;
    return true;
}
static void object_refs_drop(XrtManagedOps *ops) {
    XrtBillingOwner *owner = ops->billing;
    XrtBillingLedger *ledger = ledger_for(owner);
    if (xr_signed_rc_immortal(&ops->references)) {
        if (!ledger) { xrt_billing_owner_drop(owner); return; }
        if (ledger->owner_refs >= STOCK_KEEP) {
            XR_CHECK(xr_signed_rc_release_many(&owner->references, STOCK_BATCH),
                "a ledger's owner stock is part of the owner's count");
            ledger->owner_refs -= STOCK_BATCH;
        }
        ++ledger->owner_refs;
        return;
    }
    XrtLedgerStock *stock = ledger ? ledger_stock(ledger, ops, false) : NULL;
    if (!stock) { xrt_managed_ops_drop(ops); return; }
    if (stock->held >= STOCK_KEEP) {
        XR_CHECK(xr_signed_rc_release_many(&ops->references, STOCK_BATCH),
            "a ledger's descriptor stock is part of the descriptor's count");
        stock->held -= STOCK_BATCH;
    }
    ++stock->held;
}
XR_FUNCDEF void xrt_billing_ledger_settle(XrtBillingLedger *ledger) {
    XrtBillingOwner *owner = ledger->owner;
    if (!owner) return;
    for (unsigned at = 0; at < XRT_LEDGER_STOCKS; ++at) stock_return(&ledger->stocks[at]);
    if (ledger->owner_refs)
        XR_CHECK(xr_signed_rc_release_many(&owner->references, (int32_t)ledger->owner_refs),
            "a ledger settles while its owner has another holder");
    if (ledger->credit) xrt_billing_credit_return(owner, ledger->credit);
    atomic_fetch_add_explicit(&owner->blocks, ledger->blocks, memory_order_relaxed);
    atomic_fetch_add_explicit(&owner->allocations, ledger->allocations, memory_order_relaxed);
    *ledger = (XrtBillingLedger){.owner=owner, .home=ledger->home};
}
XR_FUNCDEF const XrtRuntimeTypeSpec *xrt_managed_producer_spec(const XrtManagedHeader *owner,
    bool (*retain)(void *), void (*drop)(void *)) {
    return owner ? xrt_managed_ops_producer_spec(owner->ops, retain, drop) : NULL;
}
XR_FUNCDEF const XrtRuntimeTypeSpec *xrt_managed_ops_producer_spec(const XrtManagedOps *ops,
    bool (*retain)(void *), void (*drop)(void *)) {
    XRT_PROVEN(ops && retain && drop, "a producer names both of its callbacks");
    const XrtRuntimeTypeSpec *spec = &ops->plan->spec;
    return spec->code.retain == retain && spec->code.drop == drop ? spec : NULL;
}
XR_FUNCDEF bool xrt_managed_layout_matches(const XrtManagedHeader *owner, const XrtRuntimeTypeSpec *expected) {
    if (!owner || !owner->ops || !expected || (expected->child_count && !expected->child_offsets) ||
        (expected->tail_child_count && !expected->tail_child_offsets) ||
        owner->ops->plan->owned_tail_length_offset != SIZE_MAX || owner->ops->plan->child_active) return false;
    const XrtRuntimeTypeSpec *actual = &owner->ops->plan->spec;
    return actual->fixed_size == expected->fixed_size && actual->alignment == expected->alignment &&
        actual->capacity_offset == expected->capacity_offset && actual->stride == expected->stride &&
        actual->child_count == expected->child_count && actual->tail_child_count == expected->tail_child_count &&
        actual->drop_payload == expected->drop_payload && actual->thaw_payload == expected->thaw_payload &&
        actual->code.context == expected->code.context &&
        actual->code.retain == expected->code.retain && actual->code.drop == expected->code.drop &&
        (!actual->child_count || !memcmp(actual->child_offsets, expected->child_offsets,
            actual->child_count * sizeof(size_t))) &&
        (!actual->tail_child_count || !memcmp(actual->tail_child_offsets, expected->tail_child_offsets,
            actual->tail_child_count * sizeof(size_t)));
}
/* A descriptor's plan never changes and a static layout never moves, so a
 * positive match is remembered on the descriptor itself. A new descriptor,
 * even at a reused address, starts without one. */
XR_FUNCDEF bool xrt_managed_layout_matches_static(const XrtManagedHeader *owner, const XrtRuntimeTypeSpec *expected) {
    if (!owner || !owner->ops || !expected) return false;
    XrtManagedOps *ops = (XrtManagedOps *)owner->ops;
    if (atomic_load_explicit(&ops->verified, memory_order_relaxed) == expected) return true;
    if (!xrt_managed_layout_matches(owner, expected)) return false;
    atomic_store_explicit(&ops->verified, expected, memory_order_relaxed);
    return true;
}

static bool allocation_extent(const XrtRuntimeTypePlan *plan, const XrtManagedHeader *value,
    size_t *bytes) {
    *bytes = plan->spec.fixed_size;
    if (!plan->spec.stride) return true;
    size_t capacity;
    memcpy(&capacity, (const unsigned char *)value + plan->spec.capacity_offset, sizeof(capacity));
    if (capacity > (SIZE_MAX - *bytes) / plan->spec.stride) return false;
    *bytes += capacity * plan->spec.stride;
    return true;
}
static bool allocation_children(const XrtRuntimeTypeSpec *spec, size_t bytes, size_t *count) {
    if (bytes < spec->fixed_size || (spec->stride ? (bytes - spec->fixed_size) % spec->stride :
        bytes != spec->fixed_size)) return false;
    size_t capacity = spec->stride ? (bytes - spec->fixed_size) / spec->stride : 0;
    if (spec->tail_child_count && capacity > (SIZE_MAX - spec->child_count) / spec->tail_child_count)
        return false;
    *count = spec->child_count + capacity * spec->tail_child_count;
    return true;
}
static bool allocation_owned_children(const XrtManagedHeader *value, size_t bytes, size_t *count) {
    const XrtRuntimeTypePlan *plan = value->ops->plan;
    const XrtRuntimeTypeSpec *spec = &plan->spec;
    if (!allocation_children(spec, bytes, count)) return false;
    if (plan->owned_tail_length_offset == SIZE_MAX) return true;
    size_t length;
    memcpy(&length, (const unsigned char *)value + plan->owned_tail_length_offset, sizeof(length));
    if (length > (bytes - spec->fixed_size) / spec->stride) return false;
    *count = spec->child_count + length * spec->tail_child_count;
    return true;
}
/* A live payload's capacity and owned length are written only by its own
 * type's runtime code, so its physical extent and owned children always fit. */
static size_t owned_children(const XrtManagedHeader *value, size_t *extent) {
    size_t bytes = 0, children = 0;
    bool fits = allocation_extent(value->ops->plan, value, &bytes) && allocation_owned_children(value, bytes, &children);
    XRT_PROVEN(fits, "a live payload keeps a whole extent and an owned length within it");
    (void)fits;
    if (extent) *extent = bytes;
    return children;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_grow_unique_scalar_tail(XrtManagedHeader **binding,
    XrtManagedOps *expected, size_t bytes, XrtManagedHeader **grown) {
    XRT_PROVEN(binding && *binding && expected && grown && !*grown && binding != grown,
        "a tail grows from a live binding into a separate empty home");
    XrtManagedHeader *value = *binding;
    XrtBillingOwner *billing = expected->billing;
    if (value->ops != expected || billing->allocator.allocate != default_allocate ||
        xr_signed_rc_read(&value->references) != 1 ||
        atomic_load_explicit(&value->flags, memory_order_relaxed)) return XRT_MANAGED_OK;
    const XrtRuntimeTypeSpec *spec = &expected->plan->spec;
    size_t previous, children;
    bool fits = allocation_extent(expected->plan, value, &previous) && allocation_children(spec, bytes, &children);
    XRT_PROVEN(spec->stride && !spec->child_count && !spec->tail_child_count && !spec->drop_payload &&
        spec->alignment <= alignof(XrMaxAlignment) && fits && previous < bytes,
        "a scalar tail grows to a larger whole-row extent");
    (void)fits;

    /* Preserve the replacement factory's reference and full quota checks.
     * The live binding still owns its original leases through the resize. */
    if (!xrt_managed_ops_retain(expected)) return XRT_MANAGED_REFCOUNT;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_ops_drop(expected);
        return XRT_MANAGED_REFCOUNT;
    }
    XrtManagedStatus status = billing_reserve(billing, bytes);
    if (status == XRT_MANAGED_OK) {
        XrtManagedHeader *replacement = xr_realloc(value, bytes);
        if (!replacement) {
            billing_failed_allocation(billing, bytes);
            status = XRT_MANAGED_OOM;
        } else {
            size_t capacity = (bytes - spec->fixed_size) / spec->stride;
            xr_signed_rc_initialize(&replacement->references);
            atomic_init(&replacement->flags, 0);
            memcpy((unsigned char *)replacement + spec->capacity_offset, &capacity, sizeof(capacity));
            XrtBillingOwner *live = live_value_owner(replacement);
            if (live) atomic_fetch_add_explicit(&live->live_bytes, bytes - previous, memory_order_relaxed);
            *binding = replacement;
            *grown = replacement;
            billing_refund(billing, previous);
        }
    }
    xrt_billing_owner_drop(billing);
    xrt_managed_ops_drop(expected);
    return status;
}
static const uint32_t retirement_cursor = UINT32_C(0x80000000);
_Static_assert(sizeof(size_t) <= sizeof(XrtManagedHeader *), "a dead child slot holds its cursor bytes");

/* The logical inventory concatenates the fixed fields with its owned rows.
 * Its first two slots provide the same continuation regardless of region. */
static size_t child_offset(const XrtManagedHeader *value, size_t index) {
    const XrtRuntimeTypeSpec *spec = &value->ops->plan->spec;
    size_t offset;
    if (index < spec->child_count) offset = spec->child_offsets[index];
    else {
        index -= spec->child_count;
        offset = spec->fixed_size + index / spec->tail_child_count * spec->stride +
            spec->tail_child_offsets[index % spec->tail_child_count];
    }
    return offset;
}
static void *child_field(XrtManagedHeader *value, size_t index) {
    return (unsigned char *)value + child_offset(value, index);
}
static void *live_child_field(XrtManagedHeader *value, size_t index) {
    size_t offset = child_offset(value, index);
    XrtManagedChildActive active = value->ops->plan->child_active;
    return !active || active(value, offset) ? (unsigned char *)value + offset : NULL;
}
static XrtManagedHeader *child_read(XrtManagedHeader *value, size_t index) {
    const void *field = live_child_field(value, index);
    XrtManagedHeader *child = NULL;
    if (field) memcpy(&child, field, sizeof(child));
    return child;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_owners_traverse(XrtManagedHeader *owner, XrtManagedOwnerVisitor visit,
    void *context) {
    const XrtRuntimeTypePlan *plan = owner->ops->plan;
    XRT_PROVEN(!plan->spec.drop_payload || plan->payload_owners, "a traversed type discloses every owned edge");
    const size_t children = owned_children(owner, NULL);
    XrtManagedStatus status = XRT_MANAGED_OK;
    for (size_t index = 0; index < children && status == XRT_MANAGED_OK; ++index) {
        XrtManagedHeader **slot = live_child_field(owner, index);
        if (slot) status = visit(context, slot);
    }
    return status == XRT_MANAGED_OK && plan->payload_owners ?
        plan->payload_owners(owner, plan->spec.code.context, visit, context) : status;
}
#include "xnative_managed_publication.inc.c"

static void child_store(XrtManagedHeader *value, size_t index, XrtManagedHeader *child) {
    memcpy(child_field(value, index), &child, sizeof(child));
}
static XrtManagedHeader *child_take_field(void *field) {
    XrtManagedHeader *child = NULL;
    if (field) {
        XrtManagedHeader *empty = NULL;
        memcpy(&child, field, sizeof(child));
        memcpy(field, &empty, sizeof(empty));
    }
    return child;
}
static XrtManagedHeader *child_take(XrtManagedHeader *value, size_t index) {
    return child_take_field(live_child_field(value, index));
}
static void cursor_store(XrtManagedHeader *value, size_t index) {
    memcpy(child_field(value, 1), &index, sizeof(index));
}
static bool value_release_last(XrtManagedHeader *value) {
    if (!value) return false;
    XrSignedRcRelease released = xr_signed_rc_release(&value->references);
    XR_CHECK(released != XR_SIGNED_RC_INVALID, "managed value reference count underflow");
    return released == XR_SIGNED_RC_LAST;
}

/* Where a release goes on behind an object: at its parent, which has more
 * children, at an object that waits for its turn, or at a note of such an
 * object. The low bits of the address say which; zero ends the release. */
typedef uintptr_t Continuation;
enum { continue_parent = 1u, continue_note = 2u, continue_kinds = 3u, waiting_literal = 4u };
_Static_assert(sizeof(Continuation) == sizeof(XrtManagedHeader *) &&
    alignof(XrtManagedHeader) > (continue_kinds | waiting_literal), "a dead child slot holds a continuation");

/* No continuation is stored before LAST. Slot zero then holds it. Slot one
 * remains a real owner until taken; only the phase bit permits cursor reads. */
static bool retirement_next(XrtManagedHeader *value, Continuation behind,
    bool entering, size_t children, XrtManagedHeader **child) {
    if (entering) {
        XR_CHECK(xr_signed_rc_read(&value->references) == 0, "only a last release owns retirement storage");
        XR_CHECK(!(atomic_load_explicit(&value->flags, memory_order_relaxed) & retirement_cursor),
            "live flags exclude the dead cursor phase");
        if (!children) return false;
        *child = child_take(value, 0);
        memcpy(child_field(value, 0), &behind, sizeof(behind));
        return true;
    }
    if (children < 2) return false;
    if (!(atomic_load_explicit(&value->flags, memory_order_relaxed) & retirement_cursor)) {
        *child = child_take(value, 1);
        cursor_store(value, 2);
        atomic_fetch_or_explicit(&value->flags, retirement_cursor, memory_order_relaxed);
        return true;
    }
    size_t index;
    memcpy(&index, child_field(value, 1), sizeof(index));
    XR_CHECK(index >= 2 && index <= children, "a dead cursor stays within the owned schema");
    /* Only a last release needs a turn of its own. An empty slot and a child
     * that others still hold are done with here, one after the other. */
    for (; index < children; ++index) {
        void *field = live_child_field(value, index);
        XrtManagedHeader *held = NULL;
        if (field) memcpy(&held, field, sizeof(held));
        if (!held) continue;
        if (!xr_signed_rc_release_unless_last(&held->references)) break;
        memset(field, 0, sizeof(held));
    }
    if (index == children) return false;
    *child = child_take(value, index);
    cursor_store(value, index + 1);
    return true;
}

static void managed_block_free(XrtManagedHeader *value, size_t bytes) {
    XrtManagedOps *ops = (XrtManagedOps *)value->ops;
    billing_free_aligned(ops->billing, value, bytes, ops->plan->spec.alignment);
    object_refs_drop(ops);
}
/* Whether weak references keep the block of an object that lost its contents.
 * The last of them then frees it. Only an owner adds one, so an object without
 * any here gets none. */
static bool weak_outlives(XrtManagedHeader *value) {
    return XR_UNLIKELY(atomic_load_explicit(&value->flags, memory_order_acquire) & weak_references) &&
        (atomic_fetch_or_explicit(&value->flags, contents_gone, memory_order_acq_rel) & weak_references);
}
XR_FUNCDEF bool xrt_managed_weak_retain(XrtManagedHeader *value) {
    XRT_PROVEN(value && xr_signed_rc_read(&value->references), "an owner makes a weak reference");
    uint32_t flags = atomic_load_explicit(&value->flags, memory_order_relaxed);
    do {
        if ((flags & weak_references) == weak_references) return false;
    } while (!atomic_compare_exchange_weak_explicit(&value->flags, &flags, flags + 1,
        memory_order_relaxed, memory_order_relaxed));
    return true;
}
XR_FUNCDEF void xrt_managed_weak_drop(XrtManagedHeader *value) {
    const uint32_t before = atomic_fetch_sub_explicit(&value->flags, 1, memory_order_acq_rel);
    XR_CHECK(before & weak_references, "a weak reference is given back once");
    if ((before & weak_references) != 1 || !(before & contents_gone)) return;
    size_t bytes;
    XR_CHECK(allocation_extent(value->ops->plan, value, &bytes), "an object keeps its extent after its contents");
    managed_block_free(value, bytes);
}
XR_FUNCDEF XrtManagedStatus xrt_managed_weak_upgrade(XrtManagedHeader *value, bool *alive) {
    *alive = xr_signed_rc_retain(&value->references);
    return *alive || !xr_signed_rc_read(&value->references) ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT;
}

/* The fields of a type say where its owners are, so allocation_dispose finds
 * them. Tags, a queue or a map say it only to drop_payload, which passes what it
 * releases to xrt_managed_drop_within. The objects that lose their last owner
 * there wait in this list until drop_payload is done: no destructor runs inside
 * another one, so a chain of any length takes one frame. */
typedef struct RetirementList {
    const XrtManagedHeader *dying;
    Continuation first, last;
    struct RetirementList *outer;
} RetirementList;
static XR_THREAD_LOCAL RetirementList *retirement_list;
/* Stands for a waiting object whose header its weak references still read. */
typedef struct RetirementNote {
    XrtManagedHeader *object;
    Continuation behind;
} RetirementNote;

static void *continuation_address(Continuation at) {
    return (void *)(at & ~(Continuation)continue_kinds);
}
/* Nobody else reads the count and the flags of a dead object without weak
 * references, so they hold what comes behind it while it waits. */
static void waiting_link(Continuation at, Continuation behind) {
    if (at & continue_note) {
        ((RetirementNote *)continuation_address(at))->behind = behind;
        return;
    }
    XrtManagedHeader *value = continuation_address(at);
    const uint32_t flags = atomic_load_explicit(&value->flags, memory_order_relaxed);
    XR_CHECK(!(flags & ~literal_backing), "a waiting object keeps no live flag");
    const uint64_t word = (uint64_t)behind | (flags ? waiting_literal : 0u);
    atomic_store_explicit(&value->references, (int32_t)(uint32_t)(word >> 32), memory_order_relaxed);
    atomic_store_explicit(&value->flags, (uint32_t)word, memory_order_relaxed);
}
static Continuation waiting_take(Continuation at, XrtManagedHeader **object) {
    if (at & continue_note) {
        RetirementNote *note = continuation_address(at);
        const Continuation behind = note->behind;
        *object = note->object;
        xr_free(note);
        return behind;
    }
    XrtManagedHeader *value = *object = continuation_address(at);
    const uint64_t high = (uint32_t)atomic_load_explicit(&value->references, memory_order_relaxed);
    const uint64_t word = high << 32 | atomic_load_explicit(&value->flags, memory_order_relaxed);
    atomic_store_explicit(&value->references, 0, memory_order_relaxed);
    atomic_store_explicit(&value->flags, word & waiting_literal ? literal_backing : 0u, memory_order_relaxed);
    return (Continuation)(word & ~(uint64_t)waiting_literal);
}

static Continuation retirement_finish(XrtManagedHeader *value, Continuation behind,
    size_t children, size_t bytes, bool committed) {
    const XrtRuntimeTypePlan *plan = value->ops->plan;
    if (XR_UNLIKELY(plan->resident)) {
        plan->spec.drop_payload(value, plan->spec.code.context);
        return behind;
    }
    if (children) {
        memcpy(&behind, child_field(value, 0), sizeof(behind));
        child_store(value, 0, NULL);
    }
    if (children > 1) child_store(value, 1, NULL);
    atomic_fetch_and_explicit(&value->flags, ~retirement_cursor, memory_order_relaxed);
    if (plan->spec.stride) {
        size_t capacity = (bytes - plan->spec.fixed_size) / plan->spec.stride;
        memcpy((unsigned char *)value + plan->spec.capacity_offset, &capacity, sizeof(capacity));
    }
    if (plan->spec.drop_payload) {
        RetirementList list = {.dying = value, .outer = retirement_list};
        retirement_list = &list;
        plan->spec.drop_payload(value, plan->spec.code.context);
        retirement_list = list.outer;
        if (list.first) {
            waiting_link(list.last, behind);
            behind = list.first;
        }
    }
    if (committed) live_value_retire(value, bytes);
    if (!weak_outlives(value)) managed_block_free(value, bytes);
    return behind;
}
static void allocation_dispose(XrtManagedHeader *root, size_t root_bytes, bool committed) {
    XrtManagedHeader *value = root;
    Continuation behind = 0;
    bool entering = true;
    for (;;) {
        size_t bytes = root_bytes, children;
        if (value != root)
            XR_CHECK(allocation_extent(value->ops->plan, value, &bytes), "published physical extent remains representable");
        XR_CHECK(allocation_owned_children(value, bytes, &children),
            "physical extent bounds every fixed and repeated owned slot");
        XrtManagedHeader *child = NULL;
        if (retirement_next(value, behind, entering, children, &child)) {
            entering = value_release_last(child);
            if (entering) {
                behind = (Continuation)value | continue_parent;
                value = child;
            }
            continue;
        }
        const bool last = value == root;
        behind = retirement_finish(value, behind, children, bytes, committed || !last);
        if (last) root = NULL;
        if (!behind) return;
        entering = !(behind & continue_parent);
        if (entering) behind = waiting_take(behind, &value);
        else value = continuation_address(behind);
    }
}
XR_UNUSED static bool allocation_whole(const XrtRuntimeTypeSpec *spec, size_t bytes) {
    size_t children;
    return allocation_children(spec, bytes, &children);
}
static XrtManagedStatus managed_prepare(XrtManagedOps *ops, size_t bytes, bool clear_tail,
    XrtManagedPending *pending) {
    XRT_PROVEN(ops && pending && !pending->value && !pending->allocation_bytes, "a payload is prepared into an empty token");
    const XrtRuntimeTypeSpec *spec = &ops->plan->spec;
    XRT_PROVEN(clear_tail || (spec->stride && !spec->child_count && !spec->tail_child_count && !spec->drop_payload),
        "only a scalar tail is left uncleared");
    /* Callers size payloads from the same spec, with checked arithmetic. */
    XRT_PROVEN(allocation_whole(spec, bytes), "a payload is a whole number of rows");
    /* An owned length says which rows of such a tail are initialized. */
    if (ops->plan->owned_tail_length_offset != SIZE_MAX) clear_tail = false;
    if (!object_refs_take(ops)) return XRT_MANAGED_REFCOUNT;
    void *memory = NULL;
    XrtManagedStatus status = billing_allocate_aligned(ops->billing, bytes, spec->alignment, &memory);
    if (status != XRT_MANAGED_OK) {
        object_refs_drop(ops);
        return status;
    }
    /* Cleared bytes are empty owners, so no field needs a store of its own. */
    memset(memory, 0, clear_tail ? bytes : spec->fixed_size);
    XrtManagedHeader *value = memory;
    xr_signed_rc_initialize(&value->references);
    atomic_init(&value->flags, 0);
    value->ops = ops;
    if (spec->stride) {
        size_t capacity = (bytes - spec->fixed_size) / spec->stride;
        memcpy((unsigned char *)memory + spec->capacity_offset, &capacity, sizeof(capacity));
    }
    *pending = (XrtManagedPending){value, bytes};
    return XRT_MANAGED_OK;
}
/* A metadata block cached outside its owner's usage: parking refunds it,
 * unparking charges it again exactly like a new allocation, and a parked
 * block is released without a second refund. */
XR_FUNCDEF void xrt_metadata_park(XrtBillingOwner *owner, size_t bytes) {
    billing_refund(owner, bytes);
}
XR_FUNCDEF XrtManagedStatus xrt_metadata_unpark(XrtBillingOwner *owner, size_t bytes) {
    return billing_reserve(owner, bytes);
}
XR_FUNCDEF XrtManagedStatus xrt_metadata_parked_allocate(XrtBillingOwner *owner, size_t bytes, void **empty) {
    XRT_PROVEN(owner && bytes && empty && !*empty, "metadata is allocated into an empty home");
    void *memory = owner->allocator.allocate(owner->allocator.context, bytes);
    if (!memory) return XRT_MANAGED_OOM;
    *empty = memory;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF void xrt_metadata_parked_free_aligned(XrtBillingOwner *owner, void *memory, size_t bytes,
    size_t alignment) {
    if (alignment <= alignof(XrMaxAlignment)) {
        owner->allocator.deallocate(owner->allocator.context, memory, bytes);
        return;
    }
    size_t physical;
    XR_CHECK(aligned_allocation_bytes(bytes, alignment, &physical), "a parked block mirrors its admitted allocation");
    owner->allocator.deallocate(owner->allocator.context, ((void **)memory)[-1], physical);
}

XR_FUNCDEF void xrt_managed_park(XrtManagedHeader *value, size_t bytes) {
    XR_CHECK(xr_signed_rc_read(&value->references) == 1, "only a sole owner parks its allocation");
    billing_refund(((XrtManagedOps *)value->ops)->billing, bytes);
}
XR_FUNCDEF XrtManagedStatus xrt_managed_unpark(XrtManagedHeader *value, size_t bytes) {
    XrtManagedStatus status = billing_reserve(((XrtManagedOps *)value->ops)->billing, bytes);
    if (status != XRT_MANAGED_OK) return status;
    xr_signed_rc_initialize(&value->references);
    atomic_store_explicit(&value->flags, 0, memory_order_relaxed);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF void xrt_managed_parked_free(XrtManagedHeader *value, size_t bytes) {
    XrtManagedOps *ops = (XrtManagedOps *)value->ops;
    XrtBillingOwner *owner = ops->billing;
    size_t alignment = ops->plan->spec.alignment, physical = bytes;
    void *memory = value;
    if (alignment > alignof(XrMaxAlignment)) {
        XR_CHECK(aligned_allocation_bytes(bytes, alignment, &physical), "a parked block mirrors its admitted allocation");
        memory = ((void **)value)[-1];
    }
    owner->allocator.deallocate(owner->allocator.context, memory, physical);
    object_refs_drop(ops);
}
XRAY_API XrtManagedStatus xrt_managed_prepare(XrtManagedOps *ops, size_t bytes, XrtManagedPending *pending) {
    return managed_prepare(ops, bytes, true, pending);
}
XR_FUNCDEF XrtManagedStatus xrt_managed_prepare_scalar_tail(XrtManagedOps *ops, size_t bytes,
    XrtManagedPending *pending) {
    return managed_prepare(ops, bytes, false, pending);
}
XRAY_API XrtManagedStatus xrt_managed_commit(XrtManagedPending *pending, XrtManagedHeader **output) {
    XRT_PROVEN(pending && pending->value && output && output != &pending->value && !*output,
        "a prepared payload commits into a separate empty home");
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    size_t bytes, children;
    XR_CHECK(allocation_extent(pending->value->ops->plan, pending->value, &bytes) &&
        bytes == pending->allocation_bytes && (pending->value->ops->plan->owned_tail_length_offset == SIZE_MAX ||
        allocation_owned_children(pending->value, bytes, &children)),
        "a committed payload keeps its prepared extent and owned length");
#endif
    XrtBillingOwner *live = live_value_owner(pending->value);
    if (live) {
        atomic_fetch_add_explicit(&live->live_bytes, pending->allocation_bytes, memory_order_relaxed);
        atomic_fetch_add_explicit(&live->live_objects, 1, memory_order_relaxed);
    }
    *output = pending->value;
    *pending = (XrtManagedPending){0};
    return XRT_MANAGED_OK;
}
XRAY_API void xrt_managed_abort(XrtManagedPending *pending) {
    if (!pending || !pending->value) return;
    XrtManagedPending owned = *pending;
    *pending = (XrtManagedPending){0};
    XR_CHECK(value_release_last(owned.value), "a pending token owns the last unpublished reference");
    allocation_dispose(owned.value, owned.allocation_bytes, false);
}
XRAY_API bool xrt_managed_retain(XrtManagedHeader *value) {
    return value && xr_signed_rc_retain(&value->references);
}
static void published_dispose(XrtManagedHeader *value) {
    size_t bytes;
    XR_CHECK(allocation_extent(value->ops->plan, value, &bytes), "published physical extent remains representable");
    allocation_dispose(value, bytes, true);
}
XRAY_API void xrt_managed_drop(XrtManagedHeader *value) {
    if (value_release_last(value)) published_dispose(value);
}
XRAY_API XrtManagedStatus xrt_managed_home_copy(void *home, const void *source) {
    XRT_PROVEN(home, "a copied reference has a home");
    XrtManagedHeader *value = NULL, *old;
    if (source) memcpy(&value, source, sizeof(value));
    if (value && !xr_signed_rc_retain(&value->references)) return XRT_MANAGED_REFCOUNT;
    memcpy(&old, home, sizeof(old));
    memcpy(home, &value, sizeof(value));
    xrt_managed_drop(old);
    return XRT_MANAGED_OK;
}
static XR_NOINLINE void dispose_within(const XrtManagedHeader *dying, XrtManagedHeader *value) {
    const XrtRuntimeTypePlan *plan = value->ops->plan;
    /* Others still read the count of a resident object, and it ends without
     * the objects below it. One that owns nothing needs no turn of its own. */
    bool waits = dying && !plan->resident &&
        (plan->spec.drop_payload || plan->spec.child_count || plan->spec.tail_child_count);
    Continuation at = (Continuation)value;
    if (waits && (atomic_load_explicit(&value->flags, memory_order_relaxed) & weak_references)) {
        RetirementNote *note = xr_malloc(sizeof(*note));
        if (note) *note = (RetirementNote){.object = value};
        at = (Continuation)note | continue_note;
        waits = note != NULL;
    }
    if (!waits) {
        published_dispose(value);
        return;
    }
    RetirementList *list = retirement_list;
    XR_CHECK(list && list->dying == dying, "only the running destructor hands over its owners");
    if (list->last) waiting_link(list->last, at);
    else list->first = at;
    list->last = at;
}
XR_FUNCDEF void xrt_managed_drop_within(XrtManagedHeader *dying, XrtManagedHeader *value) {
    if (value_release_last(value)) dispose_within(dying, value);
}
#include "xnative_managed_immortal.inc.c"
