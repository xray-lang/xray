/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_id.h - Type identities and the rules of the builtin scalars
 *
 * KEY CONCEPT:
 *   A builtin type is its own identity; other identities index one type pool.
 */
#ifndef XTY_ID_H
#define XTY_ID_H
#include "../base/xdefs.h"

#define XR_XIR_CONSTRUCTED_TYPE_BASE 256u
#define XR_XIR_CONSTRUCTED_TYPE_LIMIT 65536u
#define XR_XIR_TYPE_PARAMETER_BASE 65536u
#define XR_XIR_TYPE_PARAMETER_LIMIT 131072u
typedef enum XrXirType { XR_XIR_UNIT, XR_XIR_BOOL, XR_XIR_I64, XR_XIR_STRING,
    XR_XIR_I8 = 5, XR_XIR_I16, XR_XIR_I32, XR_XIR_U8, XR_XIR_U16, XR_XIR_U32, XR_XIR_U64, XR_XIR_F32, XR_XIR_F64,
    XR_XIR_ERROR, XR_XIR_RUNE = 16, XR_XIR_NEVER, XR_XIR_BUFFER_STORAGE,
    /* Folded seven-arm JSON type only; no physical Value carrier is admitted. */
    XR_XIR_JSON_VALUE,
    /* Constructed and binder IDs inhabit the same published representation.
     * This bound makes their C++ enum loads defined; pool checks admit types. */
    XR_XIR_TYPE_ID_LAST = XR_XIR_TYPE_PARAMETER_LIMIT - 1 } XrXirType;

static inline bool xr_xir_type_is_parameter(XrXirType type) {
    uint32_t id = (uint32_t)type;
    return id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT;
}
/* Never denotes an empty error type expression and has no runtime values. */
/* A Rune is one Unicode scalar, independently of every integer type. */
static inline bool xr_xir_rune_payload_valid(int64_t payload) {
    return payload >= 0 && payload <= INT64_C(0x10ffff) &&
        !(payload >= INT64_C(0xd800) && payload <= INT64_C(0xdfff));
}
static inline uint32_t xr_xir_integer_bits(XrXirType type) {
    switch (type) {
    case XR_XIR_I8: case XR_XIR_U8: return 8;
    case XR_XIR_I16: case XR_XIR_U16: return 16;
    case XR_XIR_I32: case XR_XIR_U32: return 32;
    case XR_XIR_I64: case XR_XIR_U64: return 64;
    default: return 0;
    }
}
static inline bool xr_xir_type_is_integer(XrXirType type) {
    return xr_xir_integer_bits(type) != 0;
}
static inline bool xr_xir_integer_signed(XrXirType type) {
    return type == XR_XIR_I64 || (type >= XR_XIR_I8 && type <= XR_XIR_I32);
}
static inline bool xr_xir_integer_payload_valid(XrXirType type, int64_t payload) {
    uint32_t bits = xr_xir_integer_bits(type);
    if (!bits) return false;
    if (bits == 64) return true;
    int64_t bound = INT64_C(1) << (bits - (xr_xir_integer_signed(type) ? 1 : 0));
    return payload >= (xr_xir_integer_signed(type) ? -bound : 0) && payload < bound;
}

static inline uint32_t xr_xir_float_bits(XrXirType type) {
    return type == XR_XIR_F32 ? 32 : type == XR_XIR_F64 ? 64 : 0;
}
static inline bool xr_xir_type_is_number(XrXirType type) {
    return xr_xir_type_is_integer(type) || xr_xir_float_bits(type) != 0;
}
/* PRINT writes these values itself. Any other value becomes a string first. */
static inline bool xr_xir_type_prints_directly(XrXirType type) {
    return type == XR_XIR_STRING || type == XR_XIR_BOOL || type == XR_XIR_RUNE || type == XR_XIR_F64 ||
        type == XR_XIR_I64 || type == XR_XIR_U8 || type == XR_XIR_I8 || type == XR_XIR_I16 || type == XR_XIR_I32 ||
        type == XR_XIR_U16;
}
static inline bool xr_xir_float_constant_payload_valid(XrXirType type, int64_t payload) {
    uint64_t bits = (uint64_t) payload;
    if (type == XR_XIR_F32) {
        if (bits > UINT32_MAX) return false;
        return (bits & UINT64_C(0x7fffffff)) <= UINT64_C(0x7f800000) || bits == UINT64_C(0x7fc00000);
    }
    return type == XR_XIR_F64 && ((bits & UINT64_C(0x7fffffffffffffff)) <= UINT64_C(0x7ff0000000000000) ||
        bits == UINT64_C(0x7ff8000000000000));
}

/* Runtime binary64 transports every bit pattern; literals remain canonical. */
static inline bool xr_xir_float_payload_valid(XrXirType type, int64_t payload) {
    return type == XR_XIR_F64 || xr_xir_float_constant_payload_valid(type, payload);
}
#endif // XTY_ID_H
