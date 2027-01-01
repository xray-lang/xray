/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_view_value_internal.h - Physical view handles and independent scope admission
 *
 * KEY CONCEPT:
 *   Self-validation and physical ownership never authenticate a live origin.
 */
#ifndef XXIR_VIEW_VALUE_INTERNAL_H
#define XXIR_VIEW_VALUE_INTERNAL_H
#include "xxir_view_storage_internal.h"

/* The actual admitted caller authenticates the current binding and complete
 * origin lifetime before returning its authority. Callback success alone does
 * not bypass the storage's exact loan, range or writable checks. */
typedef XrXirValueStatus (*XrXirViewAuthorization)(void *context,
    const XrXirValue *value, bool writable, XrXirValueAdmission *admission,
    XrXirCellAuthority *authority);
typedef struct XrXirViewAccess {
    XrXirValueAdmission *values;
    XrXirViewAuthorization authorize;
    void *context;
} XrXirViewAccess;

/* A physical origin pin is not a logical handle or an access permission. Its
 * noncopyable record keeps one exact identity stable after logical retirement. */
typedef struct XrXirViewOriginPin {
    void *body;
    XrXirCellAuthority authority;
} XrXirViewOriginPin;
/* Empty release is idempotent; terminal pin retirement cannot allocate or fail. */
XR_FUNC void xr_xir_view_origin_unpin(XrXirViewOriginPin *pin);
/* The trusted creator pins the unique view that it just constructed, before a
 * user can see it. This cannot grant access.
 * The exact origin authority must already belong to the real enclosing scope. */
XR_FUNC void xr_xir_view_scope_pin_created(const XrXirValue *value,
    const XrXirCellAuthority *authority, XrXirViewOriginPin *output);
/* Closing the actual scope revokes permission even if logical owners escaped.
 * The physical identity remains safe for late drops; empty close is idempotent. */
XR_FUNC void xr_xir_view_scope_close(XrXirViewOriginPin *pin);
/* Read-only retirement metadata never authenticates or extends a scope. */
XR_FUNC bool xr_xir_view_scope_active(const XrXirViewOriginPin *pin);

/* Only the authenticated root producer constructs a view. The caller preserves
 * the actual origin scope and any parent frame until logical retirement;
 * physical pins cannot prove that lifetime. A move transfers only the handle. */
XR_FUNC XrXirValueStatus xr_xir_view_new(XrXirType type, const XrXirValue *root,
    const XrXirCellAuthority *parent, const XrXirViewStorageSpec *spec,
    XrXirValueAdmission *admission, XrXirValue *output);
XR_FUNC XrXirValueStatus xr_xir_view_reborrow(XrXirType type,
    const XrXirValue *parent, const XrXirViewStorageSpec *spec,
    const XrXirViewAccess *access, XrXirValue *output);
XR_FUNC XrXirValueStatus xr_xir_view_len(const XrXirValue *value,
    const XrXirViewAccess *access, int64_t *output);
XR_FUNC XrXirValueStatus xr_xir_view_get(const XrXirValue *value, int64_t index,
    const XrXirViewAccess *access, XrXirValue *output, XrXirFaultDetail *fault);
#endif // XXIR_VIEW_VALUE_INTERNAL_H
