/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_move.inc.c - Consumption ordinals from actual parameter declarations
 *
 * KEY CONCEPT:
 *   Hidden captures shift physical ordinals but never acquire consumption modes.
 *   The complete common receiver independently verifies every declaration.
 */
/* A parameter that names no mode takes the one its place asks for. */
static XrParamMode source_parameter_mode(const SourceContext *ctx, const SourceParameter *parameter,const XrXirTypeNode *context,uint32_t p) {
    return context&&source_parameter_form(ctx, parameter).passing_mode==XR_PARAM_READ?(XrParamMode)context->parameters[p].mode:source_parameter_form(ctx, parameter).passing_mode;
}
static bool source_move_parameters(SourceContext *ctx,uint32_t index,
    SourceParameter *const *parameters,uint32_t count,uint32_t offset,const XrXirTypeNode *context) {
    if(index>=ctx->function_count || (count&&!parameters) ||
        offset>ctx->functions[index].parameter_count || count!=ctx->functions[index].parameter_count-offset ||
        (context&&context->parameter_count!=count))
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"consuming parameters have no exact declaration span");
    uint32_t consumes=0, escapes=0;
    for(uint32_t p=0;p<count;++p) {
        if(!(p&63u)&&!source_request_poll(ctx,NULL))return false;
        if(!parameters[p] || !xr_param_mode_is_valid(source_parameter_form(ctx, parameters[p]).passing_mode))
            return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"parameter passing mode is invalid");
        consumes+=source_parameter_mode(ctx, parameters[p],context,p)==XR_PARAM_MOVE;
        escapes+=source_parameter_form(ctx, parameters[p]).type && source_type_ref_form(ctx, source_parameter_form(ctx, parameters[p]).type).parameter_escaping;
    }
    uint32_t *ordinals=consumes?source_alloc(ctx,consumes,sizeof(*ordinals)):NULL;
    if(consumes&&!ordinals)return false;
    uint32_t *escaping=escapes?source_alloc(ctx,escapes,sizeof(*escaping)):NULL;
    if(escapes&&!escaping)return false;
    uint32_t at=0, escape_at=0;
    for(uint32_t p=0;p<count;++p) {
        if(!(p&63u)&&!source_request_poll(ctx,NULL))return false;
        if(source_parameter_mode(ctx, parameters[p],context,p)==XR_PARAM_MOVE)ordinals[at++]=offset+p;
        if(source_parameter_form(ctx, parameters[p]).type && source_type_ref_form(ctx, source_parameter_form(ctx, parameters[p]).type).parameter_escaping)escaping[escape_at++]=offset+p;
    }
    ctx->functions[index].consume_parameters=ordinals;
    ctx->functions[index].consume_parameter_count=consumes;
    ctx->functions[index].escaping_parameter_count=escapes;
    ctx->functions[index].escaping_parameters=escaping;
    return true;
}
static bool source_move(SourceContext *ctx,SourceNode *node,SourceValue *output) {
    SourceNode *position=source_only(ctx, node);
    XrHirLent place;
    /* A function of the library may share a value that was lent to it, or a part
     * of one, until it returns. It does so before it puts another value there. */
    if(position&&ctx->graph->specs[ctx->module].authority.kind==XR_MODULE_IDENTITY_STDLIB&&
        (source_is_name(position)?xr_hir_tree_lent:xr_hir_tree_placed)(&ctx->tree->view,source_row_ordinal(ctx,position)+1,&place))
        return source_expression(ctx,position,(SourceExpectedType){0},output);
    if(!position)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"move expression has no operand");
    const XrHirSpan start=source_value_start(ctx,source_row_ordinal(ctx,position)+1);
    if(!source_is_name(position))
        return source_fail_at(ctx,(int)start.line,(int)start.column,XR_XIR_BAD_TYPE,"E0397: `move` takes a whole variable; for a part of a value use `copy`, or `exchange` to leave another value there");
    SourceName *binding=visible_name(ctx,source_variable_form(ctx, position).name);
    if(!source_local_name(binding)||binding->binding_function!=ctx->function)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0397: only a variable of this function can be moved; this name belongs to the module or to a function around it");
    if(binding->captured)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,
            "E0397: a closure uses a variable of the function around it and does not own it, so it cannot move it; use `copy`");
    uint32_t flags=0;XrXirStatus status=xr_xir_compile_view_type_flags(&ctx->compile,&ctx->types,binding->type,&flags);
    if(status!=XR_XIR_OK||flags||xr_xir_type_is_cell(&ctx->types,binding->type))
        return source_fail(ctx,node,status!=XR_XIR_OK?status:XR_XIR_BAD_TYPE,"move cannot consume a borrowed value");
    if(binding->type==XR_XIR_UNIT)
        return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"Unit move has no executable local value yet");
    if(!source_move_part(ctx,position,binding->type))return false;
    /* A name that is known not to be null, or to hold one member of its union,
     * gives that away as it is read. */
    const SourceNarrowing known=source_narrowing(ctx,position,binding);
    XrXirTypedBindingAction action;
    if(!source_hir_binding_use(ctx,node,binding,XR_XIR_TYPED_BINDING_TAKE,(SourceValue){0},&action)||
        !source_query_reference(ctx,position,binding,binding,XR_XIR_SOURCE_READ_WRITE)||
        !source_query_move_value(ctx,binding->declaration,node))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx,(XrXirInstruction){action.operation,action.logical,
        {action.location},{0},0,{0}},output)&&source_hir_binding_emitted(ctx,&action,output,before)&&
        source_narrow_value(ctx,node,known,output);
}
