/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_source_map.inc.c - The Xray names of the emitted functions
 *
 * A stack overflow report names a frame by the start of its function. Every
 * emitted function is listed with its Xray name, and so are the functions
 * that call a body to start a task or the program, which can absorb it.
 */
/* One entry for function id's body: the function itself without a prefix,
 * the function the prefix and id name, or with id zero the prefix alone. */
static void c_source_name(LirC *c, const char *prefix, uint32_t id, const XrLirFunctionView *view) {
    XrLirSource name = {0};
    bool internal = false;
    xr_lir_function_display_name(view, &name.path, &name.path_length, &internal);
    c_text(c, "    { (void (*)(void))");
    if (!prefix) c_function_name(c, id);
    else if (id) c_format(c, "%s%" PRIu32, prefix, id);
    else c_text(c, prefix);
    c_text(c, internal ? ", \"<\" " : ", ");
    c_path(c, &name);
    c_format(c, internal ? " \">\", %zu },\n" : ", %zu },\n", name.path_length + (internal ? 2 : 0));
}

static void c_source_map(LirC *c) {
    if (!c->runtime)
        return;
    /* A program, unlike a test session, starts from xrl_invoke. */
    bool program = !c->test_action_count;
    if (program)
        c_text(c, c->json_host_result ? "static void xrl_invoke(const XrtNativeJsonHostLanding *landing);\n" :
            c->state ? "static void xrl_invoke(void *context, XrtModuleState *state);\n" :
            "static void xrl_invoke(void *context);\n");
    uint32_t named = 0;
    for (uint32_t n = 0; n < c->closure_count && c->status == XR_LIR_C_OK; ++n) {
        uint32_t id = c->closure[n];
        XrLirFunctionView view;
        xr_lir_function_view(c->request->module, (XrLirFunction) {c->request->module, id}, &view);
        if (view.kind == XR_LIR_FUNCTION_EXTERNAL)
            continue;
        if (!named)
            c_text(c, "static const XrtFunctionName xrl_functions[] = {\n");
        uint32_t roles = c->seen[id - 1];
        /* Each entry of a split body holds the body. */
        if (roles & LIR_C_TASK_SPLIT) {
            c->function = (XrLirFunction){c->request->module, id};
            c->view = view;
            c_source_name(c, "xrl_new", id, &view);
            c_source_name(c, c_step_resume_symbol(c), id, &view);
            ++named;
        } else c_source_name(c, NULL, id, &view);
        ++named;
        const char *worker = roles & LIR_C_TASK_WORKER ? c_task_worker_prefix(c, &view, false) : NULL;
        const char *step = roles & LIR_C_STEP_WORKER ? c_task_worker_prefix(c, &view, true) : NULL;
        if (worker) {
            c_source_name(c, worker, id, &view);
            ++named;
        }
        if (step && (!worker || strcmp(step, worker) != 0)) {
            c_source_name(c, step, id, &view);
            ++named;
        }
    }
    if (program && named) {
        XrLirFunctionView entry;
        xr_lir_function_view(c->request->module, c->request->entry, &entry);
        c_source_name(c, "xrl_invoke", 0, &entry);
        ++named;
    }
    if (named)
        c_text(c, "};\n");
    c_text(c, "const XrtSourceMap xrt_standalone_source_map = { ");
    c_format(c, "%s, UINT32_C(%" PRIu32 "), %s, UINT32_C(%" PRIu32 ") };\n\n",
        c->location_count ? "xrl_locations" : "NULL", c->location_count, named ? "xrl_functions" : "NULL", named);
}
