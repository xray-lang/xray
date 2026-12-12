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
#include "xray_native_place.h"

typedef struct XrtHostNullableOwner {
    uint8_t present;
    XrtManagedHeader *owner;
} XrtHostNullableOwner;

/* Hosted operations that stage their optional result through two frame slots
 * (the real owner and a staging owner) preflight both before any host effect
 * and publish the staged owner with its presence tag afterwards. */
typedef struct XrtHostNullableSlots {
    XrtManagedFrame *frame;
    size_t destination, temporary, offset, temporary_owner_offset;
} XrtHostNullableSlots;

typedef struct XrtHostNullablePlaces {
    XrtPlace destination, temporary;
    const XrtManagedHeader *current;
    uint8_t *tag;
} XrtHostNullablePlaces;

/* An active root also proves the staging offset and the old presence tag. */
XR_FUNC XrtManagedStatus xrt_host_nullable_prepare(const XrtHostNullableSlots *, XrtManagedRoot *,
    XrtHostNullablePlaces *);
XR_FUNC XrtManagedStatus xrt_host_nullable_publish(const XrtHostNullablePlaces *, bool present);

#endif // XNATIVE_HOST_NULLABLE_H
