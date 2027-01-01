/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_array_slice.h - Typed materialization from protected Array windows
 */
#ifndef XNATIVE_ARRAY_SLICE_H
#define XNATIVE_ARRAY_SLICE_H
#include "xray_native_window.h"
#include "xnative_array_backing.h"
#include <string.h>
/* Whether a window lies in what its live owner lends. Its producer has checked
 * that, so an access asks only in a checked build. */
XR_FUNC bool xrt_window_admitted(const XrtReadonlyWindow *, XrtBackingArrayKind, bool writable);
/* One element as register bits. The caller has checked the index. */
static inline uint64_t xrt_window_load_bits(const unsigned char *data, XrtBackingArrayKind kind, int64_t index) {
    const unsigned char *element = data + (size_t)index * xrt_backing_array_stride(kind);
    if (kind == XRT_BACKING_ARRAY_U8) return *element;
    if (kind == XRT_BACKING_ARRAY_U32) {
        uint32_t word;
        memcpy(&word, element, sizeof(word));
        return word;
    }
    uint64_t word;
    memcpy(&word, element, sizeof(word));
    return word;
}
static inline void xrt_window_store_bits(unsigned char *data, XrtBackingArrayKind kind, int64_t index,
    uint64_t bits) {
    unsigned char *element = data + (size_t)index * xrt_backing_array_stride(kind);
    if (kind == XRT_BACKING_ARRAY_U8) *element = (unsigned char)bits;
    else if (kind == XRT_BACKING_ARRAY_U32) {
        const uint32_t word = (uint32_t)bits;
        memcpy(element, &word, sizeof(word));
    } else memcpy(element, &bits, sizeof(bits));
}
/* Success lends one row until the borrow ends. The caller copies with its
 * exact plan before releasing the window. Failure leaves the output intact. */
XR_FUNC XrtManagedStatus xrt_window_read_record(const XrtReadonlyWindow *,
    const struct XrtValuePlan *element, int64_t index, const void **out);
XR_FUNC XrtManagedStatus xrt_window_copy_create(
    const XrtBackingTypes *, XrtBackingArrayKind, const XrtReadonlyWindow *, XrtManagedHeader **empty);
#endif // XNATIVE_ARRAY_SLICE_H
