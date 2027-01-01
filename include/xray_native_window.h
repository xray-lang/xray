/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_window.h - Compiler-matched borrowed window transport
 */
#ifndef XRAY_NATIVE_WINDOW_H
#define XRAY_NATIVE_WINDOW_H
#include "xray_native_array.h"
#include "xray_native_place.h"
#include "xray_native_value_image.h"

/* The compiler and runtime agree on one natural window for all producers.
 * It never grants loan permission. Only the separate Frame hold owns a ref:
 * the natural Slice plan has no owned leaf. */
typedef struct XrtReadonlyWindow {
    const XrtManagedHeader *owner;
    size_t start, count;
} XrtReadonlyWindow;
typedef struct XrtReadonlyWindowBundle {
    XrtReadonlyWindow value;
    XrtManagedHeader *hold;
} XrtReadonlyWindowBundle;
/* The Frame owns the backing of a checked Array loan, or the scoped Buffer
 * access token that owns the actual storage. */
typedef struct XrtMutableWindow {
    XrtManagedHeader *owner;
    size_t start, count;
} XrtMutableWindow;
typedef struct XrtMutableWindowBundle {
    XrtMutableWindow value;
    XrtManagedHeader *hold;
} XrtMutableWindowBundle;
static inline XrtBackingArrayKind xrt_window_backing_kind(XrtValueKind kind) {
    switch (kind) {
    case XRT_VALUE_SLICE_I64: case XRT_VALUE_MUTABLE_WINDOW_I64: return XRT_BACKING_ARRAY_I64;
    case XRT_VALUE_SLICE_U8: case XRT_VALUE_MUTABLE_WINDOW_U8: return XRT_BACKING_ARRAY_U8;
    case XRT_VALUE_SLICE_U32: case XRT_VALUE_MUTABLE_WINDOW_U32: return XRT_BACKING_ARRAY_U32;
    case XRT_VALUE_SLICE_U64: case XRT_VALUE_MUTABLE_WINDOW_U64: return XRT_BACKING_ARRAY_U64;
    default: return XRT_BACKING_ARRAY_COUNT;
    }
}
#ifndef __cplusplus
_Static_assert(sizeof(XrtReadonlyWindow) == 24 && _Alignof(XrtReadonlyWindow) == 8 &&
    offsetof(XrtReadonlyWindow, owner) == 0 && offsetof(XrtReadonlyWindow, start) == 8 &&
    offsetof(XrtReadonlyWindow, count) == 16, "a readonly window has one natural layout");
_Static_assert(sizeof(XrtReadonlyWindowBundle) == 32 && _Alignof(XrtReadonlyWindowBundle) == 8 &&
    offsetof(XrtReadonlyWindowBundle, value) == 0 && offsetof(XrtReadonlyWindowBundle, hold) == 24,
    "the keeper is outside the window's own bytes");
_Static_assert(sizeof(XrtMutableWindow) == sizeof(XrtReadonlyWindow) &&
    _Alignof(XrtMutableWindow) == _Alignof(XrtReadonlyWindow) &&
    offsetof(XrtMutableWindow, owner) == offsetof(XrtReadonlyWindow, owner) &&
    offsetof(XrtMutableWindow, start) == offsetof(XrtReadonlyWindow, start) &&
    offsetof(XrtMutableWindow, count) == offsetof(XrtReadonlyWindow, count) &&
    sizeof(XrtMutableWindowBundle) == sizeof(XrtReadonlyWindowBundle) &&
    offsetof(XrtMutableWindowBundle, hold) == offsetof(XrtReadonlyWindowBundle, hold),
    "the exclusive receiver uses the same Frame keeper layout");
#endif

#ifdef __cplusplus
extern "C" {
#endif
/* The layout of a bundle in a Frame and its one owned leaf. */
XRAY_API XrtInlineValueSpec xrt_array_slice_bundle_spec(void);
/* Ends the view that VALUE holds in its receiving home and retires the keeper
 * before it returns. Zero bytes are not another readable view. */
XRAY_API XrtManagedStatus xrt_array_slice_clear(XrtManagedFrame *, void *value, size_t first_owner);
XRAY_API XrtManagedStatus xrt_window_range_bind(const XrtInlineValueHome *,
    XrtBackingArrayKind, const XrtManagedHeader *, int64_t start, int64_t limit);
/* The caller keeps the whole fixed array alive, immobile and read-only until
 * the last borrow ends. The keeper owns only a loan and its element plan.
 * Rebind and reborrow use XRT_BACKING_ARRAY_COUNT for records. */
XRAY_API XrtManagedStatus xrt_fixed_window_bind(const XrtInlineValueHome *,
    const struct XrtValuePlan *fixed, const void *data, int64_t start, int64_t limit);
XRAY_API XrtManagedStatus xrt_string_bytes_bind(const XrtInlineValueHome *,
    const XrtManagedHeader *);
XRAY_API XrtManagedStatus xrt_window_rebind(const XrtInlineValueHome *,
    XrtBackingArrayKind, const XrtReadonlyWindow *);
XRAY_API XrtManagedStatus xrt_window_range_reborrow(const XrtInlineValueHome *,
    XrtBackingArrayKind, const XrtReadonlyWindow *, int64_t start, int64_t limit, bool open);
XRAY_API XrtManagedStatus xrt_window_length(const XrtReadonlyWindow *, int64_t *);
XRAY_API XrtManagedStatus xrt_window_read_bits(const XrtReadonlyWindow *,
    XrtBackingArrayKind, int64_t index, uint64_t *);
/* Success lends one row until the borrow ends. The caller copies with its
 * exact plan before releasing the window. Failure leaves the output intact. */
XRAY_API XrtManagedStatus xrt_window_read_record(const XrtReadonlyWindow *,
    const struct XrtValuePlan *element, int64_t index, const void **out);
XRAY_API XrtManagedStatus xrt_mutable_window_transfer(const XrtInlineValueHome *, XrtBackingArrayKind,
    const XrtMutableWindow *);
XRAY_API XrtManagedStatus xrt_mutable_window_bind(const XrtInlineValueHome *, XrtBackingArrayKind, XrtPlace,
    int64_t start, int64_t limit, uint32_t source_id);
XRAY_API XrtManagedStatus xrt_mutable_window_length(const XrtMutableWindow *, XrtBackingArrayKind, int64_t *);
XRAY_API XrtManagedStatus xrt_mutable_window_read_bits(const XrtMutableWindow *, XrtBackingArrayKind, int64_t, uint64_t *);
XRAY_API XrtManagedStatus xrt_mutable_window_write_bits(const XrtMutableWindow *, XrtBackingArrayKind, int64_t, uint64_t);
/* A failed copy leaves the receiving owner empty. */
XRAY_API XrtManagedStatus xrt_native_window_copy(XrtBackingArrayKind, const XrtReadonlyWindow *,
    uint32_t source_id, XrtManagedHeader **empty);
/* Valid UTF-8 puts a fresh String in the true-empty output; invalid UTF-8
 * also returns OK and leaves the output empty for None. Any other status is
 * a failure with an empty output. The caller stores the result in its
 * Nullable<String> home. */
XRAY_API XrtManagedStatus xrt_window_strict_utf8(const XrtReadonlyWindow *, uint32_t source_id,
    XrtManagedHeader **empty);
/* The live window keeps its bytes immutable through this call. Success puts a
 * fresh String in the true-empty output for the caller to store; failure
 * leaves the output empty and the source unchanged. */
XRAY_API XrtManagedStatus xrt_window_lossy_utf8(const XrtReadonlyWindow *, uint32_t source_id,
    XrtManagedHeader **empty);
#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_WINDOW_H
