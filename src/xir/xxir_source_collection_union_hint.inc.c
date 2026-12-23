/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Union repairs use the same finite type admission as explicit annotations. */
#include "xxir_source_collection_scope_hint.inc.c"
typedef struct SourceCollectionUnionHint {
    XrXirDataUnion members;
    XrXirType key;
    bool present;
} SourceCollectionUnionHint;
static bool source_collection_key_spelling_available(SourceContext *ctx,SourceNode *site,XrXirType type,uint32_t depth) {
    if(!source_request_poll(ctx,site))return false;
    if(depth>=128)return source_fail(ctx,site,XR_XIR_BUDGET,"collection key spelling depth exhausted");
    if(source_scalar_type_name(type))return true;
    uint32_t id=(uint32_t)type;
    if(id>=XR_XIR_TYPE_PARAMETER_BASE && id<XR_XIR_TYPE_PARAMETER_LIMIT) {
        int count=0;source_type_parameters(ctx,&count);
        return id-XR_XIR_TYPE_PARAMETER_BASE<(uint32_t)count;
    }
    const XrXirTypeNode *borrow=xr_xir_type_node(&ctx->types,type);
    if(!borrow || borrow->kind!=XR_XIR_TYPE_NOMINAL)return false;
    XrXirTypeNode current=*borrow;
    if(current.nominal.declaration>=ctx->nominals.count)return false;
    XrXirLiteral literal=ctx->nominals.declarations[current.nominal.declaration].name;
    char *name=source_alloc(ctx,(size_t)literal.length+1,1);
    if(!name || !source_copy_bytes(ctx,site,name,literal.bytes,literal.length))return false;
    name[literal.length]=0;
    SourceName *resolved=source_nominal_name(ctx,name);
    if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    if(!resolved || resolved->index!=current.nominal.declaration)return false;
    SourceCollectionAliasLookup lookup={.ctx=ctx,.site=site,.name=name};
    if(!source_collection_alias_at(source_module_root(ctx, ctx->module),&lookup))return false;
    if(!lookup.found || lookup.shadowed)return false;
    for(uint32_t n=0;n<current.nominal.argument_count;++n)
        if(!source_collection_key_spelling_available(ctx,site,current.nominal.arguments[n],depth+1))return false;
    return true;
}
/* A collection literal takes its type from its context, and a union context
 * does not pick a member for it, so a declared union would not type such an
 * element. No union repair is offered for a collection holding one. */
static bool source_collection_context_literal(const SourceContext *ctx, SourceNode *item) {
    for(uint32_t depth=0;item && source_form(ctx, item)==AST_GROUPING && depth<128;++depth)item=source_grouping_form(ctx, item);
    return item && (source_form(ctx, item)==AST_ARRAY_LITERAL || source_form(ctx, item)==AST_MAP_LITERAL);
}
static bool source_collection_union_hint(SourceContext *ctx,SourceNode *node,
    const XrXirTypedCollectionInput *input,SourceCollectionUnionHint *out) {
    *out=(SourceCollectionUnionHint){0};
    bool constructor_visible=false;
    if(!source_collection_union_constructor_visible(ctx,node,input->kind==XR_XIR_TYPED_COLLECTION_MAP,&constructor_visible))return false;
    if(!constructor_visible)return true;
    XrXirType *values=source_alloc(ctx,input->count,sizeof(*values));if(!values)return false;
    bool map=input->kind==XR_XIR_TYPED_COLLECTION_MAP;XrXirType key=XR_XIR_UNIT;
    if(source_form(ctx, node)!=(map?AST_MAP_LITERAL:AST_ARRAY_LITERAL))return true;
    SourceNode **items=map?source_map_literal_form(ctx, node).values:source_array_literal_form(ctx, node).elements;
    uint32_t written=(uint32_t)(map?source_map_literal_form(ctx, node).count:source_array_literal_form(ctx, node).count);
    for(uint32_t n=0;n<input->count && n<written;++n)
        if(!input->entries[n].spread && source_collection_context_literal(ctx, items[n]))return true;
    for(uint32_t n=0;n<input->count;++n) {
        if(!source_request_poll(ctx,node))return false;
        XrXirTypedCollection entry={0};XrXirTypedCollectionError error={0};
        XrXirStatus projected=xr_xir_typed_collection_entry_types(&ctx->types,input->kind,&input->entries[n],&entry,&error);
        if(projected==XR_XIR_BAD_TYPE)return true;
        if(projected!=XR_XIR_OK)return source_fail(ctx,node,projected,"collection repair lost its typed entry");
        if(map && n && entry.key!=key)return true;
        key=entry.key;values[n]=entry.value;
    }
    XrXirDataUnion normalized={0};
    XrXirStatus status=xr_xir_compile_data_union(&ctx->compile,&ctx->types,values,input->count,ctx->request,&normalized);
    if(status==XR_XIR_BAD_TYPE)return true;
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"collection union repair admission failed");
    if(normalized.count<2) {
        xr_compile_resources_free(normalized.members);
        return true;
    }
    XrXirType *canonical=source_alloc(ctx,normalized.count,sizeof(*canonical));
    if(!canonical) {xr_compile_resources_free(normalized.members);return false;}
    memcpy(canonical,normalized.members,(size_t)normalized.count*sizeof(*canonical));
    xr_compile_resources_free(normalized.members);
    if(map) {
        XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
        XrXirProofContext proof={&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
        status=xir_compile_type_markers_prove_controlled(&ctx->compile,&proof,key,XR_XIR_CONSTRAINT_HASHABLE,ctx->request);
        if(status==XR_XIR_BAD_TYPE)return true;
        if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"collection union repair key proof failed");
        if(!source_collection_key_spelling_available(ctx,node,key,0))return ctx->diagnostic.status==XR_XIR_OK;
    }
    for(uint32_t n=0;n<input->count;++n)if(input->entries[n].spread) {
        const XrXirTypeNode *type=xr_xir_type_node(&ctx->types,values[n]);
        bool exact=type && type->kind==XR_XIR_TYPE_DATA_UNION && type->parameter_count==normalized.count;
        for(uint32_t p=0;exact && p<normalized.count;++p)exact=type->parameters[p].type==canonical[p];
        if(!exact && !source_collection_spread_retargetable(ctx,node,map,n))
            return ctx->diagnostic.status==XR_XIR_OK;
    }
    SourceCollectionUnionHint result={.key=key,.present=true};
    result.members.members=canonical;result.members.count=normalized.count;
    *out=result;return true;
}
static bool source_collection_union_text(SourceContext *ctx,XrValueFormatSink sink,
    bool map,SourceCollectionUnionHint hint) {
    if(!xr_value_format_text(sink,map?"to keep both types in one Map, declare Map<":"to keep both types in one Array, declare Array<"))return false;
    if(map && (!source_collection_type_text(ctx,sink,hint.key,0)||!xr_value_format_text(sink,", ")))return false;
    for(uint32_t n=0;n<hint.members.count;++n)
        if((n&&!xr_value_format_text(sink," | "))||!source_collection_type_text(ctx,sink,hint.members.members[n],0))return false;
    return xr_value_format_text(sink,">")!=0;
}
