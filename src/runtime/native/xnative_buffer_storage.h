/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_BUFFER_STORAGE_H
#define XNATIVE_BUFFER_STORAGE_H

#include "xnative_value_image.h"
#include "xray_native_window.h"

XR_FUNC XrtManagedStatus xrt_buffer_storage_bind(XrtBillingOwner *, XrtManagedLease, XrtManagedOps **);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_bind(XrtBillingOwner *, XrtManagedLease, XrtManagedOps **);
/* Producers below move a new owner to *empty only on success. */
XR_FUNC XrtManagedStatus xrt_buffer_storage_borrow_pointer(XrtBoundClass pointer_type, const XrtManagedHeader *,
    XrtBoundClass storage_type, XrtManagedHeader **empty);
/* Raw byte operations require an authenticated live origin. The checked
 * unsafe caller supplies the valid address and extent. */
XR_FUNC XrtManagedStatus xrt_buffer_pointer_load(const XrtManagedHeader *, XrtBoundClass, int64_t, uint8_t *);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_store(const XrtManagedHeader *, XrtBoundClass, int64_t, uint8_t);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_copy(const XrtManagedHeader *, XrtBoundClass,
    const XrtManagedHeader *, XrtBoundClass, int64_t length, bool overlapping);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_offset(XrtBoundClass, const XrtManagedHeader *, int64_t,
    XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_readonly(XrtBoundClass, const XrtManagedHeader *, XrtBoundClass,
    XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_range(const XrtManagedHeader *, XrtBoundClass pointer_type,
    const XrtManagedHeader *, XrtBoundClass storage_type, int64_t count, size_t *offset);
XR_FUNC XrtManagedStatus xrt_buffer_storage_allocate(XrtBoundClass, uint32_t callable, int64_t length,
    int64_t alignment, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_buffer_storage_length(const XrtManagedHeader *, XrtBoundClass, int64_t *);

/* Quiescent inspection requires an authenticated storage owner. Published
 * Slice bytes use an owning loan. */
XR_FUNC XrtManagedStatus xrt_buffer_storage_bytes(const XrtManagedHeader *, XrtBoundClass,
    const uint8_t **, size_t *);

XR_FUNC XrtManagedStatus xrt_buffer_storage_mutable_window(const XrtInlineValueHome *,
    const XrtManagedHeader *owner, XrtBoundClass storage_type,
    const XrtManagedHeader *pointer, XrtBoundClass pointer_type, int64_t count);
XR_FUNC XrtManagedStatus xrt_buffer_loan_span(const XrtMutableWindow *, unsigned char **);
XR_FUNC XrtManagedStatus xrt_buffer_storage_readonly_window(const XrtInlineValueHome *,
    const XrtManagedHeader *, XrtBoundClass);
XR_FUNC XrtManagedStatus xrt_buffer_readonly_loan_bytes(const XrtReadonlyWindow *, const unsigned char **);
XR_FUNC XrtManagedStatus xrt_buffer_storage_resize(const XrtManagedHeader *, XrtBoundClass, int64_t, bool *);

#endif
