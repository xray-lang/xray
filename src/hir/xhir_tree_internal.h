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

typedef enum XrHirTableKind {
    XR_HIR_TABLE_MODULES,
    XR_HIR_TABLE_NODES,
    XR_HIR_TABLE_SPANS,
    XR_HIR_TABLE_LINKS,
    XR_HIR_TABLE_DEFINITIONS,
    XR_HIR_TABLE_SIGNATURES,
    XR_HIR_TABLE_ATTRIBUTES,
    XR_HIR_TABLE_ORIGINS,
    XR_HIR_TABLE_TYPES,
    XR_HIR_TABLE_CALLS,
    XR_HIR_TABLE_ARGUMENTS,
    XR_HIR_TABLE_MEMBERS,
    XR_HIR_TABLE_LITERALS,
    XR_HIR_TABLE_TEXTS,
    XR_HIR_TABLE_BYTES,
    XR_HIR_TABLE_SYNTAX_NODES,
    XR_HIR_TABLE_UNRESOLVED,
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

struct XrHirTree {
    XrCompileResources *resources;
    XrCompileResourceStatus status;
    XrHirTable tables[XR_HIR_TABLE_COUNT];
    uint32_t *text_index; uint32_t text_index_capacity;
    XrHirNameSlot *names; uint32_t name_count, name_capacity;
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

static inline bool xr_hir_tree_healthy(const XrHirTree *tree) {
    return tree->status == XR_COMPILE_RESOURCE_OK;
}

#endif // XHIR_TREE_INTERNAL_H
