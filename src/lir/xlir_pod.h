/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_pod.h - Physical scalar and module catalog projections
 */
#ifndef XLIR_POD_H
#define XLIR_POD_H
#include "xlir.h"
#include "../../include/xray_native_pod.h"

/* Positive binary64 encodings of FLT_MAX and the midpoint to 2^128.
 * Above FLT_MAX a C float cast is outside its guaranteed range. Round the
 * lower half to FLT_MAX and the tie (even significand) to infinity. */
#define XR_LIR_F32_MAX_F64_BITS UINT64_C(0x47efffffe0000000)
#define XR_LIR_F32_OVERFLOW_F64_BITS UINT64_C(0x47effffff0000000)

/* Binary32 transport uses the low word and a single positive quiet NaN. */
static inline bool lir_f32_bits_valid(uint64_t bits) {
    return bits <= UINT32_MAX && ((bits & UINT32_C(0x7fffffff)) <= UINT32_C(0x7f800000) ||
        bits == UINT32_C(0x7fc00000));
}

static inline XrPodScalar lir_pod_scalar(XrLirType type) {
    switch (type) {
    case XR_LIR_UNIT: return XR_POD_UNIT;
    case XR_LIR_I1: return XR_POD_BOOL;
    case XR_LIR_I8: return XR_POD_I8;
    case XR_LIR_I16: return XR_POD_I16;
    case XR_LIR_I32: return XR_POD_I32;
    case XR_LIR_I64: return XR_POD_I64;
    case XR_LIR_U8: return XR_POD_U8;
    case XR_LIR_U16: return XR_POD_U16;
    case XR_LIR_U32: return XR_POD_U32;
    case XR_LIR_U64: return XR_POD_U64;
    case XR_LIR_F32: return XR_POD_F32;
    case XR_LIR_F64: return XR_POD_F64;
    case XR_LIR_RUNE: return XR_POD_RUNE;
    default: return XR_POD_SCALAR_COUNT;
    }
}

/* A scalar that stores its own bytes inline in a value record or tuple. */
static inline bool lir_inline_scalar(XrLirType type) {
    return type != XR_LIR_UNIT && lir_pod_scalar(type) < XR_POD_SCALAR_COUNT;
}

#endif // XLIR_POD_H
