/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_literal.h - Checked numeric literals independent of parser storage
 */
#ifndef XXIR_TYPED_LITERAL_H
#define XXIR_TYPED_LITERAL_H
#include "xxir.h"
#include "../base/xcompile_request.h"

typedef struct XrXirTypedLiteralOrigin {
    uint32_t node_id,module;
    int line,column,end_line,end_column;
} XrXirTypedLiteralOrigin;
typedef enum XrXirTypedLiteralKind {XR_XIR_TYPED_LITERAL_INTEGER=1,XR_XIR_TYPED_LITERAL_FLOAT} XrXirTypedLiteralKind;
typedef struct XrXirTypedLiteral {
    XrXirTypedLiteralOrigin origin;
    XrXirType type;
    uint64_t bits;
    XrXirTypedLiteralKind kind;
} XrXirTypedLiteral;
/* Syntax and the actual type pool are borrowed for one synchronous check.
 * There is no pending typed node: scheduling incomplete context precedes it.
 * A successful node owns all its facts by value and retains no AST or text. */
typedef struct XrXirTypedLiteralInput {
    XrXirTypedLiteralOrigin origin;
    bool decimal,negative,expected;
    uint64_t magnitude;
    const char *decimal_text;
    size_t decimal_length;
    XrXirType expected_type;
} XrXirTypedLiteralInput;
/* Failure preserves output. Reason borrows a static diagnostic string. */
XR_FUNC XrXirStatus xr_xir_typed_literal_check(const XrXirTypes *,const XrXirTypedLiteralInput *,
    XrCompileRequestControl *,XrXirTypedLiteral *,const char **reason);
/* Consumes only a trusted checked node; invalid typed facts are compiler bugs. */
XR_FUNC XrXirInstruction xr_xir_typed_literal_instruction(const XrXirTypedLiteral *);
#endif // XXIR_TYPED_LITERAL_H
