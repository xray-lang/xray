/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
static bool source_timeout_read_argument(SourceContext *ctx,SourceNode *site,SourceNode *argument) {
    if(!argument||source_is(argument, XR_HIR_NODE_MOVE)||
        (source_is_name(argument)&&source_variable_form(ctx, argument).access_marker_span.line>0)||
        (source_is(argument, XR_HIR_NODE_THIS)&&source_this_expr_form(ctx, argument).access_marker_span.line>0))
        return source_fail(ctx,site,XR_XIR_BAD_TYPE,"Task.timeout takes a Task and an i64 number of milliseconds");
    return true;
}
static bool source_task_timeout_call(SourceContext *ctx,SourceNode *node,
    const XrNativeMemberDeclaration *member,SourceValue *output) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if(!member->is_public||!member->is_static||!member->is_method||
        member->operation!=XR_NATIVE_OPERATION_TASK_TIMEOUT||member->parameter_count!=2||
        call.arg_count!=2||!call.arguments||call.type_arg_count||
        (call.arg_accesses&&(call.arg_accesses[0]!=XR_CALL_ARG_PLAIN||call.arg_accesses[1]!=XR_CALL_ARG_PLAIN)))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Task.timeout requires its Task and i64 duration");
    if(!source_timeout_read_argument(ctx,node,call.arguments[0])||
        !source_timeout_read_argument(ctx,node,call.arguments[1]))return false;
    SourceValue input={0},duration={0};
    if(!expression(ctx,call.arguments[0],&input)||
        !source_expression(ctx,call.arguments[1],(SourceExpectedType){true,XR_XIR_I64,false},&duration))return false;
    const XrXirTypeNode *type=xr_xir_type_node(&ctx->types,input.type);
    if(!type||type->kind!=XR_XIR_TYPE_TASK||duration.type!=XR_XIR_I64)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Task.timeout requires its Task and i64 duration");
    if(xr_xir_type_is_thread(&ctx->types,input.type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a Thread is waited for with join(), not Task.timeout");
    SourceName *symbol=source_prelude_name(ctx,"Timeout");
    if(!symbol||symbol->kind!=SOURCE_NOMINAL)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Task.timeout requires the governed Timeout declaration");
    XrXirType timeout;
    if(!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=symbol->index}},&timeout)||
        !source_task_aggregate_reference(ctx,call.callee,member))return false;
    /* A task that is done in time gives its await no reason to wait. */
    SourceValue expired,error;
    SourceFunction *body=&ctx->bodies[ctx->function];
    if((!body->block_count&&!begin_block(ctx))||!source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_TASK_TIMEOUT,
            .type=XR_XIR_BOOL,.args={input.id,duration.id}},&expired))return false;
    uint32_t branch=body->count,late=body->block_count;
    if(!source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,.args={expired.id}},NULL)||
        !begin_block(ctx)||!source_recipe_append(ctx,(XrXirInstruction){.op=XR_XIR_ENUM_NEW,.type=timeout},&error)||
        !source_raise(ctx,node,error))return false;
    body->recipes[branch].instruction.targets[0]=late;
    body->recipes[branch].instruction.targets[1]=body->block_count;
    return begin_block(ctx)&&source_task_await_value(ctx,node,input,output);
}
