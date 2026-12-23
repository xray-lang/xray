/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
static bool source_timeout_read_argument(SourceContext *ctx,SourceNode *site,SourceNode *argument) {
    for(uint32_t depth=0;argument&&source_form(ctx, argument)==AST_GROUPING;++depth) {
        if(depth>=128)return source_fail(ctx,site,XR_XIR_BUDGET,"Task timeout argument nesting exhausted");
        if(!(depth%64u)&&!source_request_poll(ctx,site))return false;
        argument=source_grouping_form(ctx, argument);
    }
    if(!argument||source_form(ctx, argument)==AST_MOVE_EXPR||
        (source_form(ctx, argument)==AST_VARIABLE&&source_variable_form(ctx, argument).access_marker_span.line>0)||
        (source_form(ctx, argument)==AST_THIS_EXPR&&source_this_expr_form(ctx, argument).access_marker_span.line>0))
        return source_fail(ctx,site,XR_XIR_BAD_TYPE,"Task.timeout takes ordinary readonly Task and i64 arguments");
    return true;
}
static bool source_task_timeout_call(SourceContext *ctx,SourceNode *node,
    const XrNativeMemberDeclaration *member,SourceValue *output) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if(!member->is_public||!member->is_static||!member->is_method||
        member->operation!=XR_NATIVE_OPERATION_TASK_TIMEOUT||member->parameter_count!=2||
        call.arg_count!=2||!call.arguments||call.type_arg_count||call.default_arg_count||
        (call.arg_accesses&&(call.arg_accesses[0]!=XR_CALL_ARG_PLAIN||call.arg_accesses[1]!=XR_CALL_ARG_PLAIN)))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Task.timeout requires its Task and i64 duration");
    if(!source_timeout_read_argument(ctx,node,call.arguments[0])||
        !source_timeout_read_argument(ctx,node,call.arguments[1]))return false;
    SourceValue input={0},duration={0};
    if(!expression(ctx,call.arguments[0],&input)||
        !source_plan_expression(ctx,call.arguments[1],(SourceExpectedType){true,XR_XIR_I64,false,false},&duration))return false;
    const XrXirTypeNode *type=xr_xir_type_node(&ctx->types,input.type);
    if(!type||type->kind!=XR_XIR_TYPE_TASK||duration.type!=XR_XIR_I64)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Task.timeout requires its Task and i64 duration");
    if(type->parameter_span)return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"Task.timeout requires closed Task types");
    XrXirType element=type->element,error=type->result,timeout,combined;
    SourceName *symbol=source_prelude_name(ctx,"Timeout");
    if(!symbol||symbol->kind!=SOURCE_NOMINAL)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Task.timeout requires the governed Timeout declaration");
    if(!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=symbol->index}},&timeout))return false;
    XrXirCallableParameter errors[2]={{error,0,0},{timeout,0,0}};
    if(!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,.parameters=errors,.parameter_count=2},&combined))return false;
    XrXirInstruction invoke = {.op=XR_XIR_TASK_TIMEOUT,.type=combined,.args={input.id,duration.id}};
    return source_task_aggregate_reference(ctx,call.callee,member) &&
        source_task_invoke(ctx,node,invoke,element,combined,output);
}
