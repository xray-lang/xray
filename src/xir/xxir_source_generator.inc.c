/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_generator.inc.c - Generator roles from the real lexical body
 *
 * KEY CONCEPT:
 *   Nested function bodies own their yields; analyzer flags grant no role.
 */
typedef struct SourceGeneratorScan {SourceContext *ctx;uint32_t depth;bool found;} SourceGeneratorScan;
static bool source_generator_scan(SourceNode *node,void *opaque) {
    SourceGeneratorScan *scan=opaque;
    if (!node) return true;
    if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (source_form(scan->ctx, node)==AST_FUNCTION_DECL || source_form(scan->ctx, node)==AST_FUNCTION_EXPR || source_form(scan->ctx, node)==AST_METHOD_DECL) return true;
    if (source_form(scan->ctx, node)==AST_YIELD_STMT) scan->found=true;
    if (scan->depth>=128) return source_fail(scan->ctx,node,XR_XIR_BUDGET,"generator body depth exhausted");
    ++scan->depth;
    bool ok=source_each_child(scan->ctx, node,source_generator_scan,scan);
    --scan->depth;
    return ok || source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"generator body structure is not admitted");
}
/* Calls may precede the body that marks a generator, so its declaration
 * decides: an Iterator result and a body that yields, or a factory. */
static bool source_function_generates(SourceContext *ctx, uint32_t index) {
    if ((ctx->identities[index].promises & XR_XIR_FUNCTION_GENERATOR) || ctx->bodies[index].generator_factory)
        return true;
    SourceNode *node = ctx->bodies[index].node;
    const XrXirTypeNode *result = xr_xir_type_node(&ctx->types, ctx->functions[index].result);
    if (!node || source_form(ctx, node) != AST_FUNCTION_DECL || !result || result->kind != XR_XIR_TYPE_ITERATOR) return false;
    SourceGeneratorScan scan = {ctx, 0, false};
    return source_generator_scan(source_function_decl_form(ctx, node).body, &scan) && scan.found;
}
static bool source_generator_declaration(SourceContext *ctx,SourceNode *node,uint32_t index,
    XrXirFunctionIdentity *identity,uint32_t captures) {
    const XrXirFunction *function=&ctx->functions[index];
    const XrXirTypeNode *result=xr_xir_type_node(&ctx->types,function->result);
    if (!result || result->kind!=XR_XIR_TYPE_ITERATOR) return true;
    SourceGeneratorScan scan={ctx,0,false};
    SourceNode *body=source_form(ctx, node)==AST_METHOD_DECL ? source_method_decl_form(ctx, node).body : source_function_decl_form(ctx, node).body;
    if (!source_generator_scan(body,&scan)) return false;
    if (!scan.found) return true;
    if (function->error_type!=XR_XIR_NEVER)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"generator errors belong in the returned Iterator type, not a function throws clause");
    if (identity->test_role)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"generator cannot be a test or cleanup body");
    for (uint32_t p=0;p<function->parameter_count;++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (p>=captures && xr_xir_type_is_cell(&ctx->types,function->parameters[p]))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"generator cannot retain an external ref parameter");
    }
    identity->promises|=XR_XIR_FUNCTION_GENERATOR;
    return true;
}
static bool source_generator_yield(SourceContext *ctx,SourceNode *node,bool top) {
    if (top || !(ctx->identities[ctx->function].promises & XR_XIR_FUNCTION_GENERATOR) ||
        ctx->bodies[ctx->function].cleanup_depth)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"yield requires its own Iterator-result generator body");
    XrXirType element=xr_xir_iterator_element(&ctx->types,ctx->functions[ctx->function].result);
    SourceValue value={0};
    if (!source_yield_stmt_form(ctx, node).value || !source_plan_expression(ctx,source_yield_stmt_form(ctx, node).value,
        (SourceExpectedType){true,element,false,false},&value)) return false;
    if (value.type!=element) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"yield element differs from Iterator result");
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_GENERATOR_YIELD,XR_XIR_UNIT,
        {element==XR_XIR_UNIT ? 0 : value.id,0},{0},0,{0}},NULL);
}
