/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_boolean.h - Owned Bool qualifications without control-flow authority
 */
#ifndef XXIR_TYPED_BOOLEAN_H
#define XXIR_TYPED_BOOLEAN_H
#include "xxir.h"
#include "../base/xcompile_request.h"

typedef struct XrXirTypedBooleanOrigin {
    uint32_t node_id,module;
    int line,column,end_line,end_column;
} XrXirTypedBooleanOrigin;
typedef enum XrXirTypedBooleanOperation {
    XR_XIR_TYPED_BOOLEAN_INVALID,XR_XIR_TYPED_BOOLEAN_NOT,XR_XIR_TYPED_BOOLEAN_AND,XR_XIR_TYPED_BOOLEAN_OR,
    XR_XIR_TYPED_BOOLEAN_CONDITIONAL,XR_XIR_TYPED_BOOLEAN_IF,XR_XIR_TYPED_BOOLEAN_LOOP,XR_XIR_TYPED_BOOLEAN_GUARD
} XrXirTypedBooleanOperation;
typedef struct XrXirTypedBooleanInput {
    XrXirTypedBooleanOrigin origin;
    XrXirTypedBooleanOperation operation;
    XrXirType operand;
} XrXirTypedBooleanInput;
typedef struct XrXirTypedBoolean {
    XrXirTypedBooleanOrigin origin;
    XrXirTypedBooleanOperation operation;
    XrXirType type;
} XrXirTypedBoolean;
/* Successful qualifications own concrete Bool facts, never null-flow, loans,
 * epochs or branches. Failure preserves output and the request's first error. */
XR_FUNC XrXirStatus xr_xir_typed_boolean_check(const XrXirTypes *,const XrXirTypedBooleanInput *,
    XrCompileRequestControl *,XrXirTypedBoolean *,const char **reason);
/* A logical expression's declared result hint grants no operand qualification
 * and creates no checked node. Conditions do not determine their arms' types. */
XR_FUNC XrXirType xr_xir_typed_boolean_result_type(XrXirTypedBooleanOperation);
#endif // XXIR_TYPED_BOOLEAN_H
