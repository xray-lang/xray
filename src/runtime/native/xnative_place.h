/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_place.h - Internal support for the public ownership transaction ABI
 *
 * KEY CONCEPT:
 *   A place borrows storage, not a reference or mutation capability. Every
 *   possible rejection precedes publication; retirement runs while every
 *   guarded external domain still rejects reentrant ownership changes.
 */
#ifndef XNATIVE_PLACE_H
#define XNATIVE_PLACE_H
#include "xnative_managed_root.h"
#include "xray_native_place.h"
/* An update holds one present binding's actual domain from begin to end and
 * consumes its REPLACE guard at begin. In between, the caller edits the
 * borrowed owner in place, or builds a replacement in its own pending
 * allocation and publishes it. Publication cannot fail; it retires the old
 * owner while the domain is still held. Every step returns normally. */
typedef struct XrtPlaceUpdate {
    XrtManagedSlotLocation domain;
    XrtManagedHeader **result;
    bool local;
} XrtPlaceUpdate;
XR_FUNC XrtManagedStatus xrt_place_update_begin(XrtPlace, XrtPlaceUpdate *empty);
/* The current owner, borrowed until publication or end. */
static inline XrtManagedHeader *xrt_place_update_owner(const XrtPlaceUpdate *update) {
    return *update->domain.owner;
}
/* Swap in a committed owner and retire the old one. */
XR_FUNC void xrt_place_update_publish(XrtPlaceUpdate *, XrtManagedHeader *owned);
/* Grow only a binding of the executing Frame, whose owner is billed to this
 * execution. The caller has ended old payload borrows and initializes the
 * newly used elements before end. An empty output leaves the old owner
 * intact, as it does for a binding of another domain. */
XR_FUNC XrtManagedStatus xrt_place_update_grow_scalar_tail(XrtPlaceUpdate *, XrtManagedOps *expected,
    size_t bytes, XrtManagedHeader **grown);
/* Name the receiver of a consuming publication: a distinct field of the held
 * domain that takes REPLACE. Call it before any edit, so every rejection
 * precedes one. */
XR_FUNC XrtManagedStatus xrt_place_update_result(XrtPlaceUpdate *, XrtPlace result);
/* Move the binding's owner, or a committed replacement made from it, into
 * the named result and leave the binding empty. The old result, and a
 * replaced owner, retire after both fields hold their new values. */
XR_FUNC void xrt_place_update_consume(XrtPlaceUpdate *, XrtManagedHeader *made);
XR_FUNC void xrt_place_update_end(XrtPlaceUpdate *);

/* Reject an expired or foreign class binding before touching its slot guard. */
XR_FUNC XrtManagedStatus xrt_scoped_frame_slot_access(void *, XrtPlaceAction);

/* A private synchronous move between two nullable slots in one frame.
 * Begin resolves and locks both owner fields. End writes the already verified
 * presence byte along with the owner, or leaves both values alone if tag is
 * null. It always unlocks and transfers the retired owner to the caller.
 * No guest or Frame operation can intervene. */
typedef struct XrtPlaceStagedMove {
    XrtManagedSlotLocation destination, source;
} XrtPlaceStagedMove;
XR_FUNC XrtManagedStatus xrt_place_staged_move_begin(XrtManagedFrame *, size_t destination,
    size_t source, XrtPlaceStagedMove *empty);
XR_FUNC XrtManagedHeader *xrt_place_staged_move_end(XrtPlaceStagedMove *, uint8_t *tag, bool present);
#endif // XNATIVE_PLACE_H
