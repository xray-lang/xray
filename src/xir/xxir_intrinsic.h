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
/* The member of string that such an instruction performs, by the number of its
 * operation, or NULL. */
static inline const XrNativeMemberDeclaration *xr_xir_intrinsic(int64_t operation) {
    switch (operation) {
    case XR_NATIVE_OPERATION_STRING_CONTAINS: case XR_NATIVE_OPERATION_STRING_STARTS_WITH:
    case XR_NATIVE_OPERATION_STRING_ENDS_WITH: case XR_NATIVE_OPERATION_STRING_SLICE:
        return xr_native_declaration_operation(xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING),
            (XrNativeOperation)operation);
    default: return NULL;
    }
}
static inline bool xr_xir_intrinsic_parameter(const XrNativeMemberDeclaration *call,
    uint32_t ordinal, XrXirType *type) {
    if (!call || !type) return false;
    if (!ordinal) {
        *type = XR_XIR_STRING;
        return true;
    }
    if (ordinal > call->parameter_count) return false;
    const XrNativeParameter *parameter = &call->parameters[ordinal - 1];
    bool expanded_end = call->operation == XR_NATIVE_OPERATION_STRING_SLICE && ordinal == 2;
    return (!parameter->optional || expanded_end) && !parameter->variadic && xr_xir_intrinsic_type(parameter->type, type);
}
#endif // XXIR_INTRINSIC_H
