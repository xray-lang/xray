/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xtype_ref.h - Syntax-level type references for AST nodes
 *
 * XrTypeRef is a lightweight, arena-allocated representation of a type
 * annotation as written in source code.  It captures the syntactic shape
 * (name, generics, nullable, union arms, etc.) without resolving to a
 * runtime XrType*.  Resolution happens in the analyzer via
 * xr_type_ref_resolve().
 *
 * This decouples the parser from the runtime type system: the parser is
 * a pure syntax phase, and the analyzer owns all type resolution.
 */

#ifndef XTYPE_REF_H
#define XTYPE_REF_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "xerror_syntax.h"
#include "../../base/xdefs.h"
#include "../../base/xcompile_state.h"
#include "../../shared/xr_param_mode.h"
#include "../../shared/xr_view_origin.h"
#include "../../shared/xr_exact_scalar_registry.h"

struct XrCompilerSession;
struct AstNode;

/* ========== Kind Enum ========== */

typedef enum {
    /* Primitive keywords */
    XR_TREF_SCALAR, /* exact scalar; scalar_rep is the identity */
    XR_TREF_STRING, /* string                           */
    XR_TREF_BOOL,   /* bool                             */
    XR_TREF_RUNE,   /* char (Unicode scalar value)      */
    XR_TREF_UNIT,   /* unit `()` - the 0-arity tuple    */
    XR_TREF_NULL,   /* null                             */
    XR_TREF_ERROR,  /* compiler-only error recovery      */

    /* Composite */
    XR_TREF_NAMED,       /* user class / enum / interface /
                            prelude name (Array, Json, ...)   */
    XR_TREF_GENERIC,     /* Name<T1, T2, ...>                */
    XR_TREF_OPTIONAL,    /* T?  — children[0] = inner        */
    XR_TREF_UNION,       /* T | U — children[0..n-1]         */
    XR_TREF_FUNCTION,    /* (P1,..) -> R — children[0..n-2] = params,
                            children[n-1] = return type       */
    XR_TREF_TUPLE,       /* (T1, T2, ...) — children[0..n-1] */
    XR_TREF_FIXED_ARRAY, /* [T; N] — fixed_length_expr + children[0] */
    XR_TREF_TYPE_PARAM,  /* generic type parameter (T, U, ...)  */
} XrTypeRefKind;


/* ========== The Type Reference ========== */

typedef struct XrTypeNameSpan {
    int line;
    int column;
    int length;
} XrTypeNameSpan;

typedef struct XrTypeRef {
    uint8_t kind;      /* XrTypeRefKind                    */
    int nchildren; /* number of child type refs        */
    /* Source position of the annotation, 0 when synthesized. Type-level
     * diagnostics are raised long after the AST node that carried the
     * annotation is out of reach, so the position travels with the ref. */
    int line;
    int column;
    uint8_t scalar_rep;                /* XrNativeType scalar representation */
    bool requires_nothrow;             /* FUNCTION: compiler-inferred HOF specialization */
    bool function_rest;               /* FUNCTION: final READ element type */
    bool parameter_escaping;           /* Explicit qualifier on a parameter type occurrence. */
    bool requires_nosuspend;           /* FUNCTION: explicit source type qualifier */
    bool nosuspend_first;              /* FUNCTION: written before the execution bound */
    uint16_t groups;                   /* Parentheses that the source wrote around the type. */
    XrCallableThreadSyntax callable_thread; /* FUNCTION: explicit root execution bound */
    XrThrowsClause throws_clause;      /* FUNCTION: explicit source error clause */
    int fixed_length;                  /* FIXED_ARRAY: literal length if known, 0 otherwise */
    struct AstNode *fixed_length_expr; /* FIXED_ARRAY: source expression for N */
    const char *name;                  /* NAMED / GENERIC: type name
                                          (arena-allocated, NUL-terminated) */
    XrParamMode *function_param_modes; /* FUNCTION: per-param modes       */
    const char **function_param_names; /* FUNCTION: optional source names */
    XrBorrowOriginSyntaxState borrow_origin_syntax;
    AstBorrowOriginRef *borrow_origins;
    int borrow_origin_count;
    struct XrTypeRef **children;       /* child type refs (arena array)   */
    /* Exact final name token, including qualified spellings with whitespace.
     * Synthesized and alias-expanded references have no source token. */
    XrTypeNameSpan name_span;
    /* The alias and its arguments where the source names one and the other
     * fields hold what it stands for; NULL elsewhere. */
    struct XrTypeRef *written;
} XrTypeRef;

/* ========== Arena Constructors ========================================
 *
 * All allocate from the parse arena via the compiler session.  The returned
 * pointers are valid for the lifetime of the current parse.
 * ===================================================================== */

/* Primitives (singletons — safe to share across an arena lifetime) */
XR_FUNC XrTypeRef *xr_tref_i64(struct XrCompilerSession *session);
XR_FUNC XrTypeRef *xr_tref_f64(struct XrCompilerSession *session);
XR_FUNC XrTypeRef *xr_tref_string(struct XrCompilerSession *session);
XR_FUNC XrTypeRef *xr_tref_bool(struct XrCompilerSession *session);
XR_FUNC XrTypeRef *xr_tref_char(struct XrCompilerSession *session);
XR_FUNC XrTypeRef *xr_tref_unit(struct XrCompilerSession *session);
XR_FUNC XrTypeRef *xr_tref_null(struct XrCompilerSession *session);
XR_FUNC XrTypeRef *xr_tref_error(struct XrCompilerSession *session);

/* Exact scalars */
XR_FUNC XrTypeRef *xr_tref_scalar(struct XrCompilerSession *session, uint8_t scalar_rep);

/* Named type (class / enum / prelude name, no generic args) */
XR_FUNC XrTypeRef *xr_tref_named(struct XrCompilerSession *session, const char *name);

/* Generic instance: Name<T1, T2, ...> */
XR_FUNC XrTypeRef *xr_tref_generic(struct XrCompilerSession *session, const char *name,
                                   XrTypeRef **args, int nargs);

/* Optional: T? */
XR_FUNC XrTypeRef *xr_tref_optional(struct XrCompilerSession *session, XrTypeRef *inner);

/* Union: T | U | ... */
XR_FUNC XrTypeRef *xr_tref_union(struct XrCompilerSession *session, XrTypeRef **members, int count);

/* Attach the source position of the annotation this ref was parsed from. */
XR_FUNC void xr_tref_set_source_position(XrTypeRef *tref, int line, int column);

/* Function type: (P1, ...) -> R.
 * |params| has |nparam| entries; |ret| is the return type. */
XR_FUNC XrTypeRef *xr_tref_function(struct XrCompilerSession *session, XrTypeRef **params,
                                    int nparam, XrTypeRef *ret);
XR_FUNC XrTypeRef *xr_tref_function_with_modes(struct XrCompilerSession *session,
                                               XrTypeRef **params, const XrParamMode *param_modes,
                                               int nparam, XrTypeRef *ret);
XR_FUNC XrTypeRef *xr_tref_function_signature(struct XrCompilerSession *session, XrTypeRef **params,
                                              const XrParamMode *param_modes,
                                              const char **param_names, int nparam, XrTypeRef *ret,
                                              XrBorrowOriginSyntaxState borrow_origin_syntax,
                                              const AstBorrowOriginRef *borrow_origins,
                                              int borrow_origin_count);

/* Tuple: (T1, T2, ...) */
XR_FUNC XrTypeRef *xr_tref_tuple(struct XrCompilerSession *session, XrTypeRef **elems, int count);

/* Fixed-length array: [T; N] */
XR_FUNC XrTypeRef *xr_tref_fixed_array(struct XrCompilerSession *session, XrTypeRef *elem,
                                       int length);
XR_FUNC XrTypeRef *xr_tref_fixed_array_expr(struct XrCompilerSession *session, XrTypeRef *elem,
                                            struct AstNode *length_expr, int literal_length);

/* Generic type parameter: T, U, V, ... */
XR_FUNC XrTypeRef *xr_tref_type_param(struct XrCompilerSession *session, const char *name);

/* Copy a temporary type-reference pointer vector into the AST arena. */
XR_FUNC XrTypeRef **xr_tref_array_copy(struct XrCompilerSession *session, XrTypeRef **refs,
                                       int count);

/* ========== Queries ========== */

static inline bool xr_tref_is_nullable(const XrTypeRef *t) {
    return t && t->kind == XR_TREF_OPTIONAL;
}

/* Head name of a NAMED or GENERIC type reference.
 * Returns NULL for any other kind. Useful for the OOP `extends` /
 * `implements` clauses where the analyzer needs the bare interface or
 * class name regardless of whether type arguments were supplied. */
static inline const char *xr_tref_head_name(const XrTypeRef *t) {
    if (!t)
        return NULL;
    if (t->kind == XR_TREF_NAMED || t->kind == XR_TREF_GENERIC)
        return t->name;
    return NULL;
}

/* ========== Debug / Formatting ========== */

/* Return a human-readable string for a type ref (e.g. "Array<i64>").
 * The string is arena-allocated and valid for the current parse. */
XR_FUNC const char *xr_tref_to_string(struct XrCompilerSession *session, const XrTypeRef *t);

/* Where the spelling of a type goes, piece by piece. `length` writes the
 * expression of a fixed array's length; without it such a type shows the
 * literal length, or `?` when the length has to be computed. */
typedef struct XrTypeRefSink {
    void *user;
    void (*text)(void *user, const char *bytes, size_t length);
    void (*length)(void *user, struct AstNode *expression);
    bool as_written;    /* aliases, parentheses and word order as in the source */
} XrTypeRefSink;

/* Write the source spelling of a type. Stops early when the state fails. */
XR_FUNC void xr_compile_tref_write(XrCompileState *state, const XrTypeRef *t, const XrTypeRefSink *sink);

/* Write into a caller buffer using the mandatory shared compile state.
 * Returns the byte count excluding NUL, or -1 with the sticky failure preserved.
 * On failure the buffer may be partially written; only a nonnegative return
 * publishes a complete terminated result. A full buffer truncates as before. */
XR_FUNC int xr_compile_tref_to_string_buf(XrCompileState *state, const XrTypeRef *t,
                                            char *buf, int cap);

#endif  // XTYPE_REF_H
