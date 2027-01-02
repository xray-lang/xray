/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xast_nodes_expr.h - Expression AST nodes
 *
 * KEY CONCEPT (P-03):
 *   Topic header for expression-shaped AST node payloads. Pull in only
 *   via xast_nodes.h.
 */

#ifndef XAST_NODES_EXPR_H
#define XAST_NODES_EXPR_H

#include "xast_nodes_common.h"
#include "../../shared/xr_param_mode.h"

/* ========== Variable / Assignment ========== */

// Variable reference node
typedef struct TryExprNode {
    AstNode *operand;
    XrTryMode mode;
} TryExprNode;

typedef struct VariableNode {
    char *name;
    XrNameSpan access_marker_span;
    uint32_t symbol_id; /* unique ID from analyzer scope resolution; 0 = unresolved */
} VariableNode;

// Assignment node
typedef struct AssignmentNode {
    char *name;
    AstNode *value;
    uint32_t symbol_id; /* resolved target variable ID; 0 = unresolved */
} AssignmentNode;

// Compound assignment node: `name op= value`, `object.name op= value` or
// `object[index] op= value`, which has no name.
typedef struct CompoundAssignmentNode {
    char *name;
    XrNameSpan name_span, operator_span;
    XrTokenType op;
    AstNode *value;
    AstNode *object;
    AstNode *index;
    uint32_t symbol_id; /* resolved target variable ID; 0 = unresolved */
} CompoundAssignmentNode;

// Increment/decrement node
typedef struct IncDecNode {
    char *name;
    uint32_t symbol_id; /* resolved target variable ID; 0 = unresolved */
} IncDecNode;

// Destructure assignment node
typedef struct DestructureAssignNode {
    XrDestructurePattern *pattern;
    AstNode *value;
} DestructureAssignNode;

/* ========== Calls & Type-Discriminating Exprs ========== */

// Function call node — supports generic call syntax: foo<int, string>(arg1, arg2)
typedef struct CallExprNode {
    AstNode *callee;
    AstNode **arguments;
    XrCallArgAccess *arg_accesses;
    XrCallArgLabel *arg_labels;
    int arg_count;
    int supplied_arg_count;
    int default_arg_count;
    int default_arg_param_count;
    int required_arg_count;
    XrTypeRef **type_args;
    int type_arg_count;
    uint32_t semantic_type_id;
    XrTypeRef **semantic_type_args;
    int semantic_type_arg_count;
} CallExprNode;

typedef struct FunctionRefNode {
    AstNode *callee;
    XrTypeRef **type_args;
    int type_arg_count;
} FunctionRefNode;

// is expression node (runtime type check)
typedef struct IsExprNode {
    AstNode *expr;
    XrTypeRef *type;
} IsExprNode;

typedef struct AsExprNode {
    AstNode *expr;
    XrTypeRef *type;
    bool is_safe;  // true = safe cast (returns null on failure)
} AsExprNode;

typedef struct ComptimeExprNode {
    AstNode *expr;
} ComptimeExprNode;

/* ========== Aggregate / Indexed Exprs ========== */

// Array literal node
typedef struct ArrayLiteralNode {
    AstNode **elements;
    XrExpressionSpan *element_spans;
    int count;
    AstNode *repeat_value;
    AstNode *repeat_count;
    bool is_repeat;
} ArrayLiteralNode;

// Tuple literal node — `()`, `(x,)`, `(a, b, ...)`.
// Distinct from ArrayLiteral: tuples are heterogeneous, fixed-arity,
// and indexed by compile-time integers.
//
// Elements may include AST_SPREAD_EXPR nodes — `(...t, x)` splices the
// tuple `t` into the literal at compile time. The arity of every spread
// source must be statically known; the analyzer expands the per-element
// types and the lowerer emits one TUPLE_GET per spliced slot.
typedef struct TupleLiteralNode {
    AstNode **elements;
    int count;
} TupleLiteralNode;

// Spread element: `...expr`. Only valid as a child of a tuple literal
// or as an argument inside a call expression. The wrapped expression
// must evaluate to a tuple of known arity; that arity is spliced into
// the surrounding literal / argument list at static-analysis time.
typedef struct SpreadExprNode {
    AstNode *expr;
} SpreadExprNode;

// Index access / set / slice
typedef struct IndexGetNode {
    AstNode *array;
    AstNode *index;
} IndexGetNode;

typedef struct IndexSetNode {
    AstNode *array;
    AstNode *index;
    AstNode *value;
} IndexSetNode;

typedef struct SliceExprNode {
    AstNode *source;
    AstNode *start;
    AstNode *end;
} SliceExprNode;

// Member access
typedef struct MemberAccessNode {
    AstNode *object;
    char *name;
    XrNameSpan name_span;
} MemberAccessNode;

typedef struct MemberSetNode {
    AstNode *object;
    char *member;
    XrNameSpan name_span;
    AstNode *value;
} MemberSetNode;

// Template string node
typedef struct TemplateStringNode {
    AstNode **parts;
    int part_count;
    XrLiteralEscapeMode escape_mode;
    XrLiteralSourceForm source_form;
} TemplateStringNode;

typedef struct XrMapLiteralEntrySpan {
    XrNameSpan key, value,value_end;
} XrMapLiteralEntrySpan;

/* A NULL key marks a spread entry whose value is AST_SPREAD_EXPR. */
typedef struct MapLiteralNode {
    AstNode **keys;
    AstNode **values;
    XrMapLiteralEntrySpan *entry_spans;
    int count;
} MapLiteralNode;

// Struct literal node: Point{x: 1.0, y: 2.0} or pkg.Pair<int, string>{first: 1}
typedef struct StructLiteralNode {
    /* The syntactic nominal path is the only source-resolution authority.
     * struct_name is its
     * terminal spelling and may be replaced with a private
     * monomorphized import before the
     * second analysis pass. */
    struct AstNode *type_path;
    char *struct_name;
    char **field_names;
    XrNameSpan *field_name_spans;
    AstNode **field_values;
    int field_count;
    XrTypeRef **type_args;  // Generic type arguments (for monomorphization)
    int type_arg_count;
} StructLiteralNode;

/* Named payload enum construction. Field names and values retain source order;
 * the analyzer owns the declaration-slot permutation. */
typedef struct EnumConstructNode {
    AstNode *variant_path;
    char **field_names;
    XrNameSpan *field_name_spans;
    AstNode **field_values;
    int field_count;
} EnumConstructNode;

/* ========== Other Operators ========== */

// Ternary expression node
typedef struct TernaryNode {
    AstNode *condition;
    AstNode *true_expr;
    AstNode *false_expr;
} TernaryNode;

// Optional chain node
typedef struct OptionalChainNode {
    AstNode *object;
    char *name;
    XrNameSpan name_span;
    AstNode *index;
    int chain_type;
    /* True for a link the programmer wrote with a plain `.` / `[` / `(` that
     * continues an optional chain (`a?.b.c` — spec §3.6). Such a link only
     * short-circuits on a null prefix: its own member must be non-null, which
     * the analyzer enforces. */
    bool implicit_link;
    /* Analysis result: this link's own member/element type is nullable, i.e.
     * the link can produce null for a reason other than the chain's
     * short-circuit. The next implicit link uses it to demand a `?.`. */
    bool value_nullable;
} OptionalChainNode;

// Range expression node
typedef struct RangeNode {
    AstNode *start;
    AstNode *end;
    bool inclusive_end;
} RangeNode;

#endif  // XAST_NODES_EXPR_H
