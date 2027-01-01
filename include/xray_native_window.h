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

/* A borrowed run of `count` elements that starts at `data`, for every kind of
 * source: an Array, the bytes of a String, or a loan of a Buffer or of a fixed
 * array. `owner` keeps the elements in place, and the producer of a window
 * checks its bounds against the owner once, so an access checks only its
 * index. `data` may be NULL when there are no elements. A window grants no
 * permission and owns nothing; only the Frame's separate hold owns a ref. */
typedef struct XrtReadonlyWindow {
    const XrtManagedHeader *owner;
    const unsigned char *data;
    size_t count;
} XrtReadonlyWindow;
typedef struct XrtReadonlyWindowBundle {
    XrtReadonlyWindow value;
    XrtManagedHeader *hold;
} XrtReadonlyWindowBundle;
/* The Frame owns the backing of a checked Array loan, or the scoped Buffer
 * access token that owns the actual storage. */
typedef struct XrtMutableWindow {
    XrtManagedHeader *owner;
    unsigned char *data;
    size_t count;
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
    offsetof(XrtReadonlyWindow, owner) == 0 && offsetof(XrtReadonlyWindow, data) == 8 &&
    offsetof(XrtReadonlyWindow, count) == 16 && sizeof(XrtReadonlyWindowBundle) == 32 &&
    offsetof(XrtReadonlyWindowBundle, hold) == 24,
    "the compiler and the runtime agree on a window and on the keeper outside it");
_Static_assert(sizeof(XrtMutableWindow) == sizeof(XrtReadonlyWindow) &&
    _Alignof(XrtMutableWindow) == _Alignof(XrtReadonlyWindow) &&
    offsetof(XrtMutableWindow, owner) == offsetof(XrtReadonlyWindow, owner) &&
    offsetof(XrtMutableWindow, data) == offsetof(XrtReadonlyWindow, data) &&
    offsetof(XrtMutableWindow, count) == offsetof(XrtReadonlyWindow, count) &&
    sizeof(XrtMutableWindowBundle) == sizeof(XrtReadonlyWindowBundle) &&
    offsetof(XrtMutableWindowBundle, hold) == offsetof(XrtReadonlyWindowBundle, hold),
    "the exclusive receiver uses the same Frame keeper layout");
#endif

#ifdef __cplusplus
extern "C" {
#endif
/* The one place in a Frame bundle that owns a reference. */
XRAY_API XrtInlineValueSpec xrt_window_bundle_spec(void);
/* The caller has already checked the real source binding and loan permission,
 * and keeps that borrow live without an allocating callback until the call has
 * retained the new keeper. The complete bundle is published before the old
 * keeper retires, and a rejection leaves the old bundle as it was. NEW takes
 * normalized bounds; `open` takes the parent's length as the limit. */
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
/* Empties the bundle of a Frame and releases what it held. */
XRAY_API XrtManagedStatus xrt_window_clear(XrtManagedFrame *, void *value, size_t first_owner);
XRAY_API XrtManagedStatus xrt_mutable_window_transfer(const XrtInlineValueHome *, XrtBackingArrayKind,
    const XrtMutableWindow *);
XRAY_API XrtManagedStatus xrt_mutable_window_bind(const XrtInlineValueHome *, XrtBackingArrayKind, XrtPlace,
    int64_t start, int64_t limit, uint32_t source_id);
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
