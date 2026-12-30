/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcompile_type_format.c - Bounded syntax-type formatting
 */
#include "xtype_ref.h"
#include "xast.h"
#include "../../base/xchecks.h"

typedef struct TypeWriter {
    XrCompileState *state;
    const XrTypeRefSink *sink;
} TypeWriter;

static void put_type(const TypeWriter *w, const XrTypeRef *t);
static void put_base(const TypeWriter *w, const XrTypeRef *t);

static bool healthy(const TypeWriter *w) {
    return xr_compile_state_status(w->state) == XR_COMPILE_RESOURCE_OK;
}

static void put(const TypeWriter *w, const char *text) {
    if (!text) return;
    size_t length = 0;
    while (text[length]) ++length;
    w->sink->text(w->sink->user, text, length);
}

static void put_types(const TypeWriter *w, XrTypeRef *const *types, int count) {
    for (int i = 0; i < count && healthy(w); ++i) {
        if (i > 0) put(w, ", ");
        put_type(w, types[i]);
    }
}

/* A type whose place needs parentheses, unless the source brings its own. */
static void put_grouped(const TypeWriter *w, const XrTypeRef *t, bool grouped) {
    if (t && w->sink->as_written && (t->groups || t->written)) grouped = false;
    if (grouped) put(w, "(");
    put_type(w, t);
    if (grouped) put(w, ")");
}

/* Without parentheses the result type of a function takes the rest of the union. */
static void put_union(const TypeWriter *w, XrTypeRef *const *types, int count) {
    for (int i = 0; i < count && healthy(w); ++i) {
        if (i > 0) put(w, " | ");
        put_grouped(w, types[i], types[i] && types[i]->kind == XR_TREF_FUNCTION);
    }
}

static void put_borrow_origins(const TypeWriter *w, const XrTypeRef *t) {
    if (t->borrow_origin_syntax != XR_BORROW_ORIGIN_EXPLICIT_SET || t->borrow_origin_count <= 0) return;
    put(w, " from ");
    for (int i = 0; i < t->borrow_origin_count; ++i) {
        const AstBorrowOriginRef *origin = &t->borrow_origins[i];
        if (i > 0) put(w, " | ");
        if (origin->kind == AST_BORROW_ORIGIN_RECEIVER) put(w, "this");
        else if (origin->kind == AST_BORROW_ORIGIN_STATIC) put(w, "static");
        else put(w, origin->name ? origin->name : "<error>");
    }
}

static void put_function(const TypeWriter *w, const XrTypeRef *t) {
    bool nosuspend_first = w->sink->as_written && t->nosuspend_first;
    if (t->parameter_escaping) put(w, "escaping ");
    if (nosuspend_first) put(w, "nosuspend ");
    if (t->callable_thread == XR_CALLABLE_THREAD_MAIN) put(w, "main ");
    if (t->callable_thread == XR_CALLABLE_THREAD_SENDABLE) put(w, "sendable ");
    if (t->callable_thread == XR_CALLABLE_THREAD_PINNED) put(w, "pinned ");
    if (t->requires_nosuspend && !nosuspend_first) put(w, "nosuspend ");
    put(w, "fn(");
    int count = t->nchildren > 0 ? t->nchildren - 1 : 0;
    for (int i = 0; i < count && healthy(w); ++i) {
        XrParamMode mode = t->function_param_modes ? t->function_param_modes[i] : XR_PARAM_READ;
        if (i > 0) put(w, ", ");
        if (t->function_param_names && t->function_param_names[i]) {
            put(w, t->function_param_names[i]);
            put(w, ": ");
        }
        if (mode != XR_PARAM_READ) {
            put(w, xr_param_mode_label(mode));
            put(w, " ");
        }
        if (t->function_rest && i + 1 == count) put(w, "...");
        put_type(w, t->children[i]);
    }
    put(w, ")");
    if (t->throws_clause.type) {
        put(w, " throws(");
        put_type(w, t->throws_clause.type);
        put(w, ")");
    }
    /* A unit return is spelled by omission: `fn(A)`, not `fn(A) -> ()`. */
    const XrTypeRef *result = t->nchildren > 0 ? t->children[t->nchildren - 1] : NULL;
    if (!result || result->kind == XR_TREF_UNIT) return;
    put(w, " -> ");
    put_type(w, result);
    put_borrow_origins(w, t);
}

static void put_fixed_array(const TypeWriter *w, const XrTypeRef *t) {
    put(w, "[");
    if (t->nchildren > 0) put_type(w, t->children[0]);
    else put(w, "unknown");
    put(w, "; ");
    if (t->fixed_length_expr && w->sink->length) {
        w->sink->length(w->sink->user, t->fixed_length_expr);
    } else if (t->fixed_length > 0) {
        char digits[16];
        size_t at = sizeof(digits);
        for (unsigned length = (unsigned) t->fixed_length; length; length /= 10)
            digits[--at] = (char) ('0' + length % 10);
        w->sink->text(w->sink->user, digits + at, sizeof(digits) - at);
    } else {
        put(w, "?");
    }
    put(w, "]");
}

static void put_type(const TypeWriter *w, const XrTypeRef *t) {
    if (!healthy(w)) return;
    if (!t) {
        put(w, "?");
        return;
    }
    int groups = w->sink->as_written ? t->groups : 0;
    for (int i = 0; i < groups; ++i) put(w, "(");
    put_base(w, w->sink->as_written && t->written ? t->written : t);
    for (int i = 0; i < groups; ++i) put(w, ")");
}

static void put_base(const TypeWriter *w, const XrTypeRef *t) {
    switch ((XrTypeRefKind) t->kind) {
        case XR_TREF_SCALAR: {
            const char *name = xr_scalar_rep_name(t->scalar_rep);
            put(w, name ? name : "<scalar?>");
            break;
        }
        case XR_TREF_STRING: put(w, "string"); break;
        case XR_TREF_BOOL: put(w, "bool"); break;
        case XR_TREF_RUNE: put(w, "rune"); break;
        case XR_TREF_UNIT: put(w, "()"); break;
        case XR_TREF_NULL: put(w, "null"); break;
        case XR_TREF_ERROR: put(w, "<error>"); break;
        case XR_TREF_NAMED:
        case XR_TREF_TYPE_PARAM: put(w, t->name ? t->name : "?"); break;
        case XR_TREF_GENERIC:
            put(w, t->name ? t->name : "?");
            put(w, "<");
            put_types(w, t->children, t->nchildren);
            put(w, ">");
            break;
        case XR_TREF_OPTIONAL: {
            const XrTypeRef *inner = t->children[0];
            put_grouped(w, inner, inner && (inner->kind == XR_TREF_FUNCTION || inner->kind == XR_TREF_UNION));
            put(w, "?");
            break;
        }
        case XR_TREF_UNION: put_union(w, t->children, t->nchildren); break;
        case XR_TREF_FUNCTION: put_function(w, t); break;
        case XR_TREF_TUPLE:
            put(w, "(");
            put_types(w, t->children, t->nchildren);
            /* `(T)` only groups; one element needs its comma. */
            put(w, t->nchildren == 1 ? ",)" : ")");
            break;
        case XR_TREF_FIXED_ARRAY: put_fixed_array(w, t); break;
    }
}

XR_FUNC void xr_compile_tref_write(XrCompileState *state, const XrTypeRef *t, const XrTypeRefSink *sink) {
    XR_DCHECK(sink && sink->text, "xr_compile_tref_write: missing sink");
    TypeWriter writer = {state, sink};
    put_type(&writer, t);
}

typedef struct TextBuffer {
    char *bytes;
    int length, capacity;
} TextBuffer;

static void buffer_text(void *user, const char *bytes, size_t length) {
    TextBuffer *buffer = user;
    for (size_t i = 0; i < length && buffer->length < buffer->capacity - 1; ++i)
        buffer->bytes[buffer->length++] = bytes[i];
}

XR_FUNC int xr_compile_tref_to_string_buf(XrCompileState *state, const XrTypeRef *t,
                                            char *buf, int cap) {
    if (xr_compile_state_status(state) != XR_COMPILE_RESOURCE_OK) return -1;
    if (!buf || cap <= 0) {
        xr_compile_state_fail(state, XR_COMPILE_RESOURCE_BAD_ARGUMENT);
        return -1;
    }
    TextBuffer buffer = {buf, 0, cap};
    xr_compile_tref_write(state, t, &(XrTypeRefSink) {.user = &buffer, .text = buffer_text});
    buf[buffer.length] = '\0';
    return buffer.length;
}
