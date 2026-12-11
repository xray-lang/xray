/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_nullable.h - Layout of a one-owner Nullable value
 *
 * KEY CONCEPT:
 *   A producer of an optional owned value returns its owner, or NULL for
 *   None. The caller's Nullable home has this layout; present is true
 *   exactly when owner is not NULL.
 */
#ifndef XNATIVE_HOST_NULLABLE_H
#define XNATIVE_HOST_NULLABLE_H
#include "base/xdefs.h"
#include "xnative_managed_root.h"
#include "xnative_status.h"

typedef struct XrtHostNullableOwner {
    uint8_t present;
    XrtManagedHeader *owner;
} XrtHostNullableOwner;

/* A Nullable home named by Frame coordinates: the owner slot and the payload
 * offset of its XrtHostNullableOwner. The staging fields are unused. */
typedef struct XrtHostNullableSlots {
    XrtManagedFrame *frame;
    size_t destination, temporary, offset, temporary_owner_offset;
} XrtHostNullableSlots;

/* Deliver a producer's result into that home: on success the owner, or NULL
 * for None, replaces the committed owner and the tag follows it. Any owner
 * the home did not take is dropped. */
static inline XrtManagedStatus xrt_host_nullable_deliver(const XrtHostNullableSlots *output,
    XrtManagedStatus status, XrtManagedHeader *made) {
    const bool present = made != NULL;
    uint8_t *tag = status == XRT_MANAGED_OK ? xrt_managed_frame_scalar_byte(output->frame, output->offset) : NULL;
    XRT_PROVEN(status != XRT_MANAGED_OK || tag, "a Nullable home names a tag byte inside its frame");
    if (status == XRT_MANAGED_OK)
        status = present ? xrt_managed_slot_replace(output->frame, output->destination, &made) :
            xrt_managed_slot_drop(output->frame, output->destination);
    if (status == XRT_MANAGED_OK) *tag = present;
    xrt_managed_drop(made);
    return status;
}
#endif // XNATIVE_HOST_NULLABLE_H
