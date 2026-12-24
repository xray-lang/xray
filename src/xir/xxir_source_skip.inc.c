/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_skip.inc.c - Build the statement after one that has a mistake
 *
 * KEY CONCEPT:
 *   The function is again what it was when the statement began, except for
 *   what the failed attempt added to tables of the whole program. That does no
 *   harm: this construction gives no program anyway.
 */
typedef struct SourceStatementStart {
    SourceEmissionScope scope;
    SourceTaskScope *task_scope;
    uint32_t preparing_initializers;
    SourceProbe probe;
} SourceStatementStart;

static bool source_mistakes_collected(const SourceContext *ctx) {
    return ctx->mistakes && !ctx->mistakes->complete && !ctx->declarations_building;
}

static void source_statement_start(const SourceContext *ctx, SourceStatementStart *start) {
    if (source_mistakes_collected(ctx))
        *start = (SourceStatementStart){source_emission_scope(ctx), ctx->task_scope, ctx->preparing_initializers,
            source_probe_here(ctx)};
}

static bool source_statement_restore(SourceContext *ctx, SourceStatementStart *start) {
    source_emission_restore(ctx, &start->scope);
    ctx->task_scope = start->task_scope;
    ctx->preparing_initializers = start->preparing_initializers;
    ctx->binding_site = ctx->recursive_initializer = NULL;
    ctx->recursive_name = NULL;
    ctx->byte_length_operand = NULL;
    ctx->constant_initializer_owner = ctx->fresh_iterator = 0;
    return source_probe_end(ctx, &start->probe, true);
}

/* Report the failure and go on behind the statement. False when that is not possible. */
static bool source_statement_skip(SourceContext *ctx, SourceNode *node, SourceStatementStart *start) {
    if (!source_mistakes_collected(ctx) || !node || !source_mistake_take(ctx, false)) return false;
    source_link_nodes(ctx->tree);
    return source_statement_restore(ctx, start) && begin_block(ctx) && source_statement_reported(ctx, node);
}

/* The function went with a declaration that has a mistake. */
static bool source_body_gone(const SourceContext *ctx, uint32_t function) {
    const SourceNode *node = ctx->bodies[function].node;
    return node && node->row.flags & XR_HIR_FLAG_GONE;
}

/* What fails outside of a statement ends its function and not the others. */
static bool source_body_collect(SourceContext *ctx, uint32_t function, bool (*build)(SourceContext *, uint32_t)) {
    if (!source_mistakes_collected(ctx)) return build(ctx, function);
    if (source_body_gone(ctx, function)) return true;
    const SourceEmissionScope outside = source_emission_scope(ctx);
    if (build(ctx, function)) return true;
    if (!source_mistake_take(ctx, false)) return false;
    source_link_nodes(ctx->tree);
    source_emission_restore(ctx, &outside);
    ctx->task_scope = NULL;
    ctx->preparing_initializers = 0;
    ctx->statement = 0;
    return true;
}
