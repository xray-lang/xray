/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_binary.h - Typed binary operators in the canonical type pool
 *
 * KEY CONCEPT:
 *   Successful nodes own the selected operation and both operand conversions.
 *   Syntax and declaration proofs are borrowed only during checking.
 */
#ifndef XXIR_TYPED_BINARY_H
#define XXIR_TYPED_BINARY_H
#include "xxir_typed_conversion.h"

typedef enum XrXirTypedBinaryOperator {
    XR_XIR_TYPED_BINARY_ADD,XR_XIR_TYPED_BINARY_SUB,XR_XIR_TYPED_BINARY_MUL,XR_XIR_TYPED_BINARY_DIV,
    XR_XIR_TYPED_BINARY_REM,XR_XIR_TYPED_BINARY_AND,XR_XIR_TYPED_BINARY_OR,XR_XIR_TYPED_BINARY_XOR,
    XR_XIR_TYPED_BINARY_SHL,XR_XIR_TYPED_BINARY_SHR,XR_XIR_TYPED_BINARY_EQ,XR_XIR_TYPED_BINARY_NE,
    XR_XIR_TYPED_BINARY_LT,XR_XIR_TYPED_BINARY_LE,XR_XIR_TYPED_BINARY_GT,XR_XIR_TYPED_BINARY_GE
} XrXirTypedBinaryOperator;

typedef struct XrXirTypedBinaryInput {
    XrXirTypedConversionOrigin origin;
    XrXirTypedBinaryOperator operation;
    XrXirType left,right;
    XrXirTypedArgument argument;
} XrXirTypedBinaryInput;

typedef struct XrXirTypedBinary {
    XrXirTypedConversionOrigin origin;
    XrXirTypedConversion left,right;
    XrXirOp operation;
    XrXirType result;
    int64_t immediate;
} XrXirTypedBinary;

/* Failure preserves output. The context and static reason are never retained. */
XR_FUNC XrXirStatus xr_xir_typed_binary_check(const XrXirTypedConversionContext *,
    const XrXirTypedBinaryInput *,XrXirTypedBinary *,const char **reason);
/* Operands have already undergone the node's recorded conversions. */
XR_FUNC XrXirInstruction xr_xir_typed_binary_instruction(const XrXirTypedBinary *,uint32_t,uint32_t);
#endif // XXIR_TYPED_BINARY_H
