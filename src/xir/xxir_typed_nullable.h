/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_nullable.h - Owned outer-layer nullable expression types
 *
 * KEY CONCEPT:
 *   Context selection precedes checking the real default operand. Neither a
 *   context nor a result hint grants read claims, flow facts or loan authority.
 */
#ifndef XXIR_TYPED_NULLABLE_H
#define XXIR_TYPED_NULLABLE_H
#include "xxir.h"
#include "../base/xcompile_request.h"

typedef struct XrXirTypedNullableOrigin {
    uint32_t node_id,module;
    int line,column,end_line,end_column;
} XrXirTypedNullableOrigin;

typedef enum XrXirTypedNullableRole {
    XR_XIR_TYPED_NULLABLE_NULL=1,XR_XIR_TYPED_NULLABLE_EQUAL_NULL,XR_XIR_TYPED_NULLABLE_UNEQUAL_NULL,
    XR_XIR_TYPED_NULLABLE_UNWRAP,XR_XIR_TYPED_NULLABLE_FORCE,XR_XIR_TYPED_NULLABLE_COALESCE,
    XR_XIR_TYPED_NULLABLE_DEAD_DEFAULT
} XrXirTypedNullableRole;
typedef enum XrXirTypedNullableKind {
    XR_XIR_TYPED_NULLABLE_NONE,XR_XIR_TYPED_NULLABLE_PRESENCE,XR_XIR_TYPED_NULLABLE_IDENTITY,
    XR_XIR_TYPED_NULLABLE_ELEMENT,XR_XIR_TYPED_NULLABLE_BRANCH
} XrXirTypedNullableKind;
typedef struct XrXirTypedNullableInput {
    XrXirTypedNullableOrigin origin;
    XrXirTypedNullableRole role;
    XrXirType source,expected,default_base;
    bool has_expected,null_default;
} XrXirTypedNullableInput;
typedef XrXirStatus (*XrXirTypedNullableIntern)(void *,const XrXirTypeNode *,XrXirType *);
typedef struct XrXirTypedNullableContext {
    const XrXirTypes *types;
    XrCompileRequestControl *control;
    void *intern_owner;
    XrXirTypedNullableIntern intern;
} XrXirTypedNullableContext;
/* A bare null beside a known value needs exactly one outer nullable layer.
 * This supplies a type hint only, before checking the actual null operand. */
XR_FUNC XrXirStatus xr_xir_typed_nullable_null_hint(const XrXirTypedNullableContext *,XrXirType,
    XrXirType *,const char **reason);
typedef struct XrXirTypedNullablePlan {
    XrXirTypedNullableOrigin origin;
    XrXirTypedNullableRole role;
    XrXirTypedNullableKind kind;
    XrXirType source,result,default_type;
    bool has_default,unwrap_present;
    int64_t immediate;
} XrXirTypedNullablePlan;
typedef struct XrXirTypedNullable {
    XrXirTypedNullableOrigin origin;
    XrXirTypedNullableKind kind;
    XrXirType source,result,default_type;
    bool unwrap_present;
    int64_t immediate;
} XrXirTypedNullable;
/* DEAD_DEFAULT receives the default base selected by the existing read owner;
 * it only checks types and never authorizes claiming a nullable layer. The
 * interner is synchronously borrowed and may grow the shared type pool. */
XR_FUNC XrXirStatus xr_xir_typed_nullable_prepare(const XrXirTypedNullableContext *,const XrXirTypedNullableInput *,
    XrXirTypedNullablePlan *,const char **reason);
/* Only completion with the real default operand creates a checked coalescing
 * node. Failure preserves output and the first request failure. */
XR_FUNC XrXirStatus xr_xir_typed_nullable_check(const XrXirTypedNullablePlan *,XrXirType,
    XrCompileRequestControl *,XrXirTypedNullable *,const char **reason);
XR_FUNC XrXirInstruction xr_xir_typed_nullable_instruction(const XrXirTypedNullable *,uint32_t operand);
/* Classification only; no checked node or operand qualification is produced. */
XR_FUNC XrXirType xr_xir_typed_nullable_force_hint(const XrXirTypes *,XrXirType);
#endif // XXIR_TYPED_NULLABLE_H
