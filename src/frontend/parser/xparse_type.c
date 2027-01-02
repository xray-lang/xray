/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xparse_type.c - Type annotation parsing (syntax-only)
 *
 * KEY CONCEPT:
 *   Parses type annotations and produces XrTypeRef, the arena-allocated
 *   type references of the AST. Source checking gives them a meaning.
 */

#include "xparse_internal.h"
#include "xtype_ref.h"
#include "xtype_scope.h"
#include "../../shared/xerror_codes.h"
#include "../../base/xchecks.h"
#include "../../base/xarena.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../base/xmalloc.h"

/* ========== Helper Functions ========== */

/* Consume one type-closing '>' while preserving an adjacent closer or assignment.
 * Expression parsing retains the lexer's ordinary comparison and shift tokens. */
static bool consume_gt_in_generic(Parser *parser) {
    if (!xr_parser_healthy(parser)) return false;
    XR_DCHECK(parser != NULL, "consume_gt_in_generic: NULL parser");
    if (xr_parser_match(parser, TK_GT))
        return true;

    if (parser->current.type == TK_RSHIFT || parser->current.type == TK_GE ||
        parser->current.type == TK_RSHIFT_ASSIGN) {
        XrTokenType remainder = parser->current.type == TK_RSHIFT ? TK_GT :
            parser->current.type == TK_GE ? TK_ASSIGN : TK_GE;
        parser->previous = parser->current;
        parser->previous.type = TK_GT;
        parser->previous.length = 1;
        parser->current.type = remainder;
        parser->current.start++;
        parser->current.column++;
        parser->current.length--;
        parser->current.has_leading_space = false;
        return true;
    }

    do {
        xr_parser_error(parser, "expected '>' to close generic type");
        if (!xr_parser_healthy(parser)) return false;
    } while (0);
    return false;
}

static int alias_param_index(Parser *parser, const XrTypeAlias *alias, const char *name) {
    if (!alias || !name)
        return -1;
    for (int i = 0; xr_parser_healthy(parser) && (xr_parser_healthy(parser) && i < alias->type_param_count); i++) {
        if (alias->type_param_names && alias->type_param_names[i] &&
            xr_parser_compare_string(parser, alias->type_param_names[i], name) == 0)
            return i;
    }
    return -1;
}

static XrTypeRef *clone_subst_type_ref(Parser *parser, const XrTypeRef *src,
                                       const XrTypeAlias *subst_alias, XrTypeRef **type_args);

static void report_removed_source_type_name(Parser *parser, const char *message) {
    if (!xr_parser_healthy(parser)) return;
    if (!parser || !message)
        return;
    if (parser->panic_mode && parser->had_error)
        return;

    int saved_panic_mode = parser->panic_mode;
    parser->panic_mode = 0;
    do {
        xr_parser_error(parser, message);
        if (!xr_parser_healthy(parser)) return;
    } while (0);
    if (saved_panic_mode)
        parser->panic_mode = 1;
}

static bool reject_removed_source_type_name(Parser *parser, const char *name) {
    if (!xr_parser_healthy(parser)) return false;
    if (!name)
        return false;
    if (xr_parser_compare_string(parser, name, "JsonValue") == 0) {
        report_removed_source_type_name(
            parser, "Type 'JsonValue' has been removed. Use 'JSON.Value' instead.");
        return true;
    }
    if (xr_parser_compare_string(parser, name, "Json") == 0) {
        report_removed_source_type_name(
            parser, "Type 'Json' has been removed. Use 'JSON.Value' or 'JSON.Object'.");
        return true;
    }
    if (xr_parser_compare_string(parser, name, "any") == 0) {
        report_removed_source_type_name(
            parser,
            "'any' type is not supported. Use a concrete type or 'JSON.Value' for dynamic JSON.");
        return true;
    }
    if (xr_parser_compare_string(parser, name, "unknown") == 0) {
        report_removed_source_type_name(
            parser,
            "'unknown' type has been removed. Use a concrete type, a generic type parameter, or "
            "'JSON.Value' for schema-less JSON values.");
        return true;
    }
    if (xr_parser_compare_string(parser, name, "owned") == 0 || xr_parser_compare_string(parser, name, "shared") == 0) {
        char message[160];
        xr_parser_format(parser, message, sizeof(message),
                 "'%s' type capability syntax was removed; use T", name);
        report_removed_source_type_name(parser, message);
        return true;
    }
    return false;
}

/* An alias that needs itself. The mistake is in its declaration, wherever the parser is now. */
static XrTypeRef *alias_never_ends(Parser *parser, const XrTypeAlias *alias) {
    char msg[256];
    Token declared = parser->previous;
    declared.line = alias->line;
    declared.column = alias->column;
    xr_parser_format(parser, msg, sizeof(msg), "circular type alias '%s'", alias->name ? alias->name : "?");
    xr_parser_error_at(parser, &declared, msg);
    return xr_parser_healthy(parser) ? xr_tref_error(parser->compiler_session) : NULL;
}

static XrTypeRef *expand_type_alias(Parser *parser, XrTypeAlias *alias, Token used,
                                    XrTypeRef **type_args, int type_arg_count) {
    if (!xr_parser_healthy(parser)) return NULL;
    if (!alias)
        return xr_tref_error(parser->compiler_session);

    if (!alias->type_ref) {
        return alias_never_ends(parser, alias);
    }

    if (alias->type_param_count != type_arg_count) {
        char msg[256];
        if (alias->type_param_count == 0) {
            xr_parser_format(parser, msg, sizeof(msg), "type alias '%s' does not take type arguments",
                     alias->name ? alias->name : "?");
        } else {
            xr_parser_format(parser, msg, sizeof(msg), "generic type alias '%s' expects %d type arguments, got %d",
                     alias->name ? alias->name : "?", alias->type_param_count, type_arg_count);
        }
        do {
            xr_parser_error_at(parser, &used, msg);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return xr_tref_error(parser->compiler_session);
    }

    if (alias->is_expanding) {
        return alias_never_ends(parser, alias);
    }

    alias->is_expanding = true;
    XrTypeRef *result = clone_subst_type_ref(parser, alias->type_ref, alias, type_args);
    if (result) result->through_alias = true;
    if (!xr_parser_healthy(parser)) return NULL;
    alias->is_expanding = false;
    return result;
}

static XrTypeRef *expand_named_or_clone(Parser *parser, const char *name, Token used) {
    if (!xr_parser_healthy(parser)) return NULL;
    if (parser->type_scope) {
        XrTypeAlias *alias = xr_type_scope_lookup(parser->type_scope, name);
        if (!xr_parser_healthy(parser)) return NULL;
        if (alias)
            return expand_type_alias(parser, alias, used, NULL, 0);
    }
    return xr_tref_named(parser->compiler_session, name);
}

static XrTypeRef *expand_generic_or_clone(Parser *parser, const char *name, Token used,
                                          XrTypeRef **args, int arg_count) {
    if (!xr_parser_healthy(parser)) return NULL;
    if (parser->type_scope) {
        XrTypeAlias *alias = xr_type_scope_lookup(parser->type_scope, name);
        if (!xr_parser_healthy(parser)) return NULL;
        if (alias)
            return expand_type_alias(parser, alias, used, args, arg_count);
    }
    return xr_tref_generic(parser->compiler_session, name, args, arg_count);
}

/* Where SRC was written, for a mistake that only its expansion shows. */
static Token written_name(const Parser *parser, const XrTypeRef *src) {
    Token name = parser->previous;
    if (src->name_span.line > 0) {
        name.line = src->name_span.line;
        name.column = src->name_span.column;
    }
    return name;
}

static XrTypeRef *clone_subst_type_ref(Parser *parser, const XrTypeRef *src,
                                       const XrTypeAlias *subst_alias, XrTypeRef **type_args) {
    if (!xr_parser_healthy(parser)) return NULL;
    if (!src)
        return xr_tref_error(parser->compiler_session);

    switch ((XrTypeRefKind) src->kind) {
        case XR_TREF_SCALAR:
            return xr_tref_scalar(parser->compiler_session, src->scalar_rep);
        case XR_TREF_STRING:
            return xr_tref_string(parser->compiler_session);
        case XR_TREF_BOOL:
            return xr_tref_bool(parser->compiler_session);
        case XR_TREF_RUNE:
            return xr_tref_char(parser->compiler_session);
        case XR_TREF_UNIT:
            return xr_tref_unit(parser->compiler_session);
        case XR_TREF_NULL:
            return xr_tref_null(parser->compiler_session);
        case XR_TREF_ERROR:
            return xr_tref_error(parser->compiler_session);
        case XR_TREF_TYPE_PARAM: {
            int idx = alias_param_index(parser, subst_alias, src->name);
            if (!xr_parser_healthy(parser)) return NULL;
            if (idx >= 0 && type_args)
                return clone_subst_type_ref(parser, type_args[idx], NULL, NULL);
            return xr_tref_type_param(parser->compiler_session, src->name ? src->name : "?");
        }
        case XR_TREF_NAMED:
            return expand_named_or_clone(parser, src->name ? src->name : "?", written_name(parser, src));
        case XR_TREF_GENERIC: {
            XrTypeRef *args[256];
            int count = src->nchildren;
            for (int i = 0; xr_parser_healthy(parser) && (i < count); i++)
                do {
                    args[i] = clone_subst_type_ref(parser, src->children[i], subst_alias, type_args);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
            return expand_generic_or_clone(parser, src->name ? src->name : "?", written_name(parser, src), args, count);
        }
        case XR_TREF_OPTIONAL: {
            XrTypeRef *inner = src->nchildren > 0 ? clone_subst_type_ref(parser, src->children[0],
                                                                         subst_alias, type_args)
                                                  : xr_tref_error(parser->compiler_session);
            if (!xr_parser_healthy(parser)) return NULL;
            return xr_tref_optional(parser->compiler_session, inner);
        }
        case XR_TREF_UNION: {
            XrTypeRef *members[256];
            int count = src->nchildren;
            for (int i = 0; xr_parser_healthy(parser) && (i < count); i++)
                do {
                    members[i] = clone_subst_type_ref(parser, src->children[i], subst_alias, type_args);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
            return xr_tref_union(parser->compiler_session, members, count);
        }
        case XR_TREF_FUNCTION: {
            int total = src->nchildren;
            if (total <= 0)
                return xr_tref_function(parser->compiler_session, NULL, 0,
                                        xr_tref_unit(parser->compiler_session));
            XrTypeRef *params[256];
            XrParamMode modes[256];
            int nparam = total - 1;
            for (int i = 0; xr_parser_healthy(parser) && (i < nparam); i++) {
                do {
                    params[i] = clone_subst_type_ref(parser, src->children[i], subst_alias, type_args);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                modes[i] = src->function_param_modes ? src->function_param_modes[i] : XR_PARAM_READ;
            }
            XrTypeRef *ret =
                clone_subst_type_ref(parser, src->children[total - 1], subst_alias, type_args);
            if (!xr_parser_healthy(parser)) return NULL;
            XrTypeRef *result = xr_tref_function_signature(
                parser->compiler_session, params, modes, src->function_param_names, nparam, ret,
                src->borrow_origin_syntax, src->borrow_origins, src->borrow_origin_count);
            if (!xr_parser_healthy(parser) || !result) return NULL;
            result->requires_nothrow = src->requires_nothrow;
            result->parameter_escaping = src->parameter_escaping;
            result->may_suspend = src->may_suspend;
            result->callable_thread = src->callable_thread;
            result->function_rest = src->function_rest;
            result->throws_clause = src->throws_clause;
            if (src->throws_clause.type) {
                result->throws_clause.type = clone_subst_type_ref(parser, src->throws_clause.type, subst_alias, type_args);
                if (!xr_parser_healthy(parser)) return NULL;
            }
            return result;
        }
        case XR_TREF_TUPLE: {
            XrTypeRef *elems[256];
            int count = src->nchildren;
            for (int i = 0; xr_parser_healthy(parser) && (i < count); i++)
                do {
                    elems[i] = clone_subst_type_ref(parser, src->children[i], subst_alias, type_args);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
            return xr_tref_tuple(parser->compiler_session, elems, count);
        }
        case XR_TREF_FIXED_ARRAY: {
            XrTypeRef *elem = src->nchildren > 0 ? clone_subst_type_ref(parser, src->children[0],
                                                                        subst_alias, type_args)
                                                 : xr_tref_error(parser->compiler_session);
            if (!xr_parser_healthy(parser)) return NULL;
            return xr_tref_fixed_array_expr(parser->compiler_session, elem, src->fixed_length_expr,
                                            src->fixed_length);
        }
    }
    return xr_tref_error(parser->compiler_session);
}

/* ========== Type Annotation Parsing (returns XrTypeRef) ========== */

static XrTypeRef *parse_type_annotation_base(Parser *parser);

static XrTypeRef *parse_nullable_suffixes(Parser *parser, XrTypeRef *base) {
    while (xr_parser_healthy(parser) &&
        (xr_parser_check(parser,TK_QUESTION) || xr_parser_check(parser,TK_NULLISH_COALESCE))) {
        unsigned layers=xr_parser_check(parser,TK_NULLISH_COALESCE)?2u:1u;
        xr_parser_advance(parser);
        for (unsigned layer=0;layer<layers;++layer) {
            if (!xr_parser_healthy(parser)) return NULL;
            base=xr_tref_optional(parser->compiler_session,base);
            if (!xr_parser_healthy(parser)) return NULL;
        }
    }
    return base;
}

/* One type without `|` around it. Composite and named references are fresh
 * allocations. Primitive singletons must never inherit one particular use
 * site's position. */
static XrTypeRef *parse_type_member(Parser *parser) {
    const Token start = parser->current;
    XrTypeRef *type = parse_type_annotation_base(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    if (type && !type->line && type->kind >= XR_TREF_NAMED)
        xr_tref_set_source_position(type, start.line, start.column);
    /* Only the type parser interprets ?? as two Optional suffixes. */
    type = parse_nullable_suffixes(parser, type);
    if (!xr_parser_healthy(parser)) return NULL;
    if (type && !type->line && type->kind >= XR_TREF_NAMED)
        xr_tref_set_source_position(type, start.line, start.column);
    return type;
}

/* ---- Top-level: base + optional '?' + optional '|' union ---- */

// Inner implementation; public xr_parse_type_annotation wraps this with the
// recursion-depth guard. All nested type arguments recurse through the
// public entry, so the guard bounds type nesting depth.
static XrTypeRef *parse_type_annotation_inner(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_type_annotation: NULL parser");
    Token annotation_start = parser->current;
    XrTypeRef *base = parse_type_member(parser);
    if (!xr_parser_healthy(parser)) return NULL;

    /* Union type: T | U | ... */
    if (xr_parser_check(parser, TK_PIPE)) {
        int capacity = 8, count = 1;
        XrTypeRef **members = ast_alloc_array(parser->compiler_session, sizeof(*members), (size_t)capacity);
        if (!xr_parser_healthy(parser) || !members) return NULL;
        members[0] = base;
        while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_PIPE)) {
            XrTypeRef *next = parse_type_member(parser);
            if (!xr_parser_healthy(parser)) return NULL;
            if (count == capacity) {
                int grown = xr_parser_grow_capacity(parser, capacity);
                if (!xr_parser_healthy(parser)) return NULL;
                XrTypeRef **replacement = ast_array_grow(parser->compiler_session, members,
                    sizeof(*members), (size_t)capacity, (size_t)grown);
                if (!xr_parser_healthy(parser) || !replacement) return NULL;
                members = replacement; capacity = grown;
            }
            members[count++] = next;
        }

        XrTypeRef *union_ref = xr_tref_union(parser->compiler_session, members, count);
        if (!xr_parser_healthy(parser)) return NULL;
        xr_tref_set_source_position(union_ref, annotation_start.line, annotation_start.column);
        return union_ref;
    }

    return base;
}

static XrTypeRef *parse_type_annotation_guarded(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_type_annotation: NULL parser");
    if (++parser->recursion_depth > XR_PARSER_MAX_DEPTH) {
        parser->recursion_depth--;
        do {
            xr_parser_error(parser, "type nesting too deep (max 1000 levels)");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return xr_tref_error(parser->compiler_session);
    }

    XrTypeRef *result = parse_type_annotation_inner(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    parser->recursion_depth--;
    return result;
}

/* Whether `escaping` says something about the function in TYPE, or about the
 * function that it holds when it is nullable. */
static bool type_says_escaping(const XrTypeRef *type) {
    while (type && type->kind == XR_TREF_OPTIONAL && type->nchildren == 1) type = type->children[0];
    return type && type->parameter_escaping;
}

/* Only a parameter says how long its function may live. What a place holds can
 * always be kept, also through a `ref` or in a rest parameter. */
static void refuse_stored_escaping(Parser *parser, Token *at) {
    xr_parser_error_at(parser, at, "'escaping' is for a parameter that is a function itself; a function that a variable, field "
        "or element holds can always be kept, so leave the word out");
}

static bool parse_escaping_word(Parser *parser);

XR_FUNC XrTypeRef *xr_parse_type_annotation(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    Token start = parser->current;
    const bool escaping = parse_escaping_word(parser);
    XrTypeRef *type = parse_type_annotation_guarded(parser);
    if (!xr_parser_healthy(parser)) return NULL;
    bool refused = escaping || type_says_escaping(type);
    for (int i = 0; type && type->kind == XR_TREF_UNION && i < type->nchildren; ++i)
        refused |= type_says_escaping(type->children[i]);
    if (refused) refuse_stored_escaping(parser, &start);
    return xr_parser_healthy(parser) ? type : NULL;
}

static bool xr_parse_optional_param_mode(Parser *parser, bool allow_mode, XrParamMode *out_mode) {
    if (!xr_parser_healthy(parser)) return false;
    if (out_mode)
        *out_mode = XR_PARAM_READ;
    if (!allow_mode)
        return false;

    if (xr_parser_check(parser, TK_REF) || xr_parser_check_name(parser, "ref")) {
        if (out_mode)
            *out_mode = XR_PARAM_REF;
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return false;
        } while (0);
        return true;
    }
    if (xr_parser_check(parser, TK_MOVE) || xr_parser_check_name(parser, "move")) {
        if (out_mode)
            *out_mode = XR_PARAM_MOVE;
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return false;
        } while (0);
        return true;
    }
    return false;
}

static void xr_parse_reject_postfix_param_mode(Parser *parser) {
    if (!xr_parser_healthy(parser)) return;
    if (xr_parser_check(parser, TK_REF) || xr_parser_check_name(parser, "ref") ||
        xr_parser_check(parser, TK_MOVE) || xr_parser_check_name(parser, "move")) {
        Token mode_token = parser->current;
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return;
        } while (0);
        (void) mode_token;
        do {
            xr_parser_error_at_previous(parser, "parameter mode must appear immediately after ':'");
            if (!xr_parser_healthy(parser)) return;
        } while (0);
    }
}

typedef struct XrFunctionTypePrefix {
    XrCallableThreadSyntax root;
    bool suspend, suspend_late, repeated;
    const char *misplaced; /* what is wrong with a word that stands after 'suspend' */
} XrFunctionTypePrefix;

/* Keep names available as ordinary type references unless they qualify fn. */
static bool xr_parse_function_type_prefix(Parser *parser, XrFunctionTypePrefix *prefix) {
    *prefix = (XrFunctionTypePrefix){0};
    if (xr_parser_check(parser, TK_FN)) return true;
    if (!xr_parser_check_name(parser, "suspend") && !xr_parser_check_name(parser, "main") &&
        !xr_parser_check_name(parser, "sendable") && !xr_parser_check_name(parser, "pinned")) return false;
    XrParserStreamState saved = xr_parser_stream_save(parser);
    while (xr_parser_healthy(parser)) {
        if (xr_parser_check_name(parser, "suspend")) {
            prefix->repeated |= prefix->suspend;
            prefix->suspend = true;
            prefix->suspend_late |= prefix->root != XR_CALLABLE_THREAD_OMITTED;
        } else {
            XrCallableThreadSyntax root = xr_parser_check_name(parser, "main") ? XR_CALLABLE_THREAD_MAIN :
                xr_parser_check_name(parser, "sendable") ? XR_CALLABLE_THREAD_SENDABLE :
                xr_parser_check_name(parser, "pinned") ? XR_CALLABLE_THREAD_PINNED : XR_CALLABLE_THREAD_OMITTED;
            if (!root) {
                if (prefix->suspend && parser->current.line == saved.current.line)
                    prefix->misplaced = xr_parser_check_name(parser, "escaping") ? "write 'escaping' before 'suspend'" :
                        xr_parser_check_name(parser, "CFn") ? "a CFn never waits, so its type has no 'suspend'" : NULL;
                break;
            }
            prefix->repeated |= prefix->root != XR_CALLABLE_THREAD_OMITTED;
            prefix->root = root;
        }
        xr_parser_advance(parser);
    }
    if (xr_parser_check(parser, TK_FN) &&
        (xr_parser_in_group(parser) || parser->current.line == saved.current.line)) return true;
    if (prefix->misplaced) return true;
    xr_parser_stream_restore(parser, &saved);
    return false;
}

/* Takes `escaping` in front of a function type. Anywhere else it is a name. */
static bool parse_escaping_word(Parser *parser) {
    if (!xr_parser_check_name(parser, "escaping")) return false;
    XrParserStreamState saved = xr_parser_stream_save(parser);
    xr_parser_advance(parser);
    XrFunctionTypePrefix prefix;
    const bool escaping = (xr_parser_in_group(parser) || parser->current.line == saved.current.line) &&
        xr_parse_function_type_prefix(parser, &prefix);
    xr_parser_stream_restore(parser, &saved);
    if (escaping) xr_parser_advance(parser);
    return escaping;
}

/* Parameter qualifiers belong to the type occurrence, including nested signatures. */
static XrTypeRef *parse_parameter_type(Parser *parser) {
    const bool escaping = parse_escaping_word(parser);
    XrTypeRef *type = parse_type_annotation_guarded(parser);
    if (!xr_parser_healthy(parser) || !type) return NULL;
    if (escaping) type->parameter_escaping = true;
    return type;
}

static bool parse_param_type_annotation_span(Parser *parser, bool allow_mode,
    XrParamMode *out_mode, XrTypeRef **out_type, XrNameSpan *out_span) {
    if (out_span) {

        *out_span = (XrNameSpan){0};
    }
    if (!xr_parser_healthy(parser)) return false;
    XR_DCHECK(parser != NULL, "xr_parse_optional_param_type_annotation: NULL parser");
    if (out_mode)
        *out_mode = XR_PARAM_READ;
    if (out_type)
        *out_type = NULL;
    if (!xr_parser_match(parser, TK_COLON))
        return false;

    XrParamMode mode = XR_PARAM_READ;
    Token mode_token = parser->current;
    if (allow_mode) {
        do {
            xr_parse_optional_param_mode(parser, true, &mode);
            if (!xr_parser_healthy(parser)) return false;
        } while (0);
    } else {
        XrParamMode rejected_mode = XR_PARAM_READ;
        if (xr_parse_optional_param_mode(parser, true, &rejected_mode) &&
            rejected_mode != XR_PARAM_READ) {
            char message[128];
            xr_parser_format(parser, message, sizeof(message),
                     "parameter mode '%s' is not allowed in this parameter position",
                     xr_param_mode_label(rejected_mode));
            do {
                xr_parser_error_at_previous(parser, message);
                if (!xr_parser_healthy(parser)) return false;
            } while (0);
        }
    }

    Token type_token = parser->current;
    XrTypeRef *type = parse_parameter_type(parser);
    if (!xr_parser_healthy(parser)) return false;
    if (mode == XR_PARAM_REF && type_says_escaping(type)) refuse_stored_escaping(parser, &type_token);
    if (!xr_parser_healthy(parser)) return false;
    do {
        xr_parse_reject_postfix_param_mode(parser);
        if (!xr_parser_healthy(parser)) return false;
    } while (0);
    if (out_mode)
        *out_mode = mode;
    if (out_span && mode != XR_PARAM_READ) {

        *out_span = (XrNameSpan){mode_token.line, mode_token.column};
    }
    if (out_type)
        *out_type = type;
    return true;
}

XR_FUNC bool xr_parse_optional_param_type_annotation(Parser *parser, bool allow_mode,
    XrParamMode *out_mode, XrTypeRef **out_type) {
    return parse_param_type_annotation_span(parser, allow_mode, out_mode, out_type, NULL);
}

static bool xr_parse_current_is_param_mode_prefix(Parser *parser, const char **out_mode) {
    if (!xr_parser_healthy(parser)) return false;
    const char *mode = NULL;
    if (xr_parser_check(parser, TK_REF) || xr_parser_check_name(parser, "ref")) {
        mode = "ref";
    } else if (xr_parser_check(parser, TK_MOVE) || xr_parser_check_name(parser, "move")) {
        mode = "move";
    } else {
        return false;
    }

    XrParserStreamState saved = xr_parser_stream_save(parser);
    if (!xr_parser_healthy(parser)) return false;
    do {
        xr_parser_advance(parser);
        if (!xr_parser_healthy(parser)) return false;
    } while (0);
    bool is_prefix = xr_parser_check(parser, TK_NAME);
    if (!xr_parser_healthy(parser)) return false;
    do {
        xr_parser_stream_restore(parser, &saved);
        if (!xr_parser_healthy(parser)) return false;
    } while (0);
    if (!is_prefix)
        return false;
    if (out_mode)
        *out_mode = mode;
    return true;
}

XR_FUNC void xr_parse_reject_ref_out_default_param(Parser *parser, const XrParamNode *param) {
    if (!xr_parser_healthy(parser)) return;
    if (!param || (param->passing_mode != XR_PARAM_REF && param->passing_mode != XR_PARAM_MOVE))
        return;

    const char *mode = param->passing_mode == XR_PARAM_REF ? "ref" : "move";
    const char *name = param->name ? param->name : "<anonymous>";
    char message[192];
    xr_parser_format(parser, message, sizeof(message),
             "%s parameter '%s' cannot have a default value; callers must pass %s place "
             "explicitly",
             mode, name, mode);
    do {
        xr_parser_error_at_previous(parser, message);
        if (!xr_parser_healthy(parser)) return;
    } while (0);
}

static bool xr_parse_parameter_starts_destructure(Parser *parser) {
    if (!xr_parser_healthy(parser)) return false;
    return xr_parser_check(parser, TK_LBRACKET) || xr_parser_check(parser, TK_LBRACE) ||
           xr_parser_check(parser, TK_LPAREN);
}

XR_FUNC XrParamNode *xr_parse_parameter_at(Parser *parser, uint32_t flags, int param_index) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "xr_parse_parameter_at: NULL parser");
    bool is_rest = false;
    if (flags & XR_PARSE_PARAMETER_ALLOW_REST)
        do {
            is_rest = xr_parser_match(parser, TK_DOT_DOT_DOT);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);

    const char *prefix_mode = NULL;
    if (!is_rest && xr_parse_current_is_param_mode_prefix(parser, &prefix_mode)) {
        Token mode_token = parser->current;
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        (void) prefix_mode;
        (void) mode_token;
        do {
            xr_parser_error_at_previous(parser,
                                    "parameter mode must appear after the parameter name and ':'");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    }

    if (!is_rest && (flags & XR_PARSE_PARAMETER_ALLOW_DESTRUCTURE) &&
        xr_parse_parameter_starts_destructure(parser)) {
        int pattern_line = parser->current.line;
        int pattern_column = parser->current.column;
        XrDestructurePattern *pattern = xr_parse_destructure_pattern(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!pattern) {
            do {
                xr_parser_error(parser, "failed to parse destructure parameter");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }

        char temp_name[32];
        xr_parser_format(parser, temp_name, sizeof(temp_name), "__param%d", param_index >= 0 ? param_index : 0);

        XrParamNode *param =
            xr_param_node_new(parser->compiler_session, temp_name, pattern_line, pattern_column);
        if (!xr_parser_healthy(parser)) return NULL;
        param->pattern = pattern;

        do {
            xr_parse_optional_param_type_annotation(parser, false, &param->passing_mode, &param->type);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return param;
    }

    do {
        xr_parser_consume(parser, TK_NAME,
                      is_rest ? "expected parameter name after ..." : "expected parameter name");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    Token name_token = parser->previous;

    char param_name[256];
    xr_parser_format(parser, param_name, sizeof(param_name), "%.*s", name_token.length, name_token.start);

    XrParamNode *param =
        xr_param_node_new(parser->compiler_session, param_name, name_token.line, name_token.column);
    if (!xr_parser_healthy(parser)) return NULL;
    param->is_rest = is_rest;

    bool allow_mode = (flags & XR_PARSE_PARAMETER_ALLOW_MODE) && !is_rest;
    Token type_token = parser->current;
    bool has_type = parse_param_type_annotation_span(parser, allow_mode,
        &param->passing_mode, &param->type, &param->mode_span);
    if (!xr_parser_healthy(parser)) return NULL;
    if (is_rest && type_says_escaping(param->type)) refuse_stored_escaping(parser, &type_token);
    if (!xr_parser_healthy(parser)) return NULL;
    if ((flags & XR_PARSE_PARAMETER_REQUIRE_TYPE) && !has_type)
        do {
            xr_parser_error(parser, "expected ':' and type annotation after parameter name");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    return param;
}

XR_FUNC XrParamNode *xr_parse_parameter(Parser *parser, uint32_t flags) {
    if (!xr_parser_healthy(parser)) return NULL;
    return xr_parse_parameter_at(parser, flags, -1);
}

/* `result` is what `name` stands for. Keep the name when it is an alias, so
 * that the type can be written again as the source has it. */
static XrTypeRef *keep_alias_name(Parser *parser, XrTypeRef *result, const char *name, Token at,
                                  XrTypeRef **args, int arg_count) {
    if (!xr_parser_healthy(parser) || !result) return NULL;
    XrTypeNameSpan span = {at.line, at.column, at.length};
    if (result->name && !xr_parser_compare_string(parser, result->name, name)) {
        result->name_span = span;
        return result;
    }
    result->written = arg_count ? xr_tref_generic(parser->compiler_session, name, args, arg_count)
                                : xr_tref_named(parser->compiler_session, name);
    if (!xr_parser_healthy(parser)) return NULL;
    result->written->name_span = span;
    return result;
}

/* ---- Base type (no trailing ? or |) ---- */

static XrTypeRef *parse_type_annotation_base(Parser *parser) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "parse_type_annotation_base: NULL parser");
    if (xr_parser_match(parser, TK_CONST)) {
        xr_parser_error_at_previous(parser,
            "const type qualifier was removed; use const on bindings or fields");
        if (!xr_parser_healthy(parser)) return NULL;
        /* Consume the invalid type for ordinary syntax recovery; it never
         * becomes a value type or a compatibility conversion. */
        (void)xr_parse_type_annotation(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        return xr_tref_error(parser->compiler_session);
    }

    /* Fixed-length array type: [T; N] */
    if (xr_parser_check(parser, TK_LBRACKET)) {
        do {
            xr_parser_advance(parser);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        if (parser->current.type == TK_LITERAL_INT) {
            do {
                xr_parser_error(parser, "fixed array type uses [T; N], e.g. [u8; 64]");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return xr_tref_error(parser->compiler_session);
        }
        XrTypeRef *elem = xr_parse_type_annotation(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        do {
            xr_parser_consume(parser, TK_SEMICOLON, "expected ';' before fixed array length in [T; N]");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        AstNode *length_expr = xr_parse_expression(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!length_expr) {
            do {
                xr_parser_error(parser, "fixed array length must be a compile-time integer expression");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return xr_tref_error(parser->compiler_session);
        }
        int literal_length = 0;
        if (length_expr->type == AST_LITERAL_INT) {
            int64_t raw = length_expr->as.literal.raw_value.int_val;
            if (raw > 0 && raw <= INT_MAX)
                literal_length = (int) raw;
        }
        do {
            xr_parser_consume(parser, TK_RBRACKET, "expected ']' after fixed array length");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        return xr_tref_fixed_array_expr(parser->compiler_session, elem, length_expr,
                                        literal_length);
    }

    /* Primitive type keywords */
    if (xr_parser_match(parser, TK_STRING))
        return xr_tref_string(parser->compiler_session);
    if (xr_parser_match(parser, TK_BOOL))
        return xr_tref_bool(parser->compiler_session);
    if (xr_parser_match(parser, TK_RUNE))
        return xr_tref_char(parser->compiler_session);
    if (xr_parser_match(parser, TK_NULL))
        return xr_tref_null(parser->compiler_session);

    /* The exact scalar registry is the only public scalar spelling owner. */
#define XR_EXACT_SCALAR(id, source_name, native_type)                                              \
    if (xr_parser_match(parser, TK_##id))                                                          \
        return xr_tref_scalar(parser->compiler_session, native_type);
#include "../../shared/xr_exact_scalar_registry.def"
#undef XR_EXACT_SCALAR

    if (xr_parser_check(parser, TK_LBRACE)) {
        xr_parser_error_at_current(parser, "structural object types were removed; declare a struct or interface");
        return NULL;
    }

    /* The function type's contextual qualifiers precede `fn`. A `(` in type
     * position is a tuple or a grouping (handled below). A missing arrow means
     * the function returns unit; an explicit `-> ()` is rejected, since a unit
     * return is spelled by omitting the arrow. */
    Token function_token = parser->current;
    XrFunctionTypePrefix prefix;
    if (xr_parse_function_type_prefix(parser, &prefix)) {
        if (prefix.misplaced) {
            xr_parser_error_at_current(parser, prefix.misplaced);
            return NULL;
        }
        if (prefix.repeated) {
            xr_parser_error_at_current(parser, "function type qualifiers may specify each execution bound only once");
            return NULL;
        }
        if (prefix.suspend_late) {
            xr_parser_error_at_current(parser, "write 'suspend' before 'main', 'sendable' or 'pinned'");
            return NULL;
        }
        xr_parser_advance(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (xr_parser_check(parser, TK_LT)) {
            /* fn<T>(...) is a diagnostics-only rendering: a generic function is
             * not a first-class value, so it cannot be written in source. */
            do {
                xr_parser_error(parser, "a generic function type cannot be written in source");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        }
        do {
            xr_parser_consume(parser, TK_LPAREN, "expected '(' after 'fn' in a function type");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        int cap = 8;
        XrTypeRef **elems = (XrTypeRef **) ast_alloc(parser->compiler_session, (size_t) cap * sizeof(XrTypeRef *));
        if (!xr_parser_healthy(parser)) return NULL;
        XrParamMode *param_modes = (XrParamMode *) ast_alloc(parser->compiler_session, (size_t) cap * sizeof(XrParamMode));
        if (!xr_parser_healthy(parser)) return NULL;
        const char **param_names = (const char **) ast_alloc(parser->compiler_session, (size_t) cap * sizeof(const char *));
        if (!xr_parser_healthy(parser)) return NULL;
        if (!elems || !param_modes || !param_names) {

            do {
                xr_parser_error(parser, "out of memory while parsing function type");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return xr_tref_error(parser->compiler_session);
        }
        int count = 0;
        bool function_rest = false;
        while (xr_parser_healthy(parser) && !xr_parser_check(parser, TK_RPAREN) && !xr_parser_check(parser, TK_EOF)) {
            if (count > 0) {
                if (!xr_parser_match(parser, TK_COMMA)) {
                    do {
                        xr_parser_error(parser, "expected ',' between function parameter types");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    break;
                }
                if (xr_parser_check(parser, TK_RPAREN))
                    break;
            }
            if (count == cap) {
                int new_cap = xr_parser_grow_capacity(parser, cap);
                if (!xr_parser_healthy(parser)) return NULL;
                XrTypeRef **resized =
                    (XrTypeRef **) ast_array_grow(parser->compiler_session, elems, sizeof(XrTypeRef *), (size_t) cap, (size_t) new_cap);
                if (!xr_parser_healthy(parser)) return NULL;
                if (!resized) {

                    do {
                        xr_parser_error(parser, "out of memory while growing function type");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    return xr_tref_error(parser->compiler_session);
                }
                elems = resized;
                XrParamMode *resized_modes =
                    (XrParamMode *) ast_array_grow(parser->compiler_session, param_modes, sizeof(XrParamMode), (size_t) cap, (size_t) new_cap);
                if (!xr_parser_healthy(parser)) return NULL;
                if (!resized_modes) {

                    do {
                        xr_parser_error(parser, "out of memory while growing function type");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    return xr_tref_error(parser->compiler_session);
                }
                param_modes = resized_modes;
                const char **resized_names = (const char **) ast_array_grow(parser->compiler_session, param_names, sizeof(const char *), (size_t) cap, (size_t) new_cap);
                if (!xr_parser_healthy(parser)) return NULL;
                if (!resized_names) {

                    do {
                        xr_parser_error(parser, "out of memory while growing function type");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    return xr_tref_error(parser->compiler_session);
                }
                param_names = resized_names;
                cap = new_cap;
            }
            if (function_rest) {xr_parser_error(parser, "a rest type must be the final parameter");return NULL;}
            bool rest = xr_parser_match(parser, TK_DOT_DOT_DOT);
            function_rest = rest;
            param_names[count] = NULL;
            if (xr_parser_check(parser, TK_NAME)) {
                Scanner lookahead;
                if (xr_compile_state_copy(parser->state, &lookahead, &parser->scanner, sizeof(lookahead)) != XR_COMPILE_RESOURCE_OK) return NULL;
                Token next = xr_scanner_scan(&lookahead);
                if (!xr_parser_healthy(parser)) return NULL;
                if (next.type == TK_COLON) {
                    Token name = parser->current;
                    char *copy =
                        (char *) ast_alloc(parser->compiler_session, (size_t) name.length + 1);
                    if (!xr_parser_healthy(parser)) return NULL;
                    do { if (!ast_copy(parser->compiler_session, copy, name.start, (size_t) name.length)) return NULL; } while (0);
                    do { copy[name.length] = '\0'; } while (0);
                    param_names[count] = copy;
                    do {
                        xr_parser_advance(parser);
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    do {
                        xr_parser_consume(parser, TK_COLON,
                                      "expected ':' after function type parameter name");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                }
            }
            param_modes[count] = XR_PARAM_READ;
            do {
                xr_parse_optional_param_mode(parser, true, &param_modes[count]);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            if (rest && param_modes[count] != XR_PARAM_READ) {
                xr_parser_error(parser, "a rest type requires READ elements");return NULL;
            }
            Token type_token = parser->current;
            elems[count] = parse_parameter_type(parser);
            if (!xr_parser_healthy(parser)) return NULL;
            if ((rest || param_modes[count] == XR_PARAM_REF) && type_says_escaping(elems[count]))
                refuse_stored_escaping(parser, &type_token);
            if (!xr_parser_healthy(parser)) return NULL;
            count++;
        }
        do {
            xr_parser_consume(parser, TK_RPAREN, "expected ')' to close the function parameter list");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        XrThrowsClause throws_clause = {0};
        if (!xr_parse_throws_clause(parser, &throws_clause)) return NULL;
        XrTypeRef *ret;
        XrBorrowOriginSyntaxState borrow_origin_syntax = XR_BORROW_ORIGIN_OMITTED;
        AstBorrowOriginRef *borrow_origins = NULL;
        int borrow_origin_count = 0;
        if (xr_parser_match_arrow(parser, false)) {
            do {
                ret = xr_parse_type_annotation(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            do {
                xr_parse_borrow_origin_set(parser, &borrow_origin_syntax, &borrow_origins,
                                       &borrow_origin_count);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            if (ret && ret->kind == XR_TREF_UNIT)
                do {
                    xr_parser_error(parser, "a unit return is written by omitting `->`, not `-> ()`");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
        } else {
            do {
                ret = xr_tref_unit(parser->compiler_session);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        }
        XrTypeRef *result = xr_tref_function_signature(
            parser->compiler_session, elems, param_modes, param_names, count, ret,
            borrow_origin_syntax, borrow_origins, borrow_origin_count);
        if (!xr_parser_healthy(parser)) return NULL;
        if (result) {
            result->throws_clause = throws_clause;
            result->may_suspend = prefix.suspend;
            result->callable_thread = prefix.root;
            result->function_rest = function_rest;
        }
        xr_tref_set_source_position(result, function_token.line, function_token.column);

        return result;
    }

    /* A `(` in type position is a tuple or a grouping, never a function type
     * (that is `fn(...)`). Mirror the expression side: any comma makes a tuple,
     * a single element with no comma just groups, and `()` is unit. A trailing
     * `->` here is the removed `(...) -> R` spelling; emit a migration hint and
     * recover as a function type. */
    if (xr_parser_match(parser, TK_LPAREN)) {
        Token open = parser->previous;
        if (xr_parser_match(parser, TK_RPAREN)) {
            if (xr_parser_check(parser, TK_FAT_ARROW)) {
                xr_parser_arrow_error(parser, &parser->current, false);
                return NULL;
            }
            if (xr_parser_check(parser, TK_ARROW)) {
                do {
                    xr_parser_error(parser,
                                "function types are written `fn(...) -> R` (add the `fn` prefix)");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                do {
                    xr_parser_advance(parser);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                XrTypeRef *ret = xr_parse_type_annotation(parser);
                if (!xr_parser_healthy(parser)) return NULL;
                return xr_tref_function(parser->compiler_session, NULL, 0, ret);
            }
            return xr_tref_unit(parser->compiler_session);
        }
        int cap = 8;
        XrTypeRef **elems = (XrTypeRef **) ast_alloc(parser->compiler_session, (size_t) cap * sizeof(XrTypeRef *));
        if (!xr_parser_healthy(parser)) return NULL;
        if (!elems) {
            do {
                xr_parser_error(parser, "out of memory while parsing type list");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return xr_tref_error(parser->compiler_session);
        }
        int count = 0;
        bool saw_comma = false;
        while (xr_parser_healthy(parser) && !xr_parser_check(parser, TK_RPAREN) && !xr_parser_check(parser, TK_EOF)) {
            if (count > 0) {
                if (!xr_parser_match(parser, TK_COMMA)) {
                    do {
                        xr_parser_error(parser, "expected ',' between tuple element types");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    break;
                }
                saw_comma = true;
                if (xr_parser_check(parser, TK_RPAREN))
                    break;
            }
            if (count == cap) {
                int new_cap = xr_parser_grow_capacity(parser, cap);
                if (!xr_parser_healthy(parser)) return NULL;
                XrTypeRef **resized =
                    (XrTypeRef **) ast_array_grow(parser->compiler_session, elems, sizeof(XrTypeRef *), (size_t) cap, (size_t) new_cap);
                if (!xr_parser_healthy(parser)) return NULL;
                if (!resized) {

                    do {
                        xr_parser_error(parser, "out of memory while growing type list");
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
                    return xr_tref_error(parser->compiler_session);
                }
                elems = resized;
                cap = new_cap;
            }
            do {
                elems[count] = parse_parameter_type(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            count++;
        }
        do {
            xr_parser_consume(parser, TK_RPAREN, "expected ')'");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        if (xr_parser_check(parser, TK_FAT_ARROW)) {
                xr_parser_arrow_error(parser, &parser->current, false);
                return NULL;
            }
            if (xr_parser_check(parser, TK_ARROW)) {
            do {
                xr_parser_error(parser,
                            "function types are written `fn(...) -> R` (add the `fn` prefix)");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            XrTypeRef *ret = xr_parse_type_annotation(parser);
            if (!xr_parser_healthy(parser)) return NULL;
            XrTypeRef *result = xr_tref_function(parser->compiler_session, elems, count, ret);
            if (!xr_parser_healthy(parser)) return NULL;

            return result;
        }
        /* A single element with no comma is a grouping, not a 1-tuple; `(T,)`
         * (a trailing comma) is the 1-tuple. This mirrors the expression side
         * and spec 2.7. */
        if (count == 1 && !saw_comma) {
            /* No element when its type was rejected. */
            if (elems[0]) ++elems[0]->groups;
            return elems[0];
        }
        if (count == 0) {

            return xr_tref_unit(parser->compiler_session);
        }
        for (int i = 0; i < count; ++i) {
            if (!type_says_escaping(elems[i])) continue;
            refuse_stored_escaping(parser, &open);
            if (!xr_parser_healthy(parser)) return NULL;
        }
        XrTypeRef *result = xr_tref_tuple(parser->compiler_session, elems, count);
        if (!xr_parser_healthy(parser)) return NULL;

        return result;
    }

    /* Identifier: class / enum / prelude / alias / generic params */
    if (xr_parser_match(parser, TK_NAME)) {
        Token name_token = parser->previous;
        Token selected_token = name_token;
        char temp_name[256];
        int name_len = name_token.length < 255 ? name_token.length : 255;
        do {
            xr_parser_copy_string_n(parser, temp_name, name_token.start, (size_t) name_len);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        do { temp_name[name_len] = '\0'; } while (0);

        /* Module-qualified type names share one type-ref identity. JSON uses
         * this path for Value/Object/Path rather than introducing a source
         * type named `JSON`. */
        if (xr_parser_match(parser, TK_DOT)) {
            /* A lexical alias (including a generic binder) denotes a type,
             * never a namespace. Resolve the root before joining the spelling;
             * looking up only `root.member` loses this scope fact. */
            XrTypeAlias *root_alias=parser->type_scope?
                xr_type_scope_lookup(parser->type_scope,temp_name):NULL;
            if(!xr_parser_healthy(parser))return NULL;
            if(root_alias) {
                xr_parser_error_at_previous(parser,"type alias cannot be used as a namespace in a qualified type name");
                return xr_tref_error(parser->compiler_session);
            }
            if (!xr_parser_check(parser, TK_NAME)) {
                do {
                    xr_parser_error(parser, "expected type name after '.'");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                return xr_tref_error(parser->compiler_session);
            }
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            Token member_token = parser->previous;
            selected_token = member_token;
            int member_len = member_token.length;
            if (name_len + 1 + member_len >= (int) sizeof(temp_name)) {
                do {
                    xr_parser_error(parser, "qualified type name is too long");
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                return xr_tref_error(parser->compiler_session);
            }
            do { temp_name[name_len] = '.'; } while (0);
            do { if (!ast_copy(parser->compiler_session, temp_name + name_len + 1, member_token.start, (size_t) member_len)) return NULL; } while (0);
            do { temp_name[name_len + 1 + member_len] = '\0'; } while (0);
            name_len += 1 + member_len;
        }

        /* Misspelling detection (purely syntactic, kept in parser) */
        if (xr_parser_compare_string(parser, temp_name, "JsonValue") == 0) {
            reject_removed_source_type_name(parser, temp_name);
            return xr_tref_error(parser->compiler_session);
        }
        if (reject_removed_source_type_name(parser, temp_name))
            return xr_tref_error(parser->compiler_session);
        if (xr_parser_compare_string(parser, temp_name, "String") == 0 || xr_parser_compare_string(parser, temp_name, "str") == 0) {
            do {
                xr_parser_error(parser, "type 'string' must be lowercase in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return xr_tref_string(parser->compiler_session);
        }
        if (xr_parser_compare_string(parser, temp_name, "Bool") == 0 || xr_parser_compare_string(parser, temp_name, "Boolean") == 0 ||
            xr_parser_compare_string(parser, temp_name, "boolean") == 0) {
            do {
                xr_parser_error(parser, "use 'bool' (lowercase) for boolean type in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return xr_tref_bool(parser->compiler_session);
        }
        if (xr_parser_compare_string(parser, temp_name, "Char") == 0) {
            do {
                xr_parser_error(parser, "use 'char' (lowercase) for character type in Xray");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return xr_tref_char(parser->compiler_session);
        }
        if (xr_parser_compare_string(parser, temp_name, "void") == 0) {
            const XrParseFix fix = xr_parser_fix_token(&name_token, "()");
            xr_parser_error_coded(parser, &name_token, XR_ERR_SYN_VOID_REMOVED, "`void` keyword was removed", &fix);
            if (!xr_parser_healthy(parser)) return NULL;
            return xr_tref_unit(parser->compiler_session);
        }

        /* Generic type arguments: Name<T1, T2, ...> */
        if (xr_parser_match(parser, TK_LT)) {
            XrTypeRef *type_args[16];
            int type_arg_count = 0;
            do {
                if (type_arg_count < 16)
                    do {
                        type_args[type_arg_count++] = xr_parse_type_annotation(parser);
                        if (!xr_parser_healthy(parser)) return NULL;
                    } while (0);
            } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA));
            consume_gt_in_generic(parser);
            XrTypeRef *result = expand_generic_or_clone(parser, temp_name, name_token, type_args, type_arg_count);
            if (!xr_parser_healthy(parser)) return NULL;
            return keep_alias_name(parser, result, temp_name, selected_token, type_args, type_arg_count);
        }

        /* Check parser's type scope for aliases and generic params */
        if (parser->type_scope) {
            XrTypeAlias *alias = xr_type_scope_lookup(parser->type_scope, temp_name);
            if (!xr_parser_healthy(parser)) return NULL;
            if (alias) {
                XrTypeRef *result = expand_type_alias(parser, alias, name_token, NULL, 0);
                return keep_alias_name(parser, result, temp_name, name_token, NULL, 0);
            }
        }

        /* Plain named type (class, enum, prelude — resolved in analyzer) */
        XrTypeRef *result = xr_tref_named(parser->compiler_session, temp_name);
        if (result)
            result->name_span = (XrTypeNameSpan) {selected_token.line, selected_token.column, selected_token.length};
        return result;
    }

    /* Error recovery */
    do {
        xr_parser_error_expected_name(parser, "expected type name");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);
    return xr_tref_error(parser->compiler_session);
}

/* Parse one or more interface constraints joined by '&'.
 *
 *   T: Comparable                         -> [Comparable]
 *   T: Comparable & Hashable              -> [Comparable, Hashable]
 *   T: Comparable & Hashable & Stringable -> [Comparable, Hashable, Stringable]
 *
 * The leading ':' must already have been matched by the caller.  All
 * constraints are intersected: a type satisfies the parameter only when it
 * satisfies every listed constraint. */
XrTypeRef **xr_parse_constraint_list(Parser *parser, int *out_count) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "xr_parse_constraint_list: NULL parser");
    XR_DCHECK(out_count != NULL, "xr_parse_constraint_list: NULL out_count");

    XrTypeRef **list = NULL;
    int count = 0;
    int capacity = 0;

    do {
        XrTypeRef *constraint = xr_parse_type_annotation(parser);
        if (!xr_parser_healthy(parser)) return NULL;
        if (constraint == NULL)
            break;
        do {
            XR_PARSE_PUSH(parser, list, count, capacity, constraint);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_AMP));

    *out_count = count;
    return list;
}

XrGenericParam **xr_parse_generic_params(Parser *parser, int *out_count) {
    if (!xr_parser_healthy(parser)) return NULL;
    XR_DCHECK(parser != NULL, "xr_parse_generic_params: NULL parser");
    XR_DCHECK(out_count != NULL, "xr_parse_generic_params: NULL out_count");

    *out_count = 0;
    if (!xr_parser_match(parser, TK_LT))
        return NULL;

    XrGenericParam **params = NULL;
    int count = 0;
    int capacity = 0;

    /* Installed before the first parameter so a constraint can name an earlier
     * one. The caller restores its own scope; leaving this one installed is
     * what lets the signature and body see the parameters. */
    XrTypeScope *generic_scope = xr_parser_type_scope_new(parser, parser->type_scope);
    if (!xr_parser_healthy(parser)) return NULL;
    parser->type_scope = generic_scope;

    do {
        do {
            xr_parser_consume(parser, TK_NAME, "expected type parameter name");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        Token param_token = parser->previous;

        char *param_name =
            (char *) ast_alloc(parser->compiler_session, (size_t) param_token.length + 1);
        if (!xr_parser_healthy(parser)) return NULL;
        do { if (!ast_copy(parser->compiler_session, param_name, param_token.start, param_token.length)) return NULL; } while (0);
        do { param_name[param_token.length] = '\0'; } while (0);

        /* `<T, T>` would make every mention of T ambiguous and silently bind to
         * whichever the scope kept. */
        for (int i = 0; xr_parser_healthy(parser) && (i < count); i++) {
            if (params[i] && params[i]->name && xr_parser_compare_string(parser, params[i]->name, param_name) == 0) {
                char msg[160];
                xr_parser_format(parser, msg, sizeof(msg), "duplicate type parameter name '%s'", param_name);
                do {
                    xr_parser_error(parser, msg);
                    if (!xr_parser_healthy(parser)) return NULL;
                } while (0);
                break;
            }
        }

        /* Visible to every later parameter's default, and to the signature. */
        do {
            xr_parser_type_scope_define(parser, generic_scope, param_name,
                             xr_tref_type_param(parser->compiler_session, param_name));
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);

        /* Higher-kinded type parameters are a permanent non-feature
         * (LANGUAGE_SPEC 9.6.1). Name the decision instead of letting the
         * list parser report a missing '>' at the inner '<'. */
        if (xr_parser_check(parser, TK_LT)) {
            char msg[192];
            xr_parser_format(parser, msg, sizeof(msg),
                     "type parameter '%s' cannot take its own type parameters: Xray does not "
                     "provide higher-kinded types; take a concrete instantiation instead",
                     param_name);
            do {
                xr_parser_error_at_current(parser, msg);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
        }

        XrTypeRef **constraints = NULL;
        int constraint_count = 0;
        if (xr_parser_match(parser, TK_COLON))
            do {
                constraints = xr_parse_constraint_list(parser, &constraint_count);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);

        /* Default type arguments are not implemented (LANGUAGE_SPEC 9.2). Name
         * the feature rather than letting the list parser report a missing '>',
         * which points at the '=' and reads like a syntax slip. */
        if (xr_parser_check(parser, TK_ASSIGN)) {
            char msg[192];
            xr_parser_format(parser, msg, sizeof(msg),
                     "default type parameters are not supported; '%s' must be given explicitly "
                     "at each use site",
                     param_name);
            do {
                xr_parser_error_at_current(parser, msg);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            do {
                xr_parser_advance(parser);
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0); /* consume '=' */
            (void) xr_parse_type_annotation(parser);
        }

        XrGenericParam *gp =
            (XrGenericParam *) ast_alloc(parser->compiler_session, sizeof(XrGenericParam));
        if (!xr_parser_healthy(parser)) return NULL;
        gp->name = param_name;
        gp->at = (XrNameSpan) {param_token.line, param_token.column};
        gp->constraints = constraints;
        gp->constraint_count = constraint_count;
        do {
            XR_PARSE_PUSH(parser, params, count, capacity, gp);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);

    } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA) && !xr_parser_check(parser, TK_GT));

    do {
        xr_parser_consume(parser, TK_GT, "expected '>' to close generic params");
        if (!xr_parser_healthy(parser)) return NULL;
    } while (0);

    *out_count = count;
    return params;
}

XrWhereClause xr_parse_where_clause(Parser *parser, XrGenericParam **params, int param_count) {
    XrWhereClause clause = {0};
    int capacity = 0;
    if (!xr_parser_healthy(parser)) return clause;
    XR_DCHECK(parser != NULL, "xr_parse_where_clause: NULL parser");

    if (!xr_parser_match(parser, TK_WHERE))
        return clause;

    if (param_count <= 0) {
        do {
            xr_parser_error(parser, "'where' requires type parameters to constrain");
            if (!xr_parser_healthy(parser)) return clause;
        } while (0);
        /* Still parse the clause so the rest of the declaration stays in sync. */
    }

    do {
        do {
            xr_parser_consume(parser, TK_NAME, "expected type parameter name after 'where'");
            if (!xr_parser_healthy(parser)) return clause;
        } while (0);
        Token subject = parser->previous;

        XrGenericParam *target = NULL;
        for (int i = 0; xr_parser_healthy(parser) && (i < param_count); i++) {
            if (params[i] && params[i]->name &&
                xr_parser_compare_string_n(parser, params[i]->name, subject.start, (size_t) subject.length) == 0 &&
                xr_parser_read_byte(parser, params[i]->name + subject.length) == '\0') {
                if (!xr_parser_healthy(parser)) return clause;
                target = params[i];
                break;
            }
        }
        if (!target && param_count > 0) {
            char msg[192];
            xr_parser_format(parser, msg, sizeof(msg), "'where' names '%.*s', which is not a type parameter here",
                     subject.length, subject.start);
            do {
                xr_parser_error(parser, msg);
                if (!xr_parser_healthy(parser)) return clause;
            } while (0);
        }

        do {
            xr_parser_consume(parser, TK_COLON, "expected ':' after type parameter in 'where'");
            if (!xr_parser_healthy(parser)) return clause;
        } while (0);
        int added_count = 0;
        XrTypeRef **added = xr_parse_constraint_list(parser, &added_count);
        if (!xr_parser_healthy(parser)) return clause;
        if (!target || added_count <= 0)
            continue;

        /* `where` is spelling, not a second mechanism: the clause appends to the
         * same constraint list `<T: A>` fills, so one enforcement path (E0358)
         * covers both and they compose on the same parameter. */
        if (target->constraint_count < 0 || added_count > INT_MAX - target->constraint_count) {
            do {
                xr_parser_error(parser, "where constraint count exceeds parser limits");
                if (!xr_parser_healthy(parser)) return clause;
            } while (0);
            return clause;
        }
        int merged_count = target->constraint_count + added_count;
        if ((size_t)merged_count > SIZE_MAX / sizeof(XrTypeRef *)) {
            do {
                xr_parser_error(parser, "where constraint storage exceeds parser limits");
                if (!xr_parser_healthy(parser)) return clause;
            } while (0);
            return clause;
        }
        XrTypeRef **merged = (XrTypeRef **) ast_alloc_array(
            parser->compiler_session, sizeof(XrTypeRef *), (size_t) merged_count);
        if (!xr_parser_healthy(parser)) return clause;
        if (!merged) {
            do {
                xr_parser_error(parser, "where constraint allocation failed");
                if (!xr_parser_healthy(parser)) return clause;
            } while (0);
            return clause;
        }
        for (int i = 0; xr_parser_healthy(parser) && (i < target->constraint_count); i++)
            merged[i] = target->constraints[i];
        for (int i = 0; xr_parser_healthy(parser) && (i < added_count); i++)
            merged[target->constraint_count + i] = added[i];
        target->constraints = merged;
        target->constraint_count = merged_count;
        target->where_count += added_count;

        XrGenericParam *item = ast_alloc(parser->compiler_session, sizeof(*item));
        if (!xr_parser_healthy(parser)) return clause;
        *item = (XrGenericParam) {.name = target->name, .at = {subject.line, subject.column},
            .constraints = added, .constraint_count = added_count};
        XR_PARSE_PUSH(parser, clause.items, clause.count, capacity, item);
    } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA));
    return clause;
}
XrGenericParam **xr_parse_method_conditions(Parser *parser, int *out_count) {
    if (!xr_parser_healthy(parser)) return NULL;
    *out_count = 0;
    if (!xr_parser_match(parser, TK_WHERE)) return NULL;
    XrGenericParam **conditions = NULL;
    int count = 0, capacity = 0;
    do {
        do {
            xr_parser_consume(parser, TK_NAME, "expected type parameter name after 'where'");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        Token subject = parser->previous;
        XrGenericParam *condition = ast_alloc(parser->compiler_session, sizeof(*condition));
        if (!xr_parser_healthy(parser)) return NULL;
        char *name = ast_alloc(parser->compiler_session, (size_t)subject.length + 1);
        if (!xr_parser_healthy(parser)) return NULL;
        if (!condition || !name) {
            do {
                xr_parser_error(parser, "method condition allocation failed");
                if (!xr_parser_healthy(parser)) return NULL;
            } while (0);
            return NULL;
        }
        do { if (!ast_copy(parser->compiler_session, name, subject.start, (size_t)subject.length)) return NULL; } while (0);

        name[subject.length] = '\0';
        condition->name = name;
        condition->at = (XrNameSpan) {subject.line, subject.column};
        do {
            xr_parser_consume(parser, TK_COLON, "expected ':' after method condition subject");
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        do {
            condition->constraints = xr_parse_constraint_list(parser, &condition->constraint_count);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
        do {
            XR_PARSE_PUSH(parser, conditions, count, capacity, condition);
            if (!xr_parser_healthy(parser)) return NULL;
        } while (0);
    } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_COMMA));
    *out_count = count;
    return conditions;
}
void xr_parse_borrow_origin_set(Parser *parser, XrBorrowOriginSyntaxState *out_syntax,
                                AstBorrowOriginRef **out_origins, int *out_count) {
    if (!xr_parser_healthy(parser)) return;
    XR_DCHECK(parser != NULL, "parse_borrow_origin_set: NULL parser");
    XR_DCHECK(out_syntax != NULL && out_origins != NULL && out_count != NULL,
              "parse_borrow_origin_set: NULL output");
    *out_syntax = XR_BORROW_ORIGIN_OMITTED;
    *out_origins = NULL;
    *out_count = 0;
    if (!xr_parser_match_name(parser, "from") && !xr_parser_match(parser, TK_FROM))
        return;

    *out_syntax = XR_BORROW_ORIGIN_EXPLICIT_SET;
    int capacity = 0;
    do {
        AstBorrowOriginRef origin = {0};
        Token token = parser->current;
        origin.line = token.line;
        origin.column = token.column;
        if (xr_parser_match(parser, TK_THIS)) {
            origin.kind = AST_BORROW_ORIGIN_RECEIVER;
        } else if (xr_parser_match(parser, TK_STATIC)) {
            origin.kind = AST_BORROW_ORIGIN_STATIC;
        } else if (xr_parser_match(parser, TK_NAME)) {
            origin.kind = AST_BORROW_ORIGIN_PARAM_NAME;
            char *name = (char *) ast_alloc(parser->compiler_session, (size_t) token.length + 1);
            if (!xr_parser_healthy(parser)) return;
            do { if (!ast_copy(parser->compiler_session, name, token.start, (size_t) token.length)) return; } while (0);
            do { name[token.length] = '\0'; } while (0);
            origin.name = name;
        } else {
            do {
                xr_parser_error_at_current(
                parser, "expected a parameter name, 'this', or 'static' after 'from'");
                if (!xr_parser_healthy(parser)) return;
            } while (0);
            return;
        }
        do {
            XR_PARSE_PUSH(parser, *out_origins, *out_count, capacity, origin);
            if (!xr_parser_healthy(parser)) return;
        } while (0);
    } while (xr_parser_healthy(parser) && xr_parser_match(parser, TK_PIPE));
}
