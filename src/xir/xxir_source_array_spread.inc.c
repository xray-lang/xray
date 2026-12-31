/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_array_spread.inc.c - Array literals that take in the elements of other arrays
 */
typedef struct SourceArrayLiteralPart { SourceValue value; bool spread; } SourceArrayLiteralPart;
static bool source_array_spread_literal(SourceContext *ctx, SourceNode *node,
    SourceExpectedType expected, SourceValue *value) {
    SourceArrayLiteralForm literal = source_array_literal_form(ctx, node);
    SourceArrayLiteralPart *parts = source_recipe_storage(ctx,(size_t)literal.count,sizeof(*parts));
    XrXirTypedCollectionEntry *entries=source_alloc(ctx,(size_t)literal.count,sizeof(*entries));
    if (!parts || !entries) return false;
    SourceExpectedType element = {expected.present,XR_XIR_UNIT,expected.inferred};
    XrXirType array = expected.present ? expected.type : XR_XIR_UNIT;
    if (expected.present) element.type = xr_xir_array_element(&ctx->types,array);
    else if (!source_array_known_element(ctx,node,&element) ||
        (element.present && !source_array_element_type(ctx,element.type,&array))) return false;
    for (int i = 0; i < literal.count; ++i) {
        SourceNode *child = literal.elements[i];
        if (!child) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Array literal entry is missing");
        parts[i].spread = source_is(child, XR_HIR_NODE_SPREAD);
        SourceExpectedType hint = element;
        if (parts[i].spread) {
            child = source_only(ctx, child);
            if (!child) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Array literal spread source is missing");
            hint = (SourceExpectedType){element.present,array,element.inferred};
        }
        if (!source_collection_expression(ctx,child,hint,!expected.present || expected.inferred,&parts[i].value)) return false;
        entries[i]=(XrXirTypedCollectionEntry){.value=parts[i].value.type,.spread=parts[i].spread};
        XrXirType actual = parts[i].value.type;
        if (parts[i].spread) {
            if (!xr_xir_type_is_array(&ctx->types,actual))continue;
            actual = xr_xir_array_element(&ctx->types,actual);
        }
        if (!element.present || (!i && expected.inferred && actual!=element.type)) {
            element = (SourceExpectedType){true,actual,true};
            if (!source_settle(ctx, &element.type) || (!parts[i].spread &&
                !source_expression_convert(ctx, child, element, &parts[i].value))) return false;
            entries[i].value = parts[i].value.type;
            if (!source_array_element_type(ctx,element.type,&array)) return false;
            if(expected.inferred)expected.present=false;
        }
    }
    XrXirTypedCollectionInput input={.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=expected.type,.has_expected=expected.present,
        .entries=entries,.count=(uint32_t)literal.count};
    XrXirTypedCollection checked={0};XrXirTypedCollectionError error={0};
    XrXirStatus status=xr_xir_typed_collection_check(&ctx->compile,&ctx->types,&input,ctx->request,&checked,&error);
    if(status==XR_XIR_BAD_TYPE && (!expected.present || expected.inferred) && error.kind==XR_XIR_TYPED_COLLECTION_VALUE_TYPE)
        return source_collection_type_failure(ctx,node,&input,error);
    if(status==XR_XIR_BAD_TYPE && error.kind==XR_XIR_TYPED_COLLECTION_SPREAD_SOURCE) {
        SourceNode *site=literal.elements[error.second];
        if(site && source_is(site, XR_HIR_NODE_SPREAD))site=source_only(ctx, site);
        return source_fail(ctx,site,XR_XIR_BAD_TYPE,"only an array can be spread into an array literal");
    }
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"the elements of an array literal need one type");
    if(!source_array_element_type(ctx,checked.value,&array))return false;
    XrXirTypedCollectionInput seed_input={.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=array,.has_expected=true};
    SourceValue seed, store, zero;
    if (!source_native_array_declaration(ctx) ||
        !source_collection_construct(ctx,node,&seed_input,array,NULL,0,0,&seed) ||
        !source_binding_new(ctx,seed,&store) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0,{0}},&zero)) return false;
    for (int i = 0; i < literal.count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (parts[i].spread) {
            if (!source_array_append_snapshot(ctx,store,parts[i].value,zero)) return false;
        } else if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_PUSH,XR_XIR_UNIT,
            {store.id,parts[i].value.id},{0},0,{0}},NULL)) return false;
    }
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_READ,array,{store.id},{0},0,{0}},value) &&
        source_query_target_token_reference(ctx,node,ctx->array_declaration,XR_XIR_SOURCE_TYPE_USE);
}
