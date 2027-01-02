/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_tree.inc.c - The program tree of one construction and its walk
 *
 * KEY CONCEPT:
 *   Children are pointers here, and a reader never meets a row that stands
 *   for no text of its own: a conversion, a wrapper around an item or the
 *   formatting of a template part gives way to what it holds.
 */
static void source_tree_free(SourceTree *tree) {
    if (!tree) return;
    xr_compile_resources_free(tree->links);
    xr_compile_resources_free(tree->parameters);
    xr_compile_resources_free(tree->accesses);
    xr_compile_resources_free(tree->labels);
    xr_compile_resources_free(tree->names);
    xr_compile_resources_free(tree->name_spans);
    xr_hir_captures_free(tree->captures);
    xr_hir_tree_free(tree->tree);
    xr_compile_resources_free(tree);
}
static const SourceNode *source_linked_node(const XrHirTreeView *view, XrHirId id) {
    if (!id) return NULL;
    const XrHirNode *row = &view->nodes[id - 1];
    while (row->kind == XR_HIR_NODE_CONVERT || row->kind == XR_HIR_NODE_DECLARE || row->kind == XR_HIR_NODE_FORMAT)
        row = &view->nodes[view->links[row->first] - 1];
    return (const SourceNode *)row;
}
static void source_link_nodes(SourceTree *tree) {
    const XrHirTreeView *view = &tree->view;
    const SourceNode **links = tree->links;
    for (uint32_t n = 0; n < view->node_count; ++n) {
        const XrHirNode *row = &view->nodes[n];
        for (uint32_t i = 0; i < row->count; ++i) {
            /* The keys of a map stand before its values. */
            uint32_t at = row->kind != XR_HIR_NODE_MAP ? i : i % 2 ? row->count / 2 + i / 2 : i / 2;
            const SourceNode *child = source_linked_node(view, view->links[row->first + i]);
            if (!child && row->kind == XR_HIR_NODE_DESTRUCTURE) child = &source_skipped.node;
            links[row->first + at] = child;
        }
    }
}
static void source_link_types(SourceTree *tree) {
    const XrHirTreeView *view = &tree->view;
    const SourceTypeRef **links = tree->links;
    for (uint32_t t = 0; t < view->type_count; ++t)
        for (uint32_t i = 0; i < view->types[t].count; ++i) {
            const XrHirSyntaxId id = view->links[view->types[t].first + i];
            links[view->types[t].first + i] = id ? (const SourceTypeRef *)&view->types[id - 1] : NULL;
        }
}
/* An import that names no module stays unresolved in the tree and is refused
 * where it is written. A resolver that could not finish stops the check. */
static bool source_tree_import(void *owner, uint32_t module, const char *specifier, uint32_t *target) {
    SourceContext *ctx = owner;
    const XrModuleGraph *graph = ctx->graph;
    if (graph->specs[module].host) {
        const int named = xr_module_graph_written_import(graph, (int)module, specifier);
        *target = named < 0 ? 0 : (uint32_t)named;
        return named >= 0;
    }
    XrModuleId id = {0};
    char *error = NULL;
    int index = -1;
    XrModuleStatus status = xr_module_resolve_import(graph->resolver, &graph->specs[module], specifier, &id, &error);
    if (status == XR_MODULE_OK) status = xr_compile_module_graph_find(graph, id.canonical, &index);
    xr_compile_resources_free(error);
    xr_compile_module_id_cleanup(&id);
    if (status != XR_MODULE_OK) {
        index = -1;
        if (status != XR_MODULE_NOT_FOUND && status != XR_MODULE_INVALID)
            source_module_fail(ctx, NULL, status, "import resolution failed");
    }
    *target = index < 0 ? 0 : (uint32_t)index;
    return index >= 0;
}
static bool source_tree_table(SourceContext *ctx, void *slot, uint32_t count, size_t size) {
    XrCompileResourceStatus status = xr_compile_resources_calloc(ctx->compile.resources, count ? count : 1, size, slot);
    return status == XR_COMPILE_RESOURCE_OK ||
        source_fail(ctx, NULL, xir_compile_resource_status(status), "program tree allocation failed");
}
static bool source_tree_fill(SourceContext *ctx, SourceTree *tree) {
    const XrHirTreeView *view = &tree->view;
    if (!source_tree_table(ctx, &tree->links, view->link_count, sizeof(void *)) ||
        !source_tree_table(ctx, &tree->parameters, view->definition_count, sizeof(*tree->parameters)) ||
        !source_tree_table(ctx, &tree->accesses, view->argument_count, sizeof(*tree->accesses)) ||
        !source_tree_table(ctx, &tree->labels, view->argument_count, sizeof(*tree->labels)) ||
        !source_tree_table(ctx, &tree->names, view->member_count, sizeof(*tree->names)) ||
        !source_tree_table(ctx, &tree->name_spans, view->member_count, sizeof(*tree->name_spans))) return false;
    source_link_nodes(tree);
    source_link_types(tree);
    for (uint32_t d = 0; d < view->definition_count; ++d)
        tree->parameters[d] = (SourceGenericParameter *)&view->definitions[d];
    for (uint32_t a = 0; a < view->argument_count; ++a) {
        const XrHirArgument *row = &view->arguments[a];
        tree->accesses[a] = (XrCallArgAccess)row->access;
        tree->labels[a] = (SourceArgumentLabel){row->label ? view->bytes + view->texts[row->label - 1].offset : NULL,
            {(int)row->line, (int)row->column}};
    }
    for (uint32_t m = 0; m < view->member_count; ++m) {
        const XrHirMemberName *row = &view->members[m];
        tree->names[m] = row->name ? view->bytes + view->texts[row->name - 1].offset : NULL;
        tree->name_spans[m] = (XrNameSpan){(int)row->line, (int)row->column};
    }
    return source_request_poll(ctx, NULL);
}
static bool source_tree_outline(SourceContext *, uint32_t, const XrHirOutline **);
/* Every module that the graph has now. */
static bool source_tree_modules(SourceContext *ctx, const XrHirTreeModule **modules, uint32_t *count) {
    const uint32_t known = *count, present = (uint32_t)ctx->graph->spec_count;
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (known == present) return true;
    XrHirTreeModule *rows = source_alloc(ctx, present, sizeof(*rows));
    if (!rows) return false;
    for (uint32_t m = 0; m < present; ++m) {
        const XrModuleSpec *spec = &ctx->graph->specs[m];
        rows[m] = (XrHirTreeModule){spec->canonical, spec->ast,
            spec->authority.kind == XR_MODULE_IDENTITY_STDLIB ? spec->authority.namespace_id : NULL, NULL, (uint32_t)spec->host};
        if (m >= known && !spec->ast && !source_tree_outline(ctx, m, &rows[m].outline)) return false;
        if (m < known) rows[m].outline = (*modules)[m].outline;
    }
    *modules = rows;
    *count = present;
    return true;
}
static uint32_t source_tree_library(void *, uint32_t, const char *, const char *, const XrHirTreeModule **, uint32_t *);
static uint32_t source_tree_write(void *, uint32_t, const char *, const uint32_t *, uint32_t, const XrHirTreeModule **, uint32_t *);
static void source_tree_unread(SourceContext *ctx, uint32_t module, XrXirTreeFactsModule *row) {
    const XrModuleSpec *spec = &ctx->graph->specs[module];
    const int count = spec->unread_count;
    XrXirSourceRange *parts = count ? source_alloc(ctx, (size_t)count, sizeof(*parts)) : NULL;
    for (int u = 0; parts && u < count; ++u) {
        const XrUnreadText *part = &spec->unread[u];
        parts[u] = (XrXirSourceRange){module, part->line, part->column, part->end_line, part->end_column};
    }
    row->unread = parts;
    row->unread_count = parts ? (uint32_t)count : 0;
}
/* An editor asks what the names mean. Nothing is constructed for it, so the
 * mistakes of the program are in nobody's way. */
static bool source_tree_facts(SourceContext *ctx) {
    const XrHirTreeView *view = &ctx->tree->view;
    XrXirTreeFactsModule *modules = source_alloc(ctx, view->module_count, sizeof(*modules));
    for (uint32_t m = 0; modules && m < view->module_count; ++m) {
        const XrModuleSpec *spec = &ctx->graph->specs[m];
        modules[m] = (XrXirTreeFactsModule){
            {spec->canonical, spec->source_path, spec->source_content_fingerprint}, spec->host, NULL, 0};
        source_tree_unread(ctx, m, &modules[m]);
    }
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    const XrXirStatus status = xr_xir_tree_facts_build(&ctx->compile, view, modules, ctx->facts);
    return status == XR_XIR_OK || source_fail(ctx, NULL, status, "program facts could not be collected");
}
/* Build the tree of the program. The graph is complete afterwards: a module
 * that only a name or a type of the program needs has come in. */
static bool source_tree_open(SourceContext *ctx) {
    XrHirTreeInput input = {.resources = ctx->compile.resources, .control = ctx->request,
        .import = source_tree_import, .library = source_tree_library, .write = source_tree_write, .owner = ctx,
        .describe = ctx->facts != NULL, .wanted = ctx->graph->wanted};
    XrHirTree *built = NULL;
    SourceTree *tree = NULL;
    if (!source_tree_modules(ctx, &input.modules, &input.module_count)) return false;
    XrCompileResourceStatus status = xr_hir_tree_build(&input, &built);
    if (status == XR_COMPILE_RESOURCE_OK) status = xr_hir_tree_infer(built, ctx->request);
    if (ctx->diagnostic.status == XR_XIR_OK && status != XR_COMPILE_RESOURCE_OK)
        source_fail(ctx, NULL, xir_compile_resource_status(status), "program tree construction failed");
    if (ctx->diagnostic.status != XR_XIR_OK || !source_tree_table(ctx, &tree, 1, sizeof(*tree))) {
        xr_hir_tree_free(built);
        return false;
    }
    tree->tree = built;
    tree->view = *xr_hir_tree_view(built);
    ctx->tree = tree;
    if (ctx->facts) return source_tree_facts(ctx);
    if (!source_mistakes_apply(ctx)) return false;
    return source_tree_fill(ctx, tree);
}
/* The program of a module, or what a stage reads of it. A checked module has none. */
static SourceNode *source_module_root(const SourceContext *ctx, uint32_t module) {
    if (ctx->roots) return ctx->roots[module];
    const XrHirId root = ctx->tree->view.modules[module].root;
    return root ? (SourceNode *)&ctx->tree->view.nodes[root - 1] : NULL;
}

static bool source_module_declares(const SourceContext *ctx, uint32_t module, const SourceNode *node) {
    const SourceNode *root = source_module_root(ctx, module);
    for (uint32_t i = 0; root && i < root->row.count; ++i)
        if (source_child(ctx, root, i) == node) return node != NULL;
    return false;
}

/* ---- The nodes and written types right under a node ---- */

typedef struct SourceWalk {
    const SourceContext *ctx;
    SourceChildFn child;
    SourceTypeRefFn type;
    void *owner;
    bool stopped;
    uint32_t depth;
} SourceWalk;
static void source_walk_node(SourceWalk *walk, SourceNode *node) {
    if (node && walk->child && !walk->stopped) walk->stopped = !walk->child(node, walk->owner);
}
static void source_walk_nodes(SourceWalk *walk, SourceNode **nodes, int count) {
    for (int i = 0; i < count; ++i) source_walk_node(walk, nodes[i]);
}
static void source_walk_type(SourceWalk *walk, const SourceTypeRef *type) {
    if (!type || walk->stopped) return;
    if (walk->type && (walk->depth == 256 || !walk->type(type, walk->owner))) {
        walk->stopped = true;
        return;
    }
    ++walk->depth;
    if (type->row.length) source_walk_node(walk, (SourceNode *)&walk->ctx->tree->view.nodes[type->row.length - 1]);
    for (uint32_t i = 0; i < type->row.count; ++i) source_walk_type(walk, source_type_children(walk->ctx, type)[i]);
    --walk->depth;
}
static void source_walk_types(SourceWalk *walk, SourceTypeRef **types, int count) {
    for (int i = 0; i < count; ++i) source_walk_type(walk, types[i]);
}
static void source_walk_type_parameters(SourceWalk *walk, SourceGenericParameter **parameters, int count) {
    for (int i = 0; walk->type && i < count; ++i) {
        SourceGenericParameterForm parameter = source_generic_parameter_form(walk->ctx, parameters[i]);
        source_walk_types(walk, parameter.constraints, parameter.constraint_count);
    }
}
static void source_walk_callable(SourceWalk *walk, const SourceNode *node) {
    const SourceMethodDeclForm form = source_method_decl_form(walk->ctx, node);
    const bool interface = source_is_interface_method(walk->ctx, node);
    for (int i = 0; i < form.param_count; ++i) {
        const SourceParameterForm parameter = source_parameter_form(walk->ctx, form.params[i]);
        if (walk->type) source_walk_type(walk, parameter.type);
        source_walk_node(walk, parameter.default_value);
    }
    if (!interface) source_walk_type(walk, form.return_type);
    source_walk_type(walk, form.throws_clause.type);
    source_walk_type_parameters(walk, form.type_params, form.type_param_count);
    if (interface) source_walk_type(walk, form.return_type);
    for (int i = 0; walk->type && i < form.condition_count; ++i)
        source_walk_types(walk, source_type_children(walk->ctx, form.conditions[i]), (int)form.conditions[i]->row.count);
    source_walk_nodes(walk, form.base_args, form.base_arg_count);
    source_walk_node(walk, form.body);
}
static void source_walk_call(SourceWalk *walk, const SourceNode *node) {
    if (node->row.kind == XR_HIR_NODE_TYPE_NAME) {
        const SourceNewExprForm form = source_new_expr_form(walk->ctx, node);
        source_walk_types(walk, form.type_args, form.type_arg_count);
        return;
    }
    const SourceCallExprForm form = source_call_expr_form(walk->ctx, node);
    if (source_is_construction(walk->ctx, node)) {
        const SourceNewExprForm made = source_new_expr_form(walk->ctx, node);
        source_walk_types(walk, made.type_args, made.type_arg_count);
    } else if (!source_is_super_call(walk->ctx, node)) {
        source_walk_node(walk, form.callee);
        source_walk_types(walk, form.type_args, form.type_arg_count);
    }
    source_walk_nodes(walk, form.arguments, form.arg_count);
}
static void source_walk_update(SourceWalk *walk, const SourceNode *node) {
    if (node->row.flags & XR_HIR_FLAG_STEP) return;
    const SourceCompoundAssignmentForm form = source_compound_assignment_form(walk->ctx, node);
    source_walk_node(walk, form.object);
    source_walk_node(walk, form.index);
    source_walk_node(walk, form.value);
}
static void source_walk_statement(SourceWalk *walk, const SourceNode *node) {
    const SourceContext *ctx = walk->ctx;
    switch (source_kind(node)) {
    case XR_HIR_NODE_BLOCK: case XR_HIR_NODE_LOOP: {
        const SourceForStmtForm form = source_for_stmt_form(ctx, node);
        source_walk_node(walk, form.initializer);
        source_walk_node(walk, form.condition);
        source_walk_node(walk, form.increment);
        source_walk_node(walk, form.body);
        return;
    }
    case XR_HIR_NODE_FOR_IN: {
        const SourceForInStmtForm form = source_for_in_stmt_form(ctx, node);
        source_walk_type(walk, form.item_type);
        source_walk_node(walk, form.collection);
        source_walk_node(walk, form.body);
        return;
    }
    case XR_HIR_NODE_HANDLE: {
        const SourceTryCatchForm form = source_try_catch_form(ctx, node);
        source_walk_node(walk, form.try_body);
        for (int i = 0; i < form.catch_count; ++i) {
            const SourceCatchClauseForm clause = source_catch_clause_form(ctx, form.catch_clauses[i]);
            source_walk_type(walk, clause.type);
            source_walk_node(walk, clause.pattern);
            source_walk_node(walk, clause.body);
        }
        return;
    }
    case XR_HIR_NODE_SELECT_ARM: {
        const SourceSelectCaseForm form = source_select_case_form(ctx, node);
        source_walk_node(walk, form.channel);
        source_walk_node(walk, form.value);
        source_walk_node(walk, form.body);
        return;
    }
    default: {
        const SourceProvideBlockForm form = source_provide_block_form(ctx, node);
        for (int i = 0; i < form.count; ++i) {
            source_walk_node(walk, form.bindings[i].key);
            source_walk_node(walk, form.bindings[i].value);
        }
        source_walk_node(walk, form.body);
    }
    }
}
static void source_walk_item(SourceWalk *walk, const SourceNode *node) {
    const SourceContext *ctx = walk->ctx;
    const XrHirDefinition *item = source_definition(ctx, node);
    int count;
    SourceTypeRef **interfaces = source_type_list(ctx, source_item_signature(ctx, node)->interfaces, &count);
    source_walk_types(walk, interfaces, count);
    if (item->kind == XR_HIR_DEF_VARIANT)
        for (XrHirDefId field = item->first; field && field <= item->last; ++field)
            source_walk_type(walk, source_written_type(ctx, ctx->tree->view.definitions[field - 1].type));
    else source_walk_type(walk, source_written_type(ctx, item->type));
    source_walk_nodes(walk, node->row.count ? source_children(ctx, node) : NULL, (int)node->row.count);
}
/* In the order that the text gives, but for a few kinds whose order readers rely on. */
static void source_walk_kind(SourceWalk *walk, const SourceNode *node) {
    const SourceContext *ctx = walk->ctx;
    const uint32_t count = node->row.count;
    switch ((XrHirNodeKind)source_kind(node)) {
    case XR_HIR_NODE_BINARY: {
        /* The inventory and lexical scans need the operands, in source
         * order. An arithmetic operator introduces no scope of its own. */
        const SourceNode *at = source_first_arithmetic(ctx, node);
        source_walk_node(walk, source_child(ctx, at, 0));
        while (!walk->stopped) {
            source_walk_node(walk, source_child(ctx, at, 1));
            if (at == node) break;
            at = source_enclosing_arithmetic(at);
        }
        return;
    }
    case XR_HIR_NODE_CALL: case XR_HIR_NODE_TYPE_NAME: source_walk_call(walk, node); return;
    case XR_HIR_NODE_CLOSURE: node = source_child(ctx, node, 0); /* fallthrough */
    case XR_HIR_NODE_FUNCTION: source_walk_callable(walk, node); return;
    case XR_HIR_NODE_CAST: case XR_HIR_NODE_TYPE_TEST: case XR_HIR_NODE_TYPE_SHAPE:
        if (node->row.kind != XR_HIR_NODE_TYPE_SHAPE) source_walk_node(walk, source_child(ctx, node, 0));
        source_walk_type(walk, source_written_type(ctx, node->row.data));
        return;
    case XR_HIR_NODE_SPECIALIZE: {
        const SourceFunctionRefForm form = source_function_ref_form(ctx, node);
        source_walk_node(walk, form.callee);
        source_walk_types(walk, form.type_args, form.type_arg_count);
        return;
    }
    case XR_HIR_NODE_MAP: {
        const SourceMapLiteralForm form = source_map_literal_form(ctx, node);
        for (int i = 0; i < form.count; ++i) {
            source_walk_node(walk, form.keys[i]);
            source_walk_node(walk, form.values[i]);
        }
        return;
    }
    case XR_HIR_NODE_AGGREGATE: case XR_HIR_NODE_VARIANT: {
        const struct SourceFieldsForm form = source_fields_form(ctx, node);
        source_walk_node(walk, form.type_path);
        if (node->row.kind == XR_HIR_NODE_AGGREGATE) source_walk_types(walk, form.type_args, form.type_arg_count);
        source_walk_nodes(walk, form.field_values, form.field_count);
        return;
    }
    case XR_HIR_NODE_ASSIGN: {
        const SourceNode *place = source_child(ctx, node, 0);
        source_walk_nodes(walk, place && place->row.count ? source_children(ctx, place) : NULL,
            place ? (int)place->row.count : 0);
        source_walk_node(walk, source_child(ctx, node, 1));
        return;
    }
    case XR_HIR_NODE_UPDATE: source_walk_update(walk, node); return;
    case XR_HIR_NODE_BLOCK: case XR_HIR_NODE_LOOP:
        if (!(node->row.flags & XR_HIR_FLAG_COUNTED)) break;
        source_walk_statement(walk, node);
        return;
    case XR_HIR_NODE_FOR_IN: case XR_HIR_NODE_HANDLE: case XR_HIR_NODE_SELECT_ARM: case XR_HIR_NODE_PROVIDE:
        source_walk_statement(walk, node);
        return;
    case XR_HIR_NODE_BIND:
        source_walk_type(walk, source_written_type(ctx, source_definition(ctx, node)->type));
        break;
    case XR_HIR_NODE_DESTRUCTURE:
        source_walk_type(walk, source_written_type(ctx, node->row.data));
        source_walk_node(walk, source_child(ctx, node, 0));
        return;
    case XR_HIR_NODE_ARRAY_SHAPE: {
        const SourcePatternArrayForm form = source_pattern_array_form(ctx, node);
        source_walk_node(walk, form.rest_binding);
        source_walk_nodes(walk, form.patterns, form.count);
        return;
    }
    case XR_HIR_NODE_TYPE: case XR_HIR_NODE_MEMBER: source_walk_item(walk, node); return;
    default: break;
    }
    source_walk_nodes(walk, count ? source_children(ctx, node) : NULL, (int)count);
}
static bool source_each_child(const SourceContext *ctx, const SourceNode *node, SourceChildFn fn, void *owner) {
    SourceWalk walk = {.ctx = ctx, .child = fn, .owner = owner};
    source_walk_kind(&walk, node);
    return !walk.stopped;
}
static bool source_each_type_ref(const SourceContext *ctx, const SourceNode *node, SourceTypeRefFn fn, void *owner) {
    SourceWalk walk = {.ctx = ctx, .type = fn, .owner = owner};
    source_walk_kind(&walk, node);
    return !walk.stopped;
}
