/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_managed_root.c - Metered activation owners with failure-atomic publication
 *
 * KEY CONCEPT:
 *   Heap frames live until their owner releases them.
 *   A frame that leaves while only its chain refers to it releases its owners
 *   and parks its memory in a short per-Root stack, billed as released; the
 *   next frame of the same extent is charged again and reuses that memory.
 */
#include "xnative_managed_frame.h"
#include "xnative_status.h"
#include "base/xchecks.h"
#include "base/xsigned_rc.h"
#include "base/xmax_align.h"
#include <stdalign.h>
#include <string.h>
#include <stdint.h>

_Static_assert(offsetof(XrtManagedSlot,owner_offset) == sizeof(XrtManagedHeader *) &&
    sizeof(XrtManagedSlot) == sizeof(XrtManagedHeader *) + sizeof(size_t),
    "canonical slot metadata is one owner field and its payload offset");
static XrtManagedValueHome *frame_value_homes(XrtManagedFrame *frame) {
    return (XrtManagedValueHome *)(xrt_managed_frame_slots(frame) + frame->slot_count);
}
static XrtManagedHeader **frame_owner(XrtManagedFrame *frame, XrtManagedSlot *slot) {
    return slot->owner_offset == SIZE_MAX ? &slot->committed :
        (XrtManagedHeader **)((unsigned char *)frame + frame->payload_offset + slot->owner_offset);
}
static const uint32_t cell_guard = UINT32_C(1);
/* An unguarded domain has neither a busy flag nor a cell guard. A Frame slot is
 * reached only by its Root's single executor; a frozen external field is never
 * replaced, so readers on any thread enter it without exclusion. */
XR_FUNCDEF bool xrt_managed_domain_unguarded(XrtManagedSlotLocation domain) {
    return !domain.busy && !domain.cell_domain;
}
XR_FUNCDEF bool xrt_managed_domain_valid(XrtManagedSlotLocation domain) {
    return !domain.busy || !domain.cell_domain;
}
XR_FUNCDEF bool xrt_managed_domain_same(XrtManagedSlotLocation left, XrtManagedSlotLocation right) {
    return xrt_managed_domain_valid(left) && xrt_managed_domain_valid(right) &&
        left.busy == right.busy && left.cell_domain == right.cell_domain;
}
XR_FUNCDEF bool xrt_managed_domain_held(XrtManagedSlotLocation domain) {
    if (!xrt_managed_domain_valid(domain)) return false;
    if (xrt_managed_domain_unguarded(domain)) return true;
    return domain.busy ? *domain.busy :
        (atomic_load_explicit(&domain.cell_domain->flags, memory_order_acquire) & cell_guard) != 0;
}
/* A domain belongs to one executor and is never reentered: retirement
 * callbacks do not reach their own domain, and the compiler keeps a Cell out
 * of every task capture, so no second executor contends for its guard. */
XR_FUNCDEF XrtManagedStatus xrt_managed_domain_enter(XrtManagedSlotLocation domain) {
    XRT_PROVEN(xrt_managed_domain_valid(domain), "a location selects at most one domain");
    if (xrt_managed_domain_unguarded(domain)) return XRT_MANAGED_OK;
    if (domain.busy) {
        XRT_PROVEN(!*domain.busy, "a busy domain is never reentered");
        *domain.busy = true; return XRT_MANAGED_OK;
    }
    XrtManagedHeader *cell = domain.cell_domain;
    if (!xrt_managed_retain(cell)) return XRT_MANAGED_REFCOUNT;
    uint32_t flags = atomic_fetch_or_explicit(&cell->flags, cell_guard, memory_order_acquire);
    XRT_PROVEN(!(flags & cell_guard), "a Cell guard is never reentered");
    (void)flags;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF void xrt_managed_domain_leave(XrtManagedSlotLocation domain) {
    if (xrt_managed_domain_unguarded(domain)) return;
    XR_CHECK(xrt_managed_domain_held(domain), "only an acquired actual domain can leave");
    if (domain.busy) *domain.busy = false;
    else {
        atomic_fetch_and_explicit(&domain.cell_domain->flags, ~cell_guard, memory_order_release);
        xrt_managed_drop(domain.cell_domain);
    }
}
static void frame_dispose(XrtManagedHeader *value, void *context) {
    (void)context;
    XrtManagedFrame *frame = (XrtManagedFrame *)value;
    for (size_t i = 0; i < frame->slot_count; ++i) {
        XrtManagedHeader **owner = frame_owner(frame, &xrt_managed_frame_slots(frame)[i]);
        XrtManagedHeader *owned = *owner;
        if (!owned) continue;
        *owner = NULL;
        xrt_managed_drop(owned);
    }
    /* Value homes retire after every slot owner, in row order. */
    const XrtManagedValueHome *homes = frame_value_homes(frame);
    for (size_t i = 0; i < frame->value_home_count; ++i)
        frame->value_drop(homes[i].plan, (unsigned char *)frame + frame->payload_offset + homes[i].offset);
}
static void frame_chain_clear(XrtManagedFrame **chain, XrtManagedFrame *boundary) {
    while (*chain != boundary) {
        XrtManagedFrame *frame = *chain;
        *chain = frame->previous;
        frame->root = NULL;
        frame->previous = NULL;
        xrt_managed_drop(&frame->header);
    }
}
static size_t frame_bytes(const XrtManagedFrame *frame) {
    return sizeof(XrtManagedFrame) + frame->tail_bytes;
}
static void root_dispose(XrtManagedHeader *value, void *context) {
    (void)context;
    XrtManagedRoot *root = (XrtManagedRoot *)value;
    XR_CHECK(!root->detached, "every stopped stack retires before the Root");
    frame_chain_clear(&root->top, NULL);
    while (root->parked_count) {
        XrtManagedFrame *frame = root->parked[--root->parked_count];
        xrt_managed_parked_free(&frame->header, frame_bytes(frame));
    }
}
/* A slot index of an active frame; generated code and the VM name only those. */
#define SLOT_ACTIVE(frame, index) ((frame) && (frame)->root && (index) < (frame)->slot_count)

/* Roots and frames are kinds of their billing owner: a Root costs one
 * allocation and borrows both descriptors for as long as it lives. */
static const XrtRuntimeTypeSpec root_spec = {.fixed_size=sizeof(XrtManagedRoot),
    .alignment=alignof(XrtManagedRoot), .capacity_offset=SIZE_MAX, .drop_payload=root_dispose};
static const XrtRuntimeTypeSpec frame_spec = {.fixed_size=sizeof(XrtManagedFrame),
    .alignment=alignof(XrMaxAlignment), .capacity_offset=offsetof(XrtManagedFrame, tail_bytes),
    .stride=1, .drop_payload=frame_dispose};
XRAY_API XrtManagedStatus xrt_managed_root_new(XrtBillingOwner *billing,
    XrtManagedRoot **output) {
    XRT_PROVEN(billing && output && !*output, "a Root is made for a billing owner into an empty output");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(xrt_billing_kind_ops(billing, XRT_OWNER_KIND_ROOT, &root_spec),
        sizeof(XrtManagedRoot), &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedRoot *root = (XrtManagedRoot *)pending.value;
    root->top = NULL;
    root->detached = NULL;
    root->parked_count = 0;
    root->frame_ops = xrt_billing_kind_ops(billing, XRT_OWNER_KIND_FRAME, &frame_spec);
    XrtManagedHeader *committed = NULL;
    status = xrt_managed_commit(&pending, &committed);
    if (status == XRT_MANAGED_OK) *output = (XrtManagedRoot *)committed;
    xrt_managed_abort(&pending);
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_root_drain(XrtManagedRoot *root) {
    XRT_PROVEN(root && !root->detached, "only a Root with every strand attached drains");
    frame_chain_clear(&root->top, NULL);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_root_destroy(XrtManagedRoot **owned) {
    XRT_PROVEN(owned, "a Root is destroyed through its owner");
    if (!*owned) return XRT_MANAGED_OK;
    XrtManagedRoot *root = *owned;
    XRT_PROVEN(!root->detached, "only a Root with every strand attached is destroyed");
    *owned = NULL;
    xrt_managed_drop(&root->header);
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_strand_detach(XrtManagedRoot *root, XrtManagedStrand *strand) {
    XRT_PROVEN(root && strand && !strand->root && !strand->top && !strand->next,
        "a stack detaches into an empty strand token");
    *strand = (XrtManagedStrand){.root=root,.top=root->top,.next=root->detached};
    root->detached = strand;
    root->top = NULL;
    return XRT_MANAGED_OK;
}

static XrtManagedStrand **root_strand_link(XrtManagedRoot *root, XrtManagedStrand *strand) {
    XrtManagedStrand **link = &root->detached;
    while (*link && *link != strand) link = &(*link)->next;
    return *link ? link : NULL;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_strand_reattach(XrtManagedStrand *strand) {
    XrtManagedRoot *root = strand ? strand->root : NULL;
    XRT_PROVEN(root && !root->top, "a strand reattaches to its Root with no active stack");
    XrtManagedStrand **link = root_strand_link(root, strand);
    XRT_PROVEN(link, "a reattached strand is registered on its Root");
    *link = strand->next;
    root->top = strand->top;
    *strand = (XrtManagedStrand){0};
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_strand_discard(XrtManagedStrand *strand) {
    XrtManagedRoot *root = strand ? strand->root : NULL;
    XRT_PROVEN(root, "only a detached strand is discarded");
    XrtManagedStrand **link = root_strand_link(root, strand);
    XRT_PROVEN(link, "a discarded strand is registered on its Root");
    frame_chain_clear(&strand->top, NULL);
    *link = strand->next;
    *strand = (XrtManagedStrand){0};
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedFrame *xrt_managed_frame_boundary(XrtManagedRoot *root) {
    return root ? root->top : NULL;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_frame_unwind(XrtManagedRoot *root, XrtManagedFrame *boundary) {
    XRT_PROVEN(root || !boundary, "a boundary belongs to a Root");
    if (!root) return XRT_MANAGED_OK;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    XrtManagedFrame *frame = root->top;
    while (frame && frame != boundary) frame = frame->previous;
    XR_CHECK(frame == boundary, "an unwind boundary is on the Root's active chain");
#endif
    frame_chain_clear(&root->top, boundary);
    return XRT_MANAGED_OK;
}

/* A payload above the fundamental alignment cannot be placed from a static
 * offset: the frame block only promises the fundamental alignment. The extent
 * reserves the worst-case padding for that case and the offset is computed from
 * the actual base afterwards. Fundamental alignments keep their exact static
 * offset, because every power of two below the limit divides the base address. */
static size_t frame_payload_offset(uintptr_t base, size_t start, size_t alignment) {
    return start + (alignment - (base + start) % alignment) % alignment;
}
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
/* Rows are sorted, so one merge pass with the sorted owner slots finds any
 * overlap between a value home and a slot's Header field. */
static bool frame_value_homes_valid(const XrtManagedFrameSpec *spec) {
    if (!spec->value_home_count) return !spec->value_homes && !spec->value_drop;
    if (!spec->value_homes || !spec->value_drop || spec->payload_alignment < alignof(XrtManagedHeader *))
        return false;
    size_t previous_end = 0, slot = 0;
    for (size_t i = 0; i < spec->value_home_count; ++i) {
        XrtManagedValueHome home = spec->value_homes[i];
        if (!home.plan || !home.size || home.offset % alignof(XrtManagedHeader *) || home.offset < previous_end ||
            home.offset > spec->payload_size || home.size > spec->payload_size - home.offset) return false;
        previous_end = home.offset + home.size;
        for (; slot < spec->slot_count; ++slot) {
            size_t owner = spec->owned_offsets ? spec->owned_offsets[slot] : SIZE_MAX;
            if (owner == SIZE_MAX || owner + sizeof(XrtManagedHeader *) <= home.offset) continue;
            if (owner < previous_end) return false;
            break;
        }
    }
    return true;
}
static bool frame_owners_valid(const XrtManagedFrameSpec *spec) {
    size_t previous_end = 0;
    for (size_t i = 0; i < spec->slot_count; ++i) {
        size_t offset = spec->owned_offsets ? spec->owned_offsets[i] : SIZE_MAX;
        if (offset == SIZE_MAX) continue;
        if (spec->payload_alignment < alignof(XrtManagedHeader *) ||
            offset % alignof(XrtManagedHeader *) || offset < previous_end ||
            offset > spec->payload_size || sizeof(XrtManagedHeader *) > spec->payload_size - offset)
            return false;
        previous_end = offset + sizeof(XrtManagedHeader *);
    }
    return true;
}
#endif
/* The layout of an admitted spec is proven; only its size can still be too
 * large to represent. */
static XrtManagedStatus frame_extent(const XrtManagedFrameSpec *spec,
    size_t *start_out, size_t *reserve) {
    XRT_PROVEN(spec && (spec->slot_count || spec->payload_size) &&
        (spec->slot_count || !spec->owned_offsets) && spec->payload_alignment &&
        spec->payload_alignment <= XR_ALIGNMENT_LIMIT &&
        !(spec->payload_alignment & (spec->payload_alignment - 1)), "a frame spec has a power-of-two payload alignment");
    if (spec->slot_count > (SIZE_MAX - sizeof(XrtManagedFrame)) / sizeof(XrtManagedSlot))
        return XRT_MANAGED_OVERFLOW;
    size_t start = sizeof(XrtManagedFrame) + spec->slot_count * sizeof(XrtManagedSlot);
    if (spec->value_home_count > (SIZE_MAX - start) / sizeof(XrtManagedValueHome))
        return XRT_MANAGED_OVERFLOW;
    start += spec->value_home_count * sizeof(XrtManagedValueHome);
    size_t slack = spec->payload_alignment > alignof(XrMaxAlignment) ? spec->payload_alignment - 1 :
        (spec->payload_alignment - start % spec->payload_alignment) % spec->payload_alignment;
    if (start > SIZE_MAX - slack || spec->payload_size > SIZE_MAX - start - slack)
        return XRT_MANAGED_OVERFLOW;
    *start_out = start;
    *reserve = start + slack + spec->payload_size;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    XR_CHECK(frame_owners_valid(spec) && frame_value_homes_valid(spec),
        "owner fields and value homes are aligned, ordered and disjoint");
#endif
    return XRT_MANAGED_OK;
}
/* The extent check already bounds the payload for any frame address. */
static void frame_initialize(XrtManagedRoot *root, XrtManagedFrame *frame, const XrtManagedFrameSpec *spec,
    size_t start, size_t bytes) {
    size_t payload_offset = frame_payload_offset((uintptr_t)frame, start, spec->payload_alignment);
    XR_CHECK(payload_offset <= bytes && spec->payload_size <= bytes - payload_offset,
        "the frame extent reserves its aligned payload");
    frame->root = root;
    frame->previous = root->top;
    frame->slot_count = spec->slot_count;
    frame->owned_offsets = spec->owned_offsets;
    frame->payload_offset = payload_offset;
    frame->payload_size = spec->payload_size;
    frame->payload_alignment = spec->payload_alignment;
    frame->value_home_count = spec->value_home_count;
    frame->value_drop = spec->value_drop;
    for (size_t i = 0; i < spec->slot_count; ++i) {
        XrtManagedSlot *slot = &xrt_managed_frame_slots(frame)[i];
        *slot = (XrtManagedSlot){.owner_offset=spec->owned_offsets ? spec->owned_offsets[i] : SIZE_MAX};
        *frame_owner(frame, slot) = NULL;
    }
    if (spec->value_home_count)
        memcpy(frame_value_homes(frame), spec->value_homes, spec->value_home_count * sizeof(XrtManagedValueHome));
}
/* A parked frame was initialized from an admitted spec; one with the same
 * content needs neither the extent check nor new slot metadata. Disposal left
 * every owner empty. */
static bool frame_layout_same(XrtManagedFrame *frame, const XrtManagedFrameSpec *spec) {
    if (!spec || frame->slot_count != spec->slot_count || frame->payload_size != spec->payload_size ||
        frame->payload_alignment != spec->payload_alignment || (!spec->slot_count && spec->owned_offsets))
        return false;
    const XrtManagedSlot *slots = xrt_managed_frame_slots(frame);
    for (size_t i = 0; i < frame->slot_count; ++i) {
        const XrtManagedSlot *slot = &slots[i];
        XR_DCHECK(!slot->committed, "a parked frame holds no owner");
        if (slot->owner_offset != (spec->owned_offsets ? spec->owned_offsets[i] : SIZE_MAX)) return false;
    }
    /* Every owner call re-enters a parked frame, so a frame without value
     * homes stops after these two comparisons. */
    if (frame->value_home_count != spec->value_home_count || frame->value_drop != spec->value_drop) return false;
    if (!frame->value_home_count) return true;
    if (!spec->value_homes) return false;
    const XrtManagedValueHome *homes = frame_value_homes(frame);
    for (size_t i = 0; i < frame->value_home_count; ++i) {
        XrtManagedValueHome home = spec->value_homes[i];
        if (homes[i].offset != home.offset || homes[i].size != home.size || homes[i].plan != home.plan) return false;
    }
    return true;
}
static XrtManagedStatus frame_unpark(XrtManagedRoot *root, size_t p, XrtManagedFrame **output) {
    XrtManagedFrame *frame = root->parked[p];
    size_t bytes = frame_bytes(frame);
    root->parked[p] = root->parked[--root->parked_count];
    XrtManagedStatus status = xrt_managed_unpark(&frame->header, bytes);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_parked_free(&frame->header, bytes);
        return status;
    }
    *output = frame;
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_frame_enter_layout(XrtManagedRoot *root,
    const XrtManagedFrameSpec *spec, XrtManagedFrame **output) {
    XRT_PROVEN(root && output && !*output, "a frame enters its Root into an empty output");
    for (size_t p = root->parked_count; p; --p) {
        XrtManagedFrame *frame = root->parked[p - 1];
        if (!frame_layout_same(frame, spec)) continue;
        XrtManagedStatus status = frame_unpark(root, p - 1, &frame);
        if (status == XRT_MANAGED_OK) {
            /* A fresh frame's payload starts zeroed; keep the reused one identical. */
            if (frame->payload_size) memset((unsigned char *)frame + frame->payload_offset, 0, frame->payload_size);
            /* The rows are equal, so the new spec's table names them too. */
            frame->owned_offsets = spec->owned_offsets;
            frame->root = root;
            frame->previous = root->top;
            root->top = *output = frame;
        }
        return status;
    }
    size_t start = 0, bytes = 0;
    XrtManagedStatus status = frame_extent(spec, &start, &bytes);
    if (status != XRT_MANAGED_OK) return status;
    for (size_t p = root->parked_count; p; --p) {
        XrtManagedFrame *frame = root->parked[p - 1];
        if (frame_bytes(frame) != bytes) continue;
        status = frame_unpark(root, p - 1, &frame);
        if (status != XRT_MANAGED_OK) return status;
        /* A fresh frame's tail starts zeroed; keep the reused one identical. */
        memset((unsigned char *)frame + sizeof(XrtManagedFrame), 0, frame->tail_bytes);
        frame_initialize(root, frame, spec, start, bytes);
        root->top = *output = frame;
        return XRT_MANAGED_OK;
    }
    XrtManagedPending pending = {0};
    status = xrt_managed_prepare(root->frame_ops, bytes, &pending);
    if (status == XRT_MANAGED_OK) {
        XrtManagedFrame *frame = (XrtManagedFrame *)pending.value;
        size_t payload_offset = frame_payload_offset((uintptr_t)frame, start, spec->payload_alignment);
        if (payload_offset > bytes || spec->payload_size > bytes - payload_offset) {
            xrt_managed_abort(&pending);
            return XRT_MANAGED_OVERFLOW;
        }
        frame_initialize(root, frame, spec, start, bytes);
        XrtManagedHeader *committed = NULL;
        status = xrt_managed_commit(&pending, &committed);
        if (status == XRT_MANAGED_OK) root->top = *output = (XrtManagedFrame *)committed;
    }
    xrt_managed_abort(&pending);
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_frame_enter(XrtManagedRoot *root, size_t count,
    XrtManagedFrame **output) {
    XRT_PROVEN(count, "a slots-only frame has a slot");
    if (count > (SIZE_MAX - sizeof(XrtManagedFrame)) / sizeof(XrtManagedSlot)) return XRT_MANAGED_OVERFLOW;
    XrtManagedFrameSpec spec = {.slot_count=count, .payload_alignment=1};
    return xrt_managed_frame_enter_layout(root, &spec, output);
}
XRAY_API XrtManagedStatus xrt_managed_frame_payload(XrtManagedFrame *frame,
    void **output, size_t *bytes) {
    XRT_PROVEN(frame && frame->root && output && !*output && bytes, "an active frame lends its payload");
    if (frame->payload_size) *output = (unsigned char *)frame + frame->payload_offset;
    *bytes = frame->payload_size;
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_frame_enter_payload(XrtManagedRoot *root,
    const XrtManagedFrameSpec *spec, XrtManagedFrame **output, void **payload) {
    XRT_PROVEN(output && !*output && payload && !*payload && (void *)output != (void *)payload,
        "a frame and its payload enter distinct empty outputs");
    XrtManagedFrame *frame = NULL;
    void *bytes = NULL;
    size_t extent = 0;
    XrtManagedStatus status = xrt_managed_frame_enter_layout(root, spec, &frame);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_managed_frame_payload(frame, &bytes, &extent);
    if (status != XRT_MANAGED_OK) {
        XrtManagedStatus cleanup = xrt_managed_frame_leave(root, frame);
        return cleanup == XRT_MANAGED_OK ? status : cleanup;
    }
    *output = frame;
    *payload = bytes;
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_frame_enter_locations(XrtManagedRoot *root,
    const XrtManagedFrameSpec *spec, XrtManagedFrameLocations *output) {
    XRT_PROVEN(xrt_managed_frame_locations_empty(output), "frame locations enter an empty view");
    XrtManagedFrame *frame = NULL;
    XrtManagedStatus status = xrt_managed_frame_enter_layout(root,spec,&frame);
    if (status == XRT_MANAGED_OK) *output = xrt_managed_frame_locations(frame);
    return status;
}
static void frame_detach(XrtManagedRoot *root, XrtManagedFrame *frame, XrtManagedFrame **empty) {
    root->top = frame->previous;
    frame->root = NULL;
    frame->previous = NULL;
    *empty = frame;
}
XRAY_API XrtManagedStatus xrt_managed_frame_park(XrtManagedRoot *root, XrtManagedFrame *frame,
    XrtManagedFrame **empty) {
    XRT_PROVEN(root && frame && empty && !*empty && frame->root == root && root->top == frame,
        "only the Root's top frame detaches into an empty owner");
    frame_detach(root, frame, empty);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_frame_park_captures(XrtManagedRoot *root, XrtManagedFrame *active,
    XrtManagedFrame **parked, const XrtManagedFrameCapture *captures, size_t count) {
    XRT_PROVEN(captures || !count, "parked captures are listed when there are any");
    XrtManagedStatus status = XRT_MANAGED_OK;
    size_t acquired = 0;
    for (; acquired < count; ++acquired) {
        XrtManagedFrameCapture capture = captures[acquired];
        if (capture.next != capture.previous && capture.next && !xrt_managed_retain(capture.next)) {
            status = XRT_MANAGED_REFCOUNT;
            break;
        }
    }
    if (status == XRT_MANAGED_OK && active) status = xrt_managed_frame_park(root, active, parked);
    if (status != XRT_MANAGED_OK) {
        while (acquired) {
            XrtManagedFrameCapture capture = captures[--acquired];
            if (capture.next != capture.previous && capture.next) xrt_managed_drop(capture.next);
        }
        return status;
    }
    for (size_t i = 0; i < count; ++i) {
        XrtManagedFrameCapture capture = captures[i];
        if (capture.next != capture.previous && capture.previous) xrt_managed_drop(capture.previous);
    }
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_frame_suspend(XrtManagedRoot *root, XrtManagedFrame *frame,
    XrtManagedFrame **empty) {
    XRT_PROVEN(root && frame && empty && !*empty && frame->root == root && root->top == frame,
        "only the Root's top frame detaches into an empty owner");
    frame_detach(root, frame, empty);
    return XRT_MANAGED_OK;
}
XRAY_API void xrt_managed_frame_resume(XrtManagedRoot *root, XrtManagedFrame **owned,
    XrtManagedFrameLocations *empty) {
    XRT_PROVEN(xrt_managed_frame_locations_empty(empty), "a resumed frame lends an empty view");
    xrt_managed_frame_attach(root, owned, empty);
}
XRAY_API XrtManagedStatus xrt_managed_frame_discard(XrtManagedFrame **owned) {
    XRT_PROVEN(owned && *owned && !(*owned)->root, "only a detached frame is discarded");
    XrtManagedFrame *frame = *owned;
    *owned = NULL;
    xrt_managed_drop(&frame->header);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_frame_leave(XrtManagedRoot *root, XrtManagedFrame *frame) {
    XRT_PROVEN(frame && root && frame->root == root && root->top == frame, "only the Root's top frame leaves");
    root->top = frame->previous;
    frame->root = NULL;
    frame->previous = NULL;
    if (frame->header.ops == root->frame_ops && root->parked_count < XRT_ROOT_PARKED_FRAMES && xr_signed_rc_unique(&frame->header.references)) {
        frame_dispose(&frame->header, NULL);
        xrt_managed_park(&frame->header, frame_bytes(frame));
        root->parked[root->parked_count++] = frame;
    } else xrt_managed_drop(&frame->header);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_adopt(XrtManagedFrame *frame, size_t index,
    XrtManagedHeader **owned) {
    XRT_PROVEN(owned && *owned && SLOT_ACTIVE(frame, index), "an owned value is adopted into a slot of an active frame");
    XrtManagedSlot *slot = &xrt_managed_frame_slots(frame)[index];
    XRT_PROVEN(!*frame_owner(frame, slot), "adoption fills an empty slot");
    *frame_owner(frame, slot) = *owned; *owned = NULL;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_borrow(XrtManagedFrame *frame, size_t index,
    XrtManagedHeader **output) {
    XRT_PROVEN(output && !*output && SLOT_ACTIVE(frame, index), "a slot of an active frame lends its owner");
    *output = *frame_owner(frame, &xrt_managed_frame_slots(frame)[index]);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_replace(XrtManagedFrame *frame, size_t index,
    XrtManagedHeader **owned) {
    XRT_PROVEN(owned && *owned && SLOT_ACTIVE(frame, index), "an owned value replaces a slot of an active frame");
    XrtManagedSlot *slot = &xrt_managed_frame_slots(frame)[index];
    XrtManagedHeader *old = *frame_owner(frame, slot);
    *frame_owner(frame, slot) = *owned;
    *owned = NULL;
    xrt_managed_drop(old);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_take(XrtManagedFrame *frame, size_t index,
    XrtManagedHeader **output) {
    XRT_PROVEN(output && !*output && SLOT_ACTIVE(frame, index), "a slot of an active frame moves out to an empty output");
    XrtManagedSlot *slot = &xrt_managed_frame_slots(frame)[index];
    XRT_PROVEN(*frame_owner(frame, slot), "only a held owner moves out");
    *output = *frame_owner(frame, slot);
    *frame_owner(frame, slot) = NULL;
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_slot_drop(XrtManagedFrame *frame, size_t index) {
    XRT_PROVEN(SLOT_ACTIVE(frame, index), "a dropped slot belongs to an active frame");
    XrtManagedSlot *slot = &xrt_managed_frame_slots(frame)[index];
    XrtManagedHeader *owned = *frame_owner(frame, slot);
    *frame_owner(frame, slot) = NULL;
    xrt_managed_drop(owned);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_construct(XrtManagedOps *ops, size_t bytes,
    const XrtManagedSlotConstruction *construction, XrtManagedHeader **empty) {
    XRT_PROVEN(ops && construction && construction->initialize && construction->finish && empty && !*empty,
        "a construction names its factory, callbacks and empty output");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(ops, bytes, &pending);
    if (status == XRT_MANAGED_OK) {
        status = construction->initialize(pending.value, construction->context);
        if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
        if (status != XRT_MANAGED_OK) xrt_managed_abort(&pending);
    }
    construction->finish(construction->context);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_location(XrtManagedFrame *frame, size_t index,
    XrtManagedSlotLocation *output) {
    XRT_PROVEN(output && SLOT_ACTIVE(frame, index), "a slot location names a slot of an active frame");
    XrtManagedSlot *slot = &xrt_managed_frame_slots(frame)[index];
    *output = (XrtManagedSlotLocation){frame_owner(frame, slot), NULL, NULL};
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedRoot *xrt_managed_frame_root(XrtManagedFrame *frame) {
    return frame ? frame->root : NULL;
}
XR_FUNCDEF bool xrt_managed_root_has_active_frame(const XrtManagedRoot *root, const XrtManagedFrame *candidate) {
    if (!root || !candidate) return false;
    for (const XrtManagedFrame *frame = root->top; frame; frame = frame->previous)
        if (frame == candidate) return true;
    return false;
}
XR_FUNCDEF bool xrt_managed_frame_uses_billing(const XrtManagedFrame *frame, const XrtBillingOwner *billing) {
    return frame && frame->root && frame->header.ops->billing == billing;
}
XR_FUNCDEF uint8_t *xrt_managed_frame_scalar_byte(XrtManagedFrame *frame, size_t offset) {
    if (!frame || !frame->root || offset >= frame->payload_size) return NULL;
    XrtManagedSlot *slots = xrt_managed_frame_slots(frame);
    for (size_t i = 0; i < frame->slot_count; ++i) {
        size_t owner = slots[i].owner_offset;
        if (owner != SIZE_MAX && owner <= offset && offset - owner < sizeof(XrtManagedHeader *)) return NULL;
    }
    return (uint8_t *)frame + frame->payload_offset + offset;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_slot_edit_local(XrtManagedFrame *frame, size_t binding,
    XrtManagedPayloadEdit edit, void *context) {
    XRT_PROVEN(edit, "a local edit names its callback");
    if (!frame || !frame->root || binding >= frame->slot_count) return XRT_MANAGED_OK;
    XrtManagedSlot *slot = &xrt_managed_frame_slots(frame)[binding];
    if (slot->owner_offset == SIZE_MAX) return XRT_MANAGED_OK;
    XrtManagedHeader *owner = *frame_owner(frame, slot);
    if (!owner) return XRT_MANAGED_OK;
    return edit(owner, context);
}

