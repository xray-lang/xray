/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_unicode.c - Read-only runtime adapters for rune and Regex Unicode queries
 */
#include "xnative_backing_types.h"
#include "xnative_status.h"
#include "xray_native_runtime.h"
#include "xray_native_values.h"
#include "shared/xr_unicode_property.h"
#include "shared/xr_unicode_number.h"
#include "shared/xr_text_kernel.h"

XRAY_API void xrt_native_rune_validate(XrtExec *exec, uint64_t value, uint32_t source_id) {
    if (!xr_text_rune_is_scalar(value)) xrt_fatal_typed(exec, 422, source_id);
}

XRAY_API bool xrt_native_rune_is_whitespace(XrtExec *exec, uint64_t value, uint32_t source_id) {
    xrt_native_rune_validate(exec, value, source_id);
    return xr_unicode_is_whitespace((uint32_t)value);
}

XRAY_API bool xrt_native_rune_is_letter(XrtExec *exec, uint64_t value, uint32_t source_id) {
    xrt_native_rune_validate(exec, value, source_id);
    return xr_unicode_rune_is_letter((uint32_t)value);
}

XRAY_API bool xrt_native_rune_is_number(XrtExec *exec, uint64_t value, uint32_t source_id) {
    xrt_native_rune_validate(exec, value, source_id);
    return xr_unicode_rune_is_number((uint32_t)value);
}

XRAY_API bool xrt_native_rune_is_alphanumeric(XrtExec *exec, uint64_t value, uint32_t source_id) {
    xrt_native_rune_validate(exec, value, source_id);
    return xr_unicode_rune_is_alphanumeric((uint32_t)value);
}

XRAY_API int64_t xrt_unicode_property_id(const XrtStringBacking *name, uint32_t source_id) {
    XRT_PROVEN(xrt_backing_string_matches(name ? &name->managed : NULL), "a Unicode property is named by a String");
    (void)source_id;
    return xr_unicode_property_id(name->bytes, name->length);
}

XRAY_API bool xrt_unicode_has_property(int64_t codepoint, int64_t property, uint32_t source_id) {
    (void)source_id;
    return xr_unicode_has_property(codepoint, property);
}
