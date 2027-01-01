/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_wait_report.inc.c - Lists the functions that can wait, and why
 */
typedef struct SourceWaitReport {
    SourceSuspendExplanation walk;
    uint32_t follows;            /* The callback that decides, or UINT32_MAX */
    uint32_t end, instruction;   /* The function that waits by itself, and where */
} SourceWaitReport;
/* One function of the program's own modules. */
typedef struct SourceWaitRow {
    uint32_t function, module;
    int line, column;
} SourceWaitRow;

static XrXirStatus source_wait_step(void *context, const XirSuspendCauseStep *step) {
    SourceWaitReport *report = context;
    /* A function that waits only when it is given a function that does. */
    if (step->parameter_dependency && step->callee == step->function && step->instruction == UINT32_MAX) {
        report->follows = step->parameter;
        return XR_XIR_OK;
    }
    if (step->terminal) {
        report->end = step->function;
        report->instruction = step->instruction;
    }
    return source_suspend_explain_step(&report->walk, step);
}

static int source_wait_order(const void *a, const void *b) {
    const SourceWaitRow *x = a, *y = b;
    if (x->module != y->module) return x->module < y->module ? -1 : 1;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    if (x->column != y->column) return x->column < y->column ? -1 : 1;
    return x->function < y->function ? -1 : x->function > y->function;
}

static XrXirStatus source_report_wait(SourceContext *ctx, const XrXirModule *module, const XrXirEffects *effects,
    const SourceWaitRow *row) {
    char chain[768] = {0}, reason[1024];
    SourceWaitReport report = {{ctx, module, chain, 0, sizeof(chain), UINT32_MAX, false, row->function}, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    const XrXirStatus status = xir_effects_suspend_trace(effects, row->function, UINT32_MAX, source_wait_step, &report, ctx->request);
    if (status != XR_XIR_OK) return status;
    XrDiagStatus written = XR_DIAG_OK;
    if (report.follows != UINT32_MAX) {
        const char *callback = source_physical_name(ctx, row->function, report.follows);
        written = source_format(ctx, reason, sizeof(reason), "can wait if `%s` does: %s",
            callback ? callback : "a captured function", source_function_label(ctx, row->function).text);
    } else if (!chain[0]) {
        return XR_XIR_OK;
    } else {
        const bool own = report.end < ctx->function_count && source_own_module(ctx, ctx->bodies[report.end].module) &&
            ctx->bodies[report.end].debug_points && report.instruction < ctx->functions[report.end].instruction_count;
        const int line = own ? ctx->bodies[report.end].debug_points[report.instruction].range.line : 0;
        written = line > 0 ? source_format(ctx, reason, sizeof(reason), "can wait: %s, line %d", chain, line) :
            source_format(ctx, reason, sizeof(reason), "can wait: %s", chain);
    }
    if (written != XR_DIAG_OK) return XR_XIR_BUDGET;
    ctx->waits->waits(ctx->waits->context, ctx->graph->specs[row->module].source_path, row->line, row->column, reason);
    return XR_XIR_OK;
}

/* Tells the listener about each function of the program's own modules that can
 * wait, in source order. The library has too many of them, and the program
 * cannot change those. */
static XrXirStatus source_report_waits(SourceContext *ctx, const XrXirModule *module, const XrXirEffects *effects) {
    if (!ctx->waits || !ctx->function_count) return XR_XIR_OK;
    XrXirStatus status = XR_XIR_OK;
    SourceWaitRow *rows = xir_compile_calloc(&ctx->compile, ctx->function_count, sizeof(*rows), &status);
    if (!rows) return status;
    uint32_t count = 0;
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        const SourceFunction *body = &ctx->bodies[f];
        if (!body->node || !source_own_module(ctx, body->module) || !source_function_label(ctx, f).written) continue;
        const SourceSpan place = source_span(ctx, body->node);
        rows[count++] = (SourceWaitRow){f, body->module, place.line, place.column};
    }
    qsort(rows, count, sizeof(*rows), source_wait_order);
    for (uint32_t i = 0; status == XR_XIR_OK && i < count; ++i) status = source_report_wait(ctx, module, effects, &rows[i]);
    xr_compile_resources_free(rows);
    return status;
}
