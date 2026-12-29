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
    XrtManagedHeader **empty);
/* Raw byte operations require an authenticated live origin. The checked
 * unsafe caller supplies the valid address and extent. */
XR_FUNC XrtManagedStatus xrt_buffer_pointer_load(const XrtManagedHeader *, int64_t, uint8_t *);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_store(const XrtManagedHeader *, int64_t, uint8_t);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_copy(const XrtManagedHeader *, const XrtManagedHeader *,
    int64_t length, bool overlapping);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_offset(const XrtManagedHeader *, int64_t, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_readonly(XrtBoundClass, const XrtManagedHeader *,
    XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_buffer_pointer_range(const XrtManagedHeader *, const XrtManagedHeader *,
    int64_t count, size_t *offset);
XR_FUNC XrtManagedStatus xrt_buffer_storage_allocate(XrtBoundClass, int64_t length,
    int64_t alignment /* or zero */, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_buffer_storage_length(const XrtManagedHeader *, int64_t *);

/* Quiescent inspection requires an authenticated storage owner. Published
 * Slice bytes use an owning loan. */
XR_FUNC XrtManagedStatus xrt_buffer_storage_bytes(const XrtManagedHeader *, const uint8_t **, size_t *);

/* One metered loan descriptor serves both producers. Only a Buffer loan
 * owns storage and an access claim. A fixed loan owns the element plan and
 * borrows stable bytes. Fixed arrays have at most UINT16_MAX elements. */
typedef struct XrtBufferLoan {
    XrtManagedHeader *storage;
    size_t start, count;
    uint64_t generation;
} XrtBufferLoan;
typedef struct XrtFixedLoan {
    XrtValuePlan *element;
    const unsigned char *data;
    size_t stride;
    XrtValueKind kind;
    uint16_t start, count;
} XrtFixedLoan;
typedef struct XrtWindowLoan {
    XrtManagedHeader header;
    union { XrtBufferLoan buffer; XrtFixedLoan fixed; } source;
    enum { XRT_LOAN_EMPTY, XRT_LOAN_BUFFER_READ, XRT_LOAN_BUFFER_WRITE, XRT_LOAN_FIXED } kind;
} XrtWindowLoan;
_Static_assert(sizeof(XrtFixedLoan) <= sizeof(XrtBufferLoan), "a fixed loan fits the Buffer loan payload");
static inline const XrtWindowLoan *xrt_window_loan(const XrtManagedHeader *owner) {
    return xrt_managed_owner_kind(owner, XRT_OWNER_KIND_WINDOW_LOAN) ? (const XrtWindowLoan *)owner : NULL;
}
XR_FUNC XrtManagedStatus xrt_window_loan_prepare(XrtBillingOwner *, XrtManagedPending *);

XR_FUNC XrtManagedStatus xrt_buffer_storage_mutable_window(const XrtInlineValueHome *,
    const XrtManagedHeader *owner, const XrtManagedHeader *pointer, int64_t count);
XR_FUNC XrtManagedStatus xrt_buffer_loan_span(const XrtMutableWindow *, unsigned char **);
XR_FUNC XrtManagedStatus xrt_buffer_storage_readonly_window(const XrtInlineValueHome *,
    const XrtManagedHeader *);
XR_FUNC XrtManagedStatus xrt_buffer_readonly_loan_bytes(const XrtReadonlyWindow *, const unsigned char **);
XR_FUNC XrtManagedStatus xrt_buffer_storage_resize(const XrtManagedHeader *, int64_t);

#endif
