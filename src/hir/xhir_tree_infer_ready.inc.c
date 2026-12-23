/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_ready.inc.c - Which arguments speak first
 *
 * KEY CONCEPT:
 *   Two questions about an argument are kept apart. `stands_alone` tells
 *   whether its place can be left out when it is read. `is_ready` tells
 *   whether the type it then has counts before the types of literals do: a
 *   name, a field or a call of a named function counts, while `len(x)`, a cast
 *   or a lookup in a map comes after them. The order shows, because the first
 *   type found for a type parameter fixes it.
 */
static XrHirId below_conversions(HirTyper *t, XrHirId node) {
    while (node_at(t, node)->kind == XR_HIR_NODE_CONVERT)
        node = child_of(t, node, 0);
    return node;
}

/* A function named where it is declared, without type parameters of its own.
 * An imported name says so only when the module is written with it. */
static bool names_plain_function(HirTyper *t, XrHirId callee, XrHirDefId target) {
    const XrHirNode *row = node_at(t, callee);
    if (row->kind != XR_HIR_NODE_REFERENCE || own_parameters(t, target))
        return false;
    return row->count || def_at(t, row->data)->kind != XR_HIR_DEF_IMPORT;
}

static bool is_grounded(HirTyper *t, XrHirId node);

/* Native members whose result is known from the type of their object. */
static bool is_grounded_native(HirTyper *t, XrHirTypeId object, XrHirTextId name) {
    const XrXirTypeNode *type = xr_hir_pool_node(t->tree, object);
    if (!type)
        return !is_scalar(object, XR_XIR_STRING) || names(t, name, "runes") || names(t, name, "bytes");
    return type->kind == XR_XIR_TYPE_ITERATOR ||
        (type->kind == XR_XIR_TYPE_ARRAY && (names(t, name, "capacity") || names(t, name, "reserve")));
}

static bool is_grounded_call(HirTyper *t, XrHirId node) {
    const XrHirNode *row = node_at(t, node);
    const XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[row->data - 1];
    XrHirId callee = child_of(t, node, 0), object = below_conversions(t, child_of(t, callee, 0));
    if (call.form == XR_HIR_CALL_DIRECT)
        return names_plain_function(t, callee, call.target);
    if (call.form == XR_HIR_CALL_INDIRECT)
        return node_at(t, callee)->kind == XR_HIR_NODE_REFERENCE &&
            is_local_name(def_at(t, node_at(t, callee)->data)->kind);
    if (call.form != XR_HIR_CALL_METHOD || !member_row(t, callee))
        return false;
    XrHirMemberName member = *member_row(t, callee);
    XrHirDefId builtin = named_builtin(t, object);
    if (builtin)
        return names(t, member.name, "fromRune") || names(t, member.name, "join") ||
            names(t, member.name, "withCapacity") || names(t, def_at(t, builtin)->name, "Ptr") ||
            names(t, def_at(t, builtin)->name, "MutPtr") ||
            (names(t, def_at(t, builtin)->name, "JSON") && !json_is_generic(t, member.name));
    bool literal = digits_of(t, object) && node_at(t, object)->kind != XR_HIR_NODE_BINARY;
    uint32_t kind = node_at(t, object)->kind;
    if (!is_grounded(t, object) && !literal && kind != XR_HIR_NODE_BOOL && kind != XR_HIR_NODE_RUNE &&
        (kind != XR_HIR_NODE_STRING || !names(t, member.name, "runes")))
        return false;
    if (member.target)
        return def_at(t, member.target)->kind == XR_HIR_DEF_METHOD && !own_parameters(t, member.target);
    return member.native && is_grounded_native(t, node_at(t, object)->type, member.name);
}

/* Whether the type of a value follows from names alone. */
static bool is_grounded(HirTyper *t, XrHirId node) {
    node = below_conversions(t, node);
    const XrHirNode row = *node_at(t, node);
    XrHirId first = below_conversions(t, child_of(t, node, 0));
    switch ((XrHirNodeKind)row.kind) {
    case XR_HIR_NODE_THIS: case XR_HIR_NODE_TYPE_TEST: case XR_HIR_NODE_BYTES: return true;
    case XR_HIR_NODE_REFERENCE: {
        const XrHirDefinition *named = def_at(t, subject_of(t, row.data));
        return is_local_name(named->kind) ||
            (named->kind == XR_HIR_DEF_FUNCTION && def_at(t, named->parent)->kind != XR_HIR_DEF_MODULE);
    }
    case XR_HIR_NODE_OPTIONAL_FORCE: case XR_HIR_NODE_COPY: case XR_HIR_NODE_MOVE: return is_grounded(t, first);
    case XR_HIR_NODE_AWAIT:
        return is_grounded(t, first) && xr_hir_pool_is(t->tree, node_at(t, first)->type, XR_XIR_TYPE_TASK);
    case XR_HIR_NODE_UNSAFE: {
        uint32_t count = node_at(t, first)->count;
        if (node_at(t, first)->kind != XR_HIR_NODE_BLOCK)
            return false;
        XrHirId last = count ? child_of(t, first, count - 1) : 0;
        return node_at(t, last)->kind != XR_HIR_NODE_EVALUATE || is_grounded(t, child_of(t, last, 0));
    }
    case XR_HIR_NODE_COMPTIME: case XR_HIR_NODE_GO: {
        const XrHirNode *inner = node_at(t, first);
        if (inner->kind != XR_HIR_NODE_CALL || !inner->data)
            return row.kind == XR_HIR_NODE_COMPTIME && inner->kind == XR_HIR_NODE_BOOL;
        const XrHirCall *call = &HIR_ROWS(CALLS, XrHirCall)[inner->data - 1];
        return call->form == XR_HIR_CALL_DIRECT && names_plain_function(t, child_of(t, first, 0), call->target);
    }
    case XR_HIR_NODE_INDEX:
        return is_grounded(t, first) && !xr_hir_pool_is(t->tree, node_at(t, first)->type, XR_XIR_TYPE_MAP);
    case XR_HIR_NODE_FIELD: {
        const XrHirMemberName *member = member_row(t, node);
        return member && is_grounded(t, first) && (member->target ?
            def_at(t, member->target)->kind == XR_HIR_DEF_FIELD :
            xr_hir_pool_is(t->tree, node_at(t, first)->type, XR_XIR_TYPE_ARRAY));
    }
    case XR_HIR_NODE_CALL: return row.data && is_grounded_call(t, node);
    default: return false;
    }
}

static bool is_ready(HirTyper *t, XrHirId node);

/* Digits take the type of what stands beside them, and a shift the type of its
 * left side. A long sum is as deep as it is long, so its left side is walked
 * in a loop. */
static bool is_ready_sum(HirTyper *t, XrHirId node) {
    for (;;) {
        const XrHirNode *row = node_at(t, node);
        XrHirId first = below_conversions(t, child_of(t, node, 0)), second = child_of(t, node, 1);
        if (!is_shift(row->data) && !digits_of(t, below_conversions(t, second)) && !is_ready(t, second))
            return false;
        if (digits_of(t, first))
            return !is_shift(row->data);
        if (node_at(t, first)->kind != XR_HIR_NODE_BINARY || node_at(t, first)->data >= XR_HIR_EQUAL)
            return is_ready(t, first);
        node = first;
    }
}

/* Whether the type of an argument that was read counts before literals do. */
static bool is_ready(HirTyper *t, XrHirId node) {
    node = below_conversions(t, node);
    const XrHirNode row = *node_at(t, node);
    XrHirId first = below_conversions(t, child_of(t, node, 0)), second = below_conversions(t, child_of(t, node, 1));
    bool ready;
    if (!row.type || t->depth > HIR_INFER_DEPTH)
        return false;
    switch ((XrHirNodeKind)row.kind) {
    case XR_HIR_NODE_BOOL: case XR_HIR_NODE_RUNE: case XR_HIR_NODE_STRING: case XR_HIR_NODE_RANGE:
    case XR_HIR_NODE_LOGICAL: return true;
    case XR_HIR_NODE_UNARY: return row.data == XR_HIR_NOT;
    case XR_HIR_NODE_BINARY:
        if (row.data >= XR_HIR_EQUAL)
            return true;
        ++t->depth;
        ready = is_ready_sum(t, node);
        --t->depth;
        return ready;
    case XR_HIR_NODE_OPTIONAL_FORCE: case XR_HIR_NODE_TRY: return is_ready(t, first);
    case XR_HIR_NODE_CONDITIONAL: return is_ready(t, second) && is_ready(t, child_of(t, node, 2));
    case XR_HIR_NODE_ASSIGN:
        return node_at(t, first)->kind == XR_HIR_NODE_REFERENCE && (is_ready(t, second) || digits_of(t, second));
    case XR_HIR_NODE_MATCH:
        for (uint32_t i = 1; i < row.count; ++i)
            if (!is_ready(t, child_of(t, child_of(t, node, i), 2)))
                return false;
        return row.count > 1;
    default: return is_grounded(t, node);
    }
}

/* Whether an expression can be read before its place has a type. */
static bool stands_alone(HirTyper *t, XrHirId node) {
    const XrHirNode row = *node_at(t, node);
    XrHirId first = child_of(t, node, 0);
    if (digits_of(t, node))
        return false;
    switch ((XrHirNodeKind)row.kind) {
    case XR_HIR_NODE_ARRAY: case XR_HIR_NODE_MAP: case XR_HIR_NODE_TUPLE: case XR_HIR_NODE_CLOSURE:
    case XR_HIR_NODE_NULL: case XR_HIR_NODE_AGGREGATE: case XR_HIR_NODE_VARIANT: case XR_HIR_NODE_SPREAD:
    case XR_HIR_NODE_ARRAY_REPEAT: case XR_HIR_NODE_SLICE: case XR_HIR_NODE_OPTIONAL_ELSE: return false;
    case XR_HIR_NODE_BINARY:
        for (; node_at(t, node)->kind == XR_HIR_NODE_BINARY && node_at(t, node)->data < XR_HIR_EQUAL;
             node = child_of(t, node, 0)) {
            XrHirId second = child_of(t, node, 1);
            if (!is_shift(node_at(t, node)->data) && !digits_of(t, second) && !stands_alone(t, second))
                return false;
        }
        return digits_of(t, node) || node_at(t, node)->kind == XR_HIR_NODE_BINARY || stands_alone(t, node);
    case XR_HIR_NODE_REFERENCE: {
        XrHirDefId named = subject_of(t, row.data);
        return def_at(t, named)->kind != XR_HIR_DEF_VARIANT || !own_parameters(t, def_at(t, named)->parent);
    }
    case XR_HIR_NODE_CONDITIONAL:
        return stands_alone(t, child_of(t, node, 1)) && stands_alone(t, child_of(t, node, 2));
    case XR_HIR_NODE_COPY: case XR_HIR_NODE_MOVE: case XR_HIR_NODE_TRY: case XR_HIR_NODE_COMPTIME:
        return stands_alone(t, first);
    case XR_HIR_NODE_UNSAFE: {
        uint32_t count = node_at(t, first)->count;
        if (node_at(t, first)->kind != XR_HIR_NODE_BLOCK || !count)
            return node_at(t, first)->kind == XR_HIR_NODE_BLOCK || stands_alone(t, first);
        XrHirId last = child_of(t, first, count - 1);
        return node_at(t, last)->kind != XR_HIR_NODE_EVALUATE || stands_alone(t, child_of(t, last, 0));
    }
    case XR_HIR_NODE_MATCH:
        for (uint32_t i = 1; i < row.count; ++i) {
            XrHirId value = child_of(t, child_of(t, node, i), 2);
            if (node_at(t, value)->kind == XR_HIR_NODE_BLOCK || !stands_alone(t, value))
                return false;
        }
        return true;
    case XR_HIR_NODE_CALL: {
        if (!row.data)
            return true;
        const XrHirCall *call = &HIR_ROWS(CALLS, XrHirCall)[row.data - 1];
        if (call->form == XR_HIR_CALL_METHOD) {
            const XrHirMemberName *member = member_row(t, first);
            return call->arguments || !member || !named_builtin(t, child_of(t, first, 0)) ||
                (!json_is_generic(t, member->name) && !names(t, member->name, "withCapacity"));
        }
        if (call->form != XR_HIR_CALL_DIRECT && call->form != XR_HIR_CALL_CONSTRUCT)
            return true;
        XrHirDefId subject = subject_of(t, call->target);
        uint32_t kind = def_at(t, subject)->kind;
        return call->arguments || (!own_parameters(t, subject) && kind != XR_HIR_DEF_BUILTIN_TYPE);
    }
    default: return true;
    }
}
