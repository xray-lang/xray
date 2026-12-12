/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_place.c - Checked publication over stable owner fields
 *
 * KEY CONCEPT:
 *   Stable owner fields are the source of truth. A transaction checks every
 *   field first, holds incoming and replaced owners in its own locals, and
 *   publishes before any replaced owner retires.
 */
#include "xnative_place.h"
#include "xnative_status.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"

typedef struct PlaceLocation {
    XrtManagedSlotLocation slot;
    const XrtExternalOwner *external;
    XrtPlaceNull nulls;
    bool entered;
    /* An edge's incoming owner at its source and replaced owner at its
     * destination, held between publication and retirement. */
    XrtManagedHeader *held;
} PlaceLocation;
XR_FUNCDEF XrtManagedStatus xrt_scoped_frame_slot_access(void *context, XrtPlaceAction action) {
    const XrtScopedFrameSlot *slot = context;
    return slot && slot->root && slot->current && slot->current() == slot->root && action != XRT_PLACE_MOVE_FROM ?
        XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}
/* Generated code and the VM name a place from a verified plan: one frame
 * slot or one external field with its guard, never both. */
static void place_location(XrtPlace place, PlaceLocation *output) {
    XRT_PROVEN((place.nulls == XRT_PLACE_NONNULL || place.nulls == XRT_PLACE_NULLABLE) &&
        !!place.frame != !!place.external, "a place is one frame slot or one external field");
    PlaceLocation location = {.external=place.external, .nulls=place.nulls};
    if (place.frame) (void)xrt_managed_slot_location(place.frame, place.slot, &location.slot);
    else {
        XRT_PROVEN(place.external->owner && place.external->preflight, "an external field names its owner and guard");
        location.slot.owner = place.external->owner;
        location.slot.busy = place.external->busy;
        location.slot.cell_domain = place.external->cell_domain;
    }
    XRT_PROVEN(xrt_managed_domain_valid(location.slot), "a place selects at most one domain");
    *output = location;
}
/* A parked task's busy flag is single-executor storage. A foreign executor
 * is rejected before any attempt to acquire that flag. */
static XrtManagedStatus place_admit(const PlaceLocation *location) {
    if (location->external && location->external->preflight == xrt_scoped_frame_slot_access &&
        xrt_scoped_frame_slot_access(location->external->context, XRT_PLACE_BORROW) != XRT_MANAGED_OK)
        return XRT_MANAGED_ARGUMENT;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus place_check(PlaceLocation location, XrtPlaceAction action) {
    /* A scoped frame slot is the executing task's own storage: its preflight
     * checks the executor and refuses moves, so a callback may replace it. */
    XRT_PROVEN(!location.external || !xrt_managed_domain_unguarded(location.slot) ||
        location.external->preflight == xrt_scoped_frame_slot_access ||
        (action != XRT_PLACE_MOVE_FROM && action != XRT_PLACE_REPLACE), "an unguarded external field is frozen: only reads reach it");
    if (location.external) {
        XrtManagedStatus status = location.external->preflight(location.external->context, action);
        if (status != XRT_MANAGED_OK) return status;
    }
    XRT_PROVEN(action == XRT_PLACE_REPLACE || *location.slot.owner || location.nulls == XRT_PLACE_NULLABLE,
        "a Nonnull place holds an owner");
    return XRT_MANAGED_OK;
}
static XrtManagedStatus place_lock_pair(PlaceLocation destination, PlaceLocation source) {
    bool same = xrt_managed_domain_same(destination.slot, source.slot);
    XRT_PROVEN(destination.slot.owner != source.slot.owner || same, "one owner field has one domain");
    XrtManagedStatus status = xrt_managed_domain_enter(destination.slot);
    if (status != XRT_MANAGED_OK) return status;
    if (!same && (status = xrt_managed_domain_enter(source.slot)) != XRT_MANAGED_OK) {
        xrt_managed_domain_leave(destination.slot); return status;
    }
    return XRT_MANAGED_OK;
}
static void place_unlock_pair(PlaceLocation destination, PlaceLocation source) {
    if (!xrt_managed_domain_same(destination.slot, source.slot)) xrt_managed_domain_leave(source.slot);
    xrt_managed_domain_leave(destination.slot);
}
XR_FUNCDEF XrtManagedStatus xrt_place_update_begin(XrtPlace binding, XrtPlaceUpdate *output) {
    XRT_PROVEN(output && !output->domain.owner, "an update begins into an empty record");
    PlaceLocation location;
    place_location(binding, &location);
    XrtManagedStatus status = place_admit(&location);
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(location.slot);
    if (status != XRT_MANAGED_OK) return status;
    status = place_check(location, XRT_PLACE_REPLACE);
    XRT_PROVEN(status != XRT_MANAGED_OK || (*location.slot.owner && xrt_managed_domain_held(location.slot)),
        "an updated binding holds an owner under its domain");
    if (status != XRT_MANAGED_OK) {
        xrt_managed_domain_leave(location.slot);
        return status;
    }
    *output = (XrtPlaceUpdate){.domain=location.slot, .local=!location.external};
    return XRT_MANAGED_OK;
}
XR_FUNCDEF void xrt_place_update_publish(XrtPlaceUpdate *update, XrtManagedHeader *owned) {
    XR_CHECK(update && update->domain.owner && owned && xrt_managed_domain_held(update->domain),
        "only a held update publishes a committed owner");
    XrtManagedHeader *old = *update->domain.owner;
    *update->domain.owner = owned;
    xrt_managed_drop(old);
}
XR_FUNCDEF XrtManagedStatus xrt_place_update_grow_scalar_tail(XrtPlaceUpdate *update,
    XrtManagedOps *expected, size_t bytes, XrtManagedHeader **grown) {
    XRT_PROVEN(update && update->domain.owner, "only a begun update grows its binding");
    /* A binding of another domain may be billed elsewhere; it is replaced
     * through publication instead. */
    if (!update->local) return XRT_MANAGED_OK;
    return xrt_managed_grow_unique_scalar_tail(update->domain.owner, expected, bytes, grown);
}
XR_FUNCDEF XrtManagedStatus xrt_place_update_result(XrtPlaceUpdate *update, XrtPlace result) {
    XRT_PROVEN(update && update->domain.owner && !update->result, "a begun update names one result");
    PlaceLocation location;
    place_location(result, &location);
    XRT_PROVEN(location.slot.owner != update->domain.owner && xrt_managed_domain_same(location.slot, update->domain),
        "an update result is another owner of the binding's domain");
    XrtManagedStatus status = place_check(location, XRT_PLACE_REPLACE);
    if (status == XRT_MANAGED_OK) update->result = location.slot.owner;
    return status;
}
XR_FUNCDEF void xrt_place_update_consume(XrtPlaceUpdate *update, XrtManagedHeader *made) {
    XR_CHECK(update && update->domain.owner && update->result && *update->domain.owner &&
        xrt_managed_domain_held(update->domain), "only a held update with a named result is consumed");
    XrtManagedHeader *source = *update->domain.owner, *old = *update->result;
    *update->domain.owner = NULL;
    *update->result = made ? made : source;
    xrt_managed_drop(old);
    if (made) xrt_managed_drop(source);
}
XR_FUNCDEF void xrt_place_update_end(XrtPlaceUpdate *update) {
    XR_CHECK(update && update->domain.owner, "only a begun update ends");
    xrt_managed_domain_leave(update->domain);
    *update = (XrtPlaceUpdate){0};
}
XRAY_API XrtManagedStatus xrt_place_borrow(XrtPlace place, const XrtManagedHeader **output) {
    XRT_PROVEN(output, "a place lends into an output");
    PlaceLocation location;
    place_location(place, &location);
    XrtManagedStatus status = place_admit(&location);
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(location.slot);
    if (status != XRT_MANAGED_OK) return status;
    status = place_check(location, XRT_PLACE_BORROW);
    if (status == XRT_MANAGED_OK) *output = *location.slot.owner;
    xrt_managed_domain_leave(location.slot);
    return status;
}
static XrtManagedStatus place_replace(XrtPlace destination, XrtPlace source, bool copy,
    const XrtPlacePublication *publication) {
    XRT_PROVEN(!publication || publication->publish, "a publication names its callback");
    PlaceLocation to = {0}, from = {0};
    place_location(destination, &to);
    place_location(source, &from);
    XrtManagedStatus status = place_admit(&to);
    if (status == XRT_MANAGED_OK) status = place_admit(&from);
    if (status == XRT_MANAGED_OK) status = place_lock_pair(to, from);
    if (status != XRT_MANAGED_OK) return status;
    status = place_check(from, copy ? XRT_PLACE_COPY_FROM : XRT_PLACE_MOVE_FROM);
    if (status == XRT_MANAGED_OK) status = place_check(to, XRT_PLACE_REPLACE);
    XRT_PROVEN(status != XRT_MANAGED_OK || *from.slot.owner || to.nulls == XRT_PLACE_NULLABLE,
        "only a Nullable place receives an empty source");
    XrtManagedHeader *old = NULL;
    if (status == XRT_MANAGED_OK && to.slot.owner != from.slot.owner) {
        XrtManagedHeader *value = *from.slot.owner;
        if (copy && value && !xrt_managed_retain(value)) status = XRT_MANAGED_REFCOUNT;
        else {
            old = *to.slot.owner;
            *to.slot.owner = value;
            if (!copy) *from.slot.owner = NULL;
        }
    }
    if (status == XRT_MANAGED_OK) {
        if (publication) publication->publish(publication->context);
        xrt_managed_drop(old);
    }
    place_unlock_pair(to, from);
    return status;
}
XRAY_API XrtManagedStatus xrt_place_copy_replace(XrtPlace destination, XrtPlace source,
    const XrtPlacePublication *publication) {
    return place_replace(destination, source, true, publication);
}
XRAY_API XrtManagedStatus xrt_place_move_replace(XrtPlace destination, XrtPlace source,
    const XrtPlacePublication *publication) {
    return place_replace(destination, source, false, publication);
}
XRAY_API XrtManagedStatus xrt_place_frame_move_replace(XrtManagedFrame *frame, size_t destination,
    size_t source) {
    return place_replace((XrtPlace){.frame=frame, .slot=destination, .nulls=XRT_PLACE_NULLABLE},
        (XrtPlace){.frame=frame, .slot=source, .nulls=XRT_PLACE_NONNULL}, false, NULL);
}

/* An edge resolves its 2 * count locations once: source and destination per
 * owner. Usual edges fit the stack table; larger ones allocate. */
#define PLACE_EDGE_STACK_OWNERS 16u

static XrtPlace edge_place(const XrtPlaceEdge *edges, size_t index) {
    return index % 2 == 0 ? edges[index / 2].source : edges[index / 2].destination;
}
static void edge_unlock(const PlaceLocation *locations, size_t nodes) {
    while (nodes) {
        const PlaceLocation *location = &locations[--nodes];
        if (location->entered) xrt_managed_domain_leave(location->slot);
    }
}
static XrtManagedStatus edge_check(const XrtPlaceEdge *edges, const PlaceLocation *locations, size_t count) {
    for (size_t n = 0; n < count; ++n) {
        XRT_PROVEN(edges[n].transfer == XRT_PLACE_TRANSFER_COPY || edges[n].transfer == XRT_PLACE_TRANSFER_MOVE,
            "an edge copies or moves");
        const PlaceLocation *source = &locations[n * 2], *destination = &locations[n * 2 + 1];
        XrtManagedStatus status = place_check(*source,
            edges[n].transfer == XRT_PLACE_TRANSFER_COPY ? XRT_PLACE_COPY_FROM : XRT_PLACE_MOVE_FROM);
        if (status == XRT_MANAGED_OK) status = place_check(*destination, XRT_PLACE_REPLACE);
        if (status != XRT_MANAGED_OK) return status;
        XRT_PROVEN(*source->slot.owner || destination->nulls == XRT_PLACE_NULLABLE,
            "only a Nullable place receives an empty source");
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
        for (size_t p = 0; p < n; ++p)
            XR_CHECK(!(source->slot.owner == locations[p * 2].slot.owner &&
                    edges[n].transfer == XRT_PLACE_TRANSFER_MOVE && edges[p].transfer == XRT_PLACE_TRANSFER_MOVE) &&
                destination->slot.owner != locations[p * 2 + 1].slot.owner,
                "an edge moves each source and fills each destination once");
#endif
    }
    return XRT_MANAGED_OK;
}
static XrtManagedStatus edge_transfer(const XrtPlaceEdge *edges, size_t count, PlaceLocation *locations,
    const XrtPlacePublication *publication) {
    size_t nodes = count * 2;
    /* The synchronous borrow keeps these addresses and descriptors stable, so
     * each location is resolved once. Owner values and guard state are still
     * read under lock. */
    bool one_domain = true;
    for (size_t i = 0; i < nodes; ++i) {
        place_location(edge_place(edges, i), &locations[i]);
        XrtManagedStatus admitted = place_admit(&locations[i]);
        if (admitted != XRT_MANAGED_OK) { edge_unlock(locations, i); return admitted; }
        /* Generated loop edges often move every owner within one guarded
         * frame. Aliases in that prefix already have the same domain. */
        XrtManagedSlotLocation slot = locations[i].slot;
        if (i && one_domain && xrt_managed_domain_same(locations[0].slot, slot)) continue;
        if (i) one_domain = false;
        bool needs_entry = true;
        for (size_t p = 0; p < i; ++p) {
            bool aliases_owner = locations[p].slot.owner == slot.owner;
            if ((needs_entry || aliases_owner) && xrt_managed_domain_same(locations[p].slot, slot)) needs_entry = false;
            else XRT_PROVEN(!aliases_owner, "one owner field has one domain");
        }
        if (needs_entry) {
            XrtManagedStatus status = xrt_managed_domain_enter(slot);
            if (status != XRT_MANAGED_OK) { edge_unlock(locations, i); return status; }
            locations[i].entered = true;
        }
    }
    XrtManagedStatus status = edge_check(edges, locations, count);
    /* Every incoming owner is read, and every COPY retained, before any source
     * or destination changes: a COPY may read a MOVE source and a source may
     * also be a destination. A failed retain releases the earlier copies. */
    for (size_t n = 0; status == XRT_MANAGED_OK && n < count; ++n) {
        XrtManagedHeader *value = *locations[n * 2].slot.owner;
        if (edges[n].transfer == XRT_PLACE_TRANSFER_COPY && value && !xrt_managed_retain(value)) {
            while (n) if (edges[--n].transfer == XRT_PLACE_TRANSFER_COPY) xrt_managed_drop(locations[n * 2].held);
            status = XRT_MANAGED_REFCOUNT;
            break;
        }
        locations[n * 2].held = value;
    }
    if (status == XRT_MANAGED_OK) {
        for (size_t n = 0; n < count; ++n)
            if (edges[n].transfer == XRT_PLACE_TRANSFER_MOVE) *locations[n * 2].slot.owner = NULL;
        for (size_t n = 0; n < count; ++n) {
            XrtManagedHeader **destination = locations[n * 2 + 1].slot.owner;
            locations[n * 2 + 1].held = *destination;
            *destination = locations[n * 2].held;
        }
        if (publication) publication->publish(publication->context);
        for (size_t n = 0; n < count; ++n) xrt_managed_drop(locations[n * 2 + 1].held);
    }
    edge_unlock(locations, nodes);
    return status;
}
XRAY_API XrtManagedStatus xrt_place_edge_transfer(const XrtPlaceEdge *edges, size_t count,
    const XrtPlacePublication *publication) {
    XRT_PROVEN((!count || edges) && (!publication || publication->publish), "an edge names its transfers and callback");
    if (count > SIZE_MAX / 2 / sizeof(PlaceLocation)) return XRT_MANAGED_OVERFLOW;
    PlaceLocation table[PLACE_EDGE_STACK_OWNERS * 2];
    if (count <= PLACE_EDGE_STACK_OWNERS) return edge_transfer(edges, count, table, publication);
    PlaceLocation *locations = xr_malloc(count * 2 * sizeof(*locations));
    if (!locations) return XRT_MANAGED_OOM;
    XrtManagedStatus status = edge_transfer(edges, count, locations, publication);
    xr_free(locations);
    return status;
}
