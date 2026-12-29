/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump_captures.inc.c - What the functions of the entry file use of its bindings
 */

static void print_capture_place(const DumpProgram *program, const char *what, XrHirId node) {
    const XrHirSpan *span = &program->view->spans[node - 1];
    printf("%s %s:%u:%u", what, program->path, span->line, span->column);
}

/* The functions from one to a binding, as the reader meets them. */
static XrCompileResourceStatus print_capture_way(const DumpProgram *program, const XrHirCaptures *captures, XrHirId function,
    XrHirDefId binding) {
    const XrHirTreeView *view = program->view;
    for (uint32_t left = view->node_count; left; --left) {
        XrHirId step;
        XrCompileResourceStatus status = xr_hir_captures_step(captures, function, binding, &step);
        if (status != XR_COMPILE_RESOURCE_OK)
            return status;
        if (!step)
            break;
        const XrHirDefId named = view->nodes[step - 1].kind == XR_HIR_NODE_REFERENCE ? view->nodes[step - 1].data : 0;
        if (named == binding)
            break;
        function = named ? view->definitions[named - 1].node : step;
        printf(" by");
        print_definition(view, view->nodes[function - 1].data);
    }
    printf(" to");
    print_definition(view, binding);
    return XR_COMPILE_RESOURCE_OK;
}

static void print_captures(DumpProgram *program) {
    static const char *const rules[] = {"early", "type", "exported"};
    const XrHirTreeView *view = program->view;
    const uint32_t entry = program->graph ? (uint32_t)program->graph->entry_index : 0;
    XrHirCaptures *captures = NULL;
    XrCompileResourceStatus status = xr_hir_captures_build(view, program->resources, NULL, entry, &captures);
    const XrHirModule *module = status == XR_COMPILE_RESOURCE_OK ? &view->modules[entry] : NULL;
    for (XrHirId node = module ? module->first_node : 0;
            status == XR_COMPILE_RESOURCE_OK && node < module->first_node + module->node_count; ++node) {
        const XrHirNode *row = &view->nodes[node - 1];
        if (row->kind == XR_HIR_NODE_GO)
            print_capture_place(program, "go", node), printf(" flags=%x\n", row->flags);
        if (row->kind != XR_HIR_NODE_FUNCTION && row->kind != XR_HIR_NODE_PARAMETER)
            continue;
        /* A default executes in the caller. Show its own path separately
         * from the captures needed to run the function body. */
        const bool parameter = row->kind == XR_HIR_NODE_PARAMETER;
        if (parameter && (!row->count || !view->links[row->first]))
            continue;
        const XrHirId place = parameter ? view->links[row->first] : node;
        for (XrHirDefId binding = 0;
                (binding = xr_hir_captures_next(captures, node, binding, XR_HIR_CAPTURE_BODY)) != 0;) {
            print_capture_place(program, parameter ? "default" : "function", place);
            print_definition(view, row->data);
            status = print_capture_way(program, captures, node, binding);
            putchar('\n');
            if (status != XR_COMPILE_RESOURCE_OK)
                break;
        }
    }
    XrHirCaptureFaults faults = {0};
    for (int pass = 0; pass < 2 && status == XR_COMPILE_RESOURCE_OK; ++pass) {
        status = pass ? xr_hir_captures_boundaries(captures, &faults) : xr_hir_captures_order(captures, &faults);
        for (uint32_t f = 0; status == XR_COMPILE_RESOURCE_OK && f < faults.count; ++f) {
            print_capture_place(program, rules[faults.rows[f].rule], faults.rows[f].node);
            print_definition(view, faults.rows[f].binding);
            putchar('\n');
        }
    }
    xr_hir_captures_free(captures);
    if (status != XR_COMPILE_RESOURCE_OK) {
        printf("%s: captures failed with status %u\n", program->path, (unsigned)status);
        ++program->totals->malformed;
    }
}
