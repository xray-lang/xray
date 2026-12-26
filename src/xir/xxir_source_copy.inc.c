/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_copy.inc.c - Explicit logical copies of ordinary owned positions
 */
static bool source_copy_window_element(XrXirType type) {
    return type==XR_XIR_I64 || type==XR_XIR_U8 || type==XR_XIR_U32 || type==XR_XIR_U64;
}
static bool source_copy_result_type(SourceContext *ctx,XrXirType input,XrXirType *output) {
    *output=input;
    const XrXirTypeNode *node=xr_xir_type_node(&ctx->types,input);
    if (!node || node->kind!=XR_XIR_TYPE_SLICE || !source_copy_window_element(node->element)) return true;
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=node->element},output);
}
static bool source_copy_position(SourceContext *ctx,SourceNode *node) {
    XrHirLent place;
    if(node && xr_hir_tree_placed(&ctx->tree->view,source_row_ordinal(ctx,node)+1,&place))return true;
    for(uint32_t depth=0;node && depth<128;++depth) {
        if(source_is_name(node) || source_is(node, XR_HIR_NODE_THIS))return true;
        if(source_is_member(ctx, node))node=source_member_access_form(ctx, node).object;
        else if(source_is_index(ctx, node))node=source_index_get_form(ctx, node).array;
        else return source_fail(ctx,node,XR_XIR_BAD_TYPE,"copy requires a named value position");
    }
    return source_fail(ctx,node,XR_XIR_BAD_TYPE,"copy position is missing or too deep");
}
static bool source_copy_type(SourceContext *ctx,SourceNode *node,XrXirType type) {
    if(type==XR_XIR_UNIT)return true;
    uint32_t borrowed=0;
    XrXirStatus status=xr_xir_compile_view_type_flags(&ctx->compile,&ctx->types,type,&borrowed);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"copy operand type flags failed");
    if(borrowed || xr_xir_type_is_cell(&ctx->types,type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a view or a reference cannot be copied with `copy`; copy the values it borrows");
    XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
    XrXirProofContext proof={&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    status=xr_xir_compile_type_storage_prove(&ctx->compile,&proof,type);
    if(status==XR_XIR_OK)status=xr_xir_compile_type_markers_prove(&ctx->compile,&proof,type,XR_XIR_CONSTRAINT_COPYABLE);
    char message[sizeof(ctx->diagnostic.message)];
    const bool explained=status==XR_XIR_BAD_TYPE && source_obligation_message(ctx,&proof,type,XR_XIR_CONSTRAINT_COPYABLE,
        "E0358: `copy` needs a Copyable value",message,sizeof(message));
    return status==XR_XIR_OK || source_fail(ctx,node,status,explained?message:"copy requires an ordinary copyable value");
}
static bool source_copy_range_type(SourceContext *ctx,SourceNode *node,XrXirType array,XrXirType *view) {
    XrXirType element=xr_xir_array_element(&ctx->types,array);
    if (!xr_xir_type_is_array(&ctx->types,array) || !source_copy_window_element(element))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"copy range requires an Array of i64, u8, u32 or u64");
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_SLICE,.element=element},view);
}
static bool source_copy_range(SourceContext *ctx,SourceNode *node,SourceNode *slice,SourceValue *value) {
    SourceNode *root=source_slice_expr_form(ctx, slice).source;
    if (!root || !source_is_name(root))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"copy range requires a stable named Array position");
    SourceName *binding=visible_name(ctx,source_variable_form(ctx, root).name);
    if (!binding || (binding->kind!=SOURCE_LOCAL && binding->kind!=SOURCE_SLOT))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"copying a range needs a variable that holds an Array");
    if (binding->kind==SOURCE_SLOT && binding->module!=ctx->bodies[ctx->function].module)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"copying a range of a variable of another module is not supported");
    uint32_t kind=0;XrXirType element=XR_XIR_UNIT;
    if (source_view_shape(ctx,binding->type,&kind,&element)) {
        XrXirType owned,readonly;SourceValue view;
        if (kind!=XR_XIR_TYPE_SLICE)
            return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"copy range cannot yet reborrow an exclusive view");
        if (!source_copy_window_element(element))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"copy range requires an i64, u8, u32 or u64 element");
        if (!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=element},&owned) ||
            !source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_SLICE,.element=element},&readonly) ||
            !source_slice(ctx,slice,(SourceExpectedType){true,readonly,false},&view))return false;
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RANGE_COPY,owned,{view.id},{0},0,{0}},value);
    }
    if (ctx->diagnostic.status!=XR_XIR_OK)return false;
    XrXirType owned=binding->type,view_type;SourceValue snapshot,length,raw[2],args[3],view={0};
    /* Retain the selected logical value before bounds may rebind the caller's
     * root. The private Cell owns this snapshot, not a borrowed caller handle. */
    return source_copy_range_type(ctx,node,owned,&view_type) && expression(ctx,root,&snapshot) &&
        source_slice_raw_bounds(ctx,slice,raw) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_LEN,XR_XIR_I64,{snapshot.id},{0},0,{0}},&length) &&
        source_binding_new(ctx,snapshot,args) &&
        source_slice_bounds(ctx,slice,length,raw,args+1) &&
        source_recipe_group(ctx,(XrXirInstruction){XR_XIR_RANGE_BORROW,view_type,{0},{0},0,{0}},args,3,&view) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RANGE_COPY,owned,{view.id},{0},0,{0}},value);
}
static bool source_copy(SourceContext *ctx,SourceNode *node,SourceExpectedType expected,SourceValue *value) {
    SourceNode *position=source_only(ctx, node);SourceValue input;
    if (position && source_is(position, XR_HIR_NODE_SLICE))return source_copy_range(ctx,node,position,value);
    SourceExpectedType declared;
    XrXirType result=XR_XIR_UNIT;
    if (!source_copy_position(ctx,position) || !source_known_type(ctx,position,&declared) ||
        !source_copy_result_type(ctx,declared.type,&result)) return false;
    if (declared.present && result!=declared.type) expected=(SourceExpectedType){0};
    if (!source_expression(ctx,position,expected,&input) ||
        !source_copy_result_type(ctx,input.type,&result) || !source_copy_type(ctx,node,result)) return false;
    if (result!=input.type)
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RANGE_COPY,result,{input.id},{0},0,{0}},value);
    if(input.type==XR_XIR_UNIT){*value=input;return true;}
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_COPY,input.type,{input.id},{0},XR_XIR_COPY_SEPARATE,{0}},value);
}
