/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_text_helper.inc.c - Module-local functions behind throwing text operations
 *
 * KEY CONCEPT:
 *   A builtin text operation that declares an error is an ordinary throwing
 *   function over existing operations, so its error travels like any other.
 */
/* One helper per module that takes Strings and throws. Its body is built by
 * the caller's function and is complete before the first call. */
typedef struct SourceTextHelper {
    uint32_t **producers;
    const char *name,*signature;
    uint32_t parameters;
    XrNativeOperation operation;
    XrXirType result,error;
    bool (*body)(SourceContext *,const struct SourceTextHelper *);
} SourceTextHelper;
static bool source_text_helper(SourceContext *ctx,SourceNode *node,const SourceTextHelper *helper,uint32_t *output) {
    uint32_t **producers=helper->producers,count=helper->parameters;
    XrXirType result=helper->result,error=helper->error;
    uint32_t module=ctx->module;
    if(module>=ctx->module_count || ctx->bodies[ctx->function].module!=module)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"text helper has no actual module owner");
    if(!*producers) {
        *producers=source_alloc(ctx,ctx->module_count,sizeof(**producers));
        if(!*producers)return false;
    }
    if((*producers)[module]) {
        uint32_t found=(*producers)[module]-1;
        if(found>=ctx->function_count || ctx->identities[found].module!=module ||
            ctx->functions[found].result!=result || ctx->functions[found].error_type!=error)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"text helper changed its owned signature");
        *output=found;return true;
    }
    uint32_t outer=ctx->function,index=ctx->function_count;
    if(index>=ctx->function_capacity || index>=ctx->compile.limits.functions)
        return source_fail(ctx,node,XR_XIR_BUDGET,"text helper function capacity exhausted");
    XrXirType *parameters=source_alloc(ctx,count,sizeof(*parameters));char *name=source_alloc(ctx,40,1);
    if(!parameters || !name)return false;
    for(uint32_t p=0;p<count;++p)parameters[p]=XR_XIR_STRING;
    if(source_format(ctx,name,40,helper->name,index)!=XR_DIAG_OK)
        return source_fail(ctx,node,XR_XIR_BUDGET,"text helper name exhausted");
    SourceName declaration={.name=name,.node=node};
    if(!source_query_declare(ctx,&declaration,XR_XIR_SOURCE_FUNCTION,0,source_query_range(ctx,node,NULL)) ||
        !source_query_syntax_role(ctx,declaration.declaration,XR_XIR_SOURCE_SYNTAX_NONE,0))return false;
    SourceFunction *body=&ctx->bodies[index];body->node=node;body->module=module;
    body->parameters=parameters;body->declaration=declaration.declaration;
    ctx->functions[index]=(XrXirFunction){.name=name,.name_length=(uint32_t)source_text_size(ctx,name),
        .parameters=parameters,.parameter_count=count,.result=result,.error_type=error};
    ctx->generics[index]=(XrXirGeneric){0};
    ctx->identities[index]=(XrXirFunctionIdentity){.module=module,.promises=XR_XIR_FUNCTION_NO_SUSPEND};
    ++ctx->function_count;
    bool returned=ctx->returned;SourceLoop *loop=ctx->loop;
    SourceName *locals=ctx->locals,*scope=ctx->scope;SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;
    SourceTypeScope type_scope=ctx->type_scope;uint32_t alternatives=ctx->flow_alternatives,debug_function=ctx->debug_function;
    XrXirSourceDebugPoint debug_point=ctx->debug_point;bool debug_entry=ctx->debug_entry,debug_jump=ctx->debug_jump_entry;
    SourceExpressionPlan *expression=ctx->active_expression,*argument=ctx->effect_argument;
    ctx->function=index;ctx->returned=false;ctx->loop=NULL;ctx->locals=ctx->scope=NULL;ctx->facts=NULL;ctx->epochs=NULL;
    ctx->type_scope=(SourceTypeScope){0};ctx->flow_alternatives=0;ctx->debug_function=index;
    ctx->debug_point=(XrXirSourceDebugPoint){0};ctx->debug_entry=ctx->debug_jump_entry=false;
    ctx->active_expression=ctx->effect_argument=NULL;
    bool ok=helper->body(ctx,helper);
    ctx->function=outer;ctx->returned=returned;ctx->loop=loop;ctx->locals=locals;ctx->scope=scope;
    ctx->facts=facts;ctx->epochs=epochs;ctx->type_scope=type_scope;ctx->flow_alternatives=alternatives;
    ctx->debug_function=debug_function;ctx->debug_point=debug_point;ctx->debug_entry=debug_entry;ctx->debug_jump_entry=debug_jump;
    ctx->active_expression=expression;ctx->effect_argument=argument;
    if(!ok)return false;
    XrXirSourceType *query_parameters=source_alloc(ctx,count,sizeof(*query_parameters));
    const char *signature=source_owned_text(ctx,helper->signature);
    if(!query_parameters || !signature)return false;
    for(uint32_t p=0;p<count;++p)query_parameters[p]=source_query_type(ctx,XR_XIR_STRING);
    XrXirSourceDeclaration *record=(XrXirSourceDeclaration *)&ctx->query.declarations[declaration.declaration-1];
    record->signature=signature;record->parameters=query_parameters;record->parameter_count=count;record->type=source_query_type(ctx,result);
    (*producers)[module]=index+1;*output=index;return true;
}
