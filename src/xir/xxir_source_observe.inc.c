/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_observe.inc.c - Where names are written, and what checking decides there
 *
 * KEY CONCEPT:
 *   A comparison with the program tree wants one row for each decision. Every
 *   function that records one does nothing unless somebody observes.
 */
static XrXirSourceRange source_query_name_span(SourceContext *ctx,XrNameSpan span,const char *name) {
    size_t length=source_text_size(ctx,name);
    if(span.line<=0||span.column<=0||!length||length>(size_t)(INT_MAX-span.column)) {
        source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"source syntax name span is missing");
        return (XrXirSourceRange){ctx->module,0,0,0,0};
    }
    return (XrXirSourceRange){ctx->module,span.line,span.column,span.line,span.column+(int)length};
}
static XrXirSourceRange source_query_token_range(SourceContext *ctx,SourceNode *node) {
    while(node&&(source_is_call(ctx, node)||source_is(node, XR_HIR_NODE_VARIANT))) {
        if(!((ctx)->diagnostic.status == XR_XIR_OK))return (XrXirSourceRange){ctx->module,0,0,0,0};
        node=source_is_call(ctx, node)?source_call_expr_form(ctx, node).callee:source_enum_construct_form(ctx, node).type_path;
    }
    /* A loop or a text calls a method that the program does not name there. */
    if(node&&source_is(node, XR_HIR_NODE_FIELD)&&source_made(node))return (XrXirSourceRange){ctx->module,0,0,0,0};
    if(node&&source_is(node, XR_HIR_NODE_SUPER)&&source_member_span(ctx, node).line)
        return source_query_name_span(ctx,source_member_span(ctx, node),source_written_member(ctx, node));
    if(node&&source_is_member(ctx, node)&&source_member_access_form(ctx, node).name_span.line)
        return source_query_name_span(ctx,source_member_access_form(ctx, node).name_span,source_member_access_form(ctx, node).name);
    if(node&&source_is_member_assignment(ctx, node)&&source_member_set_form(ctx, node).name_span.line)
        return source_query_name_span(ctx,source_member_set_form(ctx, node).name_span,source_member_set_form(ctx, node).member);
    if(node&&source_is_compound(node)&&source_compound_assignment_form(ctx, node).name_span.line)
        return source_query_name_span(ctx,source_compound_assignment_form(ctx, node).name_span,source_compound_assignment_form(ctx, node).name);
    if(node&&source_span(ctx, node).line>0&&source_span(ctx, node).column>0&&
        (source_is_name_assignment(ctx, node)||source_is_step(node)||source_is_name(node)||source_is(node, XR_HIR_NODE_THIS))) {
        const char *name=source_is_name_assignment(ctx, node)?source_assignment_form(ctx, node).name:
            source_is_step(node)?source_inc_form(ctx, node).name:
            source_is_name(node)?source_variable_form(ctx, node).name:"this";
        return source_query_name_span(ctx,(XrNameSpan){source_span(ctx, node).line,source_span(ctx, node).column},name);
    }
    if(node&&source_is(node, XR_HIR_NODE_TYPE_NAME)&&!source_new_expr_form(ctx, node).module_name)
        return source_query_name_span(ctx,(XrNameSpan){source_span(ctx, node).line,source_span(ctx, node).column},
            source_new_expr_form(ctx, node).class_name);
    /* Other reference collection sites already carry one spelling node or an
     * explicit type/payload span. Query consumers still validate lexical bounds. */
    return source_query_range(ctx,node,NULL);
}

/* ---- What a comparison wants to know ---- */

static bool source_observe_name(SourceContext *ctx, XrXirSourceRange at, uint32_t target) {
    if (!ctx->observe || !target || at.line <= 0) return ctx->diagnostic.status == XR_XIR_OK;
    XrXirObservedName *rows = source_query_append(ctx, ctx->observed.names, &ctx->observed.name_count,
        &ctx->observed_names, sizeof(*rows));
    if (!rows) return false;
    ctx->observed.names = rows;
    rows[ctx->observed.name_count - 1] = (XrXirObservedName){at, target};
    return true;
}
static bool source_observe_token(SourceContext *ctx, SourceNode *node, uint32_t target) {
    return !ctx->observe || source_observe_name(ctx, source_query_token_range(ctx, node), target);
}
static bool source_observe_symbol(SourceContext *ctx, SourceNode *node, const SourceName *symbol) {
    return !symbol || source_observe_token(ctx, node, symbol->declaration);
}
/* A field that a literal or a pattern names. */
static bool source_observe_field(SourceContext *ctx, XrNameSpan at, const char *name, uint32_t declaration) {
    return !ctx->observe || source_observe_name(ctx, source_query_name_span(ctx, at, name), declaration);
}
static bool source_observe_qualifier(SourceContext *ctx, SourceNode *node, const SourceName *module) {
    if (!ctx->observe || !module || module->kind != SOURCE_MODULE || !node || !source_is_member(ctx, node)) return true;
    SourceNode *qualifier = source_member_access_form(ctx, node).object;
    return !qualifier || !source_is_name(qualifier) || source_observe_symbol(ctx, qualifier, module);
}
/* A type in front of a value, a variant or a static method, and its module. */
static bool source_observe_type_path(SourceContext *ctx, SourceNode *path, const SourceName *binding,
    const SourceName *owner) {
    return source_observe_qualifier(ctx, path, binding) && source_observe_symbol(ctx, path, owner);
}
static bool source_observe_value(SourceContext *ctx, SourceNode *node, XrXirType type) {
    if (!ctx->observe) return true;
    XrXirObservedValue *rows = source_query_append(ctx, ctx->observed.values, &ctx->observed.value_count,
        &ctx->observed_values, sizeof(*rows));
    if (!rows) return false;
    ctx->observed.values = rows;
    rows[ctx->observed.value_count - 1] =
        (XrXirObservedValue){source_origin(ctx, node), source_query_range(ctx, node, NULL), type};
    return true;
}
static bool source_observe_call(SourceContext *ctx, XrXirObservedCall call) {
    if (!ctx->observe || call.at.line <= 0) return ctx->diagnostic.status == XR_XIR_OK;
    XrXirObservedCall *rows = source_query_append(ctx, ctx->observed.calls, &ctx->observed.call_count,
        &ctx->observed_calls, sizeof(*rows));
    if (!rows) return false;
    ctx->observed.calls = rows;
    rows[ctx->observed.call_count - 1] = call;
    return true;
}
