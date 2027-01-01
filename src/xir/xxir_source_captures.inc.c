/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_captures.inc.c - Where the functions of a script can be used
 *
 * KEY CONCEPT:
 *   A binding of the script gets its value when its statement runs and belongs
 *   to the task that runs the script. A statement uses it after that, a task
 *   or a thread shares only what cannot change, and a type or an exported
 *   function, which outlive the script, use none of them.
 */
enum { SOURCE_CAPTURE_WAY = 5 /* functions that a diagnostic names on the way to a binding */ };

static const XrHirDefinition *source_captured_binding(const SourceContext *ctx, XrHirDefId binding) {
    return &ctx->tree->view.definitions[binding - 1];
}

static bool source_only_declares(const SourceContext *ctx, const SourceNode *program, XrHirDefId module) {
    /* A statement that was withdrawn does not say what it was. */
    for (uint32_t i = 0; i < program->row.count; ++i) {
        const SourceNode *node = source_child(ctx, program, i);
        if (node && !(node->row.flags & XR_HIR_FLAG_GONE) && !source_module_declaration(node)) return false;
    }
    XrHirDefId item = source_captured_binding(ctx, module)->first;
    while (item && !(source_captured_binding(ctx, item)->flags & XR_HIR_DEF_EXPORTED))
        item = source_captured_binding(ctx, item)->next;
    return item != 0;
}

/* A file that only declares and exports is a library, also when it is the one
 * being checked. Its state has rules of its own. */
static bool source_is_script(const SourceContext *ctx) {
    const uint32_t entry = (uint32_t)ctx->graph->entry_index;
    const SourceNode *program = ctx->linkage_kind == XR_XIR_PROGRAM ? source_module_root(ctx, entry) : NULL;
    return program && !source_only_declares(ctx, program, ctx->tree->view.modules[entry].definition);
}

/* The FUNCTION node of a body, which the closure around it may stand for. */
static XrHirId source_capture_function(const SourceContext *ctx, const SourceNode *node) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirNode *row = node ? &node->row : NULL;
    if (!row || row < view->nodes || row >= view->nodes + view->node_count) return 0;
    if (row->kind == XR_HIR_NODE_CLOSURE) row = &view->nodes[view->links[row->first] - 1];
    return row->kind == XR_HIR_NODE_FUNCTION ? (XrHirId)(row - view->nodes) + 1 : 0;
}

/* Name the functions from one to a binding: ` (work → increment → count)`. A
 * function that uses the binding itself needs no way to be shown. */
static bool source_capture_way(SourceContext *ctx, XrHirId function, XrHirDefId binding, char *text, size_t size) {
    static const char arrow[] = " \xe2\x86\x92 ";
    const XrHirTreeView *view = &ctx->tree->view;
    size_t used = 0;
    text[0] = 0;
    for (uint32_t named = 0; function; ++named) {
        const XrHirDefinition *row = source_captured_binding(ctx, view->nodes[function - 1].data);
        if (row->kind == XR_HIR_DEF_PARAMETER)
            row = source_captured_binding(ctx, row->parent);
        XrHirId step;
        XrCompileResourceStatus status = xr_hir_captures_step(ctx->tree->captures, function, binding, &step);
        if (status != XR_COMPILE_RESOURCE_OK)
            return source_fail(ctx, NULL, xir_compile_resource_status(status), "the capture path could not be read");
        const XrHirDefId next = step && view->nodes[step - 1].kind == XR_HIR_NODE_REFERENCE ? view->nodes[step - 1].data : 0;
        const bool last = !step || next == binding;
        if (last && !named) return true;
        const char *name = row->name ? source_tree_text(ctx, row->name) : NULL;
        const int length = snprintf(text + used, size - used, "%s%.40s", named ? arrow : " (",
            named == SOURCE_CAPTURE_WAY ? "\xe2\x80\xa6" : name && *name ? name : "a closure");
        if (length < 0 || (size_t)length >= size - used) { text[used] = 0; break; }
        used += (size_t)length;
        if (named == SOURCE_CAPTURE_WAY) break;
        function = last ? 0 : next ? view->definitions[next - 1].node : step;
    }
    const int length = snprintf(text + used, size - used, "%s%.40s)", arrow,
        source_tree_text(ctx, source_captured_binding(ctx, binding)->name));
    if (length < 0 || (size_t)length >= size - used) text[0] = 0;
    return true;
}

static bool source_capture_refuse(SourceContext *ctx, const XrHirCaptureFault *fault) {
    const XrHirTreeView *view = &ctx->tree->view;
    SourceNode *node = (SourceNode *)&view->nodes[fault->node - 1];
    const XrHirDefinition *binding = source_captured_binding(ctx, fault->binding);
    const char *name = source_tree_text(ctx, binding->name);
    const XrHirDefId named = node->row.kind == XR_HIR_NODE_REFERENCE ? node->row.data : 0;
    char way[256], message[sizeof(ctx->diagnostic.message)];
    way[0] = 0;
    if (named && named != fault->binding) {
        const XrHirDefinition *function = &view->definitions[named - 1];
        if (!source_capture_way(ctx, fault->origin, fault->binding, way, sizeof(way))) return false;
        if (!way[0]) snprintf(way, sizeof(way), " (%.40s \xe2\x86\x92 %.40s)", source_tree_text(ctx, function->name), name);
    }
    switch (fault->rule) {
    case XR_HIR_CAPTURE_EARLY:
        if (!way[0]) return source_fail(ctx, node, XR_XIR_BAD_VALUE, "E0372: this name is used before its declaration");
        snprintf(message, sizeof(message), "E0372: this uses `%.40s` before it has a value%s; line %u gives it one", name, way,
            view->spans[binding->node - 1].line);
        break;
    case XR_HIR_CAPTURE_TYPE:
        snprintf(message, sizeof(message), "E0363: a type cannot use `%.40s` of the script%s; pass it in or keep it in a field",
            name, way);
        break;
    default:
        snprintf(message, sizeof(message), "E0363: an exported function cannot use `%.40s` of the script%s; pass it as an argument",
            name, way);
        break;
    }
    return source_fail(ctx, node, XR_XIR_BAD_VALUE, message);
}

/* Report every use that a rule refuses, and go on without it when the check
 * looks for more mistakes. */
static bool source_captures_report(SourceContext *ctx, XrCompileResourceStatus status, const XrHirCaptureFaults *faults) {
    if (status != XR_COMPILE_RESOURCE_OK)
        return source_fail(ctx, NULL, xir_compile_resource_status(status), "the captures of the script were not read");
    for (uint32_t f = 0; f < faults->count; ++f) {
        const uint32_t module = ctx->module;
        ctx->module = (uint32_t)ctx->graph->entry_index;
        (void)source_capture_refuse(ctx, &faults->rows[f]);
        ctx->module = module;
        ctx->failed_statement = faults->rows[f].node; /* No body is being built: the node tells the statement. */
        if (!source_mistakes_collected(ctx) || !source_mistake_take(ctx, false)) return false;
        source_link_nodes(ctx->tree);
    }
    return true;
}

static bool source_captures_read(SourceContext *ctx) {
    xr_hir_captures_free(ctx->tree->captures);
    ctx->tree->captures = NULL;
    if (!source_is_script(ctx)) return true;
    return source_captures_report(ctx, xr_hir_captures_build(&ctx->tree->view, ctx->compile.resources, ctx->request,
        (uint32_t)ctx->graph->entry_index, &ctx->tree->captures), &(XrHirCaptureFaults){0});
}

/* A binding that only the statements of the script use is a local of its body,
 * and so is a place that they are lent. Any other has a place that functions
 * and other modules reach. `node` is a binding, also one in a pattern. */
static bool source_binding_is_local(const SourceContext *ctx, uint32_t module, const XrHirNode *node) {
    if (!source_standalone_entry(ctx, module)) return false;
    const XrHirCaptures *captures = ctx->tree->captures;
    const uint32_t flags = source_captured_binding(ctx, node->data)->flags;
    return (flags & XR_HIR_DEF_BORROWED) || (captures && !(flags & XR_HIR_DEF_EXPORTED) &&
        !xr_hir_captures_held(captures, node->data));
}

/* The bindings that functions use end with the body of the script as well. Only
 * what a test or a hook uses stays, because those run after the script, and what
 * other modules import. */
static bool source_captures_scope(SourceContext *ctx) {
    const uint32_t entry = (uint32_t)ctx->graph->entry_index;
    const XrHirCaptures *captures = ctx->tree->captures;
    if (!source_standalone_entry(ctx, entry)) return true;
    for (const SourceName *name = ctx->names[entry]; name; name = name->next) {
        if (!source_request_poll(ctx, NULL)) return false;
        if (name->kind == SOURCE_SLOT) ctx->slots[name->index].scoped = !source_is_exported(ctx, name->node);
    }
    for (uint32_t f = 0; f < ctx->first_closure; ++f) {
        const XrXirFunctionIdentity *identity = &ctx->identities[f];
        if (identity->module != entry || identity->test_role == XR_XIR_TEST_ROLE_NONE) continue;
        const XrHirId body = source_capture_function(ctx, ctx->bodies[f].node);
        for (XrHirDefId at = 0; body && (at = xr_hir_captures_next(captures, body, at, XR_HIR_CAPTURE_BODY)) != 0;) {
            if (!source_request_poll(ctx, NULL)) return false;
            const SourceName *name = find_name(ctx, ctx->names[entry],
                source_tree_text(ctx, source_captured_binding(ctx, at)->name));
            if (name && name->kind == SOURCE_SLOT) ctx->slots[name->index].scoped = 0;
        }
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}

/* Before any body is built: the script uses its bindings in order. The bodies
 * are built again after compile-time code or a withdrawn statement. */
static bool source_captures_open(SourceContext *ctx) {
    XrHirCaptureFaults faults = {0};
    if (!source_captures_read(ctx)) return false;
    return !ctx->tree->captures || (source_captures_scope(ctx) &&
        source_captures_report(ctx, xr_hir_captures_order(ctx->tree->captures, &faults), &faults));
}

/* Once the statements of the script are built, it is known which constants
 * have a value that stands in the code. */
static bool source_captures_check(SourceContext *ctx) {
    if (!ctx->tree->captures) return true;
    XrHirCaptureFaults faults = {0};
    const uint32_t entry = (uint32_t)ctx->graph->entry_index;
    const XrHirDefinition *module = source_captured_binding(ctx, ctx->tree->view.modules[entry].definition);
    for (XrHirDefId at = module->first; at; at = source_captured_binding(ctx, at)->next) {
        const XrHirDefinition *row = source_captured_binding(ctx, at);
        const SourceName *symbol = row->kind == XR_HIR_DEF_BINDING && !(row->flags & XR_HIR_DEF_MUTABLE) ?
            find_name(ctx, ctx->names[entry], source_tree_text(ctx, row->name)) : NULL;
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (symbol && (source_constant_known(symbol) || symbol->constant_object.pending))
            xr_hir_captures_exclude(ctx->tree->captures, at);
    }
    XrCompileResourceStatus status = xr_hir_captures_boundaries(ctx->tree->captures, &faults);
    return source_captures_report(ctx, status, &faults);
}

/* The next variable of the script behind AFTER that FUNCTION uses, itself or
 * through a function that it names, and that some `move` empties. */
static XrHirDefId source_captured_given(SourceContext *ctx, uint32_t function, XrHirDefId after) {
    const XrHirCaptures *captures = ctx->tree ? ctx->tree->captures : NULL;
    const XrHirId body = captures ? source_capture_function(ctx, ctx->bodies[function].node) : 0;
    while (body && (after = xr_hir_captures_next(captures, body, after, XR_HIR_CAPTURE_BODY)) != 0)
        if (source_captured_binding(ctx, after)->flags & XR_HIR_DEF_MOVED) return after;
    return 0;
}

/* What runs beside the script shares its constants and none of its variables.
 * `worker` says what that is. On the thread of the script it may share any
 * constant, and elsewhere only one that is Sendable. */
static bool source_captures_share(SourceContext *ctx, SourceNode *site, uint32_t function, const char *worker,
    bool same_thread) {
    const XrHirCaptures *captures = ctx->tree ? ctx->tree->captures : NULL;
    const XrHirId body = captures ? source_capture_function(ctx, ctx->bodies[function].node) : 0;
    for (XrHirDefId at = 0; body && (at = xr_hir_captures_next(captures, body, at, XR_HIR_CAPTURE_BODY)) != 0;) {
        if (!source_request_poll(ctx, site)) return false;
        const XrHirDefinition *row = source_captured_binding(ctx, at);
        const char *name = source_tree_text(ctx, row->name);
        if (row->flags & XR_HIR_DEF_MUTABLE) {
            char way[256], message[sizeof(ctx->diagnostic.message)];
            if (!source_capture_way(ctx, body, at, way, sizeof(way))) return false;
            snprintf(message, sizeof(message), "E0363: %s cannot capture the `var` `%.40s`%s; pass its value as an argument",
                worker, name, way);
            return source_fail(ctx, site, XR_XIR_BAD_TYPE, message);
        }
        const SourceName *symbol = find_name(ctx, ctx->names[ctx->graph->entry_index], name);
        if (!symbol || symbol->kind != SOURCE_SLOT || source_constant_known(symbol)) continue;
        /* The fields of a generic type are only filled in when something asks. */
        if (!source_applied_fields(ctx)) return false;
        /* It keeps a second value of a constant that the script gives away. */
        if ((row->flags & XR_HIR_DEF_MOVED) && source_type_once(ctx, symbol->type)) {
            char way[160], once[80], message[sizeof(ctx->diagnostic.message)];
            if (!source_capture_way(ctx, body, at, way, sizeof(way)) || !source_once_name(ctx, symbol->type, once, sizeof(once)))
                return false;
            snprintf(message, sizeof(message), "E0382: %s cannot share `%.40s`%s, because a `move` gives its value away%s%s%s",
                worker, name, way, *once ? " and a `" : "", once, *once ? "` cannot be copied" : "");
            return source_fail(ctx, site, XR_XIR_BAD_TYPE, message);
        }
        if (same_thread) continue;
        XrXirDeclarations declarations;
        XrXirModule module = source_module_view(ctx, &declarations);
        XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_FUNCTION, ctx->function, 0}};
        const XrXirStatus status = xr_xir_compile_type_markers_prove(&ctx->compile, &proof, symbol->type,
            XR_XIR_CONSTRAINT_SENDABLE);
        if (status == XR_XIR_OK) continue;
        char way[256], lead[320], message[sizeof(ctx->diagnostic.message)];
        if (!source_capture_way(ctx, body, at, way, sizeof(way))) return false;
        snprintf(lead, sizeof(lead), "E0358: %s cannot share `%.40s`%s", worker, name, way);
        return source_fail(ctx, site, status, status == XR_XIR_BAD_TYPE && source_obligation_message(ctx, &proof, symbol->type,
            XR_XIR_CONSTRAINT_SENDABLE, lead, message, sizeof(message)) ? message : lead);
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}
