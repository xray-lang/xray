/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xast_nodes_stmt.h - Statement / control-flow / coroutine AST nodes
 *
 * KEY CONCEPT (P-03):
 *   Topic header for statement-shaped AST node payloads. Pull in only
 *   via xast_nodes.h.
 */

#ifndef XAST_NODES_STMT_H
#define XAST_NODES_STMT_H

#include "xast_nodes_common.h"

#include "../../shared/xr_link_mode.h"

/* ========== Binding Declarations (statement form) ========== */

// Binding declaration payload, shared by var/const AST nodes.
typedef struct VarDeclNode {
    char *name;
    AstNode *initializer;
    bool is_const;
    XrTypeRef *type_annotation;
    XrAttribute **attributes;
    int attr_count;
    uint32_t symbol_id; /* unique ID from analyzer; 0 = unresolved */
} VarDeclNode;

// Destructure declaration node
typedef struct DestructureDeclNode {
    XrDestructurePattern *pattern;
    AstNode *initializer;
    bool is_const;
} DestructureDeclNode;

/* ========== Control Flow ========== */

typedef struct IfStmtNode {
    AstNode *condition;
    AstNode *then_branch;
    AstNode *else_branch;
} IfStmtNode;

typedef struct WhileStmtNode {
    char *label;
    AstNode *condition;
    AstNode *body;
} WhileStmtNode;

typedef struct ForStmtNode {
    char *label;
    AstNode *initializer;
    AstNode *condition;
    AstNode *increment;
    AstNode *body;
} ForStmtNode;

/* Compiler-known domains that use for-in syntax without implementing the
 * user-visible Iterable protocol.  The analyzer is the only producer of a
 * non-default value; lowering must not rediscover the domain from syntax. */
typedef enum XrForInDomainKind {
    XR_FOR_IN_DOMAIN_DEFAULT = 0,
    XR_FOR_IN_DOMAIN_UNIT_ENUM_VALUES = 1,
    XR_FOR_IN_DOMAIN_ENUM_VARIANTS = 2,
    XR_FOR_IN_DOMAIN_ENUM_PAYLOADS = 3,
} XrForInDomainKind;

typedef struct ForInStmtNode {
    char *label;
    XrNameSpan keyword_span;
    char *item_name;
    char *value_name;
    bool is_keyvalue;
    bool is_tuple_head; /* Preserve source syntax; not a mutable binding rewrite. */
    XrTypeRef *item_type;
    AstNode *collection;
    AstNode *body;
    uint32_t item_symbol_id;     /* symbol ID for iteration key/item variable */
    uint32_t value_symbol_id;    /* symbol ID for iteration value variable (key-value loops) */
    uint32_t enum_symbol_id;     /* concrete enum declaration selected by the analyzer */
    uint32_t enum_variant_count; /* declaration-order domain cardinality */
    uint8_t domain_kind;         /* XrForInDomainKind */
} ForInStmtNode;

typedef struct BreakStmtNode {
    char *label;
} BreakStmtNode;
typedef struct ContinueStmtNode {
    char *label;
} ContinueStmtNode;

/* ========== Exception Handling ========== */

// A single catch clause: catch (e), catch (e: NetErr), catch (NetErr.Timeout),
// or a variant with destructured payload such as catch (DbErr.Failed { query }).
typedef struct XrCatchClause {
    char *var_name;
    int var_line;      // Line of catch variable (1-indexed)
    int var_column;    // Column of catch variable (1-indexed)
    XrTypeRef *type;   // Binding type filter, or the analyzer's simple pattern-head hint
    AstNode *pattern;  // Enum variant pattern header; NULL for binding headers
    AstNode *body;
    uint32_t symbol_id;  // Analyzer-assigned unique ID; 0 = unresolved
    bool forbidden_header;  // Keep the offending token location for the Checked diagnostic.
} XrCatchClause;

typedef struct TryCatchNode {
    AstNode *try_body;
    XrCatchClause **catch_clauses;  // Array of catch clauses (top-down order)
    int catch_count;                // Number of catch clauses (>= 1)
} TryCatchNode;

typedef struct ThrowStmtNode {
    AstNode *expression;
} ThrowStmtNode;

/* ========== Return ========== */

typedef struct ReturnStmtNode {
    AstNode **values;
    int value_count;
} ReturnStmtNode;

/* ========== Match ========== */

typedef struct MatchExprNode {
    AstNode *expr;
    AstNode **arms;
    int arm_count;
} MatchExprNode;

typedef struct MatchArmNode {
    AstNode *pattern;
    AstNode *guard;
    AstNode *body;
} MatchArmNode;

typedef struct PatternLiteralNode {
    AstNode *value;
} PatternLiteralNode;

typedef struct PatternRangeNode {
    AstNode *start;
    AstNode *end;
    bool inclusive_end;
} PatternRangeNode;

typedef struct PatternWildcardNode {
    int placeholder;
} PatternWildcardNode;

typedef struct PatternMultiNode {
    AstNode **patterns;
    int count;
} PatternMultiNode;

/* Positional tuple pattern: `(p0, p1, ...)`.
 * Each sub-pattern is itself a regular AST_PATTERN_* node, so tuple
 * patterns nest naturally and may contain wildcards, bindings (a bare
 * AST_VARIABLE wrapped in AST_PATTERN_LITERAL) or further tuples. The
 * arity is fixed at parse time and validated against the scrutinee's
 * static tuple type by the analyzer. */
typedef struct PatternTupleNode {
    AstNode **patterns;
    int count;
} PatternTupleNode;

/* Named ADT variant destructure. Field names and patterns retain source order;
 * the analyzer resolves every field to its declaration slot. */
// Array match pattern: `[a, b, ..rest]`. patterns[i] are positional element
// sub-patterns. has_rest enables a trailing rest binding capturing the tail as a
// new array; rest_name is the binding (NULL for a bare `..` that drops the tail).
typedef struct PatternArrayNode {
    AstNode **patterns;
    int count;
    bool has_rest;
    char *rest_name;
    uint32_t rest_symbol_id;  // analyzer-assigned id for the rest binding (0 if none)
    AstNode *rest_binding;  // Exact parser-owned declaration token, absent for a discarded tail.
} PatternArrayNode;

typedef struct PatternAdtNode {
    AstNode *variant;
    char **field_names;
    XrNameSpan *field_name_spans;
    AstNode **patterns;
    int count;
} PatternAdtNode;

/* Type pattern: `is T` or `is T name`.
 * type is the static type to test against; binding_name is the optional
 * narrowed binding (NULL when absent). symbol_id is assigned by the
 * analyzer when binding_name is non-NULL. */
typedef struct PatternTypeNode {
    XrTypeRef *type;
    const char *binding_name;
    uint32_t symbol_id;
} PatternTypeNode;

/* ========== Coroutine / Concurrency ==========
 *
 * Supports:
 *   go fn()                       - start coroutine
 *   go(name: "xxx") fn()          - coroutine with name
 *   linked go fn()                - bidirectional error propagation
 */
typedef enum SpawnExprKind {
    XR_SPAWN_COROUTINE = 0,
    XR_SPAWN_THREAD = 1,
} SpawnExprKind;

typedef struct GoExprNode {
    AstNode *expr;       // Expression to execute (function call or closure)
    const char *name;    // Coroutine name (optional, for debugging)
    uint8_t link_mode;   // XR_LINK_NONE / XR_LINK_LINKED
    uint8_t spawn_kind;  // SpawnExprKind; sys.Thread.spawn reuses go capture rules
    bool explicit_discard; // Statement spelled `_ = go f()`.
    bool main_domain;   // Contextual option `go(main)`.
    bool background;    // Contextual option `go(background)`.
    bool pinned;        // Contextual option `go(pinned)`.
} GoExprNode;

typedef struct AwaitExprNode {
    AstNode *expr;
    AstNode *timeout;
    AstNode *into;
    bool is_any;
    bool is_all;
    bool is_any_success;
} AwaitExprNode;

typedef struct ChannelNewNode {
    AstNode *buffer_size;
} ChannelNewNode;

typedef enum XrSelectArmKind {
    XR_SELECT_RECV,
    XR_SELECT_SEND,
    XR_SELECT_CLOSED,
    XR_SELECT_DEFAULT,
    XR_SELECT_TIMEOUT
} XrSelectArmKind;

typedef struct SelectCaseNode {
    char *var_name;
    AstNode *channel;
    AstNode *value;
    AstNode *body;
    XrSelectArmKind kind;
    uint32_t var_symbol_id; /* symbol ID for recv variable; 0 = unresolved */
} SelectCaseNode;

typedef struct SelectStmtNode {
    AstNode **cases;
    int case_count;
} SelectStmtNode;

// yield statement:
//   `yield expr`     — generator value production (the enclosing function is a
//                      generator returning Iterator<T>).
//   value == NULL is invalid at parse time (bare `yield` is rejected; use
//   `Coro.yield()` for cooperative scheduling).
typedef struct YieldStmtNode {
    AstNode *value;
} YieldStmtNode;

typedef struct DeferStmtNode {
    AstNode *body;
} DeferStmtNode;

/* Value one is the retired linked mode and must never alias isolated. */
typedef enum XrSourceScopeMode {
    XR_SOURCE_SCOPE_NORMAL = 0, XR_SOURCE_SCOPE_ISOLATED = 2
} XrSourceScopeMode;
/* A NULL key marks a `...value` entry that spreads a context snapshot. */
typedef struct ProvideBinding {
    AstNode *key, *value;
} ProvideBinding;

typedef struct ProvideBlockNode {
    ProvideBinding *bindings;
    int count;
    AstNode *body;
} ProvideBlockNode;

typedef struct ScopeBlockNode {
    AstNode *body;
    uint8_t scope_mode;  // XrSourceScopeMode; no execution permission is encoded here.
} ScopeBlockNode;

// move expression: move var (explicit ownership transfer)
typedef struct MoveExprNode {
    AstNode *expr;  // must be a variable reference
    /* Ownership-evidence snapshot, filled by the analyzer when this consume
     * verifies. A binding may be rebound and moved again, so per-binding
     * evidence is generational; the snapshot pins the generation this node
     * consumed for the lowering that follows. Plain scalars keep this header
     * free of analyzer types. */
    uint32_t move_evidence_id;
    uint32_t move_root_id;
    uint32_t move_source_symbol_id;
    uint32_t move_storage_plan_id;
    uint32_t move_evidence_bits;
    uint8_t move_capability;
    uint8_t move_storage_domain;
} MoveExprNode;

// unsafe expression: unsafe { expr }
// Semantically transparent (value/type = operand); the wrapper exists so
// the analyzer can permit otherwise-restricted operations (extern calls,
// raw-pointer dereference) only inside its dynamic extent.
typedef struct UnsafeExprNode {
    AstNode *operand;
} UnsafeExprNode;

// cancelled() expression
typedef struct CancelledExprNode {
    int placeholder;
} CancelledExprNode;

#endif  // XAST_NODES_STMT_H
