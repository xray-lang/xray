/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_conversion.h - Owned contextual conversions in the canonical type pool
 *
 * KEY CONCEPT:
 *   Successful nodes contain complete conversion and callable identity facts.
 *   Syntax, declaration proofs and interning callbacks are borrowed only while
 *   checking; lowering never repeats the conversion relation.
 */
#ifndef XXIR_TYPED_CONVERSION_H
#define XXIR_TYPED_CONVERSION_H
#include "xxir.h"
#include "xxir_constraint_proof.h"
#include "../base/xcompile_request.h"

typedef struct XrXirTypedConversionOrigin {
    uint32_t node_id,module;
    int line,column,end_line,end_column;
} XrXirTypedConversionOrigin;
typedef enum XrXirTypedConversionKind {
    XR_XIR_TYPED_CONVERSION_IDENTITY,XR_XIR_TYPED_CONVERSION_COPY,XR_XIR_TYPED_CONVERSION_NULLABLE,
    XR_XIR_TYPED_CONVERSION_CALLABLE,XR_XIR_TYPED_CONVERSION_ERROR,XR_XIR_TYPED_CONVERSION_NUMBER,
    XR_XIR_TYPED_CONVERSION_POINTER,XR_XIR_TYPED_CONVERSION_DATA_UNION,XR_XIR_TYPED_CONVERSION_JSON,
    XR_XIR_TYPED_CONVERSION_INTERFACE
} XrXirTypedConversionKind;
/* How a call takes the function it is given. A declared callee keeps the type
 * that the function has, under the bound of the parameter. A callee known only
 * by its function type takes the type that this one declares. */
typedef enum XrXirTypedArgument {
    XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_TYPED_ARGUMENT_BOUND,XR_XIR_TYPED_ARGUMENT_CONVERTED
} XrXirTypedArgument;
typedef struct XrXirTypedConversion {
    XrXirTypedConversionOrigin origin;
    /* For nullable injection the bound is the exact inner type. A distinct
     * bound records the one checked ancestor view to form before SOME. */
    XrXirType source,target,declared_bound;
    XrXirTypedConversionKind kind;
    XrXirTypedArgument argument; /* Set for a function only. */
    union {
        /* Exact active member after any numeric widening, before union injection. */
        XrXirType selected_member;
        uint32_t interface_variant;
    };
} XrXirTypedConversion;
typedef struct XrXirTypedInterfaceView {
    XrXirType type;
    uint32_t requirement,count;
    uint32_t *implementations;
} XrXirTypedInterfaceView;
typedef struct XrXirTypedConversionInput {
    XrXirTypedConversionOrigin origin;
    XrXirType actual,expected;
    bool has_expected,inferred;
    XrXirTypedArgument argument;
    /* Only an authenticated prelude JSON.value call may select a container. */
    bool explicit_json_value;
    /* Borrowed only during checking. Never infer this authority from an enum shape. */
    const XrXirTypedInterfaceView *interface_view;
} XrXirTypedConversionInput;
typedef struct XrXirTypedConversionContext {
    const XrXirCompileContext *compile;
    const XrXirTypes *types;
    const XrXirProofContext *proof;
    XrCompileRequestControl *control;
} XrXirTypedConversionContext;
/* Failure preserves output and the first request failure. Reason is static. */
XR_FUNC const char *xr_xir_callable_mismatch(const XrXirTypes *types, XrXirType actual, XrXirType expected, bool open);
XR_FUNC XrXirStatus xr_xir_typed_conversion_check(const XrXirTypedConversionContext *,
    const XrXirTypedConversionInput *,XrXirTypedConversion *,const char **reason);
/* JSON null is a distinct typed constructor, never a Unit conversion or outer
 * Nullable NONE. The target must be exactly the folded JSON atom. */
XR_FUNC XrXirStatus xr_xir_typed_json_null_check(XrXirTypedConversionOrigin,bool,XrXirType,
    XrCompileRequestControl *,XrXirInstruction *,const char **);
/* A trusted typed conversion is consumed mechanically, after any recorded
 * nullable-element COPY. Identity has no instruction. Interface conversions
 * go through the nominal constructor with the selected variant. */
XR_FUNC XrXirInstruction xr_xir_typed_conversion_instruction(const XrXirTypedConversion *,uint32_t);
#endif // XXIR_TYPED_CONVERSION_H
