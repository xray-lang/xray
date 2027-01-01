/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_task_aggregate.inc.c - Governed aggregate creation and ordinary await
 *
 * KEY CONCEPT:
 *   The input Array owns real Tasks. A closed native signature creates an
 *   aggregate handle; the existing await path owns its error continuation.
 */
static bool source_task_timeout_call(SourceContext *ctx,SourceNode *node,
    const XrNativeMemberDeclaration *member,SourceValue *output);
static bool source_task_aggregate_receiver(SourceContext *ctx,SourceNode *callee) {
    SourceNode *object=source_member_access_form(ctx, callee).object;
    if(!object||!source_is_name(object)||source_native_type_shadowed(ctx,source_variable_form(ctx, object).name))return false;
    const XrNativeTypeDeclaration *native=source_native_find(ctx,source_variable_form(ctx, object).name);
    return native&&native->id==XR_NATIVE_DECLARATION_TASK;
}
static bool source_task_aggregate_type(SourceContext *ctx,SourceNode *node,SourceValue input,
    bool all,XrXirType *result) {
    const XrXirTypeNode *array=xr_xir_type_node(&ctx->types,input.type);
    const XrXirTypeNode *task=array&&array->kind==XR_XIR_TYPE_ARRAY?xr_xir_type_node(&ctx->types,array->element):NULL;
    if(!task||task->kind!=XR_XIR_TYPE_TASK)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Task aggregate requires Array<Task<T,E>>");
    if(xr_xir_type_span(&ctx->types,input.type))
        return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"Task.all and its kind need tasks of known types");
    XrXirType element=task->element,error=task->result;
    if(all&&element==XR_XIR_UNIT)
        return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"Task.all cannot collect tasks that give no value yet");
    return (!all||source_array_element_type(ctx,element,&element))&&source_task_type(ctx,node,element,error,result);
}
static bool source_task_query(const XrNativeMemberDeclaration *member) {
    return member->operation==XR_NATIVE_OPERATION_TASK_IS_MAIN || member->operation==XR_NATIVE_OPERATION_TASK_IS_CANCELLED;
}
static bool source_task_aggregate_begin(SourceContext *ctx,SourceNode *node,uint32_t native,
    SourceValue input,SourceValue *output) {
    bool all=native==XR_NATIVE_OPERATION_TASK_ALL_BEGIN;
    XrXirType result;
    if(!source_task_aggregate_type(ctx,node,input,all,&result))return false;
    uint32_t target=UINT32_MAX;
    for(uint32_t f=0;f<ctx->function_count;++f) {
        if(!(f%64u)&&!source_request_poll(ctx,node))return false;
        if(ctx->identities[f].native_callable==native&&ctx->identities[f].module==ctx->module&&
            ctx->functions[f].parameter_count==1&&ctx->functions[f].parameters[0]==input.type&&
            ctx->functions[f].result==result) {target=f;break;}
    }
    if(target==UINT32_MAX) {
        if(ctx->function_count>=ctx->function_capacity||ctx->function_count>=ctx->compile.limits.functions)
            return source_fail(ctx,node,XR_XIR_BUDGET,"native aggregate inventory exhausted");
        XrXirType *parameter=source_alloc(ctx,1,sizeof(*parameter));
        char spelling[96];
        snprintf(spelling,sizeof(spelling),"$task_aggregate_%u_%u",native,input.type);
        const char *name=source_owned_text(ctx,spelling);
        if(!parameter||!name)return false;
        *parameter=input.type;target=ctx->function_count++;
        ctx->functions[target]=(XrXirFunction){.name=name,.name_length=(uint32_t)strlen(name),
            .parameters=parameter,.parameter_count=1,.result=result,.error_type=XR_XIR_NEVER};
        ctx->identities[target]=(XrXirFunctionIdentity){.module=ctx->module,
            .promises=XR_XIR_FUNCTION_NO_SUSPEND,.native_callable=native};
        ctx->bodies[target].module=ctx->module;
    }
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_CALL,result,{0},{0},target,{0}},&input,1,output);
}
static bool source_task_aggregate_call(SourceContext *ctx,SourceNode *node,SourceValue *output) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_TASK);
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,source_member_access_form(ctx, call.callee).name);
    if(member && (member->operation==XR_NATIVE_OPERATION_TASK_YIELD ||
        member->operation==XR_NATIVE_OPERATION_TASK_CHECKPOINT)) {
        const bool checkpoint=member->operation==XR_NATIVE_OPERATION_TASK_CHECKPOINT;
        if(!member->is_public || !member->is_static || !member->is_method || member->parameter_count ||
            call.arg_count || call.type_arg_count)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,checkpoint ?
                "Task.checkpoint takes no arguments or type arguments" : "Task.yieldNow takes no arguments or type arguments");
        return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_TASK_YIELD,.type=XR_XIR_UNIT,.immediate=checkpoint},output);
    }
    if(member&&source_task_query(member)) {
        const bool cancelled=member->operation==XR_NATIVE_OPERATION_TASK_IS_CANCELLED;
        if(!member->is_public || !member->is_static || !member->is_method || member->parameter_count || call.arg_count ||
            call.type_arg_count)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,cancelled ?
                "Task.isCancelled takes no arguments or type arguments" : "Task.isMain takes no arguments or type arguments");
        return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_TASK_QUERY,.type=XR_XIR_BOOL,.immediate=cancelled},output);
    }
    if(member&&member->operation==XR_NATIVE_OPERATION_TASK_TIMEOUT)
        return source_task_timeout_call(ctx,node,member,output);
    if (!member || !member->is_public || !member->is_static || !member->is_method)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0380: only a static method can be called on a type");
    if ((member->operation!=XR_NATIVE_OPERATION_TASK_ALL&&member->operation!=XR_NATIVE_OPERATION_TASK_FIRST)||
        call.arg_count!=1||!call.arguments||call.type_arg_count||
        (call.arg_accesses&&call.arg_accesses[0]!=XR_CALL_ARG_PLAIN))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Task aggregate requires its governed static recipe");
    uint32_t id=member->operation==XR_NATIVE_OPERATION_TASK_ALL?
        XR_NATIVE_OPERATION_TASK_ALL_BEGIN:XR_NATIVE_OPERATION_TASK_FIRST_BEGIN;
    if(!source_native_admit(ctx,native))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Task aggregate canonical declaration is missing");
    SourceNode *argument=call.arguments[0];
    if(!argument||source_is(argument, XR_HIR_NODE_MOVE)||
        (source_is_name(argument)&&source_variable_form(ctx, argument).access_marker_span.line>0)||
        (source_is(argument, XR_HIR_NODE_THIS)&&source_this_expr_form(ctx, argument).access_marker_span.line>0))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Task aggregate takes an ordinary readonly Array argument");
    SourceValue input,task;
    return source_expression(ctx,call.arguments[0],(SourceExpectedType){0},&input)&&
        source_task_aggregate_begin(ctx,node,id,input,&task)&&
        source_task_await_value(ctx,node,task,output);
}
