/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
static bool source_net_resolve_declare(SourceContext *ctx) {
    uint32_t saved_module=ctx->module,saved_function=ctx->function;
    for(uint32_t m=0;m<ctx->module_count;++m) {
        if(!source_request_poll(ctx,NULL))return false;
        const XrModuleSpec *spec=ctx->graph->specs+m;
        if(spec->authority.kind!=XR_MODULE_IDENTITY_STDLIB || !spec->authority.namespace_id ||
            !source_text_same(ctx,NULL,spec->authority.namespace_id,"net") || !spec->logical_path ||
            !source_text_same(ctx,NULL,spec->logical_path,"net/net.xr") || source_owned_checked(spec))continue;
        ctx->module=m;
        const XrNativeCallableDeclaration *native=xr_native_callable_by_id(XR_NATIVE_CALLABLE_NET_RESOLVE_ALL);
        if(!native || !native->member)return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"net resolver declaration is missing");
        if(find_name(ctx,ctx->names[m],native->member->name))continue;
        if(ctx->function_count>=ctx->function_capacity)
            return source_fail(ctx,NULL,XR_XIR_BUDGET,"net native callable inventory exhausted");
        const char *name=source_owned_text(ctx,native->member->name);
        const char *signature=source_owned_text(ctx,native->member->signature);
        XrXirType *parameter=source_alloc(ctx,1,sizeof(*parameter));
        XrXirType result=XR_XIR_UNIT;
        if(!name || !signature || !parameter || !source_intern_type(ctx,
            (XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_STRING},&result))return false;
        *parameter=XR_XIR_STRING;
        SourceName *symbol=add_module_name(ctx,m,name,NULL);if(!symbol)return false;
        uint32_t index=ctx->function_count++;
        symbol->kind=SOURCE_FUNCTION;symbol->index=index;symbol->module=m;
        ctx->functions[index]=(XrXirFunction){.name=name,.name_length=(uint32_t)strlen(name),
            .parameters=parameter,.parameter_count=1,.result=result,.error_type=XR_XIR_NEVER};
        ctx->identities[index]=(XrXirFunctionIdentity){.module=m,.native_callable=XR_NATIVE_CALLABLE_NET_RESOLVE_ALL};
        ctx->bodies[index].module=m;ctx->bodies[index].parameters=parameter;
        if(!source_query_declare(ctx,symbol,XR_XIR_SOURCE_FUNCTION,0,(XrXirSourceRange){m,0,0,0,0}))return false;
        ((XrXirSourceDeclaration *)ctx->query.declarations)[symbol->declaration-1].signature=signature;
        ctx->bodies[index].declaration=symbol->declaration;ctx->function=index;
        if(!source_query_parameters(ctx,symbol->declaration))return false;
    }
    ctx->module=saved_module;ctx->function=saved_function;return true;
}
