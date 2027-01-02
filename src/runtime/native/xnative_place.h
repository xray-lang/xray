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
    bool local;
} XrtPlaceUpdate;
/* The owner field of a binding in a frame, which has neither a domain nor a
 * guard, or NULL for an external field. */
XR_FUNC XrtManagedHeader **xrt_place_frame_home(XrtPlace);
XR_FUNC XrtManagedStatus xrt_place_update_begin(XrtPlace, XrtPlaceUpdate *empty);
/* The current owner, borrowed until publication or end. */
static inline XrtManagedHeader *xrt_place_update_owner(const XrtPlaceUpdate *update) {
    return *update->domain.owner;
}
/* Swap in a committed owner and retire the old one. */
XR_FUNC void xrt_place_update_publish(XrtPlaceUpdate *, XrtManagedHeader *owned);
XR_FUNC void xrt_place_update_end(XrtPlaceUpdate *);
#endif // XNATIVE_PLACE_H
