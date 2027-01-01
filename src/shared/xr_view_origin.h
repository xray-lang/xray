/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_view_origin.h - Syntax of the origins that a borrowed result names
 */

#ifndef XR_VIEW_ORIGIN_H
#define XR_VIEW_ORIGIN_H

typedef enum XrBorrowOriginSyntaxState {
    XR_BORROW_ORIGIN_OMITTED = 0,
    XR_BORROW_ORIGIN_EXPLICIT_SET = 1,
} XrBorrowOriginSyntaxState;

typedef enum AstBorrowOriginKind {
    AST_BORROW_ORIGIN_PARAM_NAME = 0,
    AST_BORROW_ORIGIN_RECEIVER = 1,
    AST_BORROW_ORIGIN_STATIC = 2,
} AstBorrowOriginKind;

typedef struct AstBorrowOriginRef {
    AstBorrowOriginKind kind;
    const char *name;
    int line;
    int column;
} AstBorrowOriginRef;

#endif  // XR_VIEW_ORIGIN_H
