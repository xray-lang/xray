/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_overflow.h - Which written integer operators can leave their type
 *
 * KEY CONCEPT:
 *   Constant initializers and checked builds ask one table, so a constant is
 *   reported exactly where the same operator would be reported at run time.
 */

#ifndef XXIR_OVERFLOW_H
#define XXIR_OVERFLOW_H

#include "../../include/xray_native_overflow.h"
#include "xxir.h"

static inline uint32_t xr_xir_overflow_type(XrXirType type) {
    uint32_t width = 0;
    while (xr_xir_integer_bits(type) > 8u << width) ++width;
    return width | (xr_xir_integer_signed(type) ? XRT_OVERFLOW_I8 : XRT_OVERFLOW_U8);
}

/* The check of one operator with these operand types, or -1 when its result
 * always fits or the compiler wrote the operation itself. */
static inline int64_t xr_xir_overflow_code(const XrXirInstruction *op, XrXirType left, XrXirType right, bool panics) {
    if (!xr_xir_op_can_overflow(op->op) || op->immediate == XR_XIR_WRITTEN_NONE) return -1;
    uint32_t operation = 0;
    XrXirType other = op->type;
    switch (op->op) {
    case XR_XIR_ADD_INT: operation = XRT_OVERFLOW_ADD; break;
    case XR_XIR_SUB_INT:
        operation = (op->immediate & XR_XIR_WRITTEN_KINDS) == XR_XIR_WRITTEN_NEGATION ? XRT_OVERFLOW_NEGATE : XRT_OVERFLOW_SUB;
        break;
    case XR_XIR_MUL_INT: operation = XRT_OVERFLOW_MUL; break;
    case XR_XIR_DIV_INT:
        if (!xr_xir_integer_signed(op->type)) return -1;
        operation = XRT_OVERFLOW_DIV;
        break;
    case XR_XIR_SHL_INT: case XR_XIR_SHR_INT:
        operation = op->op == XR_XIR_SHL_INT ? XRT_OVERFLOW_SHL : XRT_OVERFLOW_SHR;
        other = right;
        break;
    default:
        operation = XRT_OVERFLOW_CAST;
        other = left;
        if (!xr_xir_type_is_integer(op->type) || !xr_xir_type_is_integer(other) ||
            xr_xir_integer_bits(op->type) >= xr_xir_integer_bits(other)) return -1;
        break;
    }
    return xrt_overflow_code(operation, xr_xir_overflow_type(op->type), xr_xir_overflow_type(other), panics);
}

#endif // XXIR_OVERFLOW_H
