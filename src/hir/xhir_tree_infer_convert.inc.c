/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_convert.inc.c - Values in a place of another type
 */

/* A class value may stand where one of its bases is asked for. */
static bool is_below(HirTyper *t, XrHirTypeId actual, XrHirTypeId wanted) {
    XrHirDefId below = xr_hir_pool_definition(t->tree, actual), above = xr_hir_pool_definition(t->tree, wanted);
    if (!below || !above || def_at(t, below)->kind != XR_HIR_DEF_CLASS)
        return false;
    for (uint32_t step = 0; below && step < XR_HIR_LINK_LIMIT; ++step, below = base_of(t, below))
        if (below == above)
            return step != 0;
    return false;
}

static bool is_member(HirTyper *t, XrHirTypeId actual, XrHirTypeId wanted) {
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, wanted);
    if (!node || node->kind != XR_XIR_TYPE_DATA_UNION)
        return false;
    for (uint32_t i = 0; i < node->parameter_count; ++i)
        if (node->parameters[i].type == xr_hir_type_of(actual))
            return true;
    return false;
}

static bool widens(XrXirType actual, XrXirType wanted) {
    if (actual == XR_XIR_F32)
        return wanted == XR_XIR_F64;
    return xr_xir_type_is_integer(actual) && xr_xir_type_is_integer(wanted) &&
        xr_xir_integer_signed(actual) == xr_xir_integer_signed(wanted) &&
        xr_xir_integer_bits(actual) < xr_xir_integer_bits(wanted);
}

static bool is_json_scalar(XrXirType type) {
    return type == XR_XIR_BOOL || type == XR_XIR_I64 || type == XR_XIR_F64 || type == XR_XIR_STRING;
}

/* A function value may promise more than its place asks for. */
static bool promises(HirTyper *t, XrHirTypeId actual, XrHirTypeId wanted) {
    const XrXirCompileContext context = {t->tree->resources, xr_xir_compile_default_limits()};
    return xr_xir_held_signature(&t->tree->pool, xr_hir_type_of(actual)) &&
        xr_xir_held_signature(&t->tree->pool, xr_hir_type_of(wanted)) &&
        xr_hir_pool_answers(t->tree, xr_xir_compile_callable_weakening(&context, &t->tree->pool,
            xr_hir_type_of(actual), xr_hir_type_of(wanted)));
}

/* Whether a value of one type may stand in a place of another. */
static bool converts(HirTyper *t, XrHirTypeId actual, XrHirTypeId wanted) {
    if (is_scalar(wanted, XR_XIR_JSON_VALUE))
        return is_json_scalar(xr_hir_type_of(actual));
    if (is_member(t, actual, wanted) || is_below(t, actual, wanted) || is_implemented(t, actual, wanted))
        return true;
    if (xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_NULLABLE)) {
        XrHirTypeId element = xr_hir_pool_element(t->tree, wanted);
        return element == actual || is_below(t, actual, element) || promises(t, actual, element) ||
            promises(t, actual, wanted);
    }
    if (is_scalar(wanted, XR_XIR_ERROR))
        return def_at(t, xr_hir_pool_definition(t->tree, actual))->kind == XR_HIR_DEF_ENUM ||
            xr_xir_type_is_parameter(xr_hir_type_of(actual));
    if (xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_PTR) && xr_hir_pool_is(t->tree, actual, XR_XIR_TYPE_MUT_PTR))
        return xr_hir_pool_element(t->tree, wanted) == xr_hir_pool_element(t->tree, actual);
    return widens(xr_hir_type_of(actual), xr_hir_type_of(wanted)) || promises(t, actual, wanted);
}

/* The node that gives `node` in the type its place wants. */
static XrHirId converted(HirTyper *t, XrHirId node, XrHirTypeId wanted) {
    XrHirNode *row = xr_hir_tree_append(t->tree, XR_HIR_TABLE_NODES, 1);
    XrHirSpan *span = row ? xr_hir_tree_append(t->tree, XR_HIR_TABLE_SPANS, 1) : NULL;
    uint32_t first = HIR_COUNT(LINKS), *link = span ? xr_hir_tree_append(t->tree, XR_HIR_TABLE_LINKS, 1) : NULL;
    if (!link)
        return node;
    *link = node;
    *span = HIR_ROWS(SPANS, XrHirSpan)[node - 1];
    row = node_at(t, HIR_COUNT(NODES));
    *row = (XrHirNode){.kind = XR_HIR_NODE_CONVERT, .flags = XR_HIR_FLAG_SYNTHESIZED,
        .origin = node_at(t, node)->origin, .type = wanted, .first = first, .count = 1};
    return HIR_COUNT(NODES);
}

/* The place of a task whose result is known and whose errors are not. No task
 * lets out the unit type, so that stands for the errors. */
static XrHirTypeId awaited_place(HirTyper *t, XrHirTypeId result) {
    return result && result != HIR_FREE ? xr_hir_pool_pair(t->tree, XR_XIR_TYPE_TASK, result, scalar(XR_XIR_UNIT)) :
        HIR_FREE;
}

static bool is_awaited_place(HirTyper *t, XrHirTypeId wanted) {
    return xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_TASK) &&
        xr_hir_pool_node(t->tree, wanted)->result == XR_XIR_UNIT;
}

static XrHirTypeId named_function(HirTyper *t, XrHirTypeId type, XrHirTypeId wanted);
static XrHirTypeId place_child(HirTyper *t, XrHirId node, uint32_t at, XrHirTypeId actual, XrHirTypeId wanted);

/* A function that was read before its place was known promises what the place
 * asks for all the same. */
static XrHirTypeId function_in_place(HirTyper *t, XrHirId node, XrHirTypeId type, XrHirTypeId wanted) {
    const XrHirNode *value = node_at(t, node);
    bool made = value->kind == XR_HIR_NODE_CLOSURE;
    if (value->kind == XR_HIR_NODE_REFERENCE) {
        const uint8_t kind = def_at(t, subject_of(t, value->data))->kind;
        made = kind == XR_HIR_DEF_FUNCTION || kind == XR_HIR_DEF_METHOD || kind == XR_HIR_DEF_BUILTIN_FUNCTION;
    }
    if (value->kind == XR_HIR_NODE_CONDITIONAL && xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_CALLABLE)) {
        for (uint32_t arm = 1; arm < 3; ++arm)
            (void)place_child(t, node, arm, node_at(t, child_of(t, node, arm))->type, wanted);
        return set_type(t, node, wanted);
    }
    return made && type ? set_type(t, node, named_function(t, type, wanted)) : type;
}

/* Puts a child whose own type is known in its place. */
static XrHirTypeId place_child(HirTyper *t, XrHirId node, uint32_t at, XrHirTypeId actual, XrHirTypeId wanted) {
    XrHirId child = child_of(t, node, at);
    if (wanted == HIR_FREE || actual == wanted || is_awaited_place(t, wanted) || !healthy(t))
        return actual;
    actual = function_in_place(t, child, actual, wanted);
    if (actual == wanted)
        return actual;
    if (child == t->path_root && actual == json_object(t))
        return actual; /* the path starts at an object */
    if (!actual || !wanted || !converts(t, actual, wanted))
        return set_type(t, child, 0);
    XrHirId place = converted(t, child, wanted);
    if (healthy(t))
        HIR_ROWS(LINKS, XrHirId)[node_at(t, node)->first + at] = place;
    return wanted;
}

/* The type of a child in its place. */
static XrHirTypeId infer_child(HirTyper *t, XrHirId node, uint32_t at, XrHirTypeId wanted) {
    XrHirId child = child_of(t, node, at);
    return child ? place_child(t, node, at, infer(t, child, wanted), wanted) : 0;
}

/* The type of a child whose value is kept. The type of a function in it says
 * whether a call waits, for the calls do not see the function. */
static XrHirTypeId keep_child(HirTyper *t, XrHirId node, uint32_t at, XrHirTypeId actual) {
    return place_child(t, node, at, actual, xr_hir_pool_settled(t->tree, actual));
}

/* The type a collection or function literal is read in, without the optional
 * around it. */
static XrHirTypeId without_optional(HirTyper *t, XrHirTypeId wanted) {
    return wanted != HIR_FREE && xr_hir_pool_is(t->tree, wanted, XR_XIR_TYPE_NULLABLE) ?
        xr_hir_pool_element(t->tree, wanted) : wanted;
}

static bool has_elements(HirTyper *t, XrHirTypeId type) {
    static const uint8_t kinds[] = {XR_XIR_TYPE_ARRAY, XR_XIR_TYPE_FIXED_ARRAY, XR_XIR_TYPE_SLICE,
        XR_XIR_TYPE_MUT_SLICE};
    for (size_t i = 0; i < sizeof(kinds); ++i)
        if (xr_hir_pool_is(t->tree, type, (XrXirTypeKind)kinds[i]))
            return true;
    return false;
}

static void infer_children(HirTyper *t, XrHirId node, uint32_t from, XrHirTypeId wanted) {
    for (uint32_t i = from; i < node_at(t, node)->count && healthy(t); ++i)
        (void)infer_child(t, node, i, wanted);
}
