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
 *   possible rejection precedes publication; retirement runs while both storage
 *   domains still reject reentrant ownership changes.
 */
#ifndef XNATIVE_PLACE_H
#define XNATIVE_PLACE_H
#include "xnative_managed_root.h"
#include "xray_native_place.h"
typedef XrtManagedSlotReservation XrtPlaceReplacement;
/* A caller already owns the binding's admitted mutation authority. Begin
 * consumes REPLACE guards and locks the binding and empty candidate domains
 * once, including when both fields share the same Root. The registered handle
 * is address-bound and cannot be copied or used after end. No callback may
 * throw or longjmp; all allocation, publication and retirement returns here. */
XR_FUNC XrtManagedStatus xrt_place_replacement_begin(XrtPlace, XrtManagedFrame *, size_t,
    XrtPlaceReplacement *empty);
XR_FUNC XrtManagedStatus xrt_place_replacement_publish(XrtPlaceReplacement *);
XR_FUNC XrtManagedStatus xrt_place_replacement_end(XrtPlaceReplacement *);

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

#endif // XNATIVE_PLACE_H
