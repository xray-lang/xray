/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_tuple_compare.inc.c - Compare tuple members in order
 *
 * KEY CONCEPT:
 *   Existing tuples pass by reference to an ordinary comparison.
 *   Its body borrows the members one at a time. Literal pairs need
 *   only the comparisons of their members, without a tuple parameter.
 */
static void put_tuple_binders(HirTyper *t, HirForm *form, uint32_t count, const char *bound) {
    for (uint32_t i = 0; i < count; ++i) {
        put(t, form, i ? ", P" : "<P");
        put_number(t, form, i);
        put(t, form, bound);
    }
    if (count) put(t, form, ">");
}

/* A wide tuple in f<U, T> might mention only T. The comparison binds T
 * as its first parameter. An unrelated U cannot acquire a new constraint. */
static uint32_t tuple_parameters(HirTyper *t, XrXirType type, uint32_t depth) {
    if (!healthy(t) || !xr_xir_type_span(&t->tree->pool, type)) return 0;
    if (depth >= HIR_CONSTANT_DEPTH) {
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
        return 0;
    }
    if (xr_xir_type_is_parameter(type))
        return UINT32_C(1) << ((uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE);
    const uint32_t index = xr_hir_type_id(type) - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (t->compared[index].parameters) return t->compared[index].parameters;
    const XrXirTypeNode *row = xr_hir_pool_node(t->tree, xr_hir_type_id(type));
    uint32_t mask = tuple_parameters(t, row->element, depth + 1);
    mask |= tuple_parameters(t, row->result, depth + 1);
    for (uint32_t p = 0; p < xr_xir_type_parameter_slots(row) && healthy(t); ++p)
        mask |= tuple_parameters(t, row->parameters[p].type, depth + 1);
    for (uint32_t p = 0; p < row->nominal.argument_count && healthy(t); ++p)
        mask |= tuple_parameters(t, row->nominal.arguments[p], depth + 1);
    t->compared[index].parameters = mask;
    return mask;
}

static XrHirTypeId tuple_comparison_shape(HirTyper *t, XrHirTypeId actual) {
    const XrXirTypeNode *tuple = xr_hir_pool_node(t->tree, actual);
    if (tuple->parameter_count > HIR_BINDER_LIMIT) {
        /* Repeated member types can share a binder. Keep the comparison
         * bound on that binder, so a refusal belongs to the caller. */
        XrXirCallableParameter *members = NULL;
        fail(t, xr_compile_resources_calloc(t->tree->resources, tuple->parameter_count, sizeof(*members),
            (void **)&members));
        if (!members) return 0;
        XrXirType known[HIR_BINDER_LIMIT];
        uint32_t count = 0, i = 0;
        for (; i < tuple->parameter_count; ++i) {
            XrXirType type = tuple->parameters[i].type;
            uint32_t p = 0;
            while (p < count && known[p] != type) ++p;
            if (p == HIR_BINDER_LIMIT) break;
            if (p == count) known[count++] = type;
            members[i].type = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + p);
        }
        if (i == tuple->parameter_count) {
            XrHirTypeId shape = xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_TUPLE,
                .parameters = members, .parameter_count = i});
            xr_compile_resources_free(members);
            return shape;
        }
        xr_compile_resources_free(members);
        if (!tuple->parameter_span) return actual;
        const uint32_t mask = tuple_parameters(t, xr_hir_type_of(actual), 0);
        XrHirTypeId with[HIR_BINDER_LIMIT] = {0};
        uint32_t used = 0;
        for (uint32_t p = 0; p < tuple->parameter_span; ++p)
            if (mask & (UINT32_C(1) << p))
                with[p] = scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + used++));
        return used == tuple->parameter_span ? actual :
            xr_hir_pool_substitute(t->tree, actual, with, tuple->parameter_span);
    }
    XrXirCallableParameter members[HIR_BINDER_LIMIT] = {{0}};
    for (uint32_t i = 0; i < tuple->parameter_count; ++i)
        members[i].type = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i);
    return xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_TUPLE,
        .parameters = members, .parameter_count = tuple->parameter_count});
}

static XrHirDefId tuple_comparison(HirTyper *t, XrHirTypeId actual, HirRelation relation) {
    if (!healthy(t)) return 0;
    const uint32_t ordinal = t->compared[actual - XR_XIR_CONSTRUCTED_TYPE_BASE].tuple;
    if (!ordinal || ordinal > t->comparison_count) return 0;
    HirTupleComparison *comparison = &t->comparisons[ordinal - 1];
    const XrHirLibrary selection = relation.collection ?
        (relation.equality ? XR_HIR_LIBRARY_SAME : XR_HIR_LIBRARY_BEFORE) :
        relation.equality ? XR_HIR_LIBRARY_EQUAL : relation.inclusive ? XR_HIR_LIBRARY_AT_MOST : XR_HIR_LIBRARY_LESS;
    XrHirDefId *written = &comparison->functions[selection - XR_HIR_LIBRARY_EQUAL];
    if (*written) return *written;
    const XrHirDefId function = library_function(t, selection);
    if (!function) return 0;
    if (relation.collection && !relation.equality && !library_function(t, XR_HIR_LIBRARY_SAME)) return 0;
    if (!comparison->shape) comparison->shape = tuple_comparison_shape(t, actual);
    const XrHirTypeId type = comparison->shape;
    if (!type || !healthy(t)) return 0;
    const XrXirTypeNode tuple = *xr_hir_pool_node(t->tree, type);
    const uint32_t count = tuple.parameter_count;
    HirForm form = {.named = {function}, .name_count = 1, .read = "compare",
        .host = naming_host(t, type, def_at(t, function)->module, 0) + 1};
    put(t, &form, "@by_type(N0, ");
    put_type(t, &form, type);
    put(t, &form, ")\nnosuspend fn compare");
    put_tuple_binders(t, &form, tuple.parameter_span, relation.equality ? ": Equal" : ": Comparable");
    put(t, &form, "(a: ");
    put_type(t, &form, type);
    put(t, &form, ", b: ");
    put_type(t, &form, type);
    put(t, &form, ") -> bool {\n");
    for (uint32_t i = 0; i < count && healthy(t); ++i)
        put_field_comparison(t, &form, 0, i + 1, relation);
    put(t, &form, relation.equality || relation.inclusive ? "    return true\n}\n" : "    return false\n}\n");
    *written = close_form(t, &form);
    return *written;
}

static void write_tuple_comparisons(HirTyper *t) {
    for (uint32_t i = 0; i < t->comparison_count && healthy(t); ++i) {
        if (!t->comparisons[i].compared) continue;
        const XrHirTypeId type = t->comparisons[i].type;
        tuple_comparison(t, type, (HirRelation){.equality = true});
        tuple_comparison(t, type, (HirRelation){.equality = true, .collection = true});
        if (t->comparisons[i].order) {
            tuple_comparison(t, type, (HirRelation){0});
            tuple_comparison(t, type, (HirRelation){.inclusive = true});
            tuple_comparison(t, type, (HirRelation){.collection = true});
        }
    }
}

static bool tuple_literal(HirTyper *t, XrHirId node, uint32_t count) {
    const XrHirNode *row = node_at(t, node);
    if (row->kind != XR_HIR_NODE_TUPLE || row->count != count) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (node_at(t, child_of(t, node, i))->kind == XR_HIR_NODE_SPREAD) return false;
    return true;
}
