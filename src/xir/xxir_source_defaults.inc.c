/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Default declarations are received once; Source installs the scheduled IDs. */
#include "../types/xty_native_opaque.h"
static bool source_hir_nominal_declarations(SourceContext *ctx) {
    XrXirTypedNominalImport *imports=ctx->nominals.count?source_alloc(ctx,ctx->nominals.count,sizeof(*imports)):NULL;
    if(ctx->nominals.count&&!imports)return false;
    if(!source_hir_nominal_imports(ctx,imports,ctx->nominals.count))return false;
    for(uint32_t d=0;d<ctx->nominals.count;++d) {
        SourceName *symbol=ctx->nominal_sources[d];if(!source_request_poll(ctx,symbol->node))return false;
        XrXirTypedNominalDeclarationInput input={.types=&ctx->types,.declaration=d,.module=symbol->module,.source_declaration=symbol->declaration};
        if(symbol->checked_library) {
            if(!imports[d].construction)return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"library nominal construction owner is missing");
            input.imported=&imports[d];
        } else if(symbol->node&&(source_item(ctx, symbol->node) == XR_HIR_DEF_STRUCT||source_item(ctx, symbol->node) == XR_HIR_DEF_CLASS)) {
            SourceClassDeclForm source = source_class_decl_form(ctx, symbol->node);
            uint32_t count=ctx->nominals.declarations[d].field_count;
            uint32_t *initializers=count?source_alloc(ctx,count,sizeof(*initializers)):NULL;if(count&&!initializers)return false;
            uint32_t parent=ctx->nominals.declarations[d].parent;
            uint32_t prefix=parent?ctx->nominals.declarations[parent-1].field_count:0;
            for(uint32_t own=0;own<(uint32_t)source.field_count;++own) {
                uint32_t f=prefix+own;
                if(!source_request_poll(ctx,source.fields[own]))return false;
                if(source_field_decl_form(ctx, source.fields[own]).initializer)initializers[f]=ctx->nominal_members[d][f];
            }
            input.field_initializers=initializers;
            for(int m=0;m<source.method_count;++m) {
                if(!source_request_poll(ctx,source.methods[m]))return false;
                if(source_is_method(ctx, source.methods[m])&&source_method_decl_form(ctx, source.methods[m]).is_constructor)input.explicit_initializer=true;
            }
        }
        const char *reason=NULL;XrXirStatus status=xr_xir_typed_body_nominal_declare(ctx->typed_body,&input,ctx->request,&reason);
        if(!source_hir_nominal_status(ctx,symbol->node,status,reason))return false;
    }
    return true;
}
static bool source_struct_defaultability(SourceContext *ctx) {
    if (!source_hir_nominal_declarations(ctx))
        return false;
    uint32_t added = 0, failed = UINT32_MAX;
    XrXirStatus status=xr_xir_typed_body_nominal_schedule(ctx->typed_body,ctx->function_count,ctx->compile.limits.functions,ctx->request,&added,&failed);
    if(status!=XR_XIR_OK)return source_fail(ctx,failed<ctx->nominals.count?ctx->nominal_sources[failed]->node:NULL,status,
        status==XR_XIR_BUDGET?"default constructor function budget exhausted":"default declaration receiving failed");
    ctx->function_count+=added;ctx->first_closure+=added;ctx->next_closure+=added;return true;
}
static bool source_struct_constructors(SourceContext *ctx,uint32_t *next) {
    for(uint32_t d=0;d<ctx->nominals.count;++d) {
        SourceName *symbol=ctx->nominal_sources[d];
        /* An opaque host-owned nominal has no source declaration and no
         * constructor: the native query that produced it owns the body. */
        if(symbol->checked_library || xir_native_opaque_storage(ctx->nominals.declarations[d].native.native_id))continue;
        if(!source_request_poll(ctx,symbol->node))return false;
        XrXirTypedNominalDefaults defaults=source_hir_nominal_defaults(ctx,d);if(ctx->diagnostic.status!=XR_XIR_OK)return false;
        if(!defaults.available)continue;
        if(*next>=ctx->first_closure)return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"default constructor function inventory mismatch");
        uint32_t index=(*next)++;
        ctx->functions[index]=(XrXirFunction){"$default",8,NULL,0,symbol->type,NULL,0,NULL,0,NULL,0,XR_XIR_UNIT,0,NULL,0,NULL};
        ctx->bodies[index].infer_errors=ctx->bodies[index].infer_initializer=true;
        ctx->bodies[index].node=symbol->node;ctx->bodies[index].module=symbol->module;ctx->bodies[index].declaration=symbol->declaration;
        if(!source_nominal_function_scope(ctx,index,symbol))return false;
        ctx->identities[index]=(XrXirFunctionIdentity){.module=symbol->module,.exported=ctx->nominals.declarations[d].exported,.nominal_owner=d+1,
            .promises=ctx->nominals.declarations[d].kind==XR_XIR_NOMINAL_CLASS?XR_XIR_FUNCTION_NO_SUSPEND:0,.method_kind=XR_XIR_CONSTRUCTOR};
        if(!source_hir_nominal_bind(ctx,symbol->node,d,index,XR_XIR_TYPED_NOMINAL_IMPLICIT,UINT32_MAX))return false;
    }
    return true;
}
/* A tuple and a fixed array start with the default of each part. */
static bool source_default_parts(SourceContext *ctx,SourceNode *node,XrXirType type,SourceValue *value) {
    const XrXirTypeNode shape=*xr_xir_type_node(&ctx->types,type);
    if(shape.kind==XR_XIR_TYPE_FIXED_ARRAY) {
        SourceValue fill={0};
        return source_default_value(ctx,node,shape.element,&fill)&&source_fixed_array_fill(ctx,type,fill,value);
    }
    SourceValue *fields=shape.parameter_count?source_alloc(ctx,shape.parameter_count,sizeof(*fields)):NULL;
    if(shape.parameter_count&&!fields)return false;
    for(uint32_t f=0;f<shape.parameter_count;++f)
        if(!source_default_value(ctx,node,shape.parameters[f].type,&fields[f]))return false;
    return source_tuple_construct(ctx,node,type,fields,shape.parameter_count,NULL,value);
}
static bool source_default_value(SourceContext *ctx,SourceNode *node,XrXirType type,SourceValue *value) {
    if (ctx->diagnostic.status != XR_XIR_OK)
        return false;
    XrXirTypedNominalShape shape = {0};
    XrXirTypedBodyScope scope = {0};
    if(type==XR_XIR_STRING)return source_string_literal(ctx,node,"",0,value);
    const XrXirTypeNode *found=xr_xir_type_node(&ctx->types,type);
    const uint32_t kind=found?found->kind:0;
    if(kind==XR_XIR_TYPE_TUPLE||kind==XR_XIR_TYPE_FIXED_ARRAY)return source_default_parts(ctx,node,type,value);
    if(kind==XR_XIR_TYPE_ARRAY||kind==XR_XIR_TYPE_MAP||kind==XR_XIR_TYPE_SET)
        return source_recipe_group(ctx,(XrXirInstruction){.op=kind==XR_XIR_TYPE_ARRAY?XR_XIR_ARRAY_NEW:
            kind==XR_XIR_TYPE_MAP?XR_XIR_MAP_NEW:XR_XIR_SET_NEW,.type=type},NULL,0,value);
    if(found&&found->kind==XR_XIR_TYPE_NOMINAL&&!source_hir_nominal_shape(ctx,node,type,&shape,NULL))return false;
    if(!source_hir_current_scope(ctx,&scope))return false;
    XrXirTypedNominalPool pool=source_hir_nominal_pool(ctx);XrXirTypedNominalAction action;const char *reason=NULL;
    XrXirTypedNominalUseInput input={.pool=&pool,.shape=shape,.scope=scope,.origin=source_hir_origin(ctx,node,0),.type=type};
    XrXirStatus status=xr_xir_typed_body_nominal_default(ctx->typed_body,&input,ctx->request,&action,&reason);
    return source_hir_nominal_status(ctx,node,status,reason)&&source_hir_nominal_emit(ctx,node,&action,value);
}
static bool source_class_stage_wrapper(SourceContext *ctx);
static bool source_class_implicit_derived(SourceContext *,SourceName *,uint32_t);
static bool source_struct_constructor_body(SourceContext *ctx) {
    if(ctx->bodies[ctx->function].constructor_stage)return source_class_stage_wrapper(ctx);
    uint32_t d=ctx->identities[ctx->function].nominal_owner-1;SourceName *symbol=ctx->nominal_sources[d];
    uint32_t parent=ctx->nominals.declarations[d].parent;
    if(parent)return source_class_implicit_derived(ctx,symbol,parent);
    SourceClassDeclForm source = source_class_decl_form(ctx, symbol->node);
    XrXirTypedNominalShape shape={0};XrXirTypedNominalInfo info={0};
    if(!source_hir_nominal_shape(ctx,symbol->node,symbol->type,&shape,&info))return false;
    SourceValue *fields=info.count?source_alloc(ctx,info.count,sizeof(*fields)):NULL;if(info.count&&!fields)return false;
    XrXirTypedNominalDefaults defaults=source_hir_nominal_defaults(ctx,d);if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    for(uint32_t f=0;f<info.count;++f) {
        SourceNode *field=source.fields[f];if(!source_request_poll(ctx,field))return false;
        if(defaults.fields[f]) {
            if(!source_hir_nominal_helper(ctx,field,symbol->type,f,&fields[f],NULL))return false;
        } else {
            XrXirTypedNominalField received={0};
            if(!source_hir_nominal_field(ctx,field,shape,f,&received)||!source_default_value(ctx,field,received.type,&fields[f]))return false;
        }
    }
    SourceValue value;
    if(ctx->identities[ctx->function].method_kind==XR_XIR_CONSTRUCTOR_FIELDS) {
        if(!source_tuple_construct(ctx,symbol->node,ctx->functions[ctx->function].result,
            fields,info.count,NULL,&value))return false;
    } else if(!source_hir_nominal_construct(ctx,symbol->node,
        &(SourceNominalEmission){symbol->type,0,fields,info.count},&value))return false;
    if(!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RETURN,XR_XIR_UNIT,{value.id,0},{0},0,{0}},NULL))return false;
    ctx->returned=true;return true;
}
