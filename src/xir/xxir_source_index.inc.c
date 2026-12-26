/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_index.inc.c - Type-directed indexing with one receiver
 */
static bool source_index_map_reference(SourceContext *ctx, SourceNode *node, XrXirType type) {
    const XrNativeTypeDeclaration *native = source_hash_native(ctx, type);
    uint32_t declaration = 0;
    return native && source_native_hash_declaration(ctx, native, &declaration) &&
        source_query_target_token_reference(ctx, node, declaration, XR_XIR_SOURCE_TYPE_USE);
}
static bool source_index_get(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceNode *receiver = source_index_get_form(ctx, node).array, *index = source_index_get_form(ctx, node).index;
    SourceValue container = {0}, key = {0};
    if (!source_array_receiver(ctx, receiver, index, false, &container)) return false;
    if (xr_xir_typed_tuple_kind(&ctx->types, container.type) != XR_XIR_TYPED_TUPLE_OTHER) {
        uint32_t field;
        return source_tuple_subscript(ctx, index, container.type, &field) &&
            source_tuple_index_references(index, ctx) &&
            source_tuple_projection(ctx, node, container, field, value);
    }
    if(xr_xir_type_is_fixed_array(&ctx->types,container.type)) {
        if(!source_expression(ctx,index,(SourceExpectedType){true,XR_XIR_I64,false},&key))return false;
        if(key.type!=XR_XIR_I64)return source_fail(ctx,index,XR_XIR_BAD_TYPE,"an index into a fixed array must be i64");
        return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_FIXED_ARRAY_GET,
            .type=xr_xir_fixed_array_element(&ctx->types,container.type),.args={container.id,key.id}},value);
    }
    if (xr_xir_type_is_pointer(&ctx->types,container.type)) {
        return source_pointer_access(ctx,node,container.type,false) &&
            source_expression(ctx,index,(SourceExpectedType){true,XR_XIR_I64,false},&key) &&
            source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_PTR_LOAD,.type=XR_XIR_U8,
                .args={container.id,key.id}},value);
    }
    if (source_range_is(ctx,container.type)) return source_range_index(ctx,node,container,index,value);
    uint32_t view_kind=0;XrXirType view_element=XR_XIR_UNIT;
    if (source_view_shape(ctx,container.type,&view_kind,&view_element)) {
        if (!source_expression(ctx,index,(SourceExpectedType){true,XR_XIR_I64,false},&key)) return false;
        if (key.type!=XR_XIR_I64) return source_fail(ctx,index,XR_XIR_BAD_TYPE,"an index into a view must be i64");
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_GET,view_element,
            {container.id,key.id},{0},0,{0}},value);
    }
    if (!xr_xir_type_is_map(&ctx->types, container.type))
        return source_array_get(ctx, node, receiver, index, &container, NULL, value);
    XrXirTypedPlaceAction shape,action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_SHAPE,.parent=container.place,
        .type=container.type,.base=container.id},&shape)||
        !source_hir_place_emitted(ctx,&shape,NULL,ctx->bodies[ctx->function].count)||
        !source_expression(ctx,index,(SourceExpectedType){true,shape.key,false},&key)||
        !source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_INDEX_READ,.parent=container.place,
            .type=container.type,.base=container.id,.key=key.type,.selector=key.id,.failure="Map index requires its exact key type"},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{container.id,key.id},{0},0,{0}},value)&&
        source_hir_place_emitted(ctx,&action,value,before)&&source_index_map_reference(ctx,node,container.type);
}
/* The operator of a compound assignment, after its element is read. */
static bool source_binary_apply(SourceContext *ctx, SourceNode *node, uint32_t operation,
    SourceValue left, SourceValue right, SourceValue *value);
/* What an element takes. `old` is what it held before the right side ran, which
 * a compound assignment combines with it. */
static bool source_index_stored(SourceContext *ctx, SourceNode *node, XrXirType element,
    SourceValue old, SourceValue *value) {
    if (!source_is_compound(node))
        return source_expression(ctx, source_index_set_form(ctx, node).value, (SourceExpectedType){true, element, false}, value);
    const SourceCompoundAssignmentForm written = source_compound_assignment_form(ctx, node);
    const bool shift = written.operation == XR_HIR_SHIFT_LEFT || written.operation == XR_HIR_SHIFT_RIGHT;
    SourceValue right = {0};
    return source_expression(ctx, written.value, shift ? (SourceExpectedType){0} :
            (SourceExpectedType){true, element, false}, &right) &&
        source_binary_apply(ctx, node, written.operation, old, right, value) &&
        (value->type == element ||
            source_fail(ctx, node, XR_XIR_BAD_TYPE, "compound assignment cannot narrow its result"));
}
static bool source_view_index_set(SourceContext *ctx,SourceNode *node) {
    SourceValue args[3]={{0}},old={0};uint32_t kind=0;XrXirType element=XR_XIR_UNIT;
    if(!expression(ctx,source_index_set_form(ctx, node).array,args))return false;
    if(!source_view_shape(ctx,args[0].type,&kind,&element)||kind!=XR_XIR_TYPE_MUT_SLICE||
        !xr_xir_array_window_element(element))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0353: only a MutSlice can be written through an index");
    if(!source_expression(ctx,source_index_set_form(ctx, node).index,(SourceExpectedType){true,XR_XIR_I64,false},args+1))return false;
    if(args[1].type!=XR_XIR_I64)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"an index into a view must be i64");
    if((source_is_compound(node)&&!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=element,
            .args={args[0].id,args[1].id}},&old))||
        !source_index_stored(ctx,node,element,old,args+2))return false;
    XrXirTypedPlaceAction action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_INDEX_WRITE,
        .type=args[0].type,.base=args[0].id,.key=args[1].type,.selector=args[1].id,
        .value=args[2].type,.value_id=args[2].id},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_recipe_group(ctx,(XrXirInstruction){.op=action.operation,.type=action.type},args,3,NULL)&&
        source_hir_place_emitted(ctx,&action,NULL,before);
}
static bool source_fixed_index_set(SourceContext *ctx, SourceNode *node, SourceNode *receiver,
    XrXirType type) {
    bool field = source_is_member(ctx, receiver);
    SourceNode *root = field ? source_member_access_form(ctx, receiver).object : receiver;
    SourceName *symbol = root && source_is_name(root) ? visible_name(ctx,source_variable_form(ctx, root).name) :
        field && root && source_is(root, XR_HIR_NODE_THIS) ? visible_name(ctx,"this") : NULL;
    if (!symbol || (field && (symbol->construction || !xr_xir_type_is_struct(&ctx->types,symbol->type))))
        return source_fail(ctx,receiver,XR_XIR_BAD_TYPE,symbol ? "E0353: only a `var`, or a field of one, can hold a fixed array that is changed" :
            "E0353: only a `var`, or a field or element of one, can be changed here");
    SourceName binding = {0};
    SourceMemberPlace member = {0};
    if (field) {
        /* Prepare only the location. A selector or RHS may replace the complete record. */
        if (!source_member_place(ctx,receiver,root,source_member_access_form(ctx, receiver).name,3,&member)) return false;
        if (member.type != type)
            return source_fail(ctx,receiver,XR_XIR_BAD_TYPE,"fixed array field type does not match its place");
        if (!source_query_expression(ctx,receiver,member.type)) return false;
    } else {
        binding = *symbol;
        XrXirTypedBindingAction preparation;
        if (!source_hir_binding_use(ctx,node,&binding,XR_XIR_TYPED_BINDING_ASSIGN,(SourceValue){0},&preparation) ||
            !source_hir_binding_emitted(ctx,&preparation,NULL,ctx->bodies[ctx->function].count) ||
            !source_query_reference(ctx,receiver,&binding,&binding,XR_XIR_SOURCE_READ_WRITE)) return false;
    }

    XrXirType element = xr_xir_fixed_array_element(&ctx->types,type);
    SourceValue args[3] = {{0}}, whole = {0}, old = {0}, updated = {0};
    if (!source_expression(ctx,source_index_set_form(ctx, node).index,(SourceExpectedType){true,XR_XIR_I64,false},args+1))
        return false;
    if (source_is_compound(node) &&
        (!(field ? source_member_read(ctx,&member,&whole) : source_binding_read(ctx,&binding,&whole)) ||
            !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_FIXED_ARRAY_GET,.type=element,
                .args={whole.id,args[1].id}},&old)))
        return false;
    if (!source_index_stored(ctx,node,element,old,args+2)) return false;
    /* The RHS may rebind the same storage. Update the current value only
     * after both expressions finish, and publish only after bounds checking. */
    return (field ? source_member_read(ctx,&member,args) : source_binding_read(ctx,&binding,args)) &&
        source_recipe_group(ctx,(XrXirInstruction){.op=XR_XIR_FIXED_ARRAY_UPDATE,.type=type},args,3,&updated) &&
        (field ? source_member_store(ctx,&member,updated,"fixed array field assignment type mismatch") :
            source_binding_assign(ctx,node,&binding,updated));
}
/* The value of an element of an Array or a Map before the right side of its
 * compound assignment runs. */
static bool source_index_old(SourceContext *ctx, SourceNode *node, SourceValue container, SourceValue key,
    SourceValue *old) {
    SourceNode *read = source_child(ctx, node, 0);
    if (!xr_xir_type_is_map(&ctx->types, container.type))
        return source_array_get_values(ctx, read, container, key, NULL, old);
    XrXirTypedPlaceAction action;
    if (!source_hir_place_check(ctx, read, (XrXirTypedPlaceInput){.kind = XR_XIR_TYPED_PLACE_INDEX_READ,
            .parent = container.place, .type = container.type, .base = container.id, .key = key.type,
            .selector = key.id, .failure = "Map index requires its exact key type"}, &action)) return false;
    const uint32_t before = ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx, (XrXirInstruction){.op = action.operation, .type = action.type,
            .args = {container.id, key.id}}, old) &&
        source_hir_place_emitted(ctx, &action, old, before);
}
/* `a[i] = v` and `a[i] op= v`. The container and the index are evaluated once. */
static bool source_index_set(SourceContext *ctx, SourceNode *node) {
    SourceValue args[3] = {{0}}, old = {0};
    SourceExpectedType receiver={0};
    SourceNode *target=source_index_set_form(ctx, node).array;
    if (!source_known_type(ctx,target,&receiver)) return false;
    if (receiver.present && xr_xir_typed_tuple_kind(&ctx->types, receiver.type) == XR_XIR_TYPED_TUPLE_ORDERED)
        return source_fail(ctx, target, XR_XIR_BAD_TYPE, "E0373: Tuple fields are immutable");
    if (receiver.present && xr_xir_type_is_fixed_array(&ctx->types,receiver.type))
        return source_fixed_index_set(ctx,node,target,receiver.type);
    uint32_t view_kind=0;XrXirType view_element=XR_XIR_UNIT;
    if(receiver.present&&source_view_shape(ctx,receiver.type,&view_kind,&view_element))
        return source_view_index_set(ctx,node);
    if (receiver.present && xr_xir_type_is_pointer(&ctx->types,receiver.type)) {
        return source_pointer_access(ctx,node,receiver.type,true) && expression(ctx,source_index_set_form(ctx, node).array,args) &&
            source_expression(ctx,source_index_set_form(ctx, node).index,(SourceExpectedType){true,XR_XIR_I64,false},args+1) &&
            (!source_is_compound(node) || (source_pointer_access(ctx,source_child(ctx, node, 0),receiver.type,false) &&
                source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_PTR_LOAD,.type=XR_XIR_U8,
                    .args={args[0].id,args[1].id}},&old))) &&
            source_index_stored(ctx,node,XR_XIR_U8,old,args+2) &&
            source_recipe_group(ctx,(XrXirInstruction){.op=XR_XIR_PTR_STORE},args,3,NULL);
    }
    if (!source_array_receiver(ctx, source_index_set_form(ctx, node).array, NULL, true, args)) return false;
    XrXirTypedPlaceAction shape,action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_SHAPE,.parent=args[0].place,
        .type=args[0].type,.failure=xr_xir_type_is_nullable(&ctx->types,args[0].type)?XR_XIR_MAY_BE_NULL:
            "only an element of an Array, a Map or a MutSlice can be assigned to"},&shape)||
        !source_hir_place_emitted(ctx,&shape,NULL,ctx->bodies[ctx->function].count)||
        !source_expression(ctx,source_index_set_form(ctx, node).index,(SourceExpectedType){true,shape.key,false},args+1)||
        (source_is_compound(node)&&!source_index_old(ctx,node,args[0],args[1],&old))||
        !source_index_stored(ctx,node,shape.type,old,args+2)||
        !source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_INDEX_WRITE,.parent=args[0].place,
            .key=args[1].type,.selector=args[1].id,.value=args[2].type,.value_id=args[2].id,
            .failure="E0352: the index or the value has another type than the container takes"},&action))return false;
    if(action.operation==XR_XIR_ARRAY_SET)return source_array_set_values(ctx,node,args,&action);
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_recipe_group(ctx,(XrXirInstruction){action.operation,action.type,{0},{0},0,{0}},args,3,NULL)&&
        source_hir_place_emitted(ctx,&action,NULL,before)&&source_index_map_reference(ctx,node,args[0].type);
}
