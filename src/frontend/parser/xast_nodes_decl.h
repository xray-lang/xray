/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xast_nodes_decl.h - Declaration / OOP / module-system AST nodes
 *
 * KEY CONCEPT (P-03):
 *   Topic header for declaration-shaped AST node payloads. Pull in only
 *   via xast_nodes.h.
 */

#ifndef XAST_NODES_DECL_H
#define XAST_NODES_DECL_H

#include "xast_nodes_common.h"
#include "../../shared/xr_param_mode.h"
#include "../../shared/xr_view_origin.h"

/* ========== Generic / Function Param Helpers ========== */

// Generic type parameter (for <T: Constraint1 & Constraint2> syntax)
typedef struct XrGenericParam {
    char *name;               // Type parameter name: T, U, K, V
    XrTypeRef **constraints;  // Constraint types joined by '&' (NULL if none)
    int constraint_count;     // Number of constraints (0 if unconstrained)
    int where_count;          // How many of them, at the end, a `where` clause added
} XrGenericParam;

/* The `where` clause of a declaration as it was written. Its constraints are
 * also in the parameters that it names, and only those are checked. */
typedef struct XrWhereClause {
    XrGenericParam **items;
    int count;
} XrWhereClause;

// Function parameter node — each parameter has its own position info for LSP.
typedef struct XrParamNode {
    char *name;                     // Parameter name
    int line;                       // Line number (1-indexed)
    int column;                     // Column number (1-indexed, for LSP)
    XrParamMode passing_mode;       // read / ref / move parameter contract
    XrNameSpan mode_span;           // Exact explicit mode token; zero for READ
    XrTypeRef *type;                // Type annotation (can be NULL)
    AstNode *default_value;         // Default value expression (can be NULL)
    XrDestructurePattern *pattern;  // Destructure pattern (can be NULL)
    XrDestructurePattern *written_pattern; // The pattern once the body declares its names
    bool is_rest;                   // Is this a rest parameter (...args)?
    bool type_from_default;         // The source has no annotation; `type` is that of the default
    uint32_t symbol_id;             // Unique ID from analyzer; 0 = unresolved
} XrParamNode;

/* ========== Function Declarations ========== */

/* A written modifier carries its own location, separate from the declaration name. */
typedef struct XrFunctionModifierSyntax {
    XrNameSpan span;
} XrFunctionModifierSyntax;

/* Modifiers directly before 'fn', in their one accepted order. A zero span
 * line means the modifier is absent. Declarations point to this record and
 * hold NULL when nothing is written, so a rare modifier does not enlarge
 * every syntax node. */
typedef struct XrFunctionModifiers {
    XrFunctionModifierSyntax unsafe;
    XrFunctionModifierSyntax suspend; /* a method whose callers must expect a wait */
    XrFunctionModifierSyntax thread; /* 'main' or 'pinned' */
    bool is_main;                    /* which of the two */
} XrFunctionModifiers;

static inline bool xr_function_is_unsafe(const XrFunctionModifiers *modifiers) {
    return modifiers && modifiers->unsafe.span.line;
}
static inline bool xr_function_is_suspend(const XrFunctionModifiers *modifiers) {
    return modifiers && modifiers->suspend.span.line;
}
static inline bool xr_function_is_main(const XrFunctionModifiers *modifiers) {
    return modifiers && modifiers->thread.span.line && modifiers->is_main;
}
static inline bool xr_function_is_pinned(const XrFunctionModifiers *modifiers) {
    return modifiers && modifiers->thread.span.line && !modifiers->is_main;
}

typedef struct FunctionDeclNode {
    char *name;
    XrParamNode **params;
    int param_count;
    int required_count;  // Number of required params (without defaults)
    XrTypeRef *return_type;
    XrBorrowOriginSyntaxState borrow_origin_syntax;
    AstBorrowOriginRef *borrow_origins;
    int borrow_origin_count;
    AstNode *body;
    bool is_generator;
    bool is_extern;          // bodyless declaration: an extern "C" block member, or a native one
    const XrAttribute *native;  // @native attribute of a library function implemented in C
    const char *extern_abi;  // dedicated ABI metadata; never an attribute
    uint32_t extern_flags;
    XrWordOrder extern_order;  // the qualifiers of extern_flags as they were written
    bool shares_extern_block;  // the block also holds the function before this one
    XrAttribute **attributes;
    int attr_count;
    XrGenericParam **type_params;
    int type_param_count;
    XrWhereClause where;
    uint32_t symbol_id;        // Unique ID from analyzer; 0 = unresolved / anonymous
    XrThrowsClause throws_clause;
    const XrFunctionModifiers *modifiers;
} FunctionDeclNode;

/* ========== OOP: class / struct / interface / methods ========== */

typedef struct ClassDeclNode {
    char *name;
    char *super_name;
    char *super_module;      // Parent class module (extends module.Class)
    XrNameSpan super_span;      // Start of the written superclass
    XrNameSpan super_name_span; // Its last name
    XrTypeRef **interfaces;  // Implemented interfaces (e.g. Iterable<int>, Comparable)
    int interface_count;
    AstNode **fields;
    int field_count;
    AstNode **methods;
    int method_count;
    bool is_open;              // Other files may extend this exported class
    bool is_packed;            // struct-only: `packed struct`
    bool is_move_only;         // struct-only: `move struct`
    uint32_t explicit_align;   // struct-only: `struct S align(N)`, 0 = natural
    XrAttribute **attributes;  // Declaration attributes
    int attr_count;
    XrGenericParam **type_params;  // Generic type parameters
    int type_param_count;
    XrWhereClause where;
    uint32_t symbol_id;  // Unique ID from analyzer; 0 = unresolved
    /* Monomorphization metadata (set by xa_mono_graph_pass) */
    bool is_monomorphized;             // true for cloned generic instances (e.g. Box$i64)
    bool is_generic_skeleton;          // true for original generic decl kept as skeleton
    bool mono_types_rewritten;         // mono pass rewrote a member type annotation
                                       // (Box<int> -> Box$i64); the class info collected
                                       // before the mono pass is stale and must be
                                       // re-collected by the post-mono analysis pass
    char *generic_origin_name;         // Original generic class name (e.g. "Box"), NULL if not mono
    char *display_name;                // User-visible name without mangling suffix
    const char **mono_type_arg_names;  // Concrete type display names (e.g. ["i64","string"]), NULL
                                       // if not mono
    int mono_type_arg_count;           // Element count of mono_type_arg_names
} ClassDeclNode;

// Method signature inside an interface body. Supports generic methods with
// their own constraints: `wrap<T: Hashable>(x: T) -> int`.
typedef struct InterfaceMethodNode {
    char *name;
    XrParamNode **params;
    int param_count;
    XrTypeRef *return_type;
    XrThrowsClause throws_clause;
    XrBorrowOriginSyntaxState borrow_origin_syntax;
    AstBorrowOriginRef *borrow_origins;
    int borrow_origin_count;
    XrAttribute **attributes;
    int attr_count;
    XrGenericParam **type_params;  // Method-local generic type parameters (with constraints)
    int type_param_count;
    XrWhereClause where;
    XrNameSpan receiver_mode_span;
    XrParamMode receiver_mode;  // read or ref
    const XrFunctionModifiers *modifiers;
} InterfaceMethodNode;

// Property signature inside an interface body, e.g. `length: int` or
// `const fd: int`. The `is_readonly` flag is set when the declaration is
// prefixed with `const`, mirroring object-type field syntax.
typedef struct InterfacePropertyNode {
    char *name;
    XrTypeRef *prop_type;
    bool is_readonly;
} InterfacePropertyNode;

typedef struct InterfaceDeclNode {
    char *name;
    XrTypeRef **extends;  // Parent interfaces (e.g. Pair<K, V>)
    int extends_count;
    AstNode **methods;  // AST_INTERFACE_METHOD nodes
    int method_count;
    AstNode **properties;  // AST_INTERFACE_PROPERTY nodes
    int property_count;
    XrGenericParam **type_params;  // Generic type parameters (e.g. `interface Iterable<T>`)
    int type_param_count;
    XrWhereClause where;
    uint32_t symbol_id;  // Analyzer-assigned exact declaration ID
} InterfaceDeclNode;

typedef struct FieldDeclNode {
    char *name;
    XrTypeRef *field_type;
    bool is_private;
    bool is_protected;
    bool is_static;
    bool is_const;     // immutable field (assignable only in the constructor)
    bool is_flexible;  // extern-layout unsized tail: `name: flex T`
    // `weak parent: Node?` — the slot does not keep its target alive. A
    // STORAGE modifier, not a type: it says how this slot holds the value, so
    // there is no Weak<T> in the type table and no second unwrap at the use
    // site. The only mechanism that breaks a reference cycle (spec 16.8).
    bool is_weak;
    // `unsafe value: T` in a Sendable class: the field changes while tasks share
    // the object, and the class itself keeps every two uses apart.
    bool is_unsafe;
    AstNode *initializer;
} FieldDeclNode;

/* Operators share a static method's parameters, conditions and body. Their
 * symbol occupies the name span, but is never an identifier in the source. */
typedef enum XrOperatorDecl {
    XR_OPERATOR_NONE,
    XR_OPERATOR_EQUAL,
    XR_OPERATOR_LESS
} XrOperatorDecl;

// Method declaration node
// Supports generic methods: add<T: Hashable>(item: T): void { ... }
// This is the largest AstNode payload. Group fields by alignment to reduce padding in every node.
typedef struct MethodDeclNode {
    char *name;
    XrParamNode **params;
    XrTypeRef *return_type;
    XrThrowsClause throws_clause;
    AstBorrowOriginRef *borrow_origins;
    AstNode *body;
    XrAttribute **attributes;
    AstNode **base_args;
    XrGenericParam **type_params;  // Method-local generic type parameters (with constraints)
    XrGenericParam **conditions;  // Declaration-owned requirements on enclosing or own parameters
    const XrFunctionModifiers *modifiers;
    XrNameSpan receiver_mode_span;
    XrParamMode receiver_mode;
    XrBorrowOriginSyntaxState borrow_origin_syntax;
    int param_count;
    int required_count;
    int borrow_origin_count;
    int attr_count;
    int base_arg_count;
    int type_param_count;
    int condition_count;
    bool is_constructor;
    bool is_override;
    bool is_static;
    bool is_private;
    bool is_protected;
    bool is_getter;
    bool is_setter;
    bool is_static_constructor;
    bool is_variadic;
    uint8_t operator_kind;  // XrOperatorDecl, kept in the method's tail padding
} MethodDeclNode;

// new expression node
//   new ClassName()           - module_name = NULL
//   new module.ClassName()    - module_name = "module"
//   new Box<int>(42)          - generic type arguments
typedef struct NewExprNode {
    char *module_name;
    char *class_name;
    /* Analyzer-resolved nominal declaration identity.  Lowering must not
     * rediscover a class/struct by spelling after leaving the source scope. */
    uint32_t class_symbol_id;
    AstNode **arguments;
    XrCallArgAccess *arg_accesses;
    XrCallArgLabel *arg_labels;
    int arg_count;
    XrTypeRef **type_args;
    int type_arg_count;
    /* Parser-confirmed generic type namespace (`Result<int>.variants`).
     * This stays distinct from zero-argument construction (`Result<int>()`). */
    bool is_type_namespace;
} NewExprNode;

typedef struct ThisExprNode {
    XrNameSpan access_marker_span;
} ThisExprNode;

typedef struct SuperCallNode {
    char *method_name;
    XrNameSpan name_span;
    AstNode **arguments;
    XrCallArgAccess *arg_accesses;
    XrCallArgLabel *arg_labels;
    int arg_count;
} SuperCallNode;

/* ========== Type Alias ========== */

typedef struct TypeAliasNode {
    char *name;
    uint32_t symbol_id; /* Analyzer-assigned unique ID */
    XrGenericParam **type_params;
    int type_param_count;
    char **field_names;
    XrTypeRef **field_types;
    int field_count;
    // Parser stores the fully-resolved RHS type here so the analyzer
    // can pick it up without re-resolving. May be NULL when the alias
    // body is anonymous-object only (in which case field_names /
    // field_types describe the shape).
    XrTypeRef *resolved_type;
} TypeAliasNode;

/* ========== Enum ========== */

typedef struct EnumMemberNode {
    char *name;
    /* ADT variant payload fields are always named and declaration ordered. */
    char **payload_names;
    XrNameSpan *payload_name_spans;
    XrTypeRef **payload_types; /* type annotations per field */
    int payload_count;         /* 0 = no payload (simple variant) */
} EnumMemberNode;

typedef struct EnumDeclNode {
    char *name;
    AstNode **members; /* AST_ENUM_MEMBER variants */
    int member_count;
    AstNode **methods; /* AST_METHOD_DECL nodes inside enum body */
    int method_count;
    XrAttribute **attributes; /* Declaration attributes */
    int attr_count;
    XrGenericParam **type_params; /* <T, E> generic type parameters */
    int type_param_count;
    XrWhereClause where;
    XrTypeRef **interfaces; /* implements Foo, Bar */
    int interface_count;
    bool is_move_only; /* `move enum` */
    uint32_t symbol_id; /* Analyzer-assigned unique ID */
} EnumDeclNode;

typedef struct EnumAccessNode {
    char *enum_name;
    char *member_name;
} EnumAccessNode;

// Enum index node (compiler-generated for for-in desugaring)
typedef struct EnumIndexNode {
    AstNode *collection;  // enum type expression
    AstNode *index_expr;  // index expression
} EnumIndexNode;

/* ========== Module System ========== */

// Import member (selective imports)
typedef struct ImportMember {
    char *name;          // Original name
    char *alias;         // Alias (optional, import { foo as bar })
    uint32_t symbol_id;  // Analyzer-assigned unique ID (for upvalue capture)
    // Compiler-owned direct binding to one export of a graph module. Parsed
    // source leaves this false. The monomorphizer binds a specialization it
    // materialized, recording its generic origin and exact declaration; the
    // default-argument binder binds the export a cloned default names,
    // recording at most the exact declaration.
    bool has_private_target;
    int32_t private_target_spec_index;
    struct AstNode *private_generic_decl;
    struct AstNode *private_target_decl;
    // Exact parser spellings; synthesized members keep these absent.
    XrNameSpan name_span;
    XrNameSpan alias_span;
} ImportMember;

// Import statement node — supports two forms:
//   1. import "module" as name      (whole module import)
//   2. import { a, b as c } from "module"  (selective import)
typedef struct ImportStmtNode {
    char *module_name;      // Module path/name (without quotes)
    char *alias;            // Alias for whole module import
    bool is_quoted;         // true if the specifier was a string literal (needs quotes in output)
    ImportMember *members;  // Selective import member list
    int member_count;       // 0 means whole module import
    uint32_t symbol_id;     // Analyzer-assigned unique ID (whole-module import)
    XrNameSpan alias_span;       // Absent when the alias comes from the module name
    XrNameSpan module_name_span; // Final bare module-name token, absent for quoted paths
    XrNameSpan specifier_end;    // Position immediately after the raw specifier token
} ImportStmtNode;

// Re-export member structure: export { a, b as c } from "./file"
typedef struct ReexportMember {
    char *name;
    char *alias;
} ReexportMember;

// Re-export declaration. Direct declaration visibility lives on AstNode.
typedef struct ExportStmtNode {
    char *from_path;      // Source module path (e.g. "./user")
    bool from_is_quoted;  // false for a bare stdlib module identity
    ReexportMember *reexport_members;
    int reexport_count;
    bool is_reexport_all;  // Whether it's `export * from "..."`
} ExportStmtNode;

typedef struct GlobalAsmNode {
    char *text;          // Decoded assembly template text.
    int fragment_count;  // Number of string literals that the source wrote for it.
} GlobalAsmNode;

#endif  // XAST_NODES_DECL_H
