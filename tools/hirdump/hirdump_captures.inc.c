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
static void print_capture_way(const DumpProgram *program, const XrHirCaptures *captures, XrHirId function,
    XrHirDefId binding) {
    const XrHirTreeView *view = program->view;
    for (uint32_t left = view->node_count; left; --left) {
        const XrHirId step = xr_hir_captures_step(captures, function, binding);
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
}

static void print_captures(DumpProgram *program) {
    static const char *const rules[] = {"early", "type", "exported"};
    const XrHirTreeView *view = program->view;
    const uint32_t entry = program->graph ? (uint32_t)program->graph->entry_index : 0;
    XrHirCaptures *captures = NULL;
    XrCompileResourceStatus status = xr_hir_captures_build(view, program->resources, NULL, entry, &captures);
    if (status != XR_COMPILE_RESOURCE_OK) {
        printf("%s: captures failed with status %u\n", program->path, (unsigned)status);
        ++program->totals->malformed;
        return;
    }
    const XrHirModule *module = &view->modules[entry];
    for (XrHirId node = module->first_node; node < module->first_node + module->node_count; ++node) {
        const XrHirNode *row = &view->nodes[node - 1];
        if (row->kind == XR_HIR_NODE_GO)
            print_capture_place(program, "go", node), printf(" flags=%x\n", row->flags);
        if (row->kind != XR_HIR_NODE_FUNCTION)
            continue;
        for (XrHirDefId binding = 0; (binding = xr_hir_captures_next(captures, node, binding)) != 0;) {
            print_capture_place(program, "function", node);
            print_definition(view, row->data);
            print_capture_way(program, captures, node, binding);
            putchar('\n');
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
}
