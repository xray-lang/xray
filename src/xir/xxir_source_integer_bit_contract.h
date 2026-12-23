/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_integer_bit_contract.h - Integer method operand and result classification
 *
 * KEY CONCEPT: Calls and their owned signatures must agree on the result width.
 */
#ifndef XR_XIR_SOURCE_INTEGER_BIT_CONTRACT_H
#define XR_XIR_SOURCE_INTEGER_BIT_CONTRACT_H
#include "../shared/xnative_declaration.h"
#include "../types/xty_pool.h"

static inline bool source_bits_preserve_type(XrNativeOperation operation) {
    return operation==XR_NATIVE_OPERATION_INTEGER_BYTESWAP ||
        operation==XR_NATIVE_OPERATION_INTEGER_ROTATE_LEFT || operation==XR_NATIVE_OPERATION_INTEGER_ROTATE_RIGHT;
}
static inline bool source_integer_bit_operation(XrNativeOperation operation) {
    switch (operation) {
    case XR_NATIVE_OPERATION_INTEGER_POPCOUNT: case XR_NATIVE_OPERATION_INTEGER_LEADING_ZEROS:
    case XR_NATIVE_OPERATION_INTEGER_TRAILING_ZEROS:
        return true;
    default: return source_bits_preserve_type(operation);
    }
}
/* Whether the operand and the value have the receiver's own type. */
static inline bool source_integer_own_operation(XrNativeOperation operation) {
    switch (operation) {
    case XR_NATIVE_OPERATION_INTEGER_WRAPPING_ADD: case XR_NATIVE_OPERATION_INTEGER_WRAPPING_SUB:
    case XR_NATIVE_OPERATION_INTEGER_WRAPPING_MUL: case XR_NATIVE_OPERATION_INTEGER_CHECKED_ADD:
    case XR_NATIVE_OPERATION_INTEGER_CHECKED_SUB: case XR_NATIVE_OPERATION_INTEGER_CHECKED_MUL:
    case XR_NATIVE_OPERATION_INTEGER_SATURATING_ADD: case XR_NATIVE_OPERATION_INTEGER_SATURATING_SUB:
    case XR_NATIVE_OPERATION_INTEGER_SATURATING_MUL: case XR_NATIVE_OPERATION_INTEGER_OVERFLOWING_ADD:
    case XR_NATIVE_OPERATION_INTEGER_OVERFLOWING_SUB: case XR_NATIVE_OPERATION_INTEGER_OVERFLOWING_MUL:
        return true;
    default: return false;
    }
}
static inline bool source_overflowing_type_of(const XrXirTypes *types, XrXirType pair, XrXirType value) {
    const XrXirTypeNode *node=xr_xir_tuple_signature(types,pair);
    return node && node->parameter_count==2 && node->parameters[0].type==value &&
        node->parameters[1].type==XR_XIR_BOOL;
}
#endif
