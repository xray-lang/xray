/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_string_backing.h - Fixed UTF-8 bytes under real managed ownership
 *
 * KEY CONCEPT:
 *   Capacity is the immutable allocated tail extent, including its final NUL.
 */
#ifndef XNATIVE_STRING_BACKING_H
#define XNATIVE_STRING_BACKING_H
#include "xnative_backing_types.h"

#include "xray_native_string_value.h"
#include "xray_native_value_image.h"
#include "base/xhash.h"
#include "shared/xr_value_format_core.h"

/* The typed factory initializes the caches before exposing its pending bytes. */
static inline XrtManagedStatus xrt_string_backing_prepare(XrtManagedOps *ops, size_t extent,
    XrtManagedPending *pending, XrtStringBacking **output) {
    XrtManagedStatus status = xrt_managed_prepare(ops, extent, pending);
    if (status == XRT_MANAGED_OK) {
        XrtStringBacking *text = (XrtStringBacking *)pending->value;
        atomic_init(&text->cached_hash, 0);
        atomic_init(&text->cached_boundary, 0);
        *output = text;
    }
    return status;
}
/* Publishes a complete String into the true-empty output, or retires the
 * pending token when publication is rejected. */
static inline XrtManagedStatus xrt_string_backing_publish(XrtManagedPending *pending, XrtManagedHeader **empty) {
    XrtManagedStatus status = xrt_managed_commit(pending, empty);
    if (status != XRT_MANAGED_OK) xrt_managed_abort(pending);
    return status;
}

/* A live borrow keeps the bytes stable. Readers may race to cache the same
 * derived hash; the atomic cache neither publishes bytes nor grants mutation.
 * Zero remains a valid hash and is simply recomputed on its next use. */
static inline uint64_t xrt_string_backing_hash(const XrtStringBacking *text) {
    uint64_t hash = atomic_load_explicit(&text->cached_hash, memory_order_relaxed);
    if (!hash) {
        hash = xr_hash_bytes64(text->bytes, text->length);
        atomic_store_explicit(&((XrtStringBacking *)text)->cached_hash, hash, memory_order_relaxed);
    }
    return hash;
}

/* Reserve counts tail bytes, including the terminator; zero selects length+1.
 * Inputs are synchronous borrows. The pending token exists before any payload
 * write. Failure aborts only this factory's pending token and leaves the output
 * empty. Success stores one complete owner in the true-empty output. */
XR_FUNC XrtManagedStatus xrt_string_backing_create(
    const XrtBackingTypes *, const char *bytes, size_t length, size_t reserve, XrtManagedHeader **empty);
/* The same construction for a program literal, marked before publication. */
XR_FUNC XrtManagedStatus xrt_string_backing_create_literal(
    const XrtBackingTypes *, const char *bytes, size_t length, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_string_backing_lossy_create(
    const XrtBackingTypes *, const uint8_t *bytes, size_t length, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_string_backing_concat_create(
    const XrtBackingTypes *, const XrtStringBacking *, const XrtStringBacking *, size_t reserve, XrtManagedHeader **empty);
/* The adapter must keep every formatted borrow stable through allocation. */
XR_FUNC XrtManagedStatus xrt_string_backing_format_prefixed_create(
    const XrtBackingTypes *, XrValueFormatReader, XrValueFormatNode, const char *prefix, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_string_backing_format_create(
    const XrtBackingTypes *, XrValueFormatReader, XrValueFormatNode, XrtManagedHeader **empty);
/* Borrow a display-admitted Tuple from a validated value image. Its bytes
 * and all active String leaves stay live and stable through allocation. */
XR_FUNC XrtManagedStatus xrt_string_backing_tuple_display_create(
    const XrtBackingTypes *, const XrtValueImage *, uint32_t type_id, const void *bytes, XrtManagedHeader **empty);
/* Borrow a JSON scalar whose marked image row was validated at reception. */
XR_FUNC int xrt_inline_format_read(const void *, XrValueFormatNode, XrValueFormatView *);
XR_FUNC XrtManagedStatus xrt_string_backing_json_display_held(
    const XrtBackingTypes *, const XrtValueImage *, uint32_t type_id, const void *bytes, XrtManagedHeader **empty);
#endif // XNATIVE_STRING_BACKING_H
