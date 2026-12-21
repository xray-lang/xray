/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_os.inc.c - Owned host-query declarations in the standard os module
 *
 * KEY CONCEPT:
 *   Source lexical declarations win; only the real standard module receives
 *   the governed host-query leaves.
 */
#include "xxir_os_native.h"
static bool source_os_module(SourceContext *ctx,uint32_t module) {
    const XrModuleSpec *spec=&ctx->graph->specs[module];
    return spec->authority.kind==XR_MODULE_IDENTITY_STDLIB && spec->authority.namespace_id &&
        source_text_same(ctx,NULL,spec->authority.namespace_id,"os") && spec->logical_path &&
        source_text_same(ctx,NULL,spec->logical_path,"os/os.xr");
}
/* Interns the exact type TERM declares. */
static bool source_os_type(SourceContext *ctx,XrNativeTypeTerm term,XrXirType *type) {
    XrXirType element=XR_XIR_UNIT;
    bool array=false,nullable=false;
    switch(term) {
    case XR_NATIVE_TERM_UNIT:break;
    case XR_NATIVE_TERM_BOOL:element=XR_XIR_BOOL;break;
    case XR_NATIVE_TERM_I64:element=XR_XIR_I64;break;
    case XR_NATIVE_TERM_F64:element=XR_XIR_F64;break;
    case XR_NATIVE_TERM_STRING:element=XR_XIR_STRING;break;
    case XR_NATIVE_TERM_ARRAY_U8:element=XR_XIR_U8;array=true;break;
    case XR_NATIVE_TERM_ARRAY_STRING:element=XR_XIR_STRING;array=true;break;
    case XR_NATIVE_TERM_NULLABLE_I64:element=XR_XIR_I64;nullable=true;break;
    case XR_NATIVE_TERM_NULLABLE_STRING:element=XR_XIR_STRING;nullable=true;break;
    case XR_NATIVE_TERM_NULLABLE_ARRAY_U8:element=XR_XIR_U8;array=nullable=true;break;
    case XR_NATIVE_TERM_NULLABLE_ARRAY_F64:element=XR_XIR_F64;array=nullable=true;break;
    case XR_NATIVE_TERM_NULLABLE_ARRAY_STRING:element=XR_XIR_STRING;array=nullable=true;break;
    case XR_NATIVE_TERM_NULLABLE_I64_PAIR: {
        XrXirCallableParameter *pair=source_alloc(ctx,2,sizeof(*pair));
        if(!pair)return false;
        pair[0]=pair[1]=(XrXirCallableParameter){.type=XR_XIR_I64};
        if(!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_TUPLE,.parameters=pair,.parameter_count=2},&element))
            return false;
        nullable=true;break;
    }
    default:return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"os callable requires its governed exact types");
    }
    if(array && !source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=element},&element))return false;
    if(nullable && !source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_NULLABLE,.element=element},&element))return false;
    *type=element;return true;
}
static bool source_os_declare(SourceContext *ctx) {
    uint32_t saved_module=ctx->module,saved_function=ctx->function;
    for(uint32_t m=0;m<ctx->module_count;++m) {
        if(!source_request_poll(ctx,NULL))return false;
        if(!source_os_module(ctx,m) || source_owned_checked(&ctx->graph->specs[m]))continue;
        ctx->module=m;
        for(uint32_t item=0;item<XIR_OS_NATIVES;++item) {
            uint32_t id=xir_os_contracts[item].id;
            const XrNativeCallableDeclaration *native=xr_native_callable_by_id(id);
            if(!native || !native->member || !native->member->name)
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"os callable declaration is missing");
            if(find_name(ctx,ctx->names[m],native->member->name))continue;
            if(ctx->function_count>=ctx->function_capacity)
                return source_fail(ctx,NULL,XR_XIR_BUDGET,"os native callable inventory exhausted");
            const char *name=source_owned_text(ctx,native->member->name);
            const char *signature=source_owned_text(ctx,native->member->signature);
            const XrNativeMemberDeclaration *member=native->member;
            uint32_t count=member->parameter_count;
            XrXirType *parameters=count?source_alloc(ctx,count,sizeof(*parameters)):NULL,result=XR_XIR_UNIT;
            if(!name || !signature || (count && !parameters))return false;
            for(uint32_t p=0;p<count;++p)
                if(!source_os_type(ctx,member->parameters[p].type,parameters+p))return false;
            if(!source_os_type(ctx,member->result,&result))return false;
            if(!xir_os_native_signature(id,&ctx->types,parameters,count,result,XR_XIR_NEVER))
                return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"os callable differs from its governed signature");
            SourceName *symbol=add_module_name(ctx,m,name,NULL);if(!symbol)return false;
            uint32_t index=ctx->function_count++;
            symbol->kind=SOURCE_FUNCTION;symbol->index=index;symbol->module=m;
            ctx->functions[index]=(XrXirFunction){.name=name,.name_length=(uint32_t)strlen(name),
                .parameters=parameters,.parameter_count=count,.result=result,.error_type=XR_XIR_NEVER};
            ctx->identities[index]=(XrXirFunctionIdentity){.module=m,
                .promises=xir_os_native_suspends(id)?0:XR_XIR_FUNCTION_NO_SUSPEND,.native_callable=id};
            ctx->bodies[index].module=m;ctx->bodies[index].parameters=parameters;
            if(!source_query_declare(ctx,symbol,XR_XIR_SOURCE_FUNCTION,0,(XrXirSourceRange){m,0,0,0,0}))return false;
            ((XrXirSourceDeclaration *)ctx->query.declarations)[symbol->declaration-1].signature=signature;
            ctx->bodies[index].declaration=symbol->declaration;ctx->function=index;
            if(!source_query_parameters(ctx,symbol->declaration))return false;
        }
    }
    ctx->module=saved_module;ctx->function=saved_function;return true;
}
