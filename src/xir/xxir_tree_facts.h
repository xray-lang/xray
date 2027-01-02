/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tree_facts.h - What the program tree says about every name
 *
 * KEY CONCEPT:
 *   The tree knows its names and types before anything is constructed, and it
 *   stands for a program with mistakes just as well.
 */
#ifndef XXIR_TREE_FACTS_H
#define XXIR_TREE_FACTS_H
#include "xxir_source_query.h"
#include "../hir/xhir_tree.h"
#include "../types/xcompile_context.h"

/* ---- Names ---- */

typedef struct XrXirSourceType {
    XrXirType type;
    uint32_t generic_owner;
    bool known;
} XrXirSourceType;
typedef struct XrXirTreeFactsDeclaration {
    uint32_t id, parent, target;
    XrXirSourceDeclarationKind kind;
    const char *name;
    XrXirSourceRange range;
    XrXirSourceType type;
    const XrXirSourceType *parameters;
    uint32_t parameter_count;
    /* What a function throws, Never included. Unknown for anything else. */
    XrXirSourceType failure;
    bool mutable, exported;
    uint32_t native_identity;
    const char *signature;
    /* All type parameters in scope, and how many of them belong to what is around it. */
    uint32_t generic_parent_count, generic_parameter_count;
    const XrXirConstraint *generic_constraints;
    uint32_t flags;
    /* Receiving-owned declaration display only. Hidden physical parameters have
     * NULL names; this vector never grants a callable value named-argument rights. */
    const char *const *parameter_names;
    const uint32_t *parameter_modes;
} XrXirTreeFactsDeclaration;
#define XR_XIR_SOURCE_DECL_REST 1u
typedef enum XrXirSourceAccess {
    XR_XIR_SOURCE_READ, XR_XIR_SOURCE_WRITE, XR_XIR_SOURCE_READ_WRITE,
    XR_XIR_SOURCE_CALL, XR_XIR_SOURCE_FUNCTION_VALUE, XR_XIR_SOURCE_TYPE_USE,
    /* A directive selects an export without executing or using it in code. */
    XR_XIR_SOURCE_IMPORT_SELECTOR
} XrXirSourceAccess;
typedef struct XrXirSourceReference {
    XrXirSourceRange range;
    uint32_t declaration, target;
    XrXirSourceAccess access;
    /* The member of a built-in type that the text names and the target runs; NULL elsewhere. */
    const char *member;
    bool of_object; /* such a target takes the object in front of the name first */
} XrXirSourceReference;
typedef struct XrXirTreeFactsView {
    const XrXirSourceQueryModule *modules;
    uint32_t module_count;
    const XrXirTreeFactsDeclaration *declarations;
    uint32_t declaration_count;
    const XrXirSourceReference *references;
    uint32_t reference_count;
    const XrXirTypes *types;
} XrXirTreeFactsView;

/* ---- How the text writes it ---- */

typedef enum XrXirSourceSyntaxRole {
    XR_XIR_SOURCE_SYNTAX_NONE, XR_XIR_SOURCE_SYNTAX_NAME,
    XR_XIR_SOURCE_SYNTAX_METHOD, XR_XIR_SOURCE_SYNTAX_CLOSURE,
    XR_XIR_SOURCE_SYNTAX_RECEIVER, XR_XIR_SOURCE_SYNTAX_UNRESOLVED
} XrXirSourceSyntaxRole;
#define XR_XIR_SOURCE_SYNTAX_STATIC 1u
#define XR_XIR_SOURCE_SYNTAX_UNTOLD_TYPE 2u /* neither the declaration nor its first value shows the type */
#define XR_XIR_SOURCE_SYNTAX_UNSAFE 4u
#define XR_XIR_SOURCE_SYNTAX_OPERATOR 8u
typedef struct XrXirSourceDeclarationSyntax {
    XrXirSourceRange name;
    XrXirSourceSyntaxRole role;
    uint32_t flags;
    /* Actual definition-scope order, including a real enclosing prefix.
     * NULL/count-zero is explicitly unavailable, never an invented name. */
    const char *const *type_parameters;
    uint32_t type_parameter_count;
} XrXirSourceDeclarationSyntax;
typedef enum XrXirSourceMarkerRole {
    XR_XIR_SOURCE_MARKER_REF = 1, XR_XIR_SOURCE_MARKER_MOVE, XR_XIR_SOURCE_MARKER_REF_PLACE,
    /* One parser token both selects a payload field and declares this binding.
     * Its same-range MEMBER reference identifies the field independently. */
    XR_XIR_SOURCE_MARKER_PATTERN_FIELD_BINDING,
    /* An unaliased selector also declares a local binding. Its target reference
     * retains the independent export identity. Bare modules preserve their path. */
    XR_XIR_SOURCE_MARKER_IMPORT_BINDING,
    /* Parser-certified insertion point after a quoted module specifier. */
    XR_XIR_SOURCE_MARKER_IMPORT_IMPLICIT,
    /* A checked whole-local ownership transfer, independent of parameter mode. */
    XR_XIR_SOURCE_MARKER_MOVE_VALUE
} XrXirSourceMarkerRole;
typedef struct XrXirSourceMarker {
    XrXirSourceRange range;
    uint32_t declaration;
    XrXirSourceMarkerRole role;
} XrXirSourceMarker;
typedef struct XrXirSourceSyntaxView {
    const XrXirSourceDeclarationSyntax *declarations;
    uint32_t declaration_count;
    const XrXirSourceMarker *markers;
    uint32_t marker_count;
} XrXirSourceSyntaxView;

/* ---- Calls ---- */

/* What a call looks like with the types that it gives its callee. The receiver
 * of a method comes first among the parameters, and a parameter that is passed
 * by `ref` has the type of what it refers to. The type parameters in all of it
 * are those of the function around the call. */
typedef struct XrXirSourceCallSignature {
    const XrXirSourceType *parameters;
    uint32_t parameter_count,receiver_count;
    XrXirSourceType result;
    bool known;
    /* Exact caller-scope names, indexed by the canonical type parameter ordinal.
     * Closed signatures keep this vector and its owner absent. */
    const char *const *type_parameters;
    uint32_t type_parameter_count, type_parameter_owner;
    /* Actual instantiated owner for static and instance qualification. */
    XrXirSourceType owner_type;
    const uint32_t *parameter_flags;
    /* Indirect observations retain the actual value type, never a guessed target. */
    XrXirSourceType callable;
} XrXirSourceCallSignature;
#define XR_XIR_SOURCE_CALL_OPTIONAL 1u
#define XR_XIR_SOURCE_CALL_VARIADIC 2u
/* One argument as the text has it. */
typedef struct XrXirSourceArgument {
    uint32_t formal;       /* the parameter of the signature that it fills, or UINT32_MAX for a spread that fills several */
    const char *parameter; /* the name of that parameter, which the text leaves out here; NULL when there is none */
    int line, column;      /* of a literal, which says nothing about its purpose; zero for any other argument */
} XrXirSourceArgument;
/* A selected CALL reference retains its exact reference ordinal. An indirect
 * source invocation has UINT32_MAX instead; it grants no guessed target.
 * caller is the actual source declaration of the body, zero for implicit or
 * synthetic bodies. Only the real module initializer sets module_initializer.
 * A missing lexical selection has selection_known=false and a zero span in
 * its actual module; implicit operations never acquire a fabricated token. */
typedef struct XrXirSourceCall {
    uint32_t reference, caller;
    XrXirSourceRange range;
    bool module_initializer, selection_known;
    XrXirSourceCallSignature signature;
    /* Exact checked body for generic scope, including unnamed helpers.
     * This identity never grants a lexical caller or executable authority. */
    uint32_t body;
    const XrXirSourceArgument *arguments;
    uint32_t argument_count;
    bool argument_binding_known;
} XrXirSourceCall;
typedef struct XrXirSourceFunctionRange {
    XrXirSourceRange range;
    bool known;
} XrXirSourceFunctionRange;
typedef struct XrXirSourceCalls {
    const XrXirSourceCall *items;
    uint32_t count;
    /* Indexed by Declaration.id - 1. Unknown bounds stay explicit. */
    const XrXirSourceFunctionRange *functions;
    uint32_t declaration_count;
} XrXirSourceCalls;

/* ---- Types and relations ---- */

typedef enum XrXirSourceTypeKind {
    XR_XIR_SOURCE_TYPE_NONE, XR_XIR_SOURCE_TYPE_STRUCT, XR_XIR_SOURCE_TYPE_ENUM,
    XR_XIR_SOURCE_TYPE_CLASS, XR_XIR_SOURCE_TYPE_INTERFACE
} XrXirSourceTypeKind;
typedef struct XrXirSourceTypeFact {
    XrXirSourceTypeKind kind;
    uint32_t table_index;
    XrXirSourceRange range;
    bool range_known;
} XrXirSourceTypeFact;
/* A declaration that extends, implements or carries out another one: a type
 * and a type above it, or a method and the method of such a type. */
typedef struct XrXirSourceRelation {
    uint32_t from, to;
} XrXirSourceRelation;
/* A name in the text without a known meaning. */
typedef struct XrXirSourceUnresolved {
    XrXirSourceRange range;
    const char *name;
} XrXirSourceUnresolved;
typedef struct XrXirSourceTypeFacts {
    /* Indexed by Declaration.id - 1. NONE has no table identity.
     * INTERFACE indexes SourceView.types->interfaces; other non-NONE kinds
     * index SourceView.types->nominals. Ordinals are local to these facts.
     * Missing real parser bounds remain unknown with a zero range. */
    const XrXirSourceTypeFact *declarations;
    uint32_t declaration_count;
    const XrXirSourceRelation *relations;
    uint32_t relation_count;
    const XrXirSourceUnresolved *unresolved;
    uint32_t unresolved_count;
    /* The parts of the texts that hold a mistake and were left out. */
    const XrXirSourceRange *unread;
    uint32_t unread_count;
} XrXirSourceTypeFacts;

/* ---- What an unfinished name can become ---- */

/* From the nearest to the farthest. A member is asked for by its owner. */
typedef enum XrXirSourceOfferPlace {
    XR_XIR_SOURCE_OFFER_LOCAL, XR_XIR_SOURCE_OFFER_MODULE, XR_XIR_SOURCE_OFFER_LANGUAGE, XR_XIR_SOURCE_OFFER_MEMBER
} XrXirSourceOfferPlace;
typedef struct XrXirSourceOffer {
    const char *name; /* what to write */
    uint32_t declaration; /* what it then means; zero when nothing declares it */
    const char *member; /* as in a reference: the member that the declaration carries out */
    bool of_object;
    XrXirSourceOfferPlace place;
} XrXirSourceOffer;
typedef struct XrXirSourceOffers {
    const XrXirSourceOffer *items;
    uint32_t count;
} XrXirSourceOffers;

/* ---- All of it ---- */

/* Owns every row above. They last until it is freed. */
typedef struct XrXirTreeFacts XrXirTreeFacts;
XR_FUNC const XrXirTreeFactsView *xr_xir_tree_facts_view(const XrXirTreeFacts *);
XR_FUNC const XrXirSourceSyntaxView *xr_xir_tree_facts_syntax(const XrXirTreeFacts *);
XR_FUNC const XrXirSourceCalls *xr_xir_tree_facts_calls(const XrXirTreeFacts *);
XR_FUNC const XrXirSourceTypeFacts *xr_xir_tree_facts_types(const XrXirTreeFacts *);
/* Empty unless somebody asked what a name can become. */
XR_FUNC const XrXirSourceOffers *xr_xir_tree_facts_offers(const XrXirTreeFacts *);
XR_FUNC void xr_xir_tree_facts_free(XrXirTreeFacts *);

/* A module of the tree, as the graph of modules knows it. */
typedef struct XrXirTreeFactsModule {
    XrXirSourceQueryModule row;
    bool generated; /* the compiler wrote it, and nobody sees its text */
    const XrXirSourceRange *unread; /* the parts of its text that the tree has nothing for */
    uint32_t unread_count;
} XrXirTreeFactsModule;

/* The view belongs to a tree that was built with `describe`. MODULES has one
 * row for each of its modules, and the facts copy what it needs of them.
 * The output is written on success alone. */
XR_FUNC XrXirStatus xr_xir_tree_facts_build(const XrXirCompileContext *context, const XrHirTreeView *view,
    const XrXirTreeFactsModule *modules, XrXirTreeFacts **output);
#endif // XXIR_TREE_FACTS_H
