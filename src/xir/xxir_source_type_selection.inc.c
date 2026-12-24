/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_type_selection.inc.c - Functions that stand for another by type
 *
 * KEY CONCEPT:
 *   A row is written where its implementation is declared, while the types of
 *   its form are in scope. Its function can be declared later, so the rows
 *   find theirs once every function has a number.
 */
/* Set on the number of a function that the program already knows. The other
 * rows name a definition of the tree, and those numbers stay below this bit. */
enum { SOURCE_TYPE_SELECTION_BOUND = 1 << 30 };

static bool source_type_selection_add(SourceContext *ctx, XrXirTypeSelection row) {
    XrXirTypeSelection *rows = source_query_append(ctx, ctx->type_selections, &ctx->type_selection_count,
        &ctx->type_selection_capacity, sizeof(*rows));
    if (!rows) return false;
    ctx->type_selections = rows;
    rows[ctx->type_selection_count - 1] = row;
    return true;
}

/* The type of a row: that of its one argument, or the tuple of several. */
static bool source_type_selection_form(SourceContext *ctx, SourceNode *node, const XrHirAttribute *attribute,
    XrXirType *form) {
    int count;
    SourceTypeRef **types = source_type_list(ctx, attribute->types, &count);
    if (!count || count > XIR_TYPE_SELECTION_BINDERS)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "@by_type lists the type arguments that it is for");
    XrXirCallableParameter *parts = source_alloc(ctx, (size_t)count, sizeof(*parts));
    if (!parts) return false;
    for (int t = 0; t < count; ++t)
        if (!source_type(ctx, types[t], &parts[t].type)) return false;
    *form = parts[0].type;
    return count == 1 || source_intern_type(ctx, (XrXirTypeNode){.kind = XR_XIR_TYPE_TUPLE, .parameters = parts,
        .parameter_count = (uint32_t)count}, form);
}

/* The function of a pending row is a definition of the tree. */
static bool source_type_selection_declare(SourceContext *ctx, SourceNode *node, uint32_t index) {
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    for (int a = 0; a < decl.attr_count; ++a) {
        const XrHirAttribute *attribute = &decl.attributes[a];
        if (attribute->kind != ATTR_BY_TYPE) continue;
        const XrModuleSpec *spec = &ctx->graph->specs[ctx->module];
        if (spec->authority.kind != XR_MODULE_IDENTITY_STDLIB && !spec->host)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "@by_type declares only functions of the standard library");
        if (!decl.is_nosuspend || decl.is_unsafe || decl.is_extern)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a @by_type function is a plain nosuspend function");
        if (!attribute->text) {
            if (!decl.type_param_count)
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a function chosen by type has type parameters");
            const XrXirTypeSelection own = {.function = index | SOURCE_TYPE_SELECTION_BOUND, .implementation = index,
                .form = XR_XIR_UNIT};
            if (!source_type_selection_add(ctx, own)) return false;
            continue;
        }
        XrHirDefId target = attribute->target;
        if (!target || ctx->tree->view.definitions[target - 1].kind != XR_HIR_DEF_FUNCTION)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "@by_type names no function");
        XrXirTypeSelection row = {.function = target, .implementation = index};
        if (!source_type_selection_form(ctx, node, attribute, &row.form) || !source_type_selection_add(ctx, row))
            return false;
    }
    return true;
}

static bool source_type_selection_target(SourceContext *ctx, XrXirTypeSelection *row) {
    if (row->function & SOURCE_TYPE_SELECTION_BOUND) {
        row->function &= ~SOURCE_TYPE_SELECTION_BOUND;
        return true;
    }
    const XrHirDefinition *definition = &ctx->tree->view.definitions[row->function - 1];
    const SourceName *symbol = find_name(ctx, ctx->names[definition->module], source_tree_text(ctx, definition->name));
    if (!symbol || symbol->kind != SOURCE_FUNCTION)
        return source_fail(ctx, ctx->bodies[row->implementation].node, XR_XIR_BAD_TYPE, "@by_type names no function");
    row->function = symbol->index;
    return true;
}

/* The rows of one function stand together and keep the order they came in. */
static bool source_type_selections_bind(SourceContext *ctx) {
    uint32_t count = ctx->type_selection_count;
    if (!count) return true;
    uint32_t *first = source_scratch(ctx, ctx->function_count + 1, sizeof(*first), true);
    XrXirTypeSelection *rows = source_alloc(ctx, count, sizeof(*rows));
    bool bound = first && rows;
    for (uint32_t r = 0; bound && r < count; ++r) {
        bound = source_type_selection_target(ctx, &ctx->type_selections[r]);
        if (bound) ++first[ctx->type_selections[r].function + 1];
    }
    for (uint32_t f = 0; bound && f < ctx->function_count; ++f) first[f + 1] += first[f];
    for (uint32_t r = 0; bound && r < count; ++r)
        rows[first[ctx->type_selections[r].function]++] = ctx->type_selections[r];
    xr_compile_resources_free(first);
    if (!bound) return false;
    source_retire_array(ctx, ctx->type_selections);
    ctx->type_selections = rows;
    return true;
}
