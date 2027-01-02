/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_mistakes.inc.c - Go on after a mistake to find the next one
 *
 * KEY CONCEPT:
 *   A mistake is reported once and its statement leaves the program tree. The
 *   function around it goes on behind the statement. After a mistake in a
 *   declaration, and one that only the checker finds, the construction starts
 *   again without it. Nodes have the same numbers in every construction.
 */
enum {
    SOURCE_MISTAKE_LIMIT = 100,        /* of one file */
    SOURCE_MISTAKE_CONSTRUCTIONS = 16  /* of one program; whoever has so many begins with these */
};

#define SOURCE_LOAN_CONFLICT "E0382: this use conflicts with a view, a reference or a capture that is still in use"

struct SourceMistakes {
    XrFrontendReport *report;
    XrHirMistake *sites;
    uint32_t site_count, site_capacity;
    XrXirSourceDiagnostic first;
    /* At most one failed whole-program check ends each construction. */
    XrHirId ref_callees[SOURCE_MISTAKE_CONSTRUCTIONS];
    uint32_t ref_callee_count;
    bool again;    /* this construction took something out, so it has no result */
    bool complete; /* every body was read; the constructions from here on ask the checker */
};

static void source_mistakes_free(SourceMistakes *mistakes) {
    xr_frontend_report_free(mistakes->report);
    xr_compile_resources_free(mistakes->sites);
}

static bool source_mistake_resource(SourceContext *ctx, XrCompileResourceStatus status) {
    if (status == XR_COMPILE_RESOURCE_OK) return true;
    ctx->diagnostic.status = xir_compile_resource_status(status);
    return false;
}

static XrXirFailureText source_text_of(const SourceContext *ctx, uint32_t module) {
    if (!ctx->graph || module >= (uint32_t)ctx->graph->spec_count) return (XrXirFailureText){0};
    const XrModuleSpec *spec = &ctx->graph->specs[module];
    return (XrXirFailureText){spec->source_path, spec->source_text, spec->source_length};
}
/* A failure that has its own report is richer than the bare fact. */
static bool source_mistake_record(SourceContext *ctx, SourceMistakes *mistakes, XrXirSourceFailure *single) {
    source_fix_spelling(ctx);
    const XrXirSourceDiagnostic fact = ctx->diagnostic;
    const XrXirFailureText at = source_text_of(ctx, fact.module), fixed = source_text_of(ctx, fact.fix.module);
    XrCompileResources *resources = ctx->compile.resources;
    XrCompileResourceStatus status = xr_xir_compile_source_failure_record(resources, single, &fact, &at, &fixed);
    if (status == XR_COMPILE_RESOURCE_OK && !mistakes->report)
        status = xr_frontend_report_new(resources, &mistakes->report);
    if (status == XR_COMPILE_RESOURCE_OK)
        status = xr_frontend_report_adopt(mistakes->report, single->report, SOURCE_MISTAKE_LIMIT);
    xr_xir_compile_source_failure_free(single);
    if (mistakes->first.status == XR_XIR_OK) mistakes->first = fact;
    return source_mistake_resource(ctx, status);
}

static bool source_mistake_report(SourceContext *ctx, SourceMistakes *mistakes) {
    XrXirSourceFailure single = {.report = ctx->report ? ctx->report : xr_hir_items_take_report(ctx->items)};
    ctx->report = NULL;
    return source_mistake_record(ctx, mistakes, &single);
}

static bool source_mistake_remember(SourceContext *ctx, SourceMistakes *mistakes, XrHirMistake site) {
    if (mistakes->site_count == mistakes->site_capacity) {
        void *grown = mistakes->sites;
        const uint32_t capacity = mistakes->site_capacity ? mistakes->site_capacity * 2 : 16;
        if (!source_mistake_resource(ctx, xr_compile_resources_resize(ctx->compile.resources, &grown,
                capacity * sizeof(*mistakes->sites)))) return false;
        mistakes->sites = grown;
        mistakes->site_capacity = capacity;
    }
    mistakes->sites[mistakes->site_count++] = site;
    return true;
}

static bool source_is_partial(const SourceNode *node) {
    return node && node->row.flags & (XR_HIR_FLAG_PARTIAL | XR_HIR_FLAG_GONE);
}

/* Take out the statement, or the whole declaration when its body is gone already. */
static bool source_mistake_withdraw(SourceContext *ctx, XrHirMistake *mistake) {
    XrHirTree *tree = ctx->tree->tree;
    bool taken = false;
    XrCompileResourceStatus status = xr_hir_tree_withdraw(tree, mistake, 1, false, &taken);
    if (status == XR_COMPILE_RESOURCE_OK && !taken && mistake->body) {
        mistake->body = false;
        status = xr_hir_tree_withdraw(tree, mistake, 1, false, &taken);
    }
    return source_mistake_resource(ctx, status) && taken;
}

/* Report the failure and take its statement out, or with `body` everything the
 * function around it does. A failure of a thing that already lost a part is a
 * consequence, and is not reported. False when the construction cannot go on. */
static bool source_mistake_take(SourceContext *ctx, bool body) {
    SourceMistakes *mistakes = ctx->mistakes;
    const XrXirSourceDiagnostic fact = ctx->diagnostic;
    if (!mistakes || !ctx->tree || !source_mistake_status(fact.status) ||
        fact.module >= (uint32_t)ctx->graph->spec_count) return false;
    const uint32_t name = ctx->failed_name;
    XrHirId site = name ? 0 : ctx->failed_statement;
    if (!name && !site && fact.line > 0 && !source_mistake_resource(ctx, xr_hir_tree_at(ctx->tree->tree, fact.module,
            (uint32_t)fact.line, fact.column > 0 ? (uint32_t)fact.column : 0, &site))) return false;
    if ((!site && !name) || site > ctx->tree->view.node_count) return false;
    const bool known = ctx->follows_mistake ||
        (site && source_is_partial((const SourceNode *)&ctx->tree->view.nodes[site - 1]));
    if (!known && (fact.line <= 0 || !source_mistake_report(ctx, mistakes))) return false;
    /* With so many in one file, one more from each function is enough. */
    if (mistakes->report && xr_frontend_report_count(mistakes->report,
            ctx->graph->specs[fact.module].source_path) >= SOURCE_MISTAKE_LIMIT) body = true;
    XrHirMistake mistake = {site, name, body && !name};
    if (!source_mistake_withdraw(ctx, &mistake) || !source_mistake_remember(ctx, mistakes, mistake)) return false;
    ctx->diagnostic = (XrXirSourceDiagnostic){0};
    ctx->failed_statement = ctx->failed_name = 0;
    ctx->follows_mistake = false;
    mistakes->again = true;
    return true;
}

/* What ended the construction, when it was not taken out on the way. */
static void source_mistake_last(SourceContext *ctx) {
    const XrXirSourceDiagnostic fact = ctx->diagnostic;
    if (!ctx->mistakes || ctx->mistakes->again || fact.status == XR_XIR_OK) return;
    (void)source_mistake_take(ctx, ctx->mistakes->complete);
    if (source_mistake_status(ctx->diagnostic.status) || ctx->diagnostic.status == XR_XIR_OK) ctx->diagnostic = fact;
}

/* A closure that lost a part gives no value that the code around it can use. */
static bool source_mistake_follows(SourceContext *ctx, SourceNode *node) {
    ctx->follows_mistake = ctx->diagnostic.status == XR_XIR_OK;
    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a function without one of its statements");
}

/* A proof about the whole program fails when it meets a body that was taken out. */
static void source_mistake_doubt(SourceContext *ctx) {
    ctx->follows_mistake = ctx->mistakes && ctx->mistakes->site_count;
}

/* Withdrawing a call that lent a module variable can leave its callee
 * without any actual binding for a range loan. Function numbers can change
 * on the next construction, so remember the declaration in the source tree. */
static void source_mistake_ref_call(SourceContext *ctx, uint32_t callee) {
    SourceMistakes *mistakes = ctx->mistakes;
    if (!mistakes || callee >= ctx->function_count) return;
    const SourceNode *node = ctx->bodies[callee].node;
    if (!node || source_made(node)) return;
    XR_CHECK(mistakes->ref_callee_count < SOURCE_MISTAKE_CONSTRUCTIONS, "one ref conflict per construction");
    mistakes->ref_callees[mistakes->ref_callee_count++] = source_row_ordinal(ctx, node) + 1;
}
static bool source_mistake_lost_ref_call(SourceContext *ctx, const SourceNode *node) {
    const SourceMistakes *mistakes = ctx->mistakes;
    if (!mistakes || !node || source_made(node)) return false;
    XrHirId callee = source_row_ordinal(ctx, node) + 1;
    for (uint32_t i = 0; i < mistakes->ref_callee_count; ++i)
        if (mistakes->ref_callees[i] == callee) return true;
    return false;
}

/* Do without what earlier constructions took out. The last ones also do
 * without the bodies that lack a part, so the checker reads the others. */
static bool source_mistakes_apply(SourceContext *ctx) {
    const SourceMistakes *mistakes = ctx->mistakes;
    if (!mistakes) return true;
    if (!mistakes->site_count && !mistakes->complete) return true;
    bool taken = false;
    return source_mistake_resource(ctx, xr_hir_tree_withdraw(ctx->tree->tree, mistakes->sites, mistakes->site_count,
        mistakes->complete, &taken));
}
