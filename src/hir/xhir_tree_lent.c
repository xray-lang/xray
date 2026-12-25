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

/* A part of `whole` is borrowed when that is, and always when it is a view. */
static bool lent_part(const XrHirTreeView *view, XrHirId whole, XrHirLent *output) {
    bool lent = is_view(type_of(view, whole));
    if (lent)
        output->root = whole;
    else
        lent = !is_object(view, whole) && xr_hir_tree_lent(view, whole, output);
    output->parts = false;
    return lent;
}

static bool lent_name(const XrHirTreeView *view, XrHirId node, XrHirLent *output) {
    XrHirDefId definition = node_at(view, node)->data;
    while (definition && view->definitions[definition - 1].target)
        definition = view->definitions[definition - 1].target;
    if (!definition)
        return false;
    const XrHirDefinition *name = &view->definitions[definition - 1];
    const bool binding = name->kind == XR_HIR_DEF_BINDING;
    output->parts = binding && name->flags & XR_HIR_DEF_REST;
    output->root = node;
    return binding ? name->flags & (XR_HIR_DEF_BORROWED | XR_HIR_DEF_LENT) :
        (name->kind == XR_HIR_DEF_PARAMETER || name->kind == XR_HIR_DEF_RECEIVER) && name->mode != XR_PARAM_MOVE;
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
static bool lent_result(const XrHirTreeView *view, XrHirId body, XrHirLent *output) {
    const XrHirNode *row = node_at(view, body);
    if (row->kind != XR_HIR_NODE_BLOCK)
        return xr_hir_tree_lent(view, body, output);
    const XrHirId last = row->count ? child_of(view, body, row->count - 1) : 0;
    return node_at(view, last)->kind == XR_HIR_NODE_EVALUATE && xr_hir_tree_lent(view, child_of(view, last, 0), output);
}

XR_FUNC bool xr_hir_tree_lent(const XrHirTreeView *view, XrHirId expression, XrHirLent *output) {
    output->parts = false;
    const XrHirNode *row = node_at(view, expression);
    const XrHirId first = child_of(view, expression, 0);
    XrHirId whole = 0;
    bool lent = false;
    switch ((XrHirNodeKind)row->kind) {
    case XR_HIR_NODE_CONVERT: case XR_HIR_NODE_CAST: case XR_HIR_NODE_TRY:
        return xr_hir_tree_lent(view, first, output);
    case XR_HIR_NODE_UNSAFE:
        return lent_result(view, first, output);
    case XR_HIR_NODE_CONDITIONAL:
        return xr_hir_tree_lent(view, child_of(view, expression, 1), output) ||
            xr_hir_tree_lent(view, child_of(view, expression, 2), output);
    case XR_HIR_NODE_OPTIONAL_ELSE:
        return xr_hir_tree_lent(view, first, output) ||
            xr_hir_tree_lent(view, child_of(view, expression, 1), output);
    case XR_HIR_NODE_MATCH:
        for (uint32_t i = 1; !lent && i < row->count; ++i)
            lent = lent_result(view, child_of(view, child_of(view, expression, i), 2), output);
        return lent;
    case XR_HIR_NODE_HELD:
        return node_at(view, row->data)->kind == XR_HIR_NODE_DESTRUCTURE &&
            xr_hir_tree_lent(view, child_of(view, row->data, 0), output);
    case XR_HIR_NODE_REFERENCE: case XR_HIR_NODE_THIS:
        lent = lent_name(view, expression, output);
        break;
    case XR_HIR_NODE_OPTIONAL_SCOPE: case XR_HIR_NODE_OPTIONAL_BIND: case XR_HIR_NODE_OPTIONAL_FORCE:
        lent = xr_hir_tree_lent(view, first, output);
        break;
    case XR_HIR_NODE_PROJECT:
        lent = lent_part(view, first, output);
        break;
    case XR_HIR_NODE_FIELD:
        lent = is_stored(view, row) && lent_part(view, first, output);
        break;
    case XR_HIR_NODE_INDEX:
        lent = has_elements(view, first) && lent_part(view, first, output);
        break;
    case XR_HIR_NODE_CALL:
        lent = finds_element(view, expression, &whole) && lent_part(view, whole, output);
        break;
    default:
        return false;
    }
    output->value = expression;
    return lent;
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
        if (name->kind == XR_HIR_DEF_BINDING && name->whole && lent_part(view, name->whole, &lent) &&
            (node_at(view, name->node)->kind == XR_HIR_NODE_NAME || has_elements(view, name->whole)))
            name->flags |= XR_HIR_DEF_LENT;
    }
}
