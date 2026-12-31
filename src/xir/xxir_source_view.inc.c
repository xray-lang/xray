/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_view.inc.c - Borrowed range expressions with explicit result types
 *
 * KEY CONCEPT:
 *   A source root remains a real Cell operand; a view never becomes an Array.
 */
static bool source_string_bytes_contract(const SourceContext *ctx, const SourceNode *node,XrXirType receiver,
    const XrNativeMemberDeclaration *member) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    return receiver==XR_XIR_STRING && member && member->operation==XR_NATIVE_OPERATION_STRING_BYTES &&
        !call.arg_count && !call.type_arg_count;
}

static bool source_string_bytes_type(SourceContext *ctx,XrXirType *result) {
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_SLICE,.element=XR_XIR_U8},result);
}

/* The fixed lowered declaration grants only this real readonly view recipe.
 * A writable binding keeps its actual Cell root; other immutable String values
 * are retained in a local binding whose lifetime is checked and normalized. */
static bool source_string_bytes_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (!source_string_bytes_contract(ctx, node,receiver.type,member))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"`bytes` takes no arguments");
    XrXirType result;
    if (!source_string_bytes_type(ctx,&result) ||
        !source_string_value_reference(ctx,call.callee,member,result)) return false;
    SourceNode *syntax=source_member_access_form(ctx, call.callee).object;
    SourceName *binding=syntax && source_is_name(syntax) ? visible_name(ctx,source_variable_form(ctx, syntax).name) : NULL;
    bool named=source_name_holds_value(binding) &&
        binding->type==XR_XIR_STRING;
    if (!named && ctx->byte_length_operand!=node) {
        const char *message=syntax && (source_is_name(syntax) || source_is_member(ctx, syntax)) ?
            "String bytes has no admitted stable receiver binding" : "E0384: store the string in a variable before borrowing its bytes";
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,message);
    }
    SourceValue arguments[3]={{0}};
    if (named && binding->mutable) {
        if (!source_binding_root(ctx,binding,arguments)) return false;
    } else if (!source_binding_new(ctx,receiver,arguments)) return false;
    for (uint32_t i=1;i<3;++i)
        if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0,{0}},arguments+i)) return false;
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_RANGE_BORROW,result,{0},{0},1,{0}},arguments,3,value);
}
/* Whether NODE names a variable, or a part of one, that a view can borrow from. */
static bool source_view_place(SourceContext *ctx,SourceNode *node) {
    SourceName *binding=node ? source_ref_binding(ctx,node) : NULL;
    if (binding && (binding->kind==SOURCE_LOCAL || binding->kind==SOURCE_SLOT)) return true;
    SourceNode *location = node;
    if (node && source_is_index(ctx, node) && source_span(ctx, node).column <= 0 &&
            source_index_get_form(ctx, node).index && source_span(ctx, source_index_get_form(ctx, node).index).line > 0 &&
            source_span(ctx, source_index_get_form(ctx, node).index).column > 0)
        location = source_index_get_form(ctx, node).index;
    return source_fail(ctx,location,XR_XIR_BAD_TYPE,"E0384: a view can be taken only of a variable; store the value in one first");
}
/* Whether the path NODE keeps the value that it has now. */
static bool source_view_settled(SourceContext *ctx,SourceNode *node,bool *settled) {
    SourceNode *steps[128];uint32_t count;SourceName *start;
    SourceNode *object=source_path_object(ctx,node);SourceExpectedType from={0};
    return source_path_nodes(ctx,node,object,steps,&count,&start) &&
        (!object || source_known_type(ctx,object,&from)) &&
        source_path_settled(ctx,steps,count,start,object ? from.type : source_read_type(ctx,node,start),settled);
}
/* A binding for VALUE, which the path NODE keeps. It stands for the path. But a
 * constant of this function ends with it, whatever its value came from. */
static bool source_view_binding(SourceContext *ctx,SourceNode *node,SourceValue value,SourceValue *root) {
    const SourceName *start=source_path_object(ctx,node) ? NULL : source_ref_binding(ctx,node);
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_LOCAL_NEW,value.type,{value.id,0},{0},
        !start || start->is_parameter ? XR_XIR_LOCAL_PATH : XR_XIR_LOCAL_VARIABLE,{0}},root);
}
/* What a range is taken from: the view that it narrows, the place of an Array
 * that may change later, or a binding of its own for one that keeps its value. */
static bool source_slice_root(SourceContext *ctx,SourceNode *node,uint32_t view_kind,
    SourceValue *root,bool *reborrow) {
    if (!source_view_place(ctx,node)) return false;
    SourceName *binding=source_ref_binding(ctx,node);
    XrXirType read_type;uint32_t kind=0;XrXirType element=XR_XIR_UNIT;
    if (!source_path_type(ctx,node,&read_type)) return false;
    *reborrow=source_view_shape(ctx,read_type,&kind,&element);
    if (*reborrow) return expression(ctx,node,root);
    if (xr_xir_type_is_fixed_array(&ctx->types, read_type) && view_kind == XR_XIR_TYPE_SLICE) {
        /* The range refers to the binding itself. Loading the owner to ask
         * for its length would copy every field before the loan begins. */
        if (!source_is_name(node) || binding->type != read_type ||
            (binding->kind == SOURCE_SLOT && ctx->history && binding->module != ctx->bodies[ctx->function].module))
            return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "a fixed array view needs an addressable binding");
        return source_array_read_place(ctx, node, binding, root);
    }
    if (!xr_xir_type_is_array(&ctx->types,read_type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,xr_xir_type_is_nullable(&ctx->types,read_type) ? XR_XIR_MAY_BE_NULL :
            read_type==XR_XIR_STRING ? SOURCE_STRING_INDEX : "E0322: a range can be taken only of an Array or a view");
    bool settled=false;
    if (!source_view_settled(ctx,node,&settled)) return false;
    if (view_kind==XR_XIR_TYPE_MUT_SLICE || !settled)
        return source_value_place_mode(ctx,node,root,view_kind==XR_XIR_TYPE_MUT_SLICE ? SOURCE_PLACE_EDIT : SOURCE_PLACE_READ);
    SourceValue value={0};
    return expression(ctx,node,&value) && source_view_binding(ctx,node,value,root);
}
/* Array source ranges normalize only after both explicit bounds were
 * evaluated. The owner length is already selected and never reread here. */
static bool source_slice_bound(SourceContext *ctx,SourceValue raw,SourceValue length,
    SourceValue zero,SourceValue *result) {
    SourceValue storage,negative,adjusted,below,above;SourceGuard guard;
    if (!source_binding_new(ctx,raw,&storage) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_LT_INT,XR_XIR_BOOL,{raw.id,zero.id},{0},0,{0}},&negative) ||
        !source_guard_open(ctx,negative,false,&guard) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ADD_INT,XR_XIR_I64,{length.id,raw.id},{0},0,{0}},&adjusted) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{storage.id,adjusted.id},{0},0,{0}},NULL) ||
        !source_guard_close(ctx,&guard) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_READ,XR_XIR_I64,{storage.id},{0},0,{0}},&adjusted) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_LT_INT,XR_XIR_BOOL,{adjusted.id,zero.id},{0},0,{0}},&below) ||
        !source_guard_open(ctx,below,false,&guard) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{storage.id,zero.id},{0},0,{0}},NULL) ||
        !source_guard_close(ctx,&guard) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_READ,XR_XIR_I64,{storage.id},{0},0,{0}},&adjusted) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_LT_INT,XR_XIR_BOOL,{length.id,adjusted.id},{0},0,{0}},&above) ||
        !source_guard_open(ctx,above,false,&guard) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{storage.id,length.id},{0},0,{0}},NULL) ||
        !source_guard_close(ctx,&guard)) return false;
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_READ,XR_XIR_I64,{storage.id},{0},0,{0}},result);
}
static bool source_slice_raw_bounds(SourceContext *ctx,SourceNode *node,SourceValue raw[2]) {
    SourceNode *bounds[]={source_slice_expr_form(ctx, node).start,source_slice_expr_form(ctx, node).end};
    for (uint32_t i=0;i<2;++i) {
        if (bounds[i]) {
            if (!source_expression(ctx,bounds[i],(SourceExpectedType){true,XR_XIR_I64,false},raw+i)) return false;
            if (raw[i].type!=XR_XIR_I64) return source_fail(ctx,bounds[i],XR_XIR_BAD_TYPE,"the bounds of a view must be i64");
        } else if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0,{0}},raw+i)) return false;
    }
    return true;
}
static bool source_slice_bounds(SourceContext *ctx,SourceNode *node,SourceValue length,
    const SourceValue raw[2],SourceValue output[2]) {
    SourceNode *bounds[]={source_slice_expr_form(ctx, node).start,source_slice_expr_form(ctx, node).end};SourceValue zero;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0,{0}},&zero)) return false;
    for (uint32_t i=0;i<2;++i) {
        if (bounds[i]) {if (!source_slice_bound(ctx,raw[i],length,zero,output+i)) return false;}
        else output[i]=i?length:zero;
    }
    SourceValue start,backwards;SourceGuard guard;
    if (!source_binding_new(ctx,output[0],&start) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_LT_INT,XR_XIR_BOOL,{output[1].id,output[0].id},{0},0,{0}},&backwards) ||
        !source_guard_open(ctx,backwards,false,&guard) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{start.id,output[1].id},{0},0,{0}},NULL) ||
        !source_guard_close(ctx,&guard)) return false;
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_READ,XR_XIR_I64,{start.id},{0},0,{0}},output);
}
static bool source_slice(SourceContext *ctx,SourceNode *node,SourceExpectedType expected,SourceValue *value) {
    XrXirType target=expected.type;
    if (expected.present && xr_xir_type_is_nullable(&ctx->types,target)) target=xr_xir_nullable_element(&ctx->types,target);
    uint32_t kind=0;XrXirType element=XR_XIR_UNIT;
    SourceNode *syntax=source_slice_expr_form(ctx, node).source;SourceValue args[3]={{0}};bool reborrow=false;
    if (!expected.present || !source_view_shape(ctx,target,&kind,&element)) {
        SourceName *binding=source_is_name(syntax) ? visible_name(ctx,source_variable_form(ctx, syntax).name) : NULL;
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,source_name_ready(binding) && binding->type==XR_XIR_STRING ? SOURCE_STRING_INDEX :
            "E0365: a range of an Array needs a place whose type is written as Slice or MutSlice");
    }
    if (!source_slice_root(ctx,syntax,kind,args,&reborrow)) return false;
    XrXirType source_element=XR_XIR_UNIT;uint32_t parent_kind=0, fixed_count=0;
    if (reborrow) {
        if (!source_view_shape(ctx,args[0].type,&parent_kind,&source_element) ||
            (kind==XR_XIR_TYPE_MUT_SLICE && parent_kind!=XR_XIR_TYPE_MUT_SLICE))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a shared view cannot grant a mutable subrange");
    } else {
        XrXirType array=xr_xir_contents(&ctx->types,args[0].type);
        fixed_count = xr_xir_fixed_array_length(&ctx->types, array);
        source_element = fixed_count ? xr_xir_fixed_array_element(&ctx->types, array) :
            xr_xir_array_element(&ctx->types, array);
    }
    if (source_element!=element)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"the view has another element type than the value it borrows from");
    /* Borrowing selects the real binding once. Explicit bounds finish before
     * reading what that same binding holds and establishing a loan. */
    SourceValue raw[2],length,current;
    if (!source_slice_raw_bounds(ctx,node,raw)) return false;
    if (reborrow) {
        args[1]=raw[0];args[2]=raw[1];
        return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_RANGE_BORROW,target,{0},{0},
            source_slice_expr_form(ctx, node).end?0:1,{0}},args,3,value);
    }
    if (fixed_count) {
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT, .type=XR_XIR_I64,
            .immediate=fixed_count}, &length)) return false;
    } else if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_READ,
        xr_xir_contents(&ctx->types,args[0].type),{args[0].id},{0},0,{0}},&current) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_LEN,XR_XIR_I64,{current.id},{0},0,{0}},&length)) return false;
    return source_slice_bounds(ctx,node,length,raw,args+1) &&
        source_recipe_group(ctx,(XrXirInstruction){XR_XIR_RANGE_BORROW,
            target,{0},{0},0,{0}},args,3,value);
}
