/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_tree_types.inc.c - Types that the program tree has inferred
 *
 * KEY CONCEPT:
 *   The tree and the Checked form keep the same type rows in pools of their
 *   own. Only the numbers of rows and nominal declarations differ.
 */
static SourceName *source_tree_name(SourceContext *ctx, XrHirDefId id) {
    const XrHirDefinition *definition = id ? &ctx->tree->view.definitions[id - 1] : NULL;
    return definition && definition->module < ctx->module_count ?
        find_name(ctx, ctx->names[definition->module], source_tree_text(ctx, definition->name)) : NULL;
}

/* False without a diagnostic when the tree does not know the type. */
static bool source_tree_type(SourceContext *ctx, XrHirTypeId id, uint32_t depth, XrXirType *output) {
    if (!id || ctx->diagnostic.status != XR_XIR_OK) return false;
    if (depth == 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "constructed type depth exhausted");
    const XrXirTypeNode *row = xr_xir_type_node(ctx->tree->view.pool, xr_hir_type_of(id));
    if (!row) { *output = xr_hir_type_of(id); return true; }
    XrXirTypeNode node = *row;
    if (!source_tree_type(ctx, xr_hir_type_id(row->element), depth + 1, &node.element) ||
        !source_tree_type(ctx, xr_hir_type_id(row->result), depth + 1, &node.result)) return false;
    const uint32_t slots = xr_xir_type_parameter_slots(row), count = row->nominal.argument_count;
    XrXirCallableParameter *parameters = slots ? source_alloc(ctx, slots, sizeof(*parameters)) : NULL;
    XrXirType *arguments = count ? source_alloc(ctx, count, sizeof(*arguments)) : NULL;
    if ((slots && !parameters) || (count && !arguments)) return false;
    for (uint32_t p = 0; p < slots; ++p) {
        parameters[p] = row->parameters[p];
        if (!source_tree_type(ctx, xr_hir_type_id(row->parameters[p].type), depth + 1, &parameters[p].type)) return false;
    }
    for (uint32_t a = 0; a < count; ++a)
        if (!source_tree_type(ctx, xr_hir_type_id(row->nominal.arguments[a]), depth + 1, &arguments[a])) return false;
    node.parameters = parameters;
    if (row->kind == XR_XIR_TYPE_NOMINAL) {
        const SourceName *name = source_tree_name(ctx, ctx->tree->view.nominals[row->nominal.declaration]);
        if (!name || name->kind != SOURCE_NOMINAL) return false;
        if (!count) { *output = name->type; return true; }
        node.nominal = (XrXirNominalType){name->index, arguments, count, NULL, 0};
    }
    return source_intern_type(ctx, node, output);
}
