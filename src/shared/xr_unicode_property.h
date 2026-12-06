/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_unicode_property.h - Scalar Regex Unicode boundary shared with CTFE
 */
#ifndef XR_UNICODE_PROPERTY_H
#define XR_UNICODE_PROPERTY_H

#include "base/xunicode.h"

/* The source uses signed i64 inputs and reserves -1 for an unknown name. */
static inline int64_t xr_unicode_property_id(const char *name, size_t length) {
    XrUnicodeProperty property = xr_unicode_property_lookup(name, length);
    return property == XR_UP_INVALID ? -1 : (int64_t)property;
}

static inline bool xr_unicode_has_property(int64_t codepoint, int64_t property) {
    return codepoint >= 0 && (uint64_t)codepoint <= UINT32_MAX &&
        property >= 0 && property < XR_UP_COUNT &&
        xr_unicode_is_property((uint32_t)codepoint, (XrUnicodeProperty)property);
}

#endif // XR_UNICODE_PROPERTY_H
