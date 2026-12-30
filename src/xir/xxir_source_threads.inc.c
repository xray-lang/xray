/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_threads.inc.c - Report code that lacks the thread a function asks for
 */
/* How a report calls a function or a variable: by its name, of which a long one
 * ends in dots, or by TEXT when it has none. */
static void source_thread_subject(const SourceContext *ctx, const XrHirDefinition *named, const char *text,
    char *subject, size_t size) {
    enum { SHOWN_BYTES = 40 };
    const char *name = named && named->name ? source_tree_text(ctx, named->name) : NULL;
    size_t length = name ? strlen(name) : 0;
    const bool cut = length > SHOWN_BYTES;
    if (cut)
        for (length = SHOWN_BYTES; length && xr_utf8_core_is_continuation((uint8_t)name[length]); --length) {}
    if (length) snprintf(subject, size, "`%.*s%s`", (int)length, name, cut ? "..." : "");
    else snprintf(subject, size, "%s", text);
}

/* What the reader can change so that the code around a place has the thread. */
static void source_thread_remedy(const SourceContext *ctx, const XrHirThreadFault *fault, char *text, size_t size) {
    const bool main_thread = fault->level == XR_HIR_THREAD_MAIN;
    const XrHirDefinition *around = fault->around ? source_captured_binding(ctx, fault->around) : NULL;
    char name[64];
    source_thread_subject(ctx, around, "", name, sizeof(name));
    if (fault->task)
        snprintf(text, size, "start the task with '%s'", main_thread ? "go(main)" : "go(pinned)");
    else if (around && around->kind != XR_HIR_DEF_FUNCTION && around->kind != XR_HIR_DEF_METHOD)
        snprintf(text, size, "an object can be made anywhere, so call it from a '%s fn'", main_thread ? "main" : "pinned");
    else if (around && around->operator_code)
        snprintf(text, size, "an operator cannot be a '%s fn', so do this outside of it", main_thread ? "main" : "pinned");
    else if (*name)
        snprintf(text, size, "declare %s as '%s fn'", name, main_thread ? "main" : "pinned");
    else if (around)
        snprintf(text, size, "%s", main_thread ? "give the function around it a 'main fn' type" :
            "give the function around it a 'pinned fn' type");
    else if (ctx->module != (uint32_t)ctx->graph->entry_index)
        snprintf(text, size, "a library file can start on any thread, so call it from a '%s fn'", main_thread ? "main" : "pinned");
    else
        snprintf(text, size, "%s", main_thread ? "write '@entry(main)' at the top of the file the program starts with" :
            "call it from a 'pinned fn' that 'go(pinned)' starts");
}

static bool source_thread_refuse(SourceContext *ctx, const XrHirThreadFault *fault) {
    SourceNode *node = (SourceNode *)&ctx->tree->view.nodes[fault->node - 1];
    const XrHirDefinition *named = fault->named ? source_captured_binding(ctx, fault->named) : NULL;
    char subject[64], remedy[160], message[sizeof(ctx->diagnostic.message)];
    source_thread_subject(ctx, named, "this function", subject, sizeof(subject));
    source_thread_remedy(ctx, fault, remedy, sizeof(remedy));
    const char *asked = fault->level == XR_HIR_THREAD_MAIN ? "runs only on the main thread" :
        "runs only where the thread stays the same";
    switch (fault->rule) {
    case XR_HIR_THREAD_CALL:
        snprintf(message, sizeof(message), "E0338: %s %s, and the code here can run on any thread; %s", subject, asked, remedy);
        break;
    case XR_HIR_THREAD_START:
        snprintf(message, sizeof(message), "E0338: only code on the main thread starts 'go(main)'; %s", remedy);
        break;
    case XR_HIR_THREAD_VALUE:
        snprintf(message, sizeof(message), "E0338: %s %s, and a function kept here can be called from anywhere; "
            "give this place a '%s fn' type", subject, asked, fault->level == XR_HIR_THREAD_MAIN ? "main" : "pinned");
        break;
    case XR_HIR_THREAD_VARIABLE:
        snprintf(message, sizeof(message), "E0338: %s is a variable of a library file, which only the main thread uses, "
            "and the code here can run on any thread; %s", subject, remedy);
        break;
    default:
        snprintf(message, sizeof(message), "E0338: '@entry(main)' stands only in the file that a program starts with");
        break;
    }
    return source_fail(ctx, node, XR_XIR_BAD_TYPE, message);
}

/* Before any body is built: who calls what is known from the declarations. */
static bool source_threads_check(SourceContext *ctx) {
    const uint32_t before = ctx->module;
    const XrHirTreeView *view = &ctx->tree->view;
    if (ctx->linkage_kind == XR_XIR_PROGRAM &&
        view->nodes[view->modules[ctx->graph->entry_index].root - 1].flags & XR_HIR_FLAG_MAIN)
        ctx->identities[ctx->entry_function].promises |= XR_XIR_FUNCTION_MAIN;
    XrXirStatus made = XR_XIR_OK;
    bool *scripts = xir_compile_calloc(&ctx->compile, ctx->graph->spec_count, sizeof(*scripts), &made);
    if (made != XR_XIR_OK) return source_fail(ctx, NULL, made, "the threads of a program were not read");
    for (uint32_t m = 0; m < (uint32_t)ctx->graph->spec_count; ++m)
        scripts[m] = ctx->graph->specs[m].kind == XR_MOD_HISTORY ||
            (m == (uint32_t)ctx->graph->entry_index && source_is_script(ctx));
    bool ok = true;
    for (uint32_t m = 0; ok && m < (uint32_t)ctx->graph->spec_count; ++m) {
        XrHirThreadFaults faults = {0};
        XrCompileResourceStatus status = xr_hir_threads_check(view, ctx->compile.resources, ctx->request, m,
            (uint32_t)ctx->graph->entry_index, scripts, &faults);
        if (status != XR_COMPILE_RESOURCE_OK) {
            ok = source_fail(ctx, NULL, xir_compile_resource_status(status), "the threads of a file were not read");
            break;
        }
        for (uint32_t f = 0; ok && f < faults.count; ++f) {
            ctx->module = m;
            (void)source_thread_refuse(ctx, &faults.rows[f]);
            ctx->module = before;
            ctx->failed_statement = faults.rows[f].node; /* No body is being built: the node tells the statement. */
            ok = source_mistakes_collected(ctx) && source_mistake_take(ctx, false);
            if (ok) source_link_nodes(ctx->tree);
        }
        xr_compile_resources_free(faults.rows);
    }
    xr_compile_resources_free(scripts);
    return ok;
}
