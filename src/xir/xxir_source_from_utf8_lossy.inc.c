/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_from_utf8_lossy.inc.c - Lossy decoding through an ordinary static
 *
 * KEY CONCEPT:
 *   Lossy decoding never fails, so it is an ordinary call that returns one owned
 *   string. Replacement of invalid sequences belongs to the leaf, not here.
 */
static bool source_from_utf8_lossy_call(SourceContext *ctx,SourceNode *node,SourceValue *output) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    const XrNativeTypeDeclaration *owner=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    const XrNativeMemberDeclaration *native=xr_native_declaration_operation(owner,XR_NATIVE_OPERATION_STRING_FROM_UTF8_LOSSY);
    if (!native || !source_native_admit(ctx,owner) || call.arg_count!=1 || !call.arguments ||
        call.type_arg_count || call.default_arg_count ||
        (call.arg_accesses && call.arg_accesses[0]!=XR_CALL_ARG_PLAIN))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"lossy UTF-8 conversion requires its canonical static signature");
    XrXirType slice;
    if (!source_intern_type(ctx,(XrXirTypeNode){XR_XIR_TYPE_SLICE,XR_XIR_U8,NULL,0,XR_XIR_UNIT,0,0,{0}},&slice)) return false;
    SourceValue argument;
    if (!source_plan_expression(ctx,call.arguments[0],(SourceExpectedType){true,slice,false,false},&argument)) return false;
    if (argument.type!=slice) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"lossy UTF-8 conversion requires Slice<u8>");
    uint32_t target=UINT32_MAX;
    for (uint32_t f=0;f<ctx->function_count;++f)
        if (ctx->identities[f].native_callable==(uint32_t)native->operation && ctx->identities[f].module==ctx->module) {target=f;break;}
    if (target==UINT32_MAX) {
        if (ctx->function_count>=ctx->function_capacity) return source_fail(ctx,node,XR_XIR_BUDGET,"native callable inventory exhausted");
        XrXirType *parameters=source_alloc(ctx,1,sizeof(*parameters));
        const char *name=source_owned_text(ctx,native->name);
        if (!parameters || !name) return false;
        *parameters=slice;target=ctx->function_count++;
        ctx->functions[target]=(XrXirFunction){.name=name,.name_length=(uint32_t)strlen(name),
            .parameters=parameters,.parameter_count=1,.result=XR_XIR_STRING,.error_type=XR_XIR_NEVER};
        ctx->identities[target]=(XrXirFunctionIdentity){.module=ctx->module,
            .promises=XR_XIR_FUNCTION_NO_SUSPEND,.native_callable=(uint32_t)native->operation};
        ctx->bodies[target].module=ctx->module;
    }
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_CALL,XR_XIR_STRING,{0},{0},target,{0}},&argument,1,output) &&
        source_string_static_reference(ctx,call.callee,native,&slice,1);
}
