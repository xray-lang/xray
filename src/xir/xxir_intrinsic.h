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

static inline bool xr_xir_intrinsic_type(XrNativeTypeTerm term, XrXirType *type) {
    if (!type) return false;
    switch (term) {
    case XR_NATIVE_TERM_BOOL: *type = XR_XIR_BOOL; return true;
    case XR_NATIVE_TERM_I64: *type = XR_XIR_I64; return true;
    case XR_NATIVE_TERM_F64: *type = XR_XIR_F64; return true;
    case XR_NATIVE_TERM_STRING: *type = XR_XIR_STRING; return true;
    default: return false;
    }
}
static inline const XrNativeIntrinsicDeclaration *xr_xir_intrinsic(int64_t id) {
    if (id <= 0 || (uint64_t)id > UINT32_MAX) return NULL;
    const XrNativeIntrinsicDeclaration *call = xr_native_intrinsic_by_id((uint32_t)id);
    if (!call || call->effects != XR_NATIVE_INTRINSIC_READ ||
        call->member->receiver != XR_NATIVE_RECEIVER_READ ||
        call->member->ownership != XR_NATIVE_RESULT_OWNERSHIP_OWNED ||
        call->member->is_static || !call->member->is_method)
        return NULL;
    switch (call->implementation) {
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_CONTAINS:
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_STARTS_WITH:
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_ENDS_WITH:
        if (call->owner->id != XR_NATIVE_DECLARATION_STRING ||
            call->member->allocation != XR_NATIVE_ALLOCATION_NO_HEAP ||
            strcmp(call->member->failures, "none")) return NULL;
        break;
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_SLICE:
        if (call->owner->id != XR_NATIVE_DECLARATION_STRING ||
            call->member->operation != XR_NATIVE_OPERATION_STRING_SLICE ||
            call->member->allocation != XR_NATIVE_ALLOCATION_MAY_HEAP ||
            strcmp(call->member->failures, "bounds,allocation,retain,limit") ||
            call->member->result != XR_NATIVE_TERM_STRING || call->member->parameter_count != 2 ||
            !call->member->parameters ||
            call->member->parameters[0].type != XR_NATIVE_TERM_I64 ||
            call->member->parameters[1].type != XR_NATIVE_TERM_I64 ||
            call->member->parameters[0].optional || !call->member->parameters[1].optional ||
            call->member->parameters[0].variadic || call->member->parameters[1].variadic) return NULL;
        break;
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_FLOAT_POW:
        if (call->owner->id != XR_NATIVE_DECLARATION_FLOAT ||
            call->member->operation != XR_NATIVE_OPERATION_FLOAT_POW ||
            call->member->result != XR_NATIVE_TERM_F64 || call->member->parameter_count != 1 ||
            !call->member->parameters || call->member->parameters[0].type != XR_NATIVE_TERM_F64 ||
            call->member->parameters[0].optional || call->member->parameters[0].variadic ||
            call->member->parameters[0].escaping ||
            call->member->allocation != XR_NATIVE_ALLOCATION_NO_HEAP ||
            strcmp(call->member->failures, "none")) return NULL;
        break;
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_FLOAT_SQRT:
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_FLOAT_ABS:
        if (call->owner->id != XR_NATIVE_DECLARATION_FLOAT ||
            call->member->operation != (call->implementation == XR_NATIVE_INTRINSIC_IMPLEMENTATION_FLOAT_ABS
                ? XR_NATIVE_OPERATION_FLOAT_ABS : XR_NATIVE_OPERATION_FLOAT_SQRT) ||
            call->member->result != XR_NATIVE_TERM_F64 || call->member->parameter_count ||
            call->member->allocation != XR_NATIVE_ALLOCATION_NO_HEAP ||
            strcmp(call->member->failures, "none")) return NULL;
        break;
    default: return NULL;
    }
    return call;
}
/* CTFE and both executable backends use the same math operation. */
static inline uint32_t xr_xir_intrinsic_math_id(const XrNativeIntrinsicDeclaration *call) {
    if (!call) return 0;
    switch (call->implementation) {
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_FLOAT_SQRT: return XR_NATIVE_CALLABLE_MATH_SQRT;
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_FLOAT_POW: return XR_NATIVE_CALLABLE_MATH_POW;
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_FLOAT_ABS: return XR_NATIVE_CALLABLE_MATH_ABS;
    default: return 0;
    }
}
static inline bool xr_xir_intrinsic_parameter(const XrNativeIntrinsicDeclaration *call,
    uint32_t ordinal, XrXirType *type) {
    if (!call || !type) return false;
    if (!ordinal) {
        switch (call->owner->id) {
        case XR_NATIVE_DECLARATION_STRING: *type = XR_XIR_STRING; return true;
        case XR_NATIVE_DECLARATION_FLOAT: *type = XR_XIR_F64; return true;
        default: return false;
        }
    }
    if (ordinal > call->member->parameter_count) return false;
    const XrNativeParameter *parameter = &call->member->parameters[ordinal - 1];
    bool expanded_end = call->implementation == XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_SLICE && ordinal == 2;
    return (!parameter->optional || expanded_end) && !parameter->variadic && xr_xir_intrinsic_type(parameter->type, type);
}
#endif // XXIR_INTRINSIC_H
