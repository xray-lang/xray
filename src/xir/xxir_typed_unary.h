/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_unary.h - Owned numeric unary operators in the canonical type pool
 *
 * KEY CONCEPT:
 *   Typed unary nodes own the operation and any integer seed. Lowering reads
 *   no syntax, type-pool elements, compiler resources or request callbacks.
 */
#ifndef XXIR_TYPED_UNARY_H
#define XXIR_TYPED_UNARY_H
#include "xxir.h"
#include "xxir_typed_conversion.h"

typedef enum XrXirTypedUnaryOperator {
    XR_XIR_TYPED_UNARY_NEGATE, XR_XIR_TYPED_UNARY_COMPLEMENT
} XrXirTypedUnaryOperator;

typedef struct XrXirTypedUnaryInput {
    XrXirTypedConversionOrigin origin;
    XrXirTypedUnaryOperator operation;
    XrXirType operand;
} XrXirTypedUnaryInput;

typedef struct XrXirTypedUnary {
    XrXirTypedConversionOrigin origin;
    XrXirType type;
    XrXirOp operation;
    int64_t seed;
    bool has_seed;
} XrXirTypedUnary;

/* A synchronous check borrows the pool and control; failure preserves output. */
XR_FUNC XrXirStatus xr_xir_typed_unary_check(const XrXirTypes *,const XrXirTypedUnaryInput *,
    XrCompileRequestControl *,XrXirTypedUnary *,const char **reason);
/* The seed instruction is needed only when a trusted node has_seed. */
XR_FUNC XrXirInstruction xr_xir_typed_unary_seed_instruction(const XrXirTypedUnary *);
XR_FUNC XrXirInstruction xr_xir_typed_unary_instruction(const XrXirTypedUnary *,uint32_t operand,uint32_t seed);
#endif // XXIR_TYPED_UNARY_H
