/* Copyright (c) 2026 Xinglei Xu. MIT License. */
/* Parser type aliases expand before Source type resolution. Ordinary blocks
 * and non-generic declarations share their parser's current alias scope;
 * only a declaration/expression with generic binders opens a temporary scope. */
typedef struct SourceCollectionAliasLookup {
    SourceContext *ctx;
    SourceNode *site;
    const char *name;
    uint32_t depth;
    bool active_shadowed,found,shadowed;
} SourceCollectionAliasLookup;
static bool source_collection_alias_at(SourceNode *node,void *opaque) {
    SourceCollectionAliasLookup *lookup=opaque;SourceContext *ctx=lookup->ctx;
    if(lookup->found || !node)return true;
    if(!source_request_poll(ctx,node))return false;
    if(node==lookup->site){lookup->found=true;lookup->shadowed=lookup->active_shadowed;return true;}
    if(lookup->depth==128)return source_fail(ctx,node,XR_XIR_BUDGET,"collection constructor scope depth exhausted");
    SourceGenericParameter **parameters=NULL;int count=0;
    /* An alias declares its parameters for its own type alone, which is expanded where it is used. */
    if(source_is(node, XR_HIR_NODE_CLOSURE))parameters=source_written_parameters(ctx,source_only(ctx,node),&count);
    else if(source_item(ctx,node)!=XR_HIR_DEF_NONE && source_item(ctx,node)!=XR_HIR_DEF_ALIAS)
        parameters=source_written_parameters(ctx,node,&count);
    if(count<0 || (count && !parameters))return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"collection constructor generic scope is malformed");
    bool saved=lookup->active_shadowed;
    for(int n=0;n<count;++n) {
        if(!parameters[n])return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"collection constructor generic binder is missing");
        if(source_text_same(ctx,node,source_generic_parameter_form(lookup->ctx, parameters[n]).name,lookup->name))lookup->active_shadowed=true;
        if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    }
    /* The parser registers an alias in its enclosing scope before its RHS.
     * Type-alias RHS type references are already expanded parser-owned data. */
    if(source_item(lookup->ctx, node) == XR_HIR_DEF_ALIAS && source_text_same(ctx,node,source_type_alias_form(lookup->ctx, node).name,lookup->name))
        lookup->active_shadowed=true;
    if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    ++lookup->depth;
    bool valid=source_each_child(lookup->ctx, node,source_collection_alias_at,lookup);
    --lookup->depth;
    if(count)lookup->active_shadowed=saved;
    return valid || source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"collection constructor scope syntax is unknown");
}
static bool source_collection_union_constructor_visible(SourceContext *ctx,SourceNode *node,bool map,bool *out) {
    *out=false;
    const char *name=map?"Map":"Array";
    bool shadowed=source_native_type_shadowed(ctx,name);
    if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    if(shadowed)return true;
    SourceCollectionAliasLookup lookup={.ctx=ctx,.site=node,.name=name};
    if(!source_collection_alias_at(source_module_root(ctx, ctx->module),&lookup))return false;
    if(!lookup.found)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"collection repair lost its lexical site");
    *out=!lookup.shadowed;return true;
}
