/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_intrinsic.h - Checked projections of canonical library call facts
 *
 * KEY CONCEPT:
 *   A call ID selects immutable declarations. Unsupported representations and
 *   implementations stay closed before any executable artifact is published.
 */
#ifndef XXIR_INTRINSIC_H
#define XXIR_INTRINSIC_H
#include "xxir.h"
#include "../shared/xnative_declaration.h"
#include <string.h>

static inline bool xr_xir_intrinsic_type(uint32_t shape, XrXirType *type) {
    if (!type) return false;
    switch (xr_native_shape(shape)->kind) {
    case XR_NATIVE_SHAPE_BOOL: *type = XR_XIR_BOOL; return true;
    case XR_NATIVE_SHAPE_I64: *type = XR_XIR_I64; return true;
    case XR_NATIVE_SHAPE_F64: *type = XR_XIR_F64; return true;
    case XR_NATIVE_SHAPE_STRING: *type = XR_XIR_STRING; return true;
    default: return false;
    }
}
static inline const XrNativeIntrinsicDeclaration *xr_xir_intrinsic(int64_t id) {
    return id <= 0 || (uint64_t)id > UINT32_MAX ? NULL : xr_native_intrinsic_by_id((uint32_t)id);
}
static inline bool xr_xir_intrinsic_parameter(const XrNativeIntrinsicDeclaration *call,
    uint32_t ordinal, XrXirType *type) {
    if (!call || !type) return false;
    if (!ordinal) {
        if (call->owner->id != XR_NATIVE_DECLARATION_STRING) return false;
        *type = XR_XIR_STRING;
        return true;
    }
    if (ordinal > call->member->parameter_count) return false;
    const XrNativeParameter *parameter = &call->member->parameters[ordinal - 1];
    bool expanded_end = call->implementation == XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_SLICE && ordinal == 2;
    return (!parameter->optional || expanded_end) && !parameter->variadic && xr_xir_intrinsic_type(parameter->type, type);
}
#endif // XXIR_INTRINSIC_H
