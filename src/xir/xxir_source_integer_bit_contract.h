/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_integer_bit_contract.h - Integer bit method result classification
 *
 * KEY CONCEPT: Calls and their owned signatures must agree on the result width.
 */
#ifndef XR_XIR_SOURCE_INTEGER_BIT_CONTRACT_H
#define XR_XIR_SOURCE_INTEGER_BIT_CONTRACT_H
#include "../shared/xnative_declaration.h"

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
#endif
