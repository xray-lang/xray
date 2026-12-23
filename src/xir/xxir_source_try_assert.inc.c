/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_try_assert.inc.c - Lexical error-to-panic expression continuation
 *
 * KEY CONCEPT:
 *   The operand retains its declared error channel until its actual invoke
 *   landing converts the owned error. Nested functions have separate bodies.
 */
static bool source_try_assert(SourceContext *ctx, const SourceNode *syntax, SourceExpectedType context, SourceValue *value) {
    uint32_t owner=ctx->function;
    SourceErrorContext *outer=ctx->bodies[owner].error_context;
    SourceErrorContext handler={.frontier=ctx->bodies[owner].frontier,.asserted=true,
        .assertion={ctx->module,source_span(ctx, syntax).line,source_span(ctx, syntax).column,source_span(ctx, syntax).end_line,source_span(ctx, syntax).end_column}};
    ctx->bodies[owner].error_context=&handler;
    bool complete=source_expression(ctx,source_try_expr_form(ctx, syntax).operand,context,value);
    ctx->bodies[owner].error_context=outer;
    return complete;
}
