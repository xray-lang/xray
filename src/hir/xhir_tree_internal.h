/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_internal.h - Growing tables shared by the tree and its builder
 *
 * KEY CONCEPT:
 *   The first failure sticks. Every operation after it does nothing and gives
 *   zero, so the builder checks the status once per loop and not at each step.
 */
#ifndef XHIR_TREE_INTERNAL_H
#define XHIR_TREE_INTERNAL_H

#include "xhir_tree.h"
#include "../base/xspelling.h"
#include "../types/xty_nominal.h"

typedef enum XrHirTableKind {
    XR_HIR_TABLE_MODULES,
    XR_HIR_TABLE_NODES,
    XR_HIR_TABLE_SPANS,
    XR_HIR_TABLE_LINKS,
    XR_HIR_TABLE_DEFINITIONS,
    XR_HIR_TABLE_SIGNATURES,
    XR_HIR_TABLE_COMPARISON_CONDITIONS,
    XR_HIR_TABLE_ATTRIBUTES,
    XR_HIR_TABLE_ORIGINS,
    XR_HIR_TABLE_TYPES,
    XR_HIR_TABLE_CALLS,
    XR_HIR_TABLE_ARGUMENTS,
    XR_HIR_TABLE_CALL_TYPES,
    XR_HIR_TABLE_MEMBERS,
    XR_HIR_TABLE_LITERALS,
    XR_HIR_TABLE_IMPORTS,
    XR_HIR_TABLE_RANGES,
    XR_HIR_TABLE_TEXTS,
    XR_HIR_TABLE_BYTES,
    XR_HIR_TABLE_SYNTAX_NODES,
    XR_HIR_TABLE_UNRESOLVED,
    XR_HIR_TABLE_OFFERS,
    XR_HIR_TABLE_SPELLINGS,
    XR_HIR_TABLE_POOL,
    XR_HIR_TABLE_NOMINALS,
    XR_HIR_TABLE_NOMINAL_DEFINITIONS,
    XR_HIR_TABLE_COUNT
} XrHirTableKind;

typedef struct XrHirTable {
    void *rows;
    uint32_t count, capacity;
} XrHirTable;

typedef struct XrHirNameSlot {
    XrHirDefId owner, definition;
    XrHirTextId name;
} XrHirNameSlot;

enum { XR_HIR_LINK_LIMIT = 64 }; /* aliases or base classes in a row */

typedef struct XrHirPoolBlock XrHirPoolBlock;

struct XrHirTree {
    XrCompileResources *resources;
    XrCompileResourceStatus status;
    XrHirTable tables[XR_HIR_TABLE_COUNT];
    uint32_t *text_index; uint32_t text_index_capacity;
    XrHirNameSlot *names; uint32_t name_count, name_capacity;
    XrXirTypes pool; XrXirNominalTable pool_nominals;
    uint32_t *pool_index; uint32_t pool_index_capacity;
    XrHirPoolBlock *pool_blocks; /* vectors of the descriptors */
    XrHirTreeInput input;
    XrHirTextId wanted;          /* the name that gets offers, or zero */
    XrHirTextId misspelled;      /* the name that offers are compared with instead, or zero */
    XrSpelling spelling;
    uint32_t spelled_names;      /* how many were compared */
    uint32_t built_modules;      /* the modules whose bodies stand */
    XrHirDefId library[XR_HIR_LIBRARY_COUNT];
    XrHirTreeView view;
};

/* Append zeroed rows and give the first one, or NULL after a failure. */
XR_FUNC void *xr_hir_tree_append(XrHirTree *tree, XrHirTableKind table, uint32_t count);
/* Grow a caller-owned scratch array of `size` byte elements to hold `needed`. */
XR_FUNC bool xr_hir_tree_reserve(XrHirTree *tree, void **rows, uint32_t *capacity,
    uint32_t needed, size_t size);
XR_FUNC XrHirTextId xr_hir_tree_intern(XrHirTree *tree, const char *bytes, size_t length);
/* The first definition of a name in an owner wins; a later one returns it. */
XR_FUNC XrHirDefId xr_hir_tree_name_add(XrHirTree *tree, XrHirDefId owner, XrHirTextId name,
    XrHirDefId definition);
XR_FUNC XrHirDefId xr_hir_tree_name_find(const XrHirTree *tree, XrHirDefId owner, XrHirTextId name);

/* ---- Constructed types ----
 * A descriptor has one id. A zero operand is a type not known yet, and what is
 * built from it is not known either. */
XR_FUNC XrHirTypeId xr_hir_pool_add(XrHirTree *tree, XrXirTypeNode node);
XR_FUNC XrHirTypeId xr_hir_pool_settled(XrHirTree *tree, XrHirTypeId type);
XR_FUNC XrHirTypeId xr_hir_pool_add_value(XrHirTree *tree, XrXirTypeNode node, const XrXirTypeNode *asked);
XR_FUNC XrHirTypeId xr_hir_pool_of(XrHirTree *tree, XrXirTypeKind kind, XrHirTypeId element);
XR_FUNC XrHirTypeId xr_hir_pool_pair(XrHirTree *tree, XrXirTypeKind kind, XrHirTypeId element, XrHirTypeId result);
XR_FUNC XrHirTypeId xr_hir_pool_optional(XrHirTree *tree, XrHirTypeId element);
XR_FUNC XrHirTypeId xr_hir_pool_nominal(XrHirTree *tree, XrHirDefId definition, XrXirNominalKind kind,
    const XrXirType *arguments, uint32_t count);
/* A union of values, or of errors for the kind UNION. */
XR_FUNC XrHirTypeId xr_hir_pool_union(XrHirTree *tree, XrXirTypeKind kind, const XrXirType *members, uint32_t count);
XR_FUNC XrHirTypeId xr_hir_pool_substitute(XrHirTree *tree, XrHirTypeId type, const XrHirTypeId *with, uint32_t count);
XR_FUNC bool xr_hir_pool_answers(XrHirTree *tree, XrXirStatus status);
XR_FUNC const XrXirTypeNode *xr_hir_pool_node(const XrHirTree *tree, XrHirTypeId type);
XR_FUNC bool xr_hir_pool_is(const XrHirTree *tree, XrHirTypeId type, XrXirTypeKind kind);
XR_FUNC XrHirTypeId xr_hir_pool_element(const XrHirTree *tree, XrHirTypeId type);
/* The definition a nominal type names, or zero. */
XR_FUNC XrHirDefId xr_hir_pool_definition(const XrHirTree *tree, XrHirTypeId type);
XR_FUNC void xr_hir_pool_free(XrHirTree *tree);

/* The definition that a library module gives for a name of a space, or of none.
 * The name the language has leads to it from then on. Asking brings the module
 * in, and the next call below builds its bodies. */
XR_FUNC XrHirDefId xr_hir_tree_library(XrHirTree *tree, uint32_t module, XrHirDefId space, XrHirTextId name, bool type);
/* What a file of the library exports, for the module that needs it. */
XR_FUNC XrHirDefId xr_hir_tree_library_file(XrHirTree *tree, uint32_t module, const char *file, const char *name);
/* Add a module that the tree has written. */
XR_FUNC XrHirDefId xr_hir_tree_write(XrHirTree *tree, uint32_t reader, const char *name, const char *text, const uint32_t *targets, uint32_t target_count);
/* Build the bodies of the modules that came in since the last call. */
XR_FUNC void xr_hir_tree_build_bodies(XrHirTree *tree);

/* Point the view at the rows as they are now. */
XR_FUNC void xr_hir_tree_publish(XrHirTree *tree);
/* Marks the names of borrowed parts, once the types are known. */
XR_FUNC void xr_hir_tree_mark_lent(XrHirTree *tree);
/* Another meaning for the name that gets offers, unless one of this name is there. */
XR_FUNC void xr_hir_tree_offer(XrHirTree *tree, XrHirOffer offer);
/* From here on every offer is compared with the unknown NAME. False when its
 * spelling is of no interest. */
XR_FUNC bool xr_hir_tree_spell(XrHirTree *tree, XrHirTextId name);
/* Ends that, and keeps the one name that is meant at the place of the other. */
XR_FUNC void xr_hir_tree_spelled(XrHirTree *tree, uint32_t module, uint32_t line, uint32_t column);
/* Whether looking NAME up is worth it. It always is while nothing is compared. */
XR_FUNC bool xr_hir_tree_is_like(XrHirTree *tree, const char *name);
/* What a definition stands for once imports and aliases of names are followed. */
XR_FUNC XrHirDefId xr_hir_tree_subject(const XrHirTree *tree, XrHirDefId definition);

static inline bool xr_hir_tree_healthy(const XrHirTree *tree) {
    return tree->status == XR_COMPILE_RESOURCE_OK;
}

#endif // XHIR_TREE_INTERNAL_H
