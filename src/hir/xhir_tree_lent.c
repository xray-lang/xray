/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_lent.c - Values that a function reads and does not own
 *
 * KEY CONCEPT:
 *   A parameter that is not taken over stays with the caller, and so does each
 *   part of it, whatever name the function gives the part. Only the tree is
 *   asked: whether a value matters depends on its type, which the caller of
 *   these functions knows better.
 */
#include "xhir_tree_internal.h"
#include "../shared/xr_param_mode.h"
#include "../types/xty_pool.h"
#include <string.h>

static const XrHirNode *node_at(const XrHirTreeView *view, XrHirId node) {
    static const XrHirNode none = {0};
    return node ? &view->nodes[node - 1] : &none;
}

static XrHirId child_of(const XrHirTreeView *view, XrHirId node, uint32_t at) {
    const XrHirNode *row = node_at(view, node);
    return at < row->count ? view->links[row->first + at] : 0;
}

static const XrXirTypeNode *type_of(const XrHirTreeView *view, XrHirId node) {
    const XrHirTypeId type = node_at(view, node)->type;
    return type ? xr_xir_type_node(view->pool, xr_hir_type_of(type)) : NULL;
}

/* A value that reads its parts out of storage that it never owns. */
static bool is_view(const XrXirTypeNode *type) {
    return type && (type->kind == XR_XIR_TYPE_SLICE || type->kind == XR_XIR_TYPE_MUT_SLICE);
}

/* Whether `[]` and a loop reach the elements themselves. A declared type gives
 * them through a call, and the caller of that owns the result. */
static bool has_elements(const XrHirTreeView *view, XrHirId node) {
    const XrXirTypeNode *type = type_of(view, node);
    const XrHirTypeId id = node_at(view, node)->type;
    if (!type)
        return id && xr_hir_type_of(id) == XR_XIR_JSON_VALUE;
    return is_view(type) || type->kind == XR_XIR_TYPE_ARRAY || type->kind == XR_XIR_TYPE_MAP ||
        type->kind == XR_XIR_TYPE_SET || type->kind == XR_XIR_TYPE_FIXED_ARRAY || type->kind == XR_XIR_TYPE_TUPLE;
}

/* An object keeps its fields for as long as it lives, whoever refers to it. */
static bool is_object(const XrHirTreeView *view, XrHirId node) {
    const XrXirTypeNode *type = type_of(view, node);
    if (!type || type->kind != XR_XIR_TYPE_NOMINAL)
        return false;
    const XrHirDefId declared = view->nominals[type->nominal.declaration];
    const uint32_t kind = declared ? view->definitions[declared - 1].kind : XR_HIR_DEF_NONE;
    return kind == XR_HIR_DEF_CLASS || kind == XR_HIR_DEF_INTERFACE;
}

/* Which values are looked for: those that somebody else owns, those that are
 * still in place when the function has returned, or all that stay where they
 * are after they are read. */
typedef enum HirReach { HIR_REACH_LENT, HIR_REACH_LEFT, HIR_REACH_PLACED } HirReach;
static bool reaches(const XrHirTreeView *view, XrHirId expression, HirReach reach, XrHirLent *output);

/* A part of `whole` is borrowed when that is, and always when it is a view. An
 * object is there for longer than the expression that finds it. */
static bool reaches_part(const XrHirTreeView *view, XrHirId whole, HirReach reach, XrHirLent *output) {
    const bool object = is_object(view, whole);
    bool found = is_view(type_of(view, whole)) || (object && reach != HIR_REACH_LENT);
    if (found)
        output->root = whole;
    else
        found = !object && reaches(view, whole, reach, output);
    output->parts = false;
    return found;
}

static bool reaches_name(const XrHirTreeView *view, XrHirId node, HirReach reach, XrHirLent *output) {
    XrHirDefId definition = node_at(view, node)->data;
    while (definition && view->definitions[definition - 1].target)
        definition = view->definitions[definition - 1].target;
    if (!definition)
        return false;
    const XrHirDefinition *name = &view->definitions[definition - 1];
    const bool binding = name->kind == XR_HIR_DEF_BINDING;
    output->parts = binding && name->flags & XR_HIR_DEF_REST;
    output->root = node;
    const bool parameter = name->kind == XR_HIR_DEF_PARAMETER || name->kind == XR_HIR_DEF_RECEIVER;
    if (reach == HIR_REACH_PLACED)
        return binding || parameter;
    if (binding ? name->flags & (XR_HIR_DEF_BORROWED | XR_HIR_DEF_LENT) : parameter && name->mode != XR_PARAM_MOVE)
        return true;
    if (reach == HIR_REACH_LENT || !(binding || parameter))
        return false;
    /* A closure can still use its variables. A name for a part goes with the
     * value that it is a part of. */
    return name->flags & (XR_HIR_DEF_CAPTURED | XR_HIR_DEF_MODULE_LEVEL) ||
        (name->whole && reaches(view, name->whole, reach, output));
}

/* The only call that shows a value where it is, and does not give one away. */
static bool finds_element(const XrHirTreeView *view, XrHirId call, XrHirId *whole) {
    const XrHirNode *callee = node_at(view, child_of(view, call, 0));
    *whole = callee->kind == XR_HIR_NODE_FIELD ? child_of(view, child_of(view, call, 0), 0) : 0;
    return *whole && callee->member && has_elements(view, *whole) &&
        !strcmp(xr_hir_tree_text(view, view->members[callee->member - 1].name, NULL), "get");
}

/* A field, and not a method or a property, which run code. */
static bool is_stored(const XrHirTreeView *view, const XrHirNode *field) {
    const XrHirDefId member = field->member ? view->members[field->member - 1].target : 0;
    return member && view->definitions[member - 1].kind == XR_HIR_DEF_FIELD;
}

/* The value of an expression or of a block that ends with one. */
static bool reaches_result(const XrHirTreeView *view, XrHirId body, HirReach reach, XrHirLent *output) {
    const XrHirNode *row = node_at(view, body);
    if (row->kind != XR_HIR_NODE_BLOCK)
        return reaches(view, body, reach, output);
    const XrHirId last = row->count ? child_of(view, body, row->count - 1) : 0;
    return node_at(view, last)->kind == XR_HIR_NODE_EVALUATE && reaches(view, child_of(view, last, 0), reach, output);
}

static bool reaches(const XrHirTreeView *view, XrHirId expression, HirReach reach, XrHirLent *output) {
    output->parts = false;
    const XrHirNode *row = node_at(view, expression);
    const XrHirId first = child_of(view, expression, 0);
    XrHirId whole = 0;
    bool found = false;
    switch ((XrHirNodeKind)row->kind) {
    case XR_HIR_NODE_CONVERT: case XR_HIR_NODE_CAST: case XR_HIR_NODE_TRY:
        return reaches(view, first, reach, output);
    case XR_HIR_NODE_UNSAFE:
        return reaches_result(view, first, reach, output);
    case XR_HIR_NODE_CONDITIONAL:
        return reaches(view, child_of(view, expression, 1), reach, output) ||
            reaches(view, child_of(view, expression, 2), reach, output);
    case XR_HIR_NODE_OPTIONAL_ELSE:
        return reaches(view, first, reach, output) ||
            reaches(view, child_of(view, expression, 1), reach, output);
    case XR_HIR_NODE_MATCH:
        for (uint32_t i = 1; !found && i < row->count; ++i)
            found = reaches_result(view, child_of(view, child_of(view, expression, i), 2), reach, output);
        return found;
    case XR_HIR_NODE_HELD:
        return node_at(view, row->data)->kind == XR_HIR_NODE_DESTRUCTURE &&
            reaches(view, child_of(view, row->data, 0), reach, output);
    case XR_HIR_NODE_REFERENCE: case XR_HIR_NODE_THIS:
        found = reaches_name(view, expression, reach, output);
        break;
    case XR_HIR_NODE_OPTIONAL_SCOPE: case XR_HIR_NODE_OPTIONAL_BIND: case XR_HIR_NODE_OPTIONAL_FORCE:
        found = reaches(view, first, reach, output);
        break;
    case XR_HIR_NODE_PROJECT:
        found = reaches_part(view, first, reach, output);
        break;
    case XR_HIR_NODE_FIELD:
        found = is_stored(view, row) && reaches_part(view, first, reach, output);
        break;
    case XR_HIR_NODE_INDEX:
        found = has_elements(view, first) && reaches_part(view, first, reach, output);
        break;
    case XR_HIR_NODE_CALL:
        found = finds_element(view, expression, &whole) && reaches_part(view, whole, reach, output);
        break;
    default:
        return false;
    }
    output->value = expression;
    return found;
}

XR_FUNC bool xr_hir_tree_lent(const XrHirTreeView *view, XrHirId expression, XrHirLent *output) {
    return reaches(view, expression, HIR_REACH_LENT, output);
}

XR_FUNC bool xr_hir_tree_left(const XrHirTreeView *view, XrHirId expression, XrHirLent *output) {
    return reaches(view, expression, HIR_REACH_LEFT, output);
}

XR_FUNC bool xr_hir_tree_placed(const XrHirTreeView *view, XrHirId expression, XrHirLent *output) {
    return reaches(view, expression, HIR_REACH_PLACED, output);
}

/* A name is declared after everything that its value is a part of, so one pass
 * in that order is enough. */
/* A name that a `move` gives away. Another name for the same value then needs a
 * copy of it. */
static void mark_moved(const XrHirTreeView *view, XrHirDefinition *names, XrHirId node) {
    const XrHirNode *read = node_at(view, child_of(view, node, 0));
    XrHirDefinition *name = read->kind == XR_HIR_NODE_REFERENCE && read->data ? &names[read->data - 1] : NULL;
    if (name && (name->kind == XR_HIR_DEF_BINDING || name->kind == XR_HIR_DEF_PARAMETER))
        name->flags |= XR_HIR_DEF_MOVED;
}

XR_FUNC bool xr_hir_tree_shares_moved(const XrHirTreeView *view, XrHirDefId name, XrHirId value) {
    const XrHirNode *read = node_at(view, value);
    if (!name || read->kind != XR_HIR_NODE_REFERENCE || !read->data)
        return false;
    const XrHirDefinition *first = &view->definitions[read->data - 1];
    return (first->kind == XR_HIR_DEF_BINDING || first->kind == XR_HIR_DEF_PARAMETER) &&
        (first->flags | view->definitions[name - 1].flags) & XR_HIR_DEF_MOVED;
}

XR_FUNC void xr_hir_tree_mark_lent(XrHirTree *tree) {
    const XrHirTreeView *view = &tree->view;
    XrHirDefinition *names = tree->tables[XR_HIR_TABLE_DEFINITIONS].rows;
    for (XrHirId node = 1; node <= view->node_count; ++node)
        if (node_at(view, node)->kind == XR_HIR_NODE_MOVE)
            mark_moved(view, names, node);
    for (uint32_t d = 0; d < view->definition_count; ++d) {
        XrHirDefinition *name = &names[d];
        XrHirLent lent;
        if (name->kind == XR_HIR_DEF_BINDING && name->whole && reaches_part(view, name->whole, HIR_REACH_LENT, &lent) &&
            (node_at(view, name->node)->kind == XR_HIR_NODE_NAME || has_elements(view, name->whole)))
            name->flags |= XR_HIR_DEF_LENT;
    }
}
