/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_interface_value.inc.c - Closed class witnesses in inferred arrays
 *
 * KEY CONCEPT:
 *   A private sum holds exactly one class reference. Its tag selects a verified
 *   binding of the interface requirement, never a second method-name lookup.
 */
static bool source_interface_view_declare(SourceContext *ctx,AstNode *node,SourceInterfaceValue *view) {
    uint32_t d=ctx->nominals.count,count=view->count;
    if(d>=ctx->nominal_capacity || d-ctx->interface_value_first>=ctx->interfaces.count)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"interface view has no reserved declaration");
    SourceName *owner=source_alloc(ctx,1,sizeof(*owner));
    XrXirNominalField *fields=source_alloc(ctx,count,sizeof(*fields));
    XrXirNominalVariant *variants=source_alloc(ctx,count,sizeof(*variants));
    XrXirType *types=source_alloc(ctx,count,sizeof(*types));
    if(!owner || !fields || !variants || !types)return false;
    const XrXirInterfaceDeclaration requirement=ctx->interfaces.declarations[view->requirement];
    for(uint32_t v=0;v<count;++v) {
        if(!source_request_poll(ctx,node))return false;
        uint32_t actual=ctx->implementations.records[view->implementations[v]].nominal_declaration;
        types[v]=ctx->nominal_sources[actual]->type;
        fields[v]=(XrXirNominalField){{"value",5},types[v],0};
        variants[v]=(XrXirNominalVariant){ctx->nominals.declarations[actual].name,v,1};
    }
    /* The original interface owns the query identity. No name or enum
     * intrinsics are added to the language namespace for the physical view. */
    *owner=(SourceName){.kind=SOURCE_NOMINAL,.index=d,.module=ctx->module,
        .hidden=true,.name=ctx->interface_sources[view->requirement]->name};
    ((XrXirNominalDeclaration *)ctx->nominals.declarations)[d]=(XrXirNominalDeclaration){
        .kind=XR_XIR_NOMINAL_ENUM,.name=requirement.name,.module=requirement.module,
        .fields=fields,.field_count=count,.variants=variants,.variant_count=count};
    ctx->nominal_sources[d]=owner;
    ++ctx->nominals.count;
    XrXirTypeNode physical={.kind=XR_XIR_TYPE_NOMINAL,
        .nominal={.declaration=d,.fields=types,.field_count=count}};
    if(!source_intern_type(ctx,physical,&owner->type))return false;
    XrHirNominalDeclarationInput input={.types=&ctx->types,.declaration=d,.module=ctx->module,
        .source_declaration=ctx->interface_sources[view->requirement]->declaration};
    const char *reason=NULL;
    XrXirStatus status=xr_hir_body_nominal_declare(ctx->typed_body,&input,ctx->request,&reason);
    if(!source_hir_nominal_status(ctx,node,status,reason))return false;
    view->type=owner->type;
    return true;
}
static bool source_interface_array(SourceContext *ctx,AstNode *node,const XrHirArrayInterface *shared,
    SourceValue *elements,XrHirCollectionEntry *entries) {
    uint32_t count=(uint32_t)node->as.array_literal.count,requirement=shared->declaration-1;
    if(!ctx->implementations_ready || ctx->linkage_kind!=XR_XIR_PROGRAM ||
        ctx->interface_sources[requirement]->module!=ctx->module ||
        ctx->interfaces.declarations[requirement].parent_count)
        return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"interface array requires a closed local interface");
    if(!ctx->interface_values) {
        ctx->interface_values=source_alloc(ctx,ctx->interfaces.count,sizeof(*ctx->interface_values));
        if(!ctx->interface_values)return false;
        ctx->interface_value_first=ctx->nominals.count;
    }
    for(uint32_t i=0;i<count;++i) {
        if(!source_request_poll(ctx,node))return false;
        uint32_t d=xr_xir_type_node(&ctx->types,elements[i].type)->nominal.declaration;
        if(d>=ctx->interface_value_first || ctx->nominal_sources[d]->module!=ctx->module ||
            ctx->nominal_sources[d]->type!=elements[i].type)
            return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"interface array requires closed local classes");
    }
    uint32_t used=ctx->nominals.count-ctx->interface_value_first,at=0;
    while(at<used && ctx->interface_values[at].requirement!=requirement)++at;
    if(at>=ctx->interfaces.count)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"interface view inventory changed");
    SourceInterfaceValue *view=&ctx->interface_values[at];
    if(at==used) {
        view->requirement=requirement;
        view->count=shared->count;
        view->implementations=source_alloc(ctx,view->count,sizeof(*view->implementations));
        if(!view->implementations || !source_copy_bytes(ctx,node,view->implementations,shared->implementations,
            view->count*sizeof(*view->implementations)) || !source_interface_view_declare(ctx,node,view))return false;
    } else {
        int order=0;
        if(view->count==shared->count) {
            XrXirStatus status=xir_receive_compare(ctx->request,view->implementations,shared->implementations,
                view->count*sizeof(*view->implementations),&order);
            if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"interface witness comparison failed");
        }
        if(view->count!=shared->count || order)
            return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"interface arrays require the same closed witness set");
    }
    for(uint32_t i=0;i<count;++i) {
        if(!source_request_poll(ctx,node))return false;
        SourceNominalEmission emission={view->type,shared->ordinals[i],&elements[i],1};
        if(!source_hir_nominal_construct(ctx,node->as.array_literal.elements[i],&emission,&elements[i]))return false;
        entries[i].value=view->type;
    }
    return true;
}
static bool source_interface_invoke(SourceContext *ctx,AstNode *node,const XrHirInterfaceCall *call,
    uint32_t implementation,SourceValue actual,SourceValue *out) {
    XrXirDeclarations declarations;
    XrXirModule module=source_module_view(ctx,&declarations);
    uint32_t target=0;
    XrXirStatus status=xr_hir_interface_target(&module,call,implementation,actual.type,ctx->request,&target);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"interface method lost its checked witness");
    SourceDirectRequest direct={.function=target,.receiver=&actual};
    SourceDirectArguments prepared={0};
    if(!source_direct_arguments(ctx,node,&direct,&prepared))return false;
    return source_hir_call_group(ctx,prepared.signature,(XrXirInstruction){.op=XR_XIR_CALL,
        .type=prepared.result,.immediate=target},prepared.values,out);
}
static bool source_interface_call(SourceContext *ctx,AstNode *node,SourceValue receiver,
    const SourceInterfaceValue *view,SourceValue *value) {
    AstNode *callee=node->as.call_expr.callee;
    const char *name=callee->as.member_access.name;
    size_t length=source_text_size(ctx,name);
    if(length>UINT32_MAX)return source_fail(ctx,node,XR_XIR_BUDGET,"interface method name exceeds its limit");
    XrHirInterfaceCall call={0};
    XrXirStatus status=xr_hir_interface_call(&ctx->types,view->requirement,
        (XrXirLiteral){name,(uint32_t)length},ctx->request,&call);
    if(status==XR_XIR_BAD_TYPE)return source_fail(ctx,callee,status,"interface does not declare this method");
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"interface dispatch requires a zero-argument read method");
    if(node->as.call_expr.arg_count || node->as.call_expr.type_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"interface method takes no arguments");
    XrXirType result=call.result;
    if(!source_query_target_token_reference(ctx,callee,
        ctx->interface_member_declarations[view->requirement][call.member],XR_XIR_SOURCE_CALL))return false;
    SourceValue *inputs=source_recipe_storage(ctx,view->count*2,sizeof(*inputs));
    uint32_t *jumps=source_recipe_storage(ctx,view->count,sizeof(*jumps));
    if(!inputs || !jumps)return false;
    SourceFunction *body=&ctx->bodies[ctx->function];
    if(!body->block_count && !begin_block(ctx))return false;
    for(uint32_t v=0;v<view->count;++v) {
        SourceMatchFailure *failure=NULL;
        if(v+1<view->count && !source_match_variant_test(ctx,v,receiver,&failure))return false;
        SourceValue actual,out;
        if(!source_hir_nominal_get(ctx,node,receiver,0,v,&actual) ||
            !source_interface_invoke(ctx,node,&call,view->implementations[v],actual,&out))return false;
        if(out.type!=result)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"interface witness result changed");
        inputs[2*v]=(SourceValue){.id=body->current_block.identity,.type=XR_XIR_UNIT};
        inputs[2*v+1]=out;
        jumps[v]=body->count;
        if(!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_JUMP},NULL))return false;
        if(failure) {
            body->recipes[failure->instruction].instruction.targets[failure->target]=body->block_count;
            if(!begin_block(ctx))return false;
        }
    }
    uint32_t join=body->block_count;
    if(!begin_block(ctx))return false;
    for(uint32_t v=0;v<view->count;++v)body->recipes[jumps[v]].instruction.targets[0]=join;
    if(result==XR_XIR_UNIT){*value=(SourceValue){.type=XR_XIR_UNIT};return true;}
    return source_recipe_group(ctx,(XrXirInstruction){.op=XR_XIR_PHI,.type=result},inputs,2*view->count,value);
}
