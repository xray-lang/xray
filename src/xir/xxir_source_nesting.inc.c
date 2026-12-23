/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_nesting.inc.c - What the scopes, expressions and bindings of a body stand in
 */
static bool source_nesting(SourceContext *ctx, SourceNestingKind kind, uint32_t name, uint32_t within) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (ctx->diagnostic.status != XR_XIR_OK || body->region_sealed) return false;
    SourceNesting *record;
    if (body->nesting_spare) {
        record = body->nestings + 1;
        --body->nesting_spare;
    } else {
        uint32_t count = body->nestings ? 16u : 8u;
        record = source_alloc(ctx, count, sizeof(*record));
        if (!record) return false;
        body->nesting_spare = (uint8_t)(count - 1);
    }
    *record = (SourceNesting){body->nestings, body->block_count ? body->current_block.identity : 0, name, within, kind};
    body->nestings = record;
    return true;
}

static bool source_full_expression(SourceContext *ctx, SourceNode *node, SourceFullExpression enclosing, bool begin) {
    if (!node) return true;
    if (source_origin(ctx, node) == UINT32_MAX)
        return source_fail(ctx, node, XR_XIR_BUDGET, "full expression identity exhausted");
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (begin) {
        body->expression = (SourceFullExpression){source_origin(ctx, node) + 1, enclosing.statement};
        return source_nesting(ctx, SOURCE_NESTING_EXPRESSION, source_origin(ctx, node) + 1, enclosing.statement);
    }
    if (body->expression.statement != source_origin(ctx, node) + 1 || body->expression.parent_statement != enclosing.statement)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "full expression lost the one around it");
    body->expression = enclosing;
    return true;
}

/* A binding that this use gives its first value names that value. */
static bool source_nesting_binding(SourceContext *ctx, XrXirTypedBodyUse use, const SourceValue *value) {
    XrXirTypedBodyScope scope;
    if (!xr_xir_typed_body_declared_scope(ctx->typed_body, use, &scope))
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "binding use lost its declaration");
    return !scope.owner || !value || value->type == XR_XIR_UNIT || value->id == UINT32_MAX ||
        source_nesting(ctx, SOURCE_NESTING_BINDING, value->id, scope.index);
}
