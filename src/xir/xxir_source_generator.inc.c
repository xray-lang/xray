/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_generator.inc.c - Generators and what they yield
 */
/* A yield makes a generator of the innermost function around it. */
static bool source_yields(const SourceContext *ctx, const SourceNode *function) {
    return source_definition(ctx, function)->flags & XR_HIR_DEF_GENERATOR;
}
/* Calls may precede the body that marks a generator, so its declaration
 * decides: an Iterator result and a body that yields, or a factory. */
static bool source_function_generates(SourceContext *ctx, uint32_t index) {
    if ((ctx->identities[index].promises & XR_XIR_FUNCTION_GENERATOR) || ctx->bodies[index].generator_factory)
        return true;
    SourceNode *node = ctx->bodies[index].node;
    const XrXirTypeNode *result = xr_xir_type_node(&ctx->types, ctx->functions[index].result);
    return node && source_item(ctx, node) == XR_HIR_DEF_FUNCTION && result && result->kind == XR_XIR_TYPE_ITERATOR &&
        source_yields(ctx, node);
}
static bool source_generator_declaration(SourceContext *ctx,SourceNode *node,uint32_t index,
    XrXirFunctionIdentity *identity,uint32_t captures) {
    const XrXirFunction *function=&ctx->functions[index];
    const XrXirTypeNode *result=xr_xir_type_node(&ctx->types,function->result);
    if (!result || result->kind!=XR_XIR_TYPE_ITERATOR || !source_yields(ctx,node)) return true;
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
static bool source_generator_keeps(SourceContext *, uint32_t);
static bool source_generator_yield(SourceContext *ctx,SourceNode *node,bool top) {
    if (top || !(ctx->identities[ctx->function].promises & XR_XIR_FUNCTION_GENERATOR) ||
        ctx->bodies[ctx->function].cleanup_depth)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"yield requires its own Iterator-result generator body");
    XrXirType element=xr_xir_iterator_element(&ctx->types,ctx->functions[ctx->function].result);
    SourceValue value={0};
    if (!source_only(ctx, node) || !source_expression(ctx,source_only(ctx, node),
        (SourceExpectedType){true,element,false},&value)) return false;
    if (value.type!=element) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"yield element differs from Iterator result");
    /* The consumer takes the element. A copy leaves a name its value. */
    if (element!=XR_XIR_UNIT && !source_is(source_only(ctx, node),XR_HIR_NODE_MOVE) &&
        !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_COPY,.type=element,.args={value.id}},&value)) return false;
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_GENERATOR_YIELD,XR_XIR_UNIT,
        {element==XR_XIR_UNIT ? 0 : value.id,0},{0},0,{0}},NULL);
}
