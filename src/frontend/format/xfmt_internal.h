/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xfmt_internal.h - Cross-TU helpers shared by formatter modules
 *
 * KEY CONCEPT:
 *   xfmt.c was previously a 1700+ line single-file implementation.
 *   It is now split into thematic modules:
 *
 *       xfmt.c         entry / config / init / public API
 *       xfmt_tokens.c  reads the tokens of a text, compares source and output
 *       xfmt_comments.c  puts the comments of the source into the output
 *       xfmt_type.c    type, generic-args, destructure-pattern, op strings
 *       xfmt_expr.c    expression-shaped AST nodes
 *       xfmt_stmt.c    statement / control-flow / program
 *       xfmt_decl.c    var / func / class / interface / enum / type alias
 *       xfmt_literal.c literals with the text of the source
 *
 *   This header declares the few helpers that need to cross those
 *   translation units. All declarations carry XR_FUNC and use the
 *   xfmt_ prefix. It is NOT a public formatter API and must not be
 *   included from outside src/frontend/format/.
 */

#ifndef XFMT_INTERNAL_H
#define XFMT_INTERNAL_H

#include "xfmt.h"
#include "xfmt_tokens.h"
#include "../parser/xast.h"
#include "../../base/xdefs.h"
#include "../../shared/xr_param_mode.h"

typedef struct XrFmtContext {
    char *output;
    size_t capacity, length;
    int indent_level, line_start, column;
    bool block_literal_closed, force_fn_expr;
    XrFmtConfig configuration;
    const XrFmtConfig *config;
    XrCompileState *state;
    XrFmtStatus local_status;
    XfmtText *source;    /* tokens of the program's text, or NULL when it is not known */
    int literal_at;      /* the literals before this token of the source are written */
    bool measuring;      /* the text is written to measure it and removed again */
    int refused_line;
} XrFmtContext;

XR_FUNC bool xfmt_healthy(const XrFmtContext *ctx);
XR_FUNC void xfmt_fail(XrFmtContext *ctx, XrCompileResourceStatus status);
XR_FUNC void *xfmt_alloc_array(XrFmtContext *ctx, size_t count, size_t size);
XR_FUNC size_t xfmt_length(XrFmtContext *ctx, const char *text);
XR_FUNC void xfmt_write_bytes(XrFmtContext *ctx, const char *bytes, size_t length);
XR_FUNC void xfmt_node(XrFmtContext *ctx, AstNode *node);
XR_FUNC void xfmt_scope(XrFmtContext *ctx, AstNode *node);

// ---------------------------------------------------------------------------
// Buffer helpers (defined in xfmt.c)
// ---------------------------------------------------------------------------

XR_FUNC bool xfmt_ensure_capacity(XrFmtContext *ctx, size_t additional);
XR_FUNC void xfmt_write_char(XrFmtContext *ctx, char c);
XR_FUNC void xfmt_write_str(XrFmtContext *ctx, const char *str);
XR_FUNC void xfmt_write_fmt(XrFmtContext *ctx, const char *fmt, ...) XR_PRINTF_FMT(2, 3);
XR_FUNC int xfmt_indent_width(XrFmtContext *ctx);
XR_FUNC void xfmt_write_indent(XrFmtContext *ctx);
XR_FUNC void xfmt_write_newline(XrFmtContext *ctx);
XR_FUNC void xfmt_write_space(XrFmtContext *ctx);

// ---------------------------------------------------------------------------
// Snapshot / rollback (for long-line wrapping: try single-line emit, fall
// back to multi-line when it overflows or contains a newline).
// ---------------------------------------------------------------------------

typedef struct XfmtSnapshot {
    size_t length;
    int column;
    int line_start;
    int indent_level;
    int literal_at;
    bool block_literal_closed;
} XfmtSnapshot;

XR_FUNC void xfmt_snapshot(XrFmtContext *ctx, XfmtSnapshot *snap);
XR_FUNC void xfmt_rollback(XrFmtContext *ctx, const XfmtSnapshot *snap);
// Removes the text only, so the literals that were written stay taken.
XR_FUNC void xfmt_rollback_text(XrFmtContext *ctx, const XfmtSnapshot *snap);

// Returns true if the region written since `snap` contains no newline AND
// the current column is within max_line_length. Use to decide whether the
// just-emitted single-line attempt fits, or must rollback to multi-line.
XR_FUNC bool xfmt_fits_on_line(XrFmtContext *ctx, const XfmtSnapshot *snap);

// ---------------------------------------------------------------------------
// Comments (defined in xfmt_comments.c)
// ---------------------------------------------------------------------------

// The emitters write no comments. This compares the finished output with
// ctx->source and puts every comment of the source into it. The output is
// refused when code or a comment would be missing, repeated, changed or out of
// order.
XR_FUNC void xfmt_write_comments(XrFmtContext *ctx, XrArena *arena);
XR_FUNC void xfmt_refuse(XrFmtContext *ctx, XrFmtStatus status, int line);

// ---------------------------------------------------------------------------
// Type / generic / destructure-pattern / operator-string helpers
// (defined in xfmt_type.c)
// ---------------------------------------------------------------------------

XR_FUNC void xfmt_emit_throws_clause(XrFmtContext *ctx, const XrThrowsClause *clause);
XR_FUNC void xfmt_emit_type(XrFmtContext *ctx, XrTypeRef *tref);

XR_FUNC void xfmt_emit_param_annotation(XrFmtContext *ctx, XrParamMode mode, XrTypeRef *tref);
XR_FUNC void xfmt_emit_param(XrFmtContext *ctx, const XrParamNode *param);
XR_FUNC void xfmt_emit_generic_params(XrFmtContext *ctx, XrGenericParam **params, int count);
/* ` where T: A & B, U: C`, as the source wrote it. */
XR_FUNC void xfmt_emit_where(XrFmtContext *ctx, XrGenericParam *const *items, int count);
XR_FUNC void xfmt_emit_generic_args(XrFmtContext *ctx, XrTypeRef **args, int count);
XR_FUNC void xfmt_emit_pattern(XrFmtContext *ctx, XrDestructurePattern *pattern);
XR_FUNC const char *xfmt_binary_op(AstNodeType type);
XR_FUNC const char *xfmt_compound_op(XrTokenType type);

// ---------------------------------------------------------------------------
// AST dispatchers (cross-TU recursion targets)
// ---------------------------------------------------------------------------

// xfmt_expr.c
XR_FUNC void xfmt_emit_expression(XrFmtContext *ctx, AstNode *node);

// xfmt_stmt.c
XR_FUNC void xfmt_emit_statement(XrFmtContext *ctx, AstNode *node);
/* An expression, or an assignment, where nothing takes the value. */
XR_FUNC void xfmt_emit_unvalued(XrFmtContext *ctx, AstNode *node);
XR_FUNC void xfmt_emit_block(XrFmtContext *ctx, AstNode *node);
XR_FUNC void xfmt_emit_program(XrFmtContext *ctx, AstNode *node);

// xfmt_decl.c
/* `var name: T = value`, without the indent and the line end. */
XR_FUNC void xfmt_emit_binding(XrFmtContext *ctx, const VarDeclNode *decl);
XR_FUNC void xfmt_emit_var_decl(XrFmtContext *ctx, AstNode *node);
XR_FUNC int xfmt_emit_shared_var(XrFmtContext *ctx, AstNode *const *statements, int count);
XR_FUNC void xfmt_emit_destructure_decl(XrFmtContext *ctx, AstNode *node);
XR_FUNC void xfmt_emit_function_decl(XrFmtContext *ctx, AstNode *node);
/* Writes the `extern` block of the first statement and returns how many of the
 * statements it holds. */
XR_FUNC int xfmt_emit_extern_block(XrFmtContext *ctx, AstNode *const *statements, int count);
XR_FUNC void xfmt_emit_class_decl(XrFmtContext *ctx, AstNode *node);
XR_FUNC void xfmt_emit_interface_decl(XrFmtContext *ctx, AstNode *node);
XR_FUNC void xfmt_emit_enum_decl(XrFmtContext *ctx, AstNode *node);
XR_FUNC void xfmt_emit_type_alias(XrFmtContext *ctx, AstNode *node);

#endif  // XFMT_INTERNAL_H
