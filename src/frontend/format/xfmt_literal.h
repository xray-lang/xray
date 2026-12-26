/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xfmt_literal.h - Literals with the text of the source
 *
 * KEY CONCEPT:
 *   A value has many spellings, and the syntax tree keeps none of them. The
 *   emitters write the literals of a program in the order of the source, so
 *   the next one to write is the next literal token there. A quoted block
 *   takes the margin of its new place and the smallest safe number of quotes.
 */

#ifndef XFMT_LITERAL_H
#define XFMT_LITERAL_H

#include "xfmt_internal.h"
#include "../../base/xdefs.h"

// Writes the code of an interpolation.
typedef void (*XrFmtExprEmitter)(XrFmtContext *ctx, AstNode *expr);

// Writes the next literal of the source, which has no interpolations.
XR_FUNC void xfmt_emit_literal(XrFmtContext *ctx);
// The same for the string or the template of `node`.
XR_FUNC void xfmt_emit_string(XrFmtContext *ctx, const AstNode *node, XrFmtExprEmitter emit_expr);

#endif  // XFMT_LITERAL_H
