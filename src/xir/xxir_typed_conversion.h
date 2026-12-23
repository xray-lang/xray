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
typedef enum XrXirTypedConversionRoot {
    XR_XIR_TYPED_CONVERSION_ROOT_NONE,XR_XIR_TYPED_CONVERSION_ROOT_FIXED,
    XR_XIR_TYPED_CONVERSION_ROOT_INFERRED,XR_XIR_TYPED_CONVERSION_ROOT_ARGUMENT
} XrXirTypedConversionRoot;
typedef struct XrXirTypedConversion {
    XrXirTypedConversionOrigin origin;
    /* For nullable injection the bound is the exact inner type. A distinct
     * bound records the one checked ancestor view to form before SOME. */
    XrXirType source,target,declared_bound;
    XrXirTypedConversionKind kind;
    XrXirTypedConversionRoot root;
    bool copy_nullable_element;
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
    bool has_expected,infer_result,inferred,argument_bound;
    /* Only an authenticated prelude JSON.value call may select a container. */
    bool explicit_json_value;
    /* Borrowed only during checking. Never infer this authority from an enum shape. */
    const XrXirTypedInterfaceView *interface_view;
} XrXirTypedConversionInput;
/* Interning uses the caller's existing pool and allocation owner. The callback
 * may grow its node table; no pointer into that table survives the call. */
typedef XrXirStatus (*XrXirTypedConversionIntern)(void *,const XrXirTypeNode *,XrXirType *);
typedef struct XrXirTypedConversionContext {
    const XrXirCompileContext *compile;
    const XrXirTypes *types;
    const XrXirProofContext *proof;
    XrCompileRequestControl *control;
    void *intern_owner;
    XrXirTypedConversionIntern intern;
} XrXirTypedConversionContext;
/* Failure preserves output and the first request failure. Reason is static. */
XR_FUNC const char *xr_xir_callable_mismatch(const XrXirTypes *types, XrXirType actual, XrXirType expected, bool open);
XR_FUNC XrXirStatus xr_xir_typed_conversion_check(const XrXirTypedConversionContext *,
    const XrXirTypedConversionInput *,XrXirTypedConversion *,const char **reason);
/* JSON null is a distinct typed constructor, never a Unit conversion or outer
 * Nullable NONE. The target must be exactly the folded JSON atom. */
XR_FUNC XrXirStatus xr_xir_typed_json_null_check(XrXirTypedConversionOrigin,bool,XrXirType,
    XrCompileRequestControl *,XrXirInstruction *,const char **);
/* Pure structural classification grants no value-flow or borrow authority. */
XR_FUNC XrXirStatus xr_xir_typed_conversion_contains_callable(const XrXirTypes *,XrXirType,
    XrCompileRequestControl *,bool *,const char **reason);
/* A trusted typed conversion is consumed mechanically, after any recorded
 * nullable-element COPY. Identity has no instruction. Interface conversions
 * go through the nominal constructor with the selected variant. */
XR_FUNC XrXirInstruction xr_xir_typed_conversion_instruction(const XrXirTypedConversion *,uint32_t);
#endif // XXIR_TYPED_CONVERSION_H
