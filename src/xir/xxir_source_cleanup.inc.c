/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_cleanup.inc.c - Lexical cleanup bodies without closure objects
 */
/* What the registering code had in effect. A cleanup body starts without any
 * of it: it cannot leave through an outer loop, handler or task scope, it asks
 * for unsafe operations in an unsafe block of its own, and it runs later, when
 * facts about its bindings no longer hold. */
typedef struct SourceCleanupBody {
    SourceEmissionScope outer;
    SourceErrorContext *errors;
    SourceLocalHandler *handler, *boundary;
    SourceTaskScope *tasks;
    SourceTryRegion *attempt;
    uint32_t marker, parent, first_block, scope, unsafe_depth;
} SourceCleanupBody;

static bool source_cleanup_begin(SourceContext *ctx, SourceNode *node, SourceCleanupBody *saved) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (body->cleanup_depth == UINT32_MAX)
        return source_fail(ctx, node, XR_XIR_BUDGET, "cleanup nesting exhausted");
    if (!body->block_count && !begin_block(ctx)) return false;
    *saved = (SourceCleanupBody){source_emission_scope(ctx), body->error_context, body->local_handler,
        body->catch_inference_boundary, ctx->task_scope, body->active_try,
        body->count, body->frontier, body->block_count, 0, body->unsafe_depth};
    if (!source_recipe_append(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) ||
        !begin_block(ctx)) return false;
    saved->scope = body->typed_scope.index;
    ++body->cleanup_depth;
    body->error_context = NULL; body->local_handler = body->catch_inference_boundary = NULL;
    body->active_try = NULL; ctx->task_scope = NULL; body->unsafe_depth = 0;
    ctx->loop = NULL; ctx->facts = NULL; ctx->epochs = NULL; ctx->flow_alternatives = 0;
    return true;
}
static bool source_cleanup_end(SourceContext *ctx, const SourceCleanupBody *saved) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t exit = UINT32_MAX;
    if (!ctx->returned) {
        exit = body->count;
        if (!source_recipe_append(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL)) return false;
    }
    SourceCleanup *cleanup = source_alloc(ctx, 1, sizeof(*cleanup));
    if (!cleanup) return false;
    *cleanup = (SourceCleanup){.next = body->cleanups, .marker = saved->marker, .parent = saved->parent,
        .first_block = saved->first_block, .block_count = body->block_count - saved->first_block,
        .first = saved->marker + 1, .count = body->count - saved->marker - 1, .exit = exit,
        .scope = saved->scope, .unwind_join = UINT32_MAX, .unwind_jump = UINT32_MAX};
    body->cleanups = cleanup;
    --body->cleanup_depth;
    source_emission_restore(ctx, &saved->outer);
    body->error_context = saved->errors; body->local_handler = saved->handler;
    body->catch_inference_boundary = saved->boundary;
    body->active_try = saved->attempt; ctx->task_scope = saved->tasks;
    body->unsafe_depth = saved->unsafe_depth;
    body->recipes[saved->marker].instruction.targets[0] = body->block_count;
    body->frontier = saved->marker + 1;
    return begin_block(ctx);
}
static bool source_defer(SourceContext *ctx, SourceNode *node) {
    SourceNode *block = source_defer_stmt_form(ctx, node).body;
    if (!block || source_form(ctx, block) != AST_BLOCK || !ctx->bodies[ctx->function].lexical_depth)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "defer requires an enclosing real block and a block body");
    SourceCleanupBody saved;
    return source_cleanup_begin(ctx, node, &saved) && statement(ctx, block, false) &&
        source_cleanup_end(ctx, &saved);
}
static bool source_provide_cleanup(SourceContext *ctx, SourceNode *node) {
    SourceCleanupBody saved;
    return source_cleanup_begin(ctx, node, &saved) &&
        source_recipe_append(ctx, (XrXirInstruction){.op=XR_XIR_TASK_LOCAL_POP,.type=XR_XIR_UNIT}, NULL) &&
        source_cleanup_end(ctx, &saved);
}
