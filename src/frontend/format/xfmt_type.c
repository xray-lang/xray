/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xfmt_type.c - Type, generic, destructure-pattern, operator-string output
 *
 * KEY CONCEPT:
 *   The non-recursive structural helpers used by both expr and decl
 *   modules. Type printing uses the owned syntax-type printer.
 */

#include "xfmt_internal.h"
#include "../parser/xtype_ref.h"

// ----------------------------------------------------------------------------
// Operator strings
// ----------------------------------------------------------------------------

const char *xfmt_binary_op(AstNodeType type) {
    switch (type) {
        case AST_BINARY_ADD:
            return "+";
        case AST_BINARY_SUB:
            return "-";
        case AST_BINARY_MUL:
            return "*";
        case AST_BINARY_DIV:
            return "/";
        case AST_BINARY_MOD:
            return "%";
        case AST_BINARY_BAND:
            return "&";
        case AST_BINARY_BOR:
            return "|";
        case AST_BINARY_BXOR:
            return "^";
        case AST_BINARY_LSHIFT:
            return "<<";
        case AST_BINARY_RSHIFT:
            return ">>";
        case AST_BINARY_EQ:
            return "==";
        case AST_BINARY_NE:
            return "!=";
        case AST_BINARY_LT:
            return "<";
        case AST_BINARY_LE:
            return "<=";
        case AST_BINARY_GT:
            return ">";
        case AST_BINARY_GE:
            return ">=";
        case AST_BINARY_AND:
            return "&&";
        case AST_BINARY_OR:
            return "||";
        default:
            return "?";
    }
}

const char *xfmt_compound_op(XrTokenType type) {
    switch (type) {
        case TK_PLUS_ASSIGN:
            return "+=";
        case TK_MINUS_ASSIGN:
            return "-=";
        case TK_MUL_ASSIGN:
            return "*=";
        case TK_DIV_ASSIGN:
            return "/=";
        case TK_MOD_ASSIGN:
            return "%=";
        case TK_AND_ASSIGN:
            return "&=";
        case TK_OR_ASSIGN:
            return "|=";
        case TK_XOR_ASSIGN:
            return "^=";
        case TK_LSHIFT_ASSIGN:
            return "<<=";
        case TK_RSHIFT_ASSIGN:
            return ">>=";
        default:
            return "?=";
    }
}

// ----------------------------------------------------------------------------
// Type
// ----------------------------------------------------------------------------

static void type_text(void *user, const char *bytes, size_t length) {
    xfmt_write_bytes(user, bytes, length);
}
static void type_length(void *user, AstNode *expression) {
    xfmt_emit_expression(user, expression);
}
XR_FUNC void xfmt_emit_throws_clause(XrFmtContext *ctx, const XrThrowsClause *clause) {
    if (!xfmt_healthy(ctx) || !clause->type) return;
    xfmt_write_str(ctx, " throws(");
    xfmt_emit_type(ctx, clause->type);
    xfmt_write_char(ctx, ')');
}
XR_FUNC void xfmt_emit_type(XrFmtContext *ctx, XrTypeRef *type) {
    if (!xfmt_healthy(ctx) || !type) return;
    xr_compile_tref_write(ctx->state, type, &(XrTypeRefSink) {
        .user = ctx, .text = type_text, .length = type_length, .as_written = true});
}
XR_FUNC void xfmt_emit_param_annotation(XrFmtContext *ctx, XrParamMode mode, XrTypeRef *tref) {
    if (!xfmt_healthy(ctx)) return;
    if (!tref)
        return;
    xfmt_write_str(ctx, ": ");
    if (mode != XR_PARAM_READ && xr_param_mode_is_valid(mode)) {
        xfmt_write_str(ctx, xr_param_mode_label(mode));
        xfmt_write_char(ctx, ' ');
    }
    xfmt_emit_type(ctx, tref);
}

static void emit_constraints(XrFmtContext *ctx, const XrGenericParam *param, int count) {
    for (int i = 0; xfmt_healthy(ctx) && i < count; i++) {
        xfmt_write_str(ctx, i > 0 ? " & " : ": ");
        xfmt_emit_type(ctx, param->constraints[i]);
    }
}

XR_FUNC void xfmt_emit_where(XrFmtContext *ctx, XrGenericParam *const *items, int count) {
    for (int i = 0; xfmt_healthy(ctx) && i < count; ++i) {
        xfmt_write_str(ctx, i ? ", " : " where ");
        xfmt_write_str(ctx, items[i]->name);
        emit_constraints(ctx, items[i], items[i]->constraint_count);
    }
}

// Format generic type parameters <T, U: A & B & ...>
XR_FUNC void xfmt_emit_generic_params(XrFmtContext *ctx, XrGenericParam **params, int count) {
    if (!xfmt_healthy(ctx)) return;
    if (count <= 0)
        return;

    xfmt_write_char(ctx, '<');
    for (int i = 0; xfmt_healthy(ctx) && (i < count); i++) {
        if (i > 0)
            xfmt_write_str(ctx, ", ");
        xfmt_write_str(ctx, params[i]->name);
        emit_constraints(ctx, params[i], params[i]->constraint_count - params[i]->where_count);
    }
    xfmt_write_char(ctx, '>');
}

// Format generic type arguments <int, string>
XR_FUNC void xfmt_emit_generic_args(XrFmtContext *ctx, XrTypeRef **args, int count) {
    if (!xfmt_healthy(ctx)) return;
    if (count <= 0)
        return;

    xfmt_write_char(ctx, '<');
    for (int i = 0; xfmt_healthy(ctx) && (i < count); i++) {
        if (i > 0)
            xfmt_write_str(ctx, ", ");
        xfmt_emit_type(ctx, args[i]);
    }
    xfmt_write_char(ctx, '>');
}

// ----------------------------------------------------------------------------
// Destructure patterns (used by var/const declarations and multi-assign)
// ----------------------------------------------------------------------------

XR_FUNC void xfmt_emit_pattern(XrFmtContext *ctx, XrDestructurePattern *pattern) {
    if (!xfmt_healthy(ctx)) return;
    if (!pattern)
        return;

    switch (pattern->type) {
        case PATTERN_IDENTIFIER:
            xfmt_write_str(ctx, pattern->as.identifier.name);
            if (pattern->as.identifier.type) {
                xfmt_write_str(ctx, ": ");
                xfmt_emit_type(ctx, pattern->as.identifier.type);
            }
            break;

        case PATTERN_ARRAY: {
            int count = pattern->as.array.element_count;
            xfmt_write_char(ctx, '[');
            for (int i = 0; xfmt_healthy(ctx) && (i < count); i++) {
                if (i > 0)
                    xfmt_write_str(ctx, ", ");
                xfmt_emit_pattern(ctx, pattern->as.array.elements[i]);
            }
            /* The last comma of a list ends an element. Without one, a place that
             * is left empty there would no longer count. */
            if (count > 0 && pattern->as.array.elements[count - 1] && pattern->as.array.elements[count - 1]->is_hole)
                xfmt_write_char(ctx, ',');
            xfmt_write_char(ctx, ']');
            break;
        }

        case PATTERN_TUPLE:
            xfmt_write_char(ctx, '(');
            for (int i = 0; xfmt_healthy(ctx) && (i < pattern->as.array.element_count); i++) {
                if (i > 0)
                    xfmt_write_str(ctx, ", ");
                xfmt_emit_pattern(ctx, pattern->as.array.elements[i]);
            }
            /* Unary tuple pattern needs the trailing comma so the
             * roundtripped surface form does not collapse to a
             * grouping like `(x)`. */
            if (pattern->as.array.element_count == 1)
                xfmt_write_char(ctx, ',');
            xfmt_write_char(ctx, ')');
            break;

        case PATTERN_SKIP:
            if (!pattern->is_hole) xfmt_write_char(ctx, '_');
            break;
    }
}
