/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_managed_root.c - Metered activation owners with failure-atomic publication
 *
 * KEY CONCEPT:
 *   Heap frames survive longjmp; pending allocations retire before committed parents.
 *   A frame that leaves while only its chain refers to it releases its owners
 *   and parks its memory in a short per-Root stack, billed as released; the
 *   next frame of the same extent is charged again and reuses that memory.
 */
#include "xnative_managed_frame.h"
#include "base/xchecks.h"
#include "base/xsigned_rc.h"
#include "base/xmax_align.h"
#include <stdalign.h>
#include <string.h>
#include <stdint.h>

_Static_assert(offsetof(XrtManagedSlot,pending) == sizeof(XrtManagedHeader *) &&
    offsetof(XrtManagedSlot,owner_offset) == sizeof(XrtManagedHeader *) + sizeof(XrtManagedPending) &&
    sizeof(XrtManagedSlot) == sizeof(XrtManagedHeader *) + sizeof(XrtManagedPending) + sizeof(size_t),
    "canonical slot metadata preserves its original three-field layout");
static XrtManagedValueHome *frame_value_homes(XrtManagedFrame *frame) {
    return (XrtManagedValueHome *)(xrt_managed_frame_slots(frame) + frame->slot_count);
}
static XrtManagedHeader **frame_owner(XrtManagedFrame *frame, XrtManagedSlot *slot) {
    return slot->owner_offset == SIZE_MAX ? &slot->committed :
        (XrtManagedHeader **)((unsigned char *)frame + frame->payload_offset + slot->owner_offset);
}
static const uint32_t cell_guard = UINT32_C(1);
/* A frozen domain has neither a busy flag nor a cell guard: its field is never
 * replaced, so it is entered by readers on any thread without exclusion. */
XR_FUNCDEF bool xrt_managed_domain_frozen(XrtManagedSlotLocation domain) {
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
    if (!xrt_managed_domain_valid(domain) || xrt_managed_domain_frozen(domain)) return false;
    return domain.busy ? *domain.busy :
        (atomic_load_explicit(&domain.cell_domain->flags, memory_order_acquire) & cell_guard) != 0;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_domain_enter(XrtManagedSlotLocation domain) {
    if (!xrt_managed_domain_valid(domain)) return XRT_MANAGED_ARGUMENT;
    if (xrt_managed_domain_frozen(domain)) return XRT_MANAGED_OK;
    if (domain.busy) {
        if (*domain.busy) return XRT_MANAGED_ARGUMENT;
        *domain.busy = true; return XRT_MANAGED_OK;
    }
    XrtManagedHeader *cell = domain.cell_domain;
    if (!xrt_managed_retain(cell)) return XRT_MANAGED_REFCOUNT;
    uint32_t flags = atomic_load_explicit(&cell->flags, memory_order_relaxed);
    while (!(flags & cell_guard)) {
        if (atomic_compare_exchange_weak_explicit(&cell->flags, &flags, flags | cell_guard,
            memory_order_acquire, memory_order_relaxed)) return XRT_MANAGED_OK;
    }
    xrt_managed_drop(cell);
    return XRT_MANAGED_ARGUMENT;
}
XR_FUNCDEF void xrt_managed_domain_leave(XrtManagedSlotLocation domain) {
    if (xrt_managed_domain_frozen(domain)) return;
    XR_CHECK(xrt_managed_domain_held(domain), "only an acquired actual domain can leave");
    if (domain.busy) *domain.busy = false;
    else {
        atomic_fetch_and_explicit(&domain.cell_domain->flags, ~cell_guard, memory_order_release);
        xrt_managed_drop(domain.cell_domain);
    }
}
static void frame_abort(XrtManagedFrame *frame) {
    for (size_t i = 0; i < frame->slot_count; ++i)
        if (xrt_managed_frame_slots(frame)[i].pending.value) xrt_managed_abort(&xrt_managed_frame_slots(frame)[i].pending);
}
static void frame_dispose(XrtManagedHeader *value, void *context) {
    (void)context;
    XrtManagedFrame *frame = (XrtManagedFrame *)value;
    frame_abort(frame);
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
static void root_clear_chain(XrtManagedRoot *root, XrtManagedFrame **chain, XrtManagedFrame *boundary) {
    XR_CHECK(root->busy, "exclusive mutation protects the selected frame chain");
    /* Pending payloads may depend on still-committed parents in another frame. */
    for (XrtManagedFrame *frame = *chain; frame != boundary; frame = frame->previous)
        frame_abort(frame);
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
    root->busy = true;
    root_clear_chain(root, &root->top, NULL);
    while (root->parked_count) {
        XrtManagedFrame *frame = root->parked[--root->parked_count];
        xrt_managed_parked_free(&frame->header, frame_bytes(frame));
    }
}
static bool root_begin(XrtManagedRoot *root) {
    if (!root || root->busy) return false;
    root->busy = true;
    return true;
}
static XrtManagedSlot *slot_begin(XrtManagedFrame *frame, size_t index) {
    if (!frame || !frame->root || index >= frame->slot_count || !root_begin(frame->root))
        return NULL;
    return &xrt_managed_frame_slots(frame)[index];
}
static bool slot_empty(XrtManagedFrame *frame, XrtManagedSlot *slot) {
    return !*frame_owner(frame, slot) && !slot->pending.value && !slot->pending.allocation_bytes;
}

/* Roots and frames are kinds of their billing owner: a Root costs one
 * allocation and borrows both descriptors for as long as it lives. */
static const XrtRuntimeTypeSpec root_spec = {.fixed_size=sizeof(XrtManagedRoot),
    .alignment=alignof(XrtManagedRoot), .capacity_offset=SIZE_MAX, .drop_payload=root_dispose};
static const XrtRuntimeTypeSpec frame_spec = {.fixed_size=sizeof(XrtManagedFrame),
    .alignment=alignof(XrMaxAlignment), .capacity_offset=offsetof(XrtManagedFrame, tail_bytes),
    .stride=1, .drop_payload=frame_dispose};
XRAY_API XrtManagedStatus xrt_managed_root_new(XrtBillingOwner *billing,
    XrtManagedRoot **output) {
    if (!billing || !output || *output) return XRT_MANAGED_ARGUMENT;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(xrt_billing_kind_ops(billing, XRT_OWNER_KIND_ROOT, &root_spec),
        sizeof(XrtManagedRoot), &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedRoot *root = (XrtManagedRoot *)pending.value;
    root->top = NULL;
    root->detached = NULL;
    root->parked_count = 0;
    root->busy = false;
    root->reservation = NULL;
    root->reserved_frame = NULL;
    root->reserved_index = 0;
    root->reserved_binding = (XrtManagedSlotLocation){0};
    root->reserved_phase = 0;
    root->frame_ops = xrt_billing_kind_ops(billing, XRT_OWNER_KIND_FRAME, &frame_spec);
    XrtManagedHeader *committed = NULL;
    status = xrt_managed_commit(&pending, &committed);
    if (status == XRT_MANAGED_OK) *output = (XrtManagedRoot *)committed;
    xrt_managed_abort(&pending);
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_root_drain(XrtManagedRoot *root) {
    if (!root || root->detached || !root_begin(root)) return XRT_MANAGED_ARGUMENT;
    root_clear_chain(root, &root->top, NULL);
    root->busy = false;
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_root_destroy(XrtManagedRoot **owned) {
    if (!owned) return XRT_MANAGED_ARGUMENT;
    if (!*owned) return XRT_MANAGED_OK;
    XrtManagedRoot *root = *owned;
    if (root->detached || !root_begin(root)) return XRT_MANAGED_ARGUMENT;
    *owned = NULL;
    xrt_managed_drop(&root->header);
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_strand_detach(XrtManagedRoot *root, XrtManagedStrand *strand) {
    if (!strand || strand->root || strand->top || strand->next || !root_begin(root))
        return XRT_MANAGED_ARGUMENT;
    *strand = (XrtManagedStrand){.root=root,.top=root->top,.next=root->detached};
    root->detached = strand;
    root->top = NULL;
    root->busy = false;
    return XRT_MANAGED_OK;
}

static XrtManagedStrand **root_strand_link(XrtManagedRoot *root, XrtManagedStrand *strand) {
    XrtManagedStrand **link = &root->detached;
    while (*link && *link != strand) link = &(*link)->next;
    return *link ? link : NULL;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_strand_reattach(XrtManagedStrand *strand) {
    XrtManagedRoot *root = strand ? strand->root : NULL;
    if (!root || root->busy || root->top) return XRT_MANAGED_ARGUMENT;
    XrtManagedStrand **link = root_strand_link(root, strand);
    if (!link) return XRT_MANAGED_ARGUMENT;
    *link = strand->next;
    root->top = strand->top;
    *strand = (XrtManagedStrand){0};
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_strand_discard(XrtManagedStrand *strand) {
    XrtManagedRoot *root = strand ? strand->root : NULL;
    if (!root || root->busy) return XRT_MANAGED_ARGUMENT;
    XrtManagedStrand **link = root_strand_link(root, strand);
    if (!link) return XRT_MANAGED_ARGUMENT;
    root->busy = true;
    root_clear_chain(root, &strand->top, NULL);
    *link = strand->next;
    *strand = (XrtManagedStrand){0};
    root->busy = false;
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedFrame *xrt_managed_frame_boundary(XrtManagedRoot *root) {
    return root ? root->top : NULL;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_frame_unwind(XrtManagedRoot *root, XrtManagedFrame *boundary) {
    if (!root) return boundary ? XRT_MANAGED_ARGUMENT : XRT_MANAGED_OK;
    if (!root_begin(root)) return XRT_MANAGED_ARGUMENT;
    XrtManagedFrame *frame = root->top;
    while (frame && frame != boundary) frame = frame->previous;
    if (frame != boundary) {
        root->busy = false;
        return XRT_MANAGED_ARGUMENT;
    }
    root_clear_chain(root, &root->top, boundary);
    root->busy = false;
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
static XrtManagedStatus frame_extent(const XrtManagedFrameSpec *spec,
    size_t *start_out, size_t *reserve) {
    if (!spec || (!spec->slot_count && !spec->payload_size) ||
        (!spec->slot_count && spec->owned_offsets) || !spec->payload_alignment ||
        spec->payload_alignment > XR_ALIGNMENT_LIMIT ||
        (spec->payload_alignment & (spec->payload_alignment - 1))) return XRT_MANAGED_ARGUMENT;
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
    size_t previous_end = 0;
    for (size_t i = 0; i < spec->slot_count; ++i) {
        size_t offset = spec->owned_offsets ? spec->owned_offsets[i] : SIZE_MAX;
        if (offset == SIZE_MAX) continue;
        if (spec->payload_alignment < alignof(XrtManagedHeader *) ||
            offset % alignof(XrtManagedHeader *) || offset < previous_end ||
            offset > spec->payload_size || sizeof(XrtManagedHeader *) > spec->payload_size - offset)
            return XRT_MANAGED_ARGUMENT;
        previous_end = offset + sizeof(XrtManagedHeader *);
    }
    return frame_value_homes_valid(spec) ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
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
 * every owner empty and every pending token aborted. */
static bool frame_layout_same(XrtManagedFrame *frame, const XrtManagedFrameSpec *spec) {
    if (!spec || frame->slot_count != spec->slot_count || frame->payload_size != spec->payload_size ||
        frame->payload_alignment != spec->payload_alignment || (!spec->slot_count && spec->owned_offsets))
        return false;
    const XrtManagedSlot *slots = xrt_managed_frame_slots(frame);
    for (size_t i = 0; i < frame->slot_count; ++i) {
        const XrtManagedSlot *slot = &slots[i];
        XR_DCHECK(!slot->committed && !slot->pending.value && !slot->pending.allocation_bytes,
            "a parked frame holds no owner and no pending token");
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
    if (!output || *output) return XRT_MANAGED_ARGUMENT;
    if (!root_begin(root)) return XRT_MANAGED_ARGUMENT;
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
        root->busy = false;
        return status;
    }
    root->busy = false;
    size_t start = 0, bytes = 0;
    XrtManagedStatus status = frame_extent(spec, &start, &bytes);
    if (status != XRT_MANAGED_OK) return status;
    if (!root_begin(root)) return XRT_MANAGED_ARGUMENT;
    for (size_t p = root->parked_count; p; --p) {
        XrtManagedFrame *frame = root->parked[p - 1];
        if (frame_bytes(frame) != bytes) continue;
        status = frame_unpark(root, p - 1, &frame);
        if (status != XRT_MANAGED_OK) {
            root->busy = false;
            return status;
        }
        /* A fresh frame's tail starts zeroed; keep the reused one identical. */
        memset((unsigned char *)frame + sizeof(XrtManagedFrame), 0, frame->tail_bytes);
        frame_initialize(root, frame, spec, start, bytes);
        root->top = *output = frame;
        root->busy = false;
        return XRT_MANAGED_OK;
    }
    XrtManagedPending pending = {0};
    status = xrt_managed_prepare(root->frame_ops, bytes, &pending);
    if (status == XRT_MANAGED_OK) {
        XrtManagedFrame *frame = (XrtManagedFrame *)pending.value;
        size_t payload_offset = frame_payload_offset((uintptr_t)frame, start, spec->payload_alignment);
        if (payload_offset > bytes || spec->payload_size > bytes - payload_offset) {
            xrt_managed_abort(&pending);
            root->busy = false;
            return XRT_MANAGED_OVERFLOW;
        }
        frame_initialize(root, frame, spec, start, bytes);
        XrtManagedHeader *committed = NULL;
        status = xrt_managed_commit(&pending, &committed);
        if (status == XRT_MANAGED_OK) root->top = *output = (XrtManagedFrame *)committed;
    }
    xrt_managed_abort(&pending);
    root->busy = false;
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_frame_enter(XrtManagedRoot *root, size_t count,
    XrtManagedFrame **output) {
    /* Keep the slots-only rejection boundary while sharing the physical owner. */
    if (!count || count > (SIZE_MAX - sizeof(XrtManagedFrame)) / sizeof(XrtManagedSlot))
        return XRT_MANAGED_ARGUMENT;
    XrtManagedFrameSpec spec = {.slot_count=count, .payload_alignment=1};
    return xrt_managed_frame_enter_layout(root, &spec, output);
}
XRAY_API XrtManagedStatus xrt_managed_frame_payload(XrtManagedFrame *frame,
    void **output, size_t *bytes) {
    if (!frame || !frame->root || !output || *output || !bytes) return XRT_MANAGED_ARGUMENT;
    if (frame->payload_size) *output = (unsigned char *)frame + frame->payload_offset;
    *bytes = frame->payload_size;
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_frame_enter_payload(XrtManagedRoot *root,
    const XrtManagedFrameSpec *spec, XrtManagedFrame **output, void **payload) {
    if (!output || *output || !payload || *payload || (void *)output == (void *)payload)
        return XRT_MANAGED_ARGUMENT;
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
    if (!xrt_managed_frame_locations_empty(output)) return XRT_MANAGED_ARGUMENT;
    XrtManagedFrame *frame = NULL;
    XrtManagedStatus status = xrt_managed_frame_enter_layout(root,spec,&frame);
    if (status == XRT_MANAGED_OK) *output = xrt_managed_frame_locations(frame);
    return status;
}
static bool frame_tokens_outstanding(XrtManagedFrame *frame) {
    uintptr_t outstanding = 0;
    const XrtManagedSlot *slots = xrt_managed_frame_slots(frame);
    for (size_t i = 0; i < frame->slot_count; ++i)
        outstanding |= (uintptr_t)slots[i].pending.value | (uintptr_t)slots[i].pending.allocation_bytes;
    return outstanding != 0;
}
static void frame_detach(XrtManagedRoot *root, XrtManagedFrame *frame, XrtManagedFrame **empty) {
    root->top = frame->previous;
    frame->root = NULL;
    frame->previous = NULL;
    *empty = frame;
    root->busy = false;
}
XRAY_API XrtManagedStatus xrt_managed_frame_park(XrtManagedRoot *root, XrtManagedFrame *frame,
    XrtManagedFrame **empty) {
    if (!root || !frame || !empty || *empty || frame->root != root || root->top != frame ||
        !root_begin(root)) return XRT_MANAGED_ARGUMENT;
    XR_DCHECK(!frame_tokens_outstanding(frame), "a leaf wait parks a frame without construction tokens");
    frame_detach(root, frame, empty);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_frame_park_captures(XrtManagedRoot *root, XrtManagedFrame *active,
    XrtManagedFrame **parked, const XrtManagedFrameCapture *captures, size_t count) {
    if (!captures && count) return XRT_MANAGED_ARGUMENT;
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
    if (!root || !frame || !empty || *empty || frame->root != root || root->top != frame ||
        !root_begin(root)) return XRT_MANAGED_ARGUMENT;
    if (frame_tokens_outstanding(frame)) {
        root->busy = false;
        return XRT_MANAGED_ARGUMENT;
    }
    frame_detach(root, frame, empty);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_frame_resume(XrtManagedRoot *root, XrtManagedFrame **owned,
    XrtManagedFrameLocations *empty) {
    if (!xrt_managed_frame_locations_empty(empty)) return XRT_MANAGED_ARGUMENT;
    return xrt_managed_frame_attach(root, owned, empty);
}
XRAY_API XrtManagedStatus xrt_managed_frame_discard(XrtManagedFrame **owned) {
    if (!owned || !*owned || (*owned)->root) return XRT_MANAGED_ARGUMENT;
    XrtManagedFrame *frame = *owned;
    *owned = NULL;
    xrt_managed_drop(&frame->header);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_frame_leave(XrtManagedRoot *root, XrtManagedFrame *frame) {
    if (!frame || frame->root != root || !root || root->top != frame || !root_begin(root))
        return XRT_MANAGED_ARGUMENT;
    root->top = frame->previous;
    frame->root = NULL;
    frame->previous = NULL;
    if (frame->header.ops == root->frame_ops && root->parked_count < XRT_ROOT_PARKED_FRAMES && xr_signed_rc_unique(&frame->header.references)) {
        frame_dispose(&frame->header, NULL);
        xrt_managed_park(&frame->header, frame_bytes(frame));
        root->parked[root->parked_count++] = frame;
    } else xrt_managed_drop(&frame->header);
    root->busy = false;
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_slot_adopt(XrtManagedFrame *frame, size_t index,
    XrtManagedHeader **owned) {
    if (!owned || !*owned) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlot *slot = slot_begin(frame, index);
    if (!slot) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = slot_empty(frame, slot) ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) { *frame_owner(frame, slot) = *owned; *owned = NULL; }
    frame->root->busy = false;
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_slot_borrow(XrtManagedFrame *frame, size_t index,
    XrtManagedHeader **output) {
    if (!output || *output) return XRT_MANAGED_ARGUMENT;
    if (!frame || !frame->root || index >= frame->slot_count) return XRT_MANAGED_ARGUMENT;
    *output = *frame_owner(frame, &xrt_managed_frame_slots(frame)[index]);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_managed_slot_replace(XrtManagedFrame *frame, size_t index,
    XrtManagedHeader **owned) {
    if (!owned || !*owned) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlot *slot = slot_begin(frame, index);
    if (!slot) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = slot->pending.value || slot->pending.allocation_bytes ?
        XRT_MANAGED_ARGUMENT : XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK) {
        XrtManagedHeader *old = *frame_owner(frame, slot);
        *frame_owner(frame, slot) = *owned;
        *owned = NULL;
        xrt_managed_drop(old);
    }
    frame->root->busy = false;
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_slot_take(XrtManagedFrame *frame, size_t index,
    XrtManagedHeader **output) {
    if (!output || *output) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlot *slot = slot_begin(frame, index);
    if (!slot) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = !*frame_owner(frame, slot) || slot->pending.value || slot->pending.allocation_bytes ?
        XRT_MANAGED_ARGUMENT : XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK) {
        *output = *frame_owner(frame, slot);
        *frame_owner(frame, slot) = NULL;
    }
    frame->root->busy = false;
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_slot_move(XrtManagedFrame *destination, size_t to,
    XrtManagedFrame *source, size_t from) {
    if (!source || !destination || !source->root || source->root != destination->root ||
        from >= source->slot_count || to >= destination->slot_count) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlot *target = slot_begin(destination, to);
    if (!target) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlot *input = &xrt_managed_frame_slots(source)[from];
    XrtManagedStatus status = !slot_empty(destination, target) || !*frame_owner(source, input) || input->pending.value ||
        input->pending.allocation_bytes ? XRT_MANAGED_ARGUMENT : XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK) { *frame_owner(destination, target) = *frame_owner(source, input); *frame_owner(source, input) = NULL; }
    destination->root->busy = false;
    return status;
}
XR_FUNCDEF bool xrt_managed_slot_try_edit_move(XrtManagedFrame *frame, size_t source,
    size_t result, size_t workspace, XrtManagedTryEdit edit, const void *context) {
    if (!frame || !edit || source >= frame->slot_count || result >= frame->slot_count ||
        workspace >= frame->slot_count || source == result || source == workspace || result == workspace)
        return false;
    XrtManagedRoot *root = frame->root;
    if (!root_begin(root)) return false;

    XrtManagedSlot *slots = xrt_managed_frame_slots(frame);
    XrtManagedHeader **from = frame_owner(frame, &slots[source]);
    XrtManagedHeader **to = frame_owner(frame, &slots[result]);
    bool moved = *from && !slots[source].pending.value && !slots[source].pending.allocation_bytes &&
        !*to && !slots[result].pending.value && !slots[result].pending.allocation_bytes &&
        slot_empty(frame, &slots[workspace]) && edit(*from, context);
    if (moved) {
        *to = *from;
        *from = NULL;
    }
    root->busy = false;
    return moved;
}
XRAY_API XrtManagedStatus xrt_managed_slot_drop(XrtManagedFrame *frame, size_t index) {
    XrtManagedSlot *slot = slot_begin(frame, index);
    if (!slot) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = slot->pending.value || slot->pending.allocation_bytes ?
        XRT_MANAGED_ARGUMENT : XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK) {
        XrtManagedHeader *owned = *frame_owner(frame, slot);
        *frame_owner(frame, slot) = NULL;
        xrt_managed_drop(owned);
    }
    frame->root->busy = false;
    return status;
}
static XrtManagedStatus slot_prepare_active(XrtManagedSlot *slot, XrtManagedOps *ops,
    size_t bytes, bool clear_tail, XrtManagedHeader **output) {
    XrtManagedStatus status = clear_tail ? xrt_managed_prepare(ops, bytes, &slot->pending) :
        xrt_managed_prepare_scalar_tail(ops, bytes, &slot->pending);
    if (status == XRT_MANAGED_OK) *output = slot->pending.value;
    return status;
}
static XrtManagedStatus slot_commit_active(XrtManagedFrame *frame, XrtManagedSlot *slot) {
    XrtManagedHeader *replacement = NULL;
    XrtManagedStatus status = xrt_managed_commit(&slot->pending, &replacement);
    if (status == XRT_MANAGED_OK) {
        XrtManagedHeader *old = *frame_owner(frame, slot);
        *frame_owner(frame, slot) = replacement;
        xrt_managed_drop(old);
    }
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_slot_prepare(XrtManagedFrame *frame, size_t index,
    XrtManagedOps *ops, size_t bytes, XrtManagedHeader **output) {
    if (!ops || !output || *output) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlot *slot = slot_begin(frame, index);
    if (!slot) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = slot_prepare_active(slot,ops,bytes,true,output);
    frame->root->busy = false;
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_slot_commit(XrtManagedFrame *frame, size_t index) {
    XrtManagedSlot *slot = slot_begin(frame, index);
    if (!slot) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = slot_commit_active(frame,slot);
    frame->root->busy = false;
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_slot_abort(XrtManagedFrame *frame, size_t index) {
    XrtManagedSlot *slot = slot_begin(frame, index);
    if (!slot) return XRT_MANAGED_ARGUMENT;
    xrt_managed_abort(&slot->pending);
    frame->root->busy = false;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_construct(XrtManagedFrame *frame, size_t index,
    XrtManagedOps *ops, size_t bytes, const XrtManagedSlotConstruction *construction) {
    if (!ops || !construction || !construction->initialize || !construction->finish) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlot *slot = slot_begin(frame, index);
    if (!slot) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *value = NULL;
    XrtManagedStatus status = slot_prepare_active(slot, ops, bytes, true, &value);
    if (status == XRT_MANAGED_OK) {
        status = construction->initialize(value, construction->context);
        if (status == XRT_MANAGED_OK) status = slot_commit_active(frame, slot);
        if (status != XRT_MANAGED_OK) xrt_managed_abort(&slot->pending);
    }
    construction->finish(construction->context);
    frame->root->busy = false;
    return status;
}
XRAY_API XrtManagedStatus xrt_managed_slot_location(XrtManagedFrame *frame, size_t index,
    XrtManagedSlotLocation *output) {
    if (!output || !frame || !frame->root || index >= frame->slot_count) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlot *slot = &xrt_managed_frame_slots(frame)[index];
    *output = (XrtManagedSlotLocation){frame_owner(frame, slot), &slot->pending, &frame->root->busy, NULL};
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedRoot *xrt_managed_frame_root(XrtManagedFrame *frame) {
    return frame ? frame->root : NULL;
}
XR_FUNCDEF bool xrt_managed_root_has_active_frame(const XrtManagedRoot *root, const XrtManagedFrame *candidate) {
    if (!root || root->busy || !candidate) return false;
    for (const XrtManagedFrame *frame = root->top; frame; frame = frame->previous)
        if (frame == candidate) return true;
    return false;
}
XR_FUNCDEF bool xrt_managed_frame_uses_billing(const XrtManagedFrame *frame, const XrtBillingOwner *billing) {
    return frame && frame->root && frame->header.ops->billing == billing;
}
XR_FUNCDEF uint8_t *xrt_managed_frame_scalar_byte(XrtManagedFrame *frame, size_t offset) {
    if (!frame || !frame->root || frame->root->busy || offset >= frame->payload_size) return NULL;
    XrtManagedSlot *slots = xrt_managed_frame_slots(frame);
    for (size_t i = 0; i < frame->slot_count; ++i) {
        size_t owner = slots[i].owner_offset;
        if (owner != SIZE_MAX && owner <= offset && offset - owner < sizeof(XrtManagedHeader *)) return NULL;
    }
    return (uint8_t *)frame + frame->payload_offset + offset;
}

XR_FUNCDEF XrtManagedStatus xrt_managed_slot_edit_local(XrtManagedFrame *frame, size_t binding,
    size_t workspace, XrtManagedPayloadEdit edit, void *context) {
    if (!edit) return XRT_MANAGED_ARGUMENT;
    if (!frame || !frame->root || frame->root->busy ||
        binding >= frame->slot_count || workspace >= frame->slot_count || binding == workspace)
        return XRT_MANAGED_OK;
    XrtManagedSlot *slots = xrt_managed_frame_slots(frame);
    XrtManagedSlot *slot = &slots[binding], *stage = &slots[workspace];
    if (slot->owner_offset == SIZE_MAX || stage->owner_offset == SIZE_MAX ||
        slot->owner_offset == stage->owner_offset || slot->pending.value || slot->pending.allocation_bytes ||
        !slot_empty(frame, stage)) return XRT_MANAGED_OK;
    XrtManagedHeader *owner = *frame_owner(frame, slot);
    if (!owner) return XRT_MANAGED_OK;
    XrtManagedRoot *root = frame->root;
    root->busy = true;
    XrtManagedStatus status = edit(owner, context);
    root->busy = false;
    return status;
}

enum { RESERVED_EMPTY, RESERVED_PENDING, RESERVED_COMMITTED, RESERVED_PUBLISHED, RESERVED_CALLBACK };
static XrtManagedSlot *reserved_slot(const XrtManagedSlotReservation *handle) {
    if (!handle || !handle->root) return NULL;
    XrtManagedRoot *root=handle->root;
    XrtManagedFrame *frame=root->reserved_frame;
    if (root->reservation!=handle || !root->busy || root->reserved_phase==RESERVED_CALLBACK ||
        !frame || frame->root!=root || root->reserved_index>=frame->slot_count ||
        !root->reserved_binding.owner || !xrt_managed_domain_held(root->reserved_binding)) return NULL;
    return &xrt_managed_frame_slots(frame)[root->reserved_index];
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_begin(XrtManagedFrame *frame, size_t index,
    XrtManagedSlotLocation binding, XrtManagedSlotReservation *handle) {
    if (!frame || !frame->root || !handle || handle->root || index>=frame->slot_count ||
        !binding.owner || !xrt_managed_domain_held(binding) || !*binding.owner) return XRT_MANAGED_ARGUMENT;
    XrtManagedRoot *root=frame->root;
    XrtManagedSlot *slot=&xrt_managed_frame_slots(frame)[index];
    if (!root->busy || root->reservation || !slot_empty(frame,slot) ||
        frame_owner(frame,slot)==binding.owner) return XRT_MANAGED_ARGUMENT;
    root->reservation=handle; root->reserved_frame=frame; root->reserved_index=index;
    root->reserved_binding=binding; root->reserved_phase=RESERVED_EMPTY;
    handle->root=root;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_apply(XrtManagedSlotReservation *handle,
    XrtManagedPayloadEdit apply, void *context) {
    XrtManagedSlot *slot=reserved_slot(handle);
    if (!slot || !apply || handle->root->reserved_phase!=RESERVED_EMPTY) return XRT_MANAGED_ARGUMENT;
    XrtManagedRoot *root=handle->root;
    root->reserved_phase=RESERVED_CALLBACK;
    XrtManagedStatus status=apply(*root->reserved_binding.owner,context);
    root->reserved_phase=RESERVED_EMPTY;
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_grow_scalar_tail(const XrtManagedSlotReservation *handle,
    XrtManagedOps *expected, size_t bytes, XrtManagedHeader **grown) {
    if (!reserved_slot(handle) || handle->root->reserved_phase != RESERVED_EMPTY) return XRT_MANAGED_ARGUMENT;
    /* A binding of another domain may be billed elsewhere; it is replaced
     * through publication instead. */
    if (handle->root->reserved_binding.busy != &handle->root->busy) return XRT_MANAGED_OK;
    XrtManagedRoot *root = handle->root;
    root->reserved_phase = RESERVED_CALLBACK;
    XrtManagedStatus status = xrt_managed_grow_unique_scalar_tail(root->reserved_binding.owner, expected, bytes, grown);
    root->reserved_phase = RESERVED_EMPTY;
    return status;
}
static XrtManagedStatus reserved_prepare(const XrtManagedSlotReservation *handle,
    XrtManagedOps *ops, size_t bytes, bool clear_tail, XrtManagedHeader **output) {
    XrtManagedSlot *slot=reserved_slot(handle);
    if (!slot || !ops || !output || *output || handle->root->reserved_phase!=RESERVED_EMPTY)
        return XRT_MANAGED_ARGUMENT;
    XrtManagedRoot *root=handle->root;
    root->reserved_phase=RESERVED_CALLBACK;
    XrtManagedStatus status=slot_prepare_active(slot,ops,bytes,clear_tail,output);
    root->reserved_phase=status==XRT_MANAGED_OK ? RESERVED_PENDING : RESERVED_EMPTY;
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_prepare(const XrtManagedSlotReservation *handle,
    XrtManagedOps *ops, size_t bytes, XrtManagedHeader **output) {
    return reserved_prepare(handle, ops, bytes, true, output);
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_prepare_scalar_tail(const XrtManagedSlotReservation *handle,
    XrtManagedOps *ops, size_t bytes, XrtManagedHeader **output) {
    return reserved_prepare(handle, ops, bytes, false, output);
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_commit(const XrtManagedSlotReservation *handle) {
    XrtManagedSlot *slot=reserved_slot(handle);
    if (!slot || handle->root->reserved_phase!=RESERVED_PENDING) return XRT_MANAGED_ARGUMENT;
    XrtManagedRoot *root=handle->root;
    root->reserved_phase=RESERVED_CALLBACK;
    XrtManagedStatus status=slot_commit_active(root->reserved_frame,slot);
    root->reserved_phase=status==XRT_MANAGED_OK ? RESERVED_COMMITTED : RESERVED_PENDING;
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_abort(const XrtManagedSlotReservation *handle) {
    XrtManagedSlot *slot=reserved_slot(handle);
    if (!slot || handle->root->reserved_phase==RESERVED_COMMITTED ||
        handle->root->reserved_phase==RESERVED_PUBLISHED) return XRT_MANAGED_ARGUMENT;
    XrtManagedRoot *root=handle->root;
    root->reserved_phase=RESERVED_CALLBACK;
    xrt_managed_abort(&slot->pending);
    root->reserved_phase=RESERVED_EMPTY;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_publish(XrtManagedSlotReservation *handle) {
    XrtManagedSlot *slot=reserved_slot(handle);
    if (!slot || handle->root->reserved_phase!=RESERVED_COMMITTED ||
        slot->pending.value || slot->pending.allocation_bytes) return XRT_MANAGED_ARGUMENT;
    XrtManagedRoot *root=handle->root;
    XrtManagedHeader **candidate=frame_owner(root->reserved_frame,slot);
    if (!*candidate) return XRT_MANAGED_ARGUMENT;
    root->reserved_phase=RESERVED_CALLBACK;
    XrtManagedHeader *old=*root->reserved_binding.owner;
    *root->reserved_binding.owner=*candidate; *candidate=NULL;
    xrt_managed_drop(old);
    root->reserved_phase=RESERVED_PUBLISHED;
    return XRT_MANAGED_OK;
}
static XrtManagedSlot *reserved_result_slot(const XrtManagedSlotReservation *handle, size_t index) {
    if (!reserved_slot(handle)) return NULL;
    XrtManagedRoot *root = handle->root;
    XrtManagedFrame *frame = root->reserved_frame;
    if (index >= frame->slot_count || index == root->reserved_index) return NULL;
    XrtManagedSlot *result = &xrt_managed_frame_slots(frame)[index];
    if (frame_owner(frame, result) == root->reserved_binding.owner ||
        result->pending.value || result->pending.allocation_bytes) return NULL;
    return result;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_result_check(
    const XrtManagedSlotReservation *handle, size_t index) {
    return reserved_result_slot(handle, index) && handle->root->reserved_phase == RESERVED_EMPTY ?
        XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_consume_publish(
    XrtManagedSlotReservation *handle, size_t index) {
    XrtManagedSlot *result = reserved_result_slot(handle, index);
    if (!result) return XRT_MANAGED_ARGUMENT;
    XrtManagedRoot *root = handle->root;
    bool replacement = root->reserved_phase == RESERVED_COMMITTED;
    if (!replacement && root->reserved_phase != RESERVED_EMPTY) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlot *slot = reserved_slot(handle);
    XrtManagedHeader **candidate = frame_owner(root->reserved_frame, slot);
    if (!*root->reserved_binding.owner || slot->pending.value || slot->pending.allocation_bytes ||
        (replacement ? !*candidate : !slot_empty(root->reserved_frame, slot))) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader **destination = frame_owner(root->reserved_frame, result);
    XrtManagedHeader *old_source = *root->reserved_binding.owner, *old_result = *destination;
    XrtManagedHeader *incoming = replacement ? *candidate : old_source;
    root->reserved_phase = RESERVED_CALLBACK;
    *root->reserved_binding.owner = NULL;
    *candidate = NULL;
    *destination = incoming;
    /* Both incoming ownership and source consumption precede arbitrary final
     * release callbacks. An in-place source reference is moved, never retained. */
    xrt_managed_drop(old_result);
    if (replacement) xrt_managed_drop(old_source);
    root->reserved_phase = RESERVED_PUBLISHED;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_managed_slot_reserved_end(XrtManagedSlotReservation *handle) {
    XrtManagedSlot *slot=reserved_slot(handle);
    if (!slot) return XRT_MANAGED_ARGUMENT;
    XrtManagedRoot *root=handle->root;
    root->reserved_phase=RESERVED_CALLBACK;
    xrt_managed_abort(&slot->pending);
    XrtManagedHeader **candidate=frame_owner(root->reserved_frame,slot);
    XrtManagedHeader *discard=*candidate; *candidate=NULL;
    xrt_managed_drop(discard);
    XrtManagedSlotLocation binding=root->reserved_binding;
    root->reservation=NULL; root->reserved_frame=NULL; root->reserved_index=0;
    root->reserved_binding=(XrtManagedSlotLocation){0}; root->reserved_phase=RESERVED_EMPTY;
    handle->root=NULL;
    xrt_managed_domain_leave(binding); root->busy=false;
    return XRT_MANAGED_OK;
}
