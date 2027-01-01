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
static bool source_move_parameters(SourceContext *ctx,uint32_t index,
    SourceParameter *const *parameters,uint32_t count,uint32_t offset) {
    if(index>=ctx->function_count || (count&&!parameters) ||
        offset>ctx->functions[index].parameter_count || count!=ctx->functions[index].parameter_count-offset)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"consuming parameters have no exact declaration span");
    uint32_t consumes=0, escapes=0;
    for(uint32_t p=0;p<count;++p) {
        if(!(p&63u)&&!source_request_poll(ctx,NULL))return false;
        if(!parameters[p] || !xr_param_mode_is_valid(source_parameter_form(ctx, parameters[p]).passing_mode))
            return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"parameter passing mode is invalid");
        consumes+=source_parameter_form(ctx, parameters[p]).passing_mode==XR_PARAM_MOVE;
        escapes+=source_parameter_form(ctx, parameters[p]).type && source_type_ref_form(ctx, source_parameter_form(ctx, parameters[p]).type).parameter_escaping;
    }
    uint32_t *ordinals=consumes?source_alloc(ctx,consumes,sizeof(*ordinals)):NULL;
    if(consumes&&!ordinals)return false;
    uint32_t *escaping=escapes?source_alloc(ctx,escapes,sizeof(*escaping)):NULL;
    if(escapes&&!escaping)return false;
    uint32_t at=0, escape_at=0;
    for(uint32_t p=0;p<count;++p) {
        if(!(p&63u)&&!source_request_poll(ctx,NULL))return false;
        if(source_parameter_form(ctx, parameters[p]).passing_mode==XR_PARAM_MOVE)ordinals[at++]=offset+p;
        if(source_parameter_form(ctx, parameters[p]).type && source_type_ref_form(ctx, source_parameter_form(ctx, parameters[p]).type).parameter_escaping)escaping[escape_at++]=offset+p;
    }
    ctx->functions[index].consume_parameters=ordinals;
    ctx->functions[index].consume_parameter_count=consumes;
    ctx->functions[index].escaping_parameter_count=escapes;
    ctx->functions[index].escaping_parameters=escaping;
    return true;
}
/* Only a name of this body can be moved. The body of the script owns what its
 * functions use as well, unless something can run after the script. */
static bool source_move_owned(SourceContext *ctx,SourceNode *node,const SourceName *name) {
    if(source_local_name(name)&&name->binding_function==ctx->function)return true;
    if(!source_script_body(ctx)||!name||name->kind!=SOURCE_SLOT)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0397: only a variable of this function can be moved; this name belongs to the module or to a function around it");
    return ctx->slots[name->index].scoped||source_fail(ctx,node,XR_XIR_BAD_TYPE,
        "E0397: this variable keeps its value after the script, because it is exported or a test uses it, so it cannot be moved; use `copy`");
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
    if(!source_move_owned(ctx,node,binding))return false;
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
        !source_observe_symbol(ctx, position, binding))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    SourceValue root={.id=action.location};
    return (action.route!=XR_XIR_TYPED_BINDING_SLOT_ROOT||source_binding_storage(ctx,binding,&action,&root))&&
        source_recipe_record(ctx,(XrXirInstruction){action.operation,action.logical,{root.id},{0},0,{0}},output)&&source_hir_binding_emitted(ctx,&action,output,before)&&
        source_narrow_value(ctx,node,known,output);
}
