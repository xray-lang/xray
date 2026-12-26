/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_source_map.inc.c - The Xray names of the emitted functions
 *
 * A stack overflow report names a frame by the start of its function. A
 * function in the list has its address taken, and a C compiler no longer
 * treats its only call as its only use: it stops merging the function into
 * the caller, which costs small hot functions much of their speed. So the
 * list leaves out a function that has one call and cannot reach a recursion.
 * An overflow can meet such a function only in the innermost frames. Functions
 * that recurse or lead to a recursion are listed, and so are the functions
 * that call a body to start a task or the program, which can absorb it.
 */
/* What the walk over the calls learns about a function. */
enum { C_CALLS_OPEN = 1u, C_CALLS_DONE = 2u, C_CALLS_ONCE = 4u, C_CALLS_SHARED = 8u, C_CALLS_RECURSE = 16u };
/* The callee of a call through a function value: any function made into one. */
#define C_CALLS_VALUE 0u
#define C_CALLS_END UINT32_MAX
/* A function on the walk and the instruction to look at next. */
typedef struct LirCCalls {
    uint32_t id, block, instruction;
} LirCCalls;

/* Operations that run a function value, a callback or a generator body on
 * the stack of the function that holds them. */
static bool c_calls_value(XrLirOp op) {
    return op == XR_LIR_CALL_INDIRECT || op == XR_LIR_INVOKE_INDIRECT || op == XR_LIR_PROTECTED_I64_CALL ||
        xr_lir_parallel_batch(op) || op == XR_LIR_ITERATOR_ADVANCE || op == XR_LIR_ITERATOR_CLOSE;
}

/* The next function that the one on the walk calls. Only emitted functions
 * count, and each of them is in the closure once. */
static uint32_t c_calls_next(const LirC *c, LirCCalls *at) {
    const XrLirModule *m = c->request->module;
    if (at->id == C_CALLS_VALUE) {
        while (at->instruction < c->closure_count) {
            uint32_t id = c->closure[at->instruction++];
            if ((c->callable_used && c->callable_used[id - 1]) || m->functions[id - 1].generator) return id;
        }
        return C_CALLS_END;
    }
    const XrLirFunctionData *f = &m->functions[at->id - 1];
    for (; at->block < f->block_count; ++at->block, at->instruction = 0) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(m, (XrLirFunction){m, at->id}, at->block, &block);
        xr_lir_block_view(m, block, &view);
        while (at->instruction < view.instruction_count) {
            XrLirInstructionView v;
            xr_lir_instruction_view(m, block, at->instruction++, &v);
            if (v.callee && v.callee <= m->function_count && (c->seen[v.callee - 1] & LIR_C_FUNCTION_VISITED))
                return v.callee;
            if (c_calls_value(v.op)) return C_CALLS_VALUE;
        }
    }
    return C_CALLS_END;
}

/* Finds the functions with more than one call and those that can reach a
 * recursion. C code of a package may recurse. A function finishes after all
 * it calls, so a callee still open is a cycle. */
static void c_calls_walk(LirC *c, uint8_t *marks, LirCCalls *stack) {
    const XrLirModule *m = c->request->module;
    for (uint32_t n = 0; n < c->closure_count; ++n) {
        uint32_t depth = 0;
        if (!(marks[c->closure[n]] & C_CALLS_DONE)) {
            marks[c->closure[n]] |= C_CALLS_OPEN;
            stack[depth++] = (LirCCalls){.id = c->closure[n]};
        }
        while (depth) {
            if (!c_request_poll(c)) return;
            LirCCalls *top = &stack[depth - 1];
            uint32_t callee = c_calls_next(c, top);
            if (callee == C_CALLS_END) {
                uint8_t *mark = &marks[top->id];
                if (top->id && m->functions[top->id - 1].extern_kind == XR_LIR_EXTERN_PACKAGE_C_I64)
                    *mark |= C_CALLS_RECURSE;
                *mark = (uint8_t)((*mark & ~C_CALLS_OPEN) | C_CALLS_DONE);
                if (--depth) marks[stack[depth - 1].id] |= (uint8_t)(*mark & C_CALLS_RECURSE);
                continue;
            }
            uint8_t *mark = &marks[callee];
            /* Making the function value already counted as the call. */
            if (top->id) *mark |= *mark & C_CALLS_ONCE ? C_CALLS_SHARED : C_CALLS_ONCE;
            if (*mark & C_CALLS_OPEN) marks[top->id] |= C_CALLS_RECURSE;
            else if (*mark & C_CALLS_DONE) marks[top->id] |= (uint8_t)(*mark & C_CALLS_RECURSE);
            else {
                XR_DCHECK(depth <= c->closure_count, "the walk opens each function once");
                *mark |= C_CALLS_OPEN;
                stack[depth++] = (LirCCalls){.id = callee};
            }
        }
    }
}

/* Selects the functions the list names by their own address. */
static void c_report_names(LirC *c) {
    void *marks = NULL, *stack = NULL;
    if (c_resource(c, xr_compile_resources_calloc(c->request->resources,
            (size_t)xr_lir_function_count(c->request->module) + 1, 1, &marks)) &&
        c_resource(c, xr_compile_resources_alloc(c->request->resources,
            ((size_t)c->closure_count + 1) * sizeof(LirCCalls), &stack))) {
        const uint8_t *calls = marks;
        c_calls_walk(c, marks, stack);
        for (uint32_t n = 0; n < c->closure_count; ++n)
            if (calls[c->closure[n]] & (C_CALLS_SHARED | C_CALLS_RECURSE))
                c->seen[c->closure[n] - 1] |= LIR_C_REPORT_NAME;
    }
    xr_compile_resources_free(stack);
    xr_compile_resources_free(marks);
}

/* One entry for function id's body: the function itself without a prefix,
 * the function the prefix and id name, or with id zero the prefix alone. The
 * first entry opens the list. */
static void c_source_name(LirC *c, uint32_t *named, const char *prefix, uint32_t id, const XrLirFunctionView *view) {
    XrLirSource name = {0};
    bool internal = false;
    if (!(*named)++) c_text(c, "static const XrtFunctionName xrl_functions[] = {\n");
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
    c_report_names(c);
    uint32_t named = 0;
    for (uint32_t n = 0; n < c->closure_count && c->status == XR_LIR_C_OK; ++n) {
        uint32_t id = c->closure[n];
        XrLirFunctionView view;
        xr_lir_function_view(c->request->module, (XrLirFunction) {c->request->module, id}, &view);
        if (view.kind == XR_LIR_FUNCTION_EXTERNAL)
            continue;
        uint32_t roles = c->seen[id - 1];
        /* Each entry of a split body holds the body. */
        if (roles & LIR_C_TASK_SPLIT) {
            c->function = (XrLirFunction){c->request->module, id};
            c->view = view;
            c_source_name(c, &named, "xrl_new", id, &view);
            c_source_name(c, &named, c_step_resume_symbol(c), id, &view);
        } else if (roles & LIR_C_REPORT_NAME) c_source_name(c, &named, NULL, id, &view);
        const char *worker = roles & LIR_C_TASK_WORKER ? c_task_worker_prefix(c, &view, false) : NULL;
        const char *step = roles & LIR_C_STEP_WORKER ? c_task_worker_prefix(c, &view, true) : NULL;
        if (worker) c_source_name(c, &named, worker, id, &view);
        if (step && (!worker || strcmp(step, worker) != 0)) c_source_name(c, &named, step, id, &view);
    }
    if (program) {
        XrLirFunctionView entry;
        xr_lir_function_view(c->request->module, c->request->entry, &entry);
        if (entry.kind != XR_LIR_FUNCTION_EXTERNAL) c_source_name(c, &named, "xrl_invoke", 0, &entry);
    }
    if (named)
        c_text(c, "};\n");
    c_text(c, "const XrtSourceMap xrt_standalone_source_map = { ");
    c_format(c, "%s, UINT32_C(%" PRIu32 "), %s, UINT32_C(%" PRIu32 ") };\n\n",
        c->location_count ? "xrl_locations" : "NULL", c->location_count, named ? "xrl_functions" : "NULL", named);
}
