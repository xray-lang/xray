/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_cast.h - Owned explicit numeric and scalar text conversion facts
 */
#ifndef XXIR_TYPED_CAST_H
#define XXIR_TYPED_CAST_H
#include "xxir.h"
#include "../base/xcompile_request.h"
typedef struct XrXirTypedCastOrigin {
    uint32_t node_id,module;
    int line,column,end_line,end_column;
} XrXirTypedCastOrigin;
typedef enum XrXirTypedCastRole {XR_XIR_TYPED_CAST_EXPLICIT=1,XR_XIR_TYPED_CAST_TEXT,XR_XIR_TYPED_CAST_INTERPOLATION} XrXirTypedCastRole;
typedef enum XrXirTypedCastKind {
    XR_XIR_TYPED_CAST_IDENTITY,XR_XIR_TYPED_CAST_NUMBER,XR_XIR_TYPED_CAST_TO_TEXT,XR_XIR_TYPED_CAST_JSON_SCALAR_OPTION
} XrXirTypedCastKind;
typedef struct XrXirTypedCastTargetInput {
    XrXirTypedCastOrigin origin;
    XrXirTypedCastRole role;
    XrXirType target;
    bool safe;
} XrXirTypedCastTargetInput;
typedef struct XrXirTypedCastTarget {
    XrXirTypedCastOrigin origin;
    XrXirTypedCastRole role;
    XrXirTypedCastKind kind;
    XrXirType type;
} XrXirTypedCastTarget;
typedef struct XrXirTypedCastLiteralContext {bool present;XrXirType type;} XrXirTypedCastLiteralContext;
typedef struct XrXirTypedCast {
    XrXirTypedCastOrigin origin;
    XrXirTypedCastKind kind;
    XrXirType source,target;
} XrXirTypedCast;
/* Target qualification precedes operand checking; it grants no operand or
 * value-flow authority. A successful final cast owns all facts by value.
 * Both checks synchronously borrow the pool/control and preserve failed output. */
XR_FUNC XrXirStatus xr_xir_typed_cast_target_check(const XrXirTypes *,const XrXirTypedCastTargetInput *,
    XrCompileRequestControl *,XrXirTypedCastTarget *,const char **reason);
XR_FUNC XrXirStatus xr_xir_typed_cast_check(const XrXirTypes *,const XrXirTypedCastTarget *,XrXirType,
    XrCompileRequestControl *,XrXirTypedCast *,const char **reason);
/* Numeric casts preserve the unsigned spelling of direct positive literals
 * above I64_MAX before performing the explicitly requested conversion. */
XR_FUNC XrXirTypedCastLiteralContext xr_xir_typed_cast_literal_context(const XrXirTypedCastTarget *,bool,bool,uint64_t);
/* Identity forwards the existing value. A checked JSON projection requires
 * control flow. Only numeric and text conversions emit one instruction. */
XR_FUNC XrXirInstruction xr_xir_typed_cast_instruction(const XrXirTypedCast *,uint32_t operand);
#endif // XXIR_TYPED_CAST_H
