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

/* A module of the tree, as the graph of modules knows it. */
typedef struct XrXirTreeFactsModule {
    XrXirSourceQueryModule row;
    bool generated; /* the compiler wrote it, and nobody sees its text */
    const XrXirSourceRange *unread; /* the parts of its text that the tree has nothing for */
    uint32_t unread_count;
} XrXirTreeFactsModule;

/* The view belongs to a tree that was built with `describe`. MODULES has one
 * row for each of its modules, and the snapshot copies what it needs of them.
 * The output is written on success alone. */
XR_FUNC XrXirStatus xr_xir_tree_facts_build(const XrXirCompileContext *context, const XrHirTreeView *view,
    const XrXirTreeFactsModule *modules, XrXirSourceSnapshot **output);
#endif // XXIR_TREE_FACTS_H
