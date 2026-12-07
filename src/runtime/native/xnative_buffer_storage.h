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
XR_FUNC XrtManagedStatus xrt_buffer_storage_borrow_pointer(XrtManagedFrame *, size_t temporary,
    XrtBoundClass pointer_type, const XrtManagedHeader *, XrtBoundClass storage_type);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_range(const XrtManagedHeader *, XrtBoundClass pointer_type,
    const XrtManagedHeader *, XrtBoundClass storage_type, int64_t count, size_t *offset);
XR_FUNC XrtManagedStatus xrt_buffer_storage_allocate(XrtManagedFrame *, size_t temporary,
    XrtBoundClass, uint32_t callable, int64_t length, int64_t alignment);
XR_FUNC XrtManagedStatus xrt_buffer_storage_length(const XrtManagedHeader *, XrtBoundClass, int64_t *);

/* The caller must hold the authenticated storage owner. A later loan uses
 * this backing in place and can pin the same owner for its lifetime. */
/* For inspection in a quiescent activation. Published Slice bytes use a loan. */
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
