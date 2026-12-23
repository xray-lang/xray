/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_native_read_arguments.inc.c - Ordinary native READ call arguments
 *
 * KEY CONCEPT: Governed recipes consume the same authentic ordered call plans.
 */
typedef struct SourceNativeReadInput {
    const XrXirType *parameters;
    uint32_t minimum,maximum,native_owner;
    SourceValue *values;
    uint32_t *supplied;
    bool *present;
    const char *diagnostic;
    SourceCallDisplayBinding *display;
} SourceNativeReadInput;
static bool source_native_read_declaration(SourceContext *ctx,SourceNode *node,uint32_t identity,SourceCallPlan *plan) {
    if(!identity)return true;
    SourceNode *callee=source_call_expr_form(ctx, node).callee;
    const XrNativeTypeDeclaration *owner=xr_native_declaration_by_id(identity);
    const XrNativeMemberDeclaration *member=callee&&source_form(ctx, callee)==AST_MEMBER_ACCESS?
        source_native_member(ctx,owner,source_member_access_form(ctx, callee).name):NULL;
    if(!member)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"native READ call has no actual declaration");
    plan->declaration.native_owner=identity;plan->declaration.native_member=member;return true;
}
static bool source_native_read_arguments(SourceContext *ctx,SourceNode *node,const SourceNativeReadInput *input) {
    if(!input)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"native READ input is missing");
    const XrXirType *parameters=input->parameters;uint32_t minimum=input->minimum,maximum=input->maximum;
    SourceValue *values=input->values;uint32_t *supplied=input->supplied;const char *diagnostic=input->diagnostic;
    if (!node || source_form(ctx, node)!=AST_CALL_EXPR || minimum>maximum ||
        (maximum && (!parameters || !values)) || !supplied)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"native READ parameter vector is inconsistent");
    SourceCallSyntax syntax;
    if (!source_call_syntax(ctx,node,&syntax)) return false;
    if (syntax.type_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,diagnostic);
    /* Native parameter types are already instantiated in the caller's pool.
     * Their shared READ plan preserves those binders without applying a
     * declaration callee's type substitution. */
    SourceCallPlan plan={.family=SOURCE_CALL_NATIVE,.prefix={0},.substitution={0},.function_parameters=parameters,.requirement_parameters=NULL,.result=XR_XIR_UNIT,
        .expected_result={0},.values=values,.parameter_offset=0,.value_offset=0,.parameter_kinds=NULL,.argument_contexts=NULL};
    if(!source_native_read_declaration(ctx,node,input->native_owner,&plan))return false;
    if (!source_call_expand(ctx,node,&syntax,&plan,maximum)) return false;
    if ((uint32_t)syntax.arg_count<minimum || (uint32_t)syntax.arg_count>maximum)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,diagnostic);
    if (!source_call_plan_arguments(ctx,node,&plan,&syntax,NULL)) return false;
    for(uint32_t p=0;p<maximum;++p) {
        bool present=plan.named_arguments?plan.binding.formal_arguments[p]!=UINT32_MAX:p<(uint32_t)syntax.arg_count;
        if(input->present)input->present[p]=present;
        if(!present)continue;
        XrXirTypedCallUseInput final={.kind=XR_XIR_TYPED_CALL_FINAL,.formal=p,.argument=source_call_final_argument(&plan,p),
            .check_type=true,.expected=parameters[p]};
        if(!source_hir_call_use(ctx,node,&plan,final,&values[p],NULL))return false;
    }
    if(!source_call_display_complete(ctx,node,&plan)||!source_hir_call_native_finish(ctx,&plan))return false;
    if(input->display)*input->display=(SourceCallDisplayBinding){plan.display_argument_formals,
        plan.display_argument_count,plan.display_argument_binding_known};
    *supplied=(uint32_t)syntax.arg_count;
    return true;
}
static bool source_native_read_signature(SourceContext *ctx,SourceNode *node,XrXirType owner,
    const XrNativeMemberDeclaration *member,const XrXirType *types,uint32_t count,XrXirType result,
    const SourceCallDisplayBinding *display) {
    if(!ctx->call_observations)return true;
    if(!ctx->calls.count||member->parameter_count!=count)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"native READ call display has no actual declaration");
    uint32_t selected=ctx->calls.count-1;
    const XrXirSourceCall *call=&ctx->calls.items[selected];
    if(call->reference>=ctx->query.reference_count)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"native READ call display reference is missing");
    uint32_t target=ctx->query.references[call->reference].target;
    if(!target||target>ctx->query.declaration_count||ctx->query.declarations[target-1].native_identity!=member->id)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"native READ call display identity diverged");
    XrXirSourceType *parameters=count?source_alloc(ctx,count,sizeof(*parameters)):NULL;
    uint32_t *flags=count?source_alloc(ctx,count,sizeof(*flags)):NULL;
    const char **names=count?source_alloc(ctx,count,sizeof(*names)):NULL;
    uint32_t *modes=count?source_alloc(ctx,count,sizeof(*modes)):NULL;
    if(count&&(!parameters||!flags||!names||!modes))return false;
    for(uint32_t p=0;p<count;++p) {
        if(!source_request_poll(ctx,node))return false;
        parameters[p]=source_query_type(ctx,types[p]);
        flags[p]=(member->parameters[p].optional?XR_XIR_SOURCE_CALL_OPTIONAL:0)|
            (member->parameters[p].variadic?XR_XIR_SOURCE_CALL_VARIADIC:0);
        names[p]=source_owned_text(ctx,member->parameters[p].name);if(!names[p])return false;
        modes[p]=XR_PARAM_READ;
    }
    XrXirSourceDeclaration *declaration=(XrXirSourceDeclaration *)&ctx->query.declarations[target-1];
    declaration->parameter_names=names;declaration->parameter_modes=modes;
    XrXirSourceCall *observed=(XrXirSourceCall *)&ctx->calls.items[selected];
    observed->signature=(XrXirSourceCallSignature){.parameters=parameters,.parameter_count=count,
        .result=source_query_type(ctx,result),.known=true,.owner_type=source_query_type(ctx,owner),.parameter_flags=flags};
    observed->argument_formals=display->argument_formals;observed->argument_count=display->argument_count;
    observed->argument_binding_known=display->argument_binding_known;return true;
}
typedef struct SourceNativeVariadicReadInput {
    XrXirType parameter;
    uint32_t native_owner;
    SourceValue **values;
    uint32_t *supplied;
    const char *diagnostic;
} SourceNativeVariadicReadInput;
static bool source_native_variadic_read_arguments(SourceContext *ctx,SourceNode *node,const SourceNativeVariadicReadInput *input) {
    if(!input)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"native variadic READ input is missing");
    XrXirType parameter=input->parameter;SourceValue **values=input->values;
    uint32_t *supplied=input->supplied;const char *diagnostic=input->diagnostic;
    if (!values || !supplied)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"native variadic READ parameter is inconsistent");
    SourceCallSyntax syntax;
    if (!source_call_syntax(ctx,node,&syntax)) return false;
    if (syntax.type_arg_count) return source_fail(ctx,node,XR_XIR_BAD_TYPE,diagnostic);
    SourceCallPlan plan={.family=SOURCE_CALL_VARIADIC_READ,.prefix={0},.substitution={0},.function_parameters=&parameter,.requirement_parameters=NULL,.result=XR_XIR_UNIT,
        .expected_result={0},.values=NULL,.parameter_offset=0,.value_offset=0,.parameter_kinds=NULL,.argument_contexts=NULL};
    if(!source_native_read_declaration(ctx,node,input->native_owner,&plan))return false;
    if (!source_call_expand(ctx,node,&syntax,&plan,65536)) return false;
    uint32_t count=(uint32_t)syntax.arg_count;
    plan.values=count ? source_recipe_storage(ctx,count,sizeof(*plan.values)) : NULL;
    if (count && !plan.values) return false;
    if (!source_call_plan_arguments(ctx,node,&plan,&syntax,NULL)) return false;
    if(!source_hir_call_commit(ctx,node,&plan,plan.values,count,count)||!source_hir_call_native_finish(ctx,&plan))return false;
    *values=plan.values;*supplied=count;
    return true;
}
