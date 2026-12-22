/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_overflow.h - Integer overflow check of a checked build
 *
 * KEY CONCEPT:
 *   A checked build calls this before an operator of the source that can leave
 *   its type's range. The operator itself still wraps. The compiler passes one
 *   constant that names the operation and its types, so a C compiler keeps
 *   only the comparison that this operation needs.
 */
#ifndef XRAY_NATIVE_OVERFLOW_H
#define XRAY_NATIVE_OVERFLOW_H

#include "xray_export.h"
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    XRT_OVERFLOW_ADD, XRT_OVERFLOW_SUB, XRT_OVERFLOW_MUL, XRT_OVERFLOW_DIV,
    XRT_OVERFLOW_SHL, XRT_OVERFLOW_SHR, XRT_OVERFLOW_CAST, XRT_OVERFLOW_NEGATE,
    XRT_OVERFLOW_OPERATION_COUNT
};
/* The low two bits are the binary logarithm of the width in bytes. */
enum {
    XRT_OVERFLOW_I8, XRT_OVERFLOW_I16, XRT_OVERFLOW_I32, XRT_OVERFLOW_I64,
    XRT_OVERFLOW_U8, XRT_OVERFLOW_U16, XRT_OVERFLOW_U32, XRT_OVERFLOW_U64
};
enum { XRT_OVERFLOW_PANIC = 1 << 12 };

/* The result type, and the type of the shift count or of the cast's input. */
static inline int64_t xrt_overflow_code(uint32_t operation, uint32_t type, uint32_t other, bool panics) {
    return (int64_t)(operation | type << 4 | other << 8 | (panics ? (uint32_t)XRT_OVERFLOW_PANIC : 0u));
}
static inline uint32_t xrt_overflow_operation(int64_t code) { return (uint32_t)code & 15u; }
static inline uint32_t xrt_overflow_type(int64_t code) { return (uint32_t)code >> 4 & 7u; }
static inline uint32_t xrt_overflow_other(int64_t code) { return (uint32_t)code >> 8 & 7u; }

/* The low bits of a value, extended to 64 bits as its type extends them. */
static inline int64_t xrt_overflow_wrap(uint32_t type, uint64_t bits) {
    switch (type) {
    case XRT_OVERFLOW_I8: return (int64_t)((bits & UINT64_C(0xff)) ^ UINT64_C(0x80)) - INT64_C(0x80);
    case XRT_OVERFLOW_I16: return (int64_t)((bits & UINT64_C(0xffff)) ^ UINT64_C(0x8000)) - INT64_C(0x8000);
    case XRT_OVERFLOW_I32:
        return (int64_t)((bits & UINT64_C(0xffffffff)) ^ UINT64_C(0x80000000)) - INT64_C(0x80000000);
    case XRT_OVERFLOW_U8: return (int64_t)(bits & UINT64_C(0xff));
    case XRT_OVERFLOW_U16: return (int64_t)(bits & UINT64_C(0xffff));
    case XRT_OVERFLOW_U32: return (int64_t)(bits & UINT64_C(0xffffffff));
    default: return bits >> 63 ? -(int64_t)(~bits) - 1 : (int64_t)bits;
    }
}
static inline bool xrt_overflow_multiply(uint32_t type, int64_t left, int64_t right) {
    uint64_t product = (uint64_t)left * (uint64_t)right;
    if (type == XRT_OVERFLOW_U32) return product > UINT32_MAX;
    if (type == XRT_OVERFLOW_U64) return left && (uint64_t)right > UINT64_MAX / (uint64_t)left;
    if (type != XRT_OVERFLOW_I64) return xrt_overflow_wrap(type, product) != left * right;
    if (left >= -INT64_C(0x80000000) && left <= INT64_C(0x7fffffff) &&
        right >= -INT64_C(0x80000000) && right <= INT64_C(0x7fffffff)) return false;
    if (!left || !right) return false;
    if (left == -1 || right == -1) return left == INT64_MIN || right == INT64_MIN;
    return xrt_overflow_wrap(type, product) / right != left;
}
static inline bool xrt_overflow_found(int64_t code, int64_t left, int64_t right) {
    uint32_t type = xrt_overflow_type(code);
    uint64_t a = (uint64_t)left, b = (uint64_t)right;
    switch (xrt_overflow_operation(code)) {
    case XRT_OVERFLOW_ADD:
        if (type == XRT_OVERFLOW_U64) return a + b < a;
        if (type == XRT_OVERFLOW_I64) return ((a ^ (a + b)) & (b ^ (a + b))) >> 63 != 0;
        return xrt_overflow_wrap(type, a + b) != left + right;
    case XRT_OVERFLOW_NEGATE:
    case XRT_OVERFLOW_SUB:
        if (type == XRT_OVERFLOW_U64) return a < b;
        if (type == XRT_OVERFLOW_I64) return ((a ^ b) & (a ^ (a - b))) >> 63 != 0;
        return xrt_overflow_wrap(type, a - b) != left - right;
    case XRT_OVERFLOW_MUL: return xrt_overflow_multiply(type, left, right);
    case XRT_OVERFLOW_DIV:
        /* Only the smallest value has its sign bit alone in its width. */
        return right == -1 && type < XRT_OVERFLOW_U8 && a << (64u - (8u << type)) == UINT64_C(1) << 63;
    case XRT_OVERFLOW_SHL: case XRT_OVERFLOW_SHR: return b >= UINT64_C(8) << (type & 3u);
    default:
        return xrt_overflow_wrap(type, a) != left || (xrt_overflow_other(code) == XRT_OVERFLOW_U64 && left < 0);
    }
}

/* Writes one line the first time a source position overflows, or ends the
 * execution in a panic that carries the same text. */
XRAY_API void xrt_overflow_report(int64_t code, int64_t left, int64_t right, uint32_t source_id);
static inline void xrt_overflow_check(int64_t code, int64_t left, int64_t right, uint32_t source_id) {
    if (xrt_overflow_found(code, left, right)) xrt_overflow_report(code, left, right, source_id);
}

#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_OVERFLOW_H
