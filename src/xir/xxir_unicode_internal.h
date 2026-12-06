/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_unicode_internal.h - Read-only canonical Unicode value adapters
 *
 * KEY CONCEPT:
 *   Checked value handles stay borrowed for one synchronous query.
 *   Scalar results retain no source value or compiler lifetime.
 */
#ifndef XXIR_UNICODE_INTERNAL_H
#define XXIR_UNICODE_INTERNAL_H
#include "xxir_value.h"
#include "shared/xr_unicode_property.h"

static inline XrXirValueStatus xir_unicode_property_id(const XrXirValue *input,XrXirValue *output) {
    if (!output || output->type || output->reserved || output->payload) return XR_XIR_VALUE_BAD_ARGUMENT;
    const char *bytes=NULL;size_t length=0;
    if (!xr_xir_string_view(input,&bytes,&length)) return XR_XIR_VALUE_BAD_ARGUMENT;
    *output=(XrXirValue){XR_XIR_I64,0,xr_unicode_property_id(bytes,length)};
    return XR_XIR_VALUE_OK;
}
static inline XrXirValueStatus xir_unicode_has_property(const XrXirValue *codepoint,
    const XrXirValue *property,XrXirValue *output) {
    if (!codepoint || !property || codepoint->type!=XR_XIR_I64 || property->type!=XR_XIR_I64 ||
        codepoint->reserved || property->reserved || !output || output->type || output->reserved || output->payload)
        return XR_XIR_VALUE_BAD_ARGUMENT;
    *output=(XrXirValue){XR_XIR_BOOL,0,xr_unicode_has_property(codepoint->payload,property->payload)};
    return XR_XIR_VALUE_OK;
}
#endif // XXIR_UNICODE_INTERNAL_H
