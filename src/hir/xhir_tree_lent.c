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

typedef struct HirPlaces {
    const XrHirTreeView *view;
    XrHirPlaceFn check;
    void *context;
    bool returning;
} HirPlaces;

static bool visit_places(const HirPlaces *walk, XrHirId expression, XrHirId value, bool part);

/* A caller asking only whether a place exists can stop at the first one. */
static bool first_place(void *context, XrHirLent place) {
    if (context)
        *(XrHirLent *)context = place;
    return false;
}

static bool first_lent(void *context, XrHirLent place) {
    return !place.borrowed || first_place(context, place);
}

/* A part is borrowed when its whole is, and always when read through a view.
 * An object keeps its fields whoever owns the reference to it. */
static bool visit_part(const HirPlaces *walk, XrHirId whole, XrHirId value) {
    const bool view = is_view(type_of(walk->view, whole));
    if (view || is_object(walk->view, whole))
        return walk->check(walk->context, (XrHirLent){.value = value, .root = whole, .borrowed = view});
    return visit_places(walk, whole, value, true);
}

static bool visit_name(const HirPlaces *walk, XrHirId node, XrHirId value, bool part) {
    const XrHirTreeView *view = walk->view;
    XrHirDefId definition = node_at(view, node)->data;
    while (definition && view->definitions[definition - 1].target)
        definition = view->definitions[definition - 1].target;
    if (!definition)
        return true;
    const XrHirDefinition *name = &view->definitions[definition - 1];
    const bool binding = name->kind == XR_HIR_DEF_BINDING;
    if (!binding && name->kind != XR_HIR_DEF_PARAMETER && name->kind != XR_HIR_DEF_RECEIVER)
        return true;
    const bool borrowed = binding ? (name->flags & (XR_HIR_DEF_BORROWED | XR_HIR_DEF_LENT)) != 0 : name->mode != XR_PARAM_MOVE;
    /* An uncaptured local can leave with the result, except for a name that
     * stands for part of a value that stays behind. */
    if (walk->returning && !borrowed && !(name->flags & (XR_HIR_DEF_CAPTURED | XR_HIR_DEF_MODULE_LEVEL)) &&
        (!name->whole || xr_hir_tree_check_places(view, name->whole, true, first_place, NULL)))
        return true;
    const bool parts = !part && binding && (name->flags & XR_HIR_DEF_REST);
    return walk->check(walk->context, (XrHirLent){.value = value, .root = node, .parts = parts, .borrowed = borrowed});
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
static XrHirId result_of(const XrHirTreeView *view, XrHirId body) {
    const XrHirNode *row = node_at(view, body);
    if (row->kind != XR_HIR_NODE_BLOCK)
        return body;
    const XrHirId last = row->count ? child_of(view, body, row->count - 1) : 0;
    return node_at(view, last)->kind == XR_HIR_NODE_EVALUATE ? child_of(view, last, 0) : 0;
}

/* A choice can join values of different types. Follow each arm to its own
 * read, but keep an outer projection: (a ? b : c).x reads a field either way. */
static bool visit_places(const HirPlaces *walk, XrHirId expression, XrHirId value, bool part) {
    const XrHirTreeView *view = walk->view;
    const XrHirNode *row = node_at(view, expression);
    const XrHirId first = child_of(view, expression, 0);
    const XrHirId read = value ? value : expression;
    XrHirId whole = 0;
    switch ((XrHirNodeKind)row->kind) {
    case XR_HIR_NODE_CONVERT: case XR_HIR_NODE_CAST: case XR_HIR_NODE_TRY:
        return visit_places(walk, first, value, part);
    case XR_HIR_NODE_UNSAFE:
        return visit_places(walk, result_of(view, first), value, part);
    case XR_HIR_NODE_CONDITIONAL:
        return visit_places(walk, child_of(view, expression, 1), value, part) &&
            visit_places(walk, child_of(view, expression, 2), value, part);
    case XR_HIR_NODE_OPTIONAL_ELSE:
        return visit_places(walk, first, value, part) &&
            visit_places(walk, child_of(view, expression, 1), value, part);
    case XR_HIR_NODE_MATCH:
        for (uint32_t i = 1; i < row->count; ++i) {
            const XrHirId body = child_of(view, child_of(view, expression, i), 2);
            if (!visit_places(walk, result_of(view, body), value, part))
                return false;
        }
        return true;
    case XR_HIR_NODE_HELD:
        return node_at(view, row->data)->kind != XR_HIR_NODE_DESTRUCTURE ||
            visit_places(walk, child_of(view, row->data, 0), value, part);
    case XR_HIR_NODE_REFERENCE: case XR_HIR_NODE_THIS:
        return visit_name(walk, expression, read, part);
    case XR_HIR_NODE_OPTIONAL_SCOPE: case XR_HIR_NODE_OPTIONAL_BIND: case XR_HIR_NODE_OPTIONAL_FORCE:
        return visit_places(walk, first, read, part);
    case XR_HIR_NODE_PROJECT:
        return visit_part(walk, first, read);
    case XR_HIR_NODE_FIELD:
        return !is_stored(view, row) || visit_part(walk, first, read);
    case XR_HIR_NODE_INDEX:
        return !has_elements(view, first) || visit_part(walk, first, read);
    case XR_HIR_NODE_CALL:
        return !finds_element(view, expression, &whole) || visit_part(walk, whole, read);
    default:
        return true;
    }
}

XR_FUNC bool xr_hir_tree_check_places(const XrHirTreeView *view, XrHirId expression, bool returning,
    XrHirPlaceFn check, void *context) {
    const HirPlaces walk = {view, check, context, returning};
    return visit_places(&walk, expression, 0, false);
}

XR_FUNC bool xr_hir_tree_lent(const XrHirTreeView *view, XrHirId expression, XrHirLent *output) {
    return !xr_hir_tree_check_places(view, expression, false, first_lent, output);
}

XR_FUNC bool xr_hir_tree_placed(const XrHirTreeView *view, XrHirId expression, XrHirLent *output) {
    return !xr_hir_tree_check_places(view, expression, false, first_place, output);
}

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
    /* A name is declared after everything its value is a part of. */
    const HirPlaces walk = {view, first_lent, NULL, false};
    for (uint32_t d = 0; d < view->definition_count; ++d) {
        XrHirDefinition *name = &names[d];
        if (name->kind == XR_HIR_DEF_BINDING && name->whole && !visit_part(&walk, name->whole, name->whole) &&
            (node_at(view, name->node)->kind == XR_HIR_NODE_NAME || has_elements(view, name->whole)))
            name->flags |= XR_HIR_DEF_LENT;
    }
}
