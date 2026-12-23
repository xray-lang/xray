/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * A JSON repair is offered only for an available namespace and real coercions. */
static SourceNode *source_collection_binding_site(SourceContext *ctx,SourceNode *node) {
    SourceNode *binding=ctx->binding_site,*initializer=binding?source_var_decl_form(ctx, binding).initializer:NULL;
    while(initializer && source_form(ctx, initializer)==AST_GROUPING)initializer=source_grouping_form(ctx, initializer);
    return binding && initializer==node?binding:node;
}
static bool source_collection_json_hint(SourceContext *ctx,SourceNode *node,
    const XrXirTypedCollectionInput *input,bool *output) {
    *output=false;
    if(input->kind!=XR_XIR_TYPED_COLLECTION_MAP)return true;
    for(uint32_t n=0;n<input->count;++n) {
        if(!source_request_poll(ctx,node))return false;
        XrXirTypedCollection entry={0};XrXirTypedCollectionError error={0};
        XrXirStatus status=xr_xir_typed_collection_entry_types(&ctx->types,input->kind,&input->entries[n],&entry,&error);
        if(status==XR_XIR_BAD_TYPE)return true;
        if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"JSON repair lost its typed entry");
        if(entry.key!=XR_XIR_STRING ||
            (entry.value!=XR_XIR_JSON_VALUE && !xr_xir_json_implicit_scalar(entry.value)))return true;
        if(input->entries[n].spread && entry.value!=XR_XIR_JSON_VALUE &&
            !source_collection_spread_retargetable(ctx,node,true,n))return ctx->diagnostic.status==XR_XIR_OK;
    }
    bool available=source_json_namespace_available(ctx);
    if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    if(available) {
        SourceCollectionAliasLookup lookup={.ctx=ctx,.site=node,.name="JSON"};
        if(!source_collection_alias_at(source_module_root(ctx, ctx->module),&lookup))return false;
        if(!lookup.found)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"JSON repair lost its lexical site");
        available=!lookup.shadowed;
    }
    *output=available;return true;
}
static bool source_collection_json_text(SourceContext *ctx,XrValueFormatSink sink,SourceNode *node) {
    SourceNode *binding=source_collection_binding_site(ctx,node);
    const char *name=binding!=node?source_var_decl_form(ctx, binding).name:"value";
    return xr_value_format_text(sink,"for JSON data, declare the type: var ") &&
        xr_value_format_text(sink,name) && xr_value_format_text(sink,": JSON.Object = {...}");
}
