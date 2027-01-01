/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_managed_frame.h - Frame and Root records for runtime hot paths
 *
 * KEY CONCEPT:
 *   A Root owns a LIFO chain of frames. A suspended activation detaches its
 *   frame and relinks the same frame on resume, so runtime waits that resume
 *   an activation attach it inline instead of through the public entry.
 */
#ifndef XNATIVE_MANAGED_FRAME_H
#define XNATIVE_MANAGED_FRAME_H
#include "xnative_managed_root.h"
#include "xnative_status.h"
#include <stdalign.h>

struct XrtManagedFrame {
    XrtManagedHeader header;
    XrtManagedRoot *root;
    XrtManagedFrame *previous;
    size_t slot_count, payload_offset, payload_size, payload_alignment, tail_bytes;
    size_t value_home_count;
    void (*value_drop)(const void *plan, void *home);
    const size_t *owned_offsets;
};
_Static_assert(sizeof(XrtManagedFrame) % alignof(XrtManagedSlot) == 0 &&
    alignof(XrtManagedFrame) >= alignof(XrtManagedSlot), "frame tail has slot alignment");
_Static_assert(sizeof(XrtManagedSlot) % alignof(XrtManagedValueHome) == 0 &&
    alignof(XrtManagedSlot) >= alignof(XrtManagedValueHome), "value home rows follow the slots");
enum { XRT_ROOT_PARKED_FRAMES = 8 };
struct XrtManagedRoot {
    XrtManagedHeader header;
    XrtManagedFrame *top;
    XrtManagedOps *frame_ops;
    XrtManagedFrame *parked[XRT_ROOT_PARKED_FRAMES];
    size_t parked_count;
};

/* The allocation owns a fixed, checked tail, not an independently movable bank. */
static inline XrtManagedSlot *xrt_managed_frame_slots(XrtManagedFrame *frame) {
    return (XrtManagedSlot *)(frame + 1);
}
/* Where SLOT of FRAME has its owner. */
static inline XrtManagedHeader **xrt_managed_frame_owner(XrtManagedFrame *frame, XrtManagedSlot *slot) {
    return slot->owner_offset == SIZE_MAX ? &slot->committed :
        (XrtManagedHeader **)((unsigned char *)frame + frame->payload_offset + slot->owner_offset);
}
static inline bool xrt_managed_frame_locations_empty(const XrtManagedFrameLocations *out) {
    return out && !out->frame && !out->payload && !out->slots && !out->slot_count &&
        !out->owned_offsets;
}
static inline XrtManagedFrameLocations xrt_managed_frame_locations(XrtManagedFrame *frame) {
    return (XrtManagedFrameLocations){.frame=frame,
        .payload=frame->payload_size ? (unsigned char *)frame + frame->payload_offset : NULL,
        .slots=frame->slot_count ? xrt_managed_frame_slots(frame) : NULL,
        .slot_count=frame->slot_count,.owned_offsets=frame->owned_offsets};
}
/* Relinks a detached frame as the top of root and fills homes, which the
 * caller passes empty, with its locations. */
static XR_AINLINE void xrt_managed_frame_attach(XrtManagedRoot *root, XrtManagedFrame **owned,
    XrtManagedFrameLocations *homes) {
    XrtManagedFrame *frame = owned ? *owned : NULL;
    XRT_PROVEN(frame && !frame->root && homes && root, "a detached frame attaches to one Root");
    frame->root = root;
    frame->previous = root->top;
    root->top = frame;
    *owned = NULL;
    *homes = xrt_managed_frame_locations(frame);
}
#endif
