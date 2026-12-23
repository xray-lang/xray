/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_conversion.h - Owned contextual conversions in the canonical type pool
 *
 * KEY CONCEPT:
 *   Successful nodes contain complete conversion and callable identity facts.
 *   Syntax, declaration proofs and interning callbacks are borrowed only while
 *   checking; lowering never repeats the conversion relation.
 */
#ifndef XHIR_CONVERSION_H
#define XHIR_CONVERSION_H
#include "../xir/xxir.h"
#include "../xir/xxir_constraint_proof.h"
#include "../base/xcompile_request.h"

typedef struct XrHirConversionOrigin {
    uint32_t node_id,module;
    int line,column,end_line,end_column;
} XrHirConversionOrigin;
typedef enum XrHirConversionKind {
    XR_HIR_CONVERSION_IDENTITY,XR_HIR_CONVERSION_COPY,XR_HIR_CONVERSION_NULLABLE,
    XR_HIR_CONVERSION_CALLABLE,XR_HIR_CONVERSION_ERROR,XR_HIR_CONVERSION_NUMBER,
    XR_HIR_CONVERSION_POINTER,XR_HIR_CONVERSION_DATA_UNION,XR_HIR_CONVERSION_JSON,
    XR_HIR_CONVERSION_INTERFACE
} XrHirConversionKind;
typedef enum XrHirConversionRoot {
    XR_HIR_CONVERSION_ROOT_NONE,XR_HIR_CONVERSION_ROOT_FIXED,
    XR_HIR_CONVERSION_ROOT_INFERRED,XR_HIR_CONVERSION_ROOT_ARGUMENT
} XrHirConversionRoot;
typedef struct XrHirConversion {
    XrHirConversionOrigin origin;
    /* For nullable injection the bound is the exact inner type. A distinct
     * bound records the one checked ancestor view to form before SOME. */
    XrXirType source,target,declared_bound;
    XrHirConversionKind kind;
    XrHirConversionRoot root;
    bool copy_nullable_element;
    union {
        /* Exact active member after any numeric widening, before union injection. */
        XrXirType selected_member;
        uint32_t interface_variant;
    };
} XrHirConversion;
typedef struct XrHirInterfaceView {
    XrXirType type;
    uint32_t requirement,count;
    uint32_t *implementations;
} XrHirInterfaceView;
typedef struct XrHirConversionInput {
    XrHirConversionOrigin origin;
    XrXirType actual,expected;
    bool has_expected,infer_result,inferred,argument_bound,move_expression;
    /* Only an authenticated prelude JSON.value call may select a container. */
    bool explicit_json_value;
    /* Borrowed only during checking. Never infer this authority from an enum shape. */
    const XrHirInterfaceView *interface_view;
} XrHirConversionInput;
/* Interning uses the caller's existing pool and allocation owner. The callback
 * may grow its node table; no pointer into that table survives the call. */
typedef XrXirStatus (*XrHirConversionIntern)(void *,const XrXirTypeNode *,XrXirType *);
typedef struct XrHirConversionContext {
    const XrXirCompileContext *compile;
    const XrXirTypes *types;
    const XrXirProofContext *proof;
    XrCompileRequestControl *control;
    void *intern_owner;
    XrHirConversionIntern intern;
} XrHirConversionContext;
/* Failure preserves output and the first request failure. Reason is static. */
XR_FUNC XrXirStatus xr_hir_conversion_check(const XrHirConversionContext *,
    const XrHirConversionInput *,XrHirConversion *,const char **reason);
/* JSON null is a distinct typed constructor, never a Unit conversion or outer
 * Nullable NONE. The target must be exactly the folded JSON atom. */
XR_FUNC XrXirStatus xr_hir_json_null_check(XrHirConversionOrigin,bool,XrXirType,
    XrCompileRequestControl *,XrXirInstruction *,const char **);
/* Pure structural classification grants no value-flow or borrow authority. */
XR_FUNC XrXirStatus xr_hir_conversion_contains_callable(const XrXirTypes *,XrXirType,
    XrCompileRequestControl *,bool *,const char **reason);
/* A trusted typed conversion is consumed mechanically, after any recorded
 * nullable-element COPY. Identity has no instruction. Interface conversions
 * go through the nominal constructor with the selected variant. */
XR_FUNC XrXirInstruction xr_hir_conversion_instruction(const XrHirConversion *,uint32_t);
#endif // XHIR_CONVERSION_H
