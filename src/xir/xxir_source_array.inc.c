/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_array.inc.c - Value Array expressions and logical root places
 *
 * KEY CONCEPT:
 *   Mutation binds the root before operands and reads its current value at commit.
 */
static const XrNativeMemberDeclaration *source_array_member(SourceContext *ctx,
    SourceNode *node, const char *name) {
    if (!source_native_array_declaration(ctx)) return NULL;
    const XrNativeTypeDeclaration *array = xr_native_declaration_by_id(XR_NATIVE_DECLARATION_ARRAY);
    const XrNativeMemberDeclaration *member = source_native_member(ctx,array,name);
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
    /* Only the library uses a private member. */
    const bool visible = member && (member->is_public ||
        ctx->graph->specs[ctx->module].authority.kind == XR_MODULE_IDENTITY_STDLIB);
    if (!visible || (member->operation == XR_NATIVE_OPERATION_NONE && !member->function)) {
        source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0380: an Array has no such member");
        return NULL;
    }
    return member;
}
/* A type made from another type is left out here and added when executable
 * checking is over, so that a query never adds a type to the checked program. */
static XrXirSourceType source_array_shape(SourceContext *ctx, uint32_t shape) {
    XrXirSourceType type = {0};
    if (!xr_native_shape(shape)->count && !xr_native_shape_is(shape, XR_NATIVE_SHAPE_OWN))
        source_native_shape(ctx, ctx->array_declaration, shape, &type);
    return type;
}
static bool source_array_member_reference(SourceContext *ctx, SourceNode *node,
    const XrNativeMemberDeclaration *member) {
    uint32_t operation = (uint32_t) member->operation;
    if (!operation || operation >= sizeof(ctx->array_members) / sizeof(ctx->array_members[0]))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array member identity is not executable");
    if (!ctx->array_members[operation]) {
        SourceName symbol = {0}; symbol.name = source_owned_text(ctx, member->name);
        if (!symbol.name) return false;
        XrXirSourceRange range = {ctx->array_module, (int) member->line, (int) member->column,
            (int) member->line, (int) (member->column + source_text_size(ctx, member->name))};
        if (!source_query_declare(ctx, &symbol, XR_XIR_SOURCE_MEMBER, ctx->array_declaration, range)) return false;
        ctx->array_members[operation] = symbol.declaration;
        XrXirSourceType *parameters = member->parameter_count ? source_alloc(ctx, member->parameter_count, sizeof(*parameters)) : NULL;
        if (member->parameter_count && !parameters) return false;
        for (uint32_t p = 0; p < member->parameter_count; ++p) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            parameters[p] = source_array_shape(ctx, member->parameters[p].type);
        }
        XrXirSourceDeclaration *record = (XrXirSourceDeclaration *) &ctx->query.declarations[symbol.declaration - 1];
        record->native_identity = member->id;
        record->signature = source_owned_text(ctx, member->signature);
        if (!record->signature) return false;
        record->type = source_array_shape(ctx, member->result);
        record->parameters = parameters; record->parameter_count = member->parameter_count;
        record->exported = true; record->mutable = member->receiver == XR_NATIVE_RECEIVER_REF;
        record->generic_parent = ctx->array_declaration; record->generic_parent_count = 1;
        for(uint32_t p=0;p<member->parameter_count;++p) {
            if(!((ctx)->diagnostic.status == XR_XIR_OK))return false;
            SourceName parameter={0};parameter.name=source_owned_text(ctx,member->parameters[p].name);
            if(!parameter.name||!source_query_declare(ctx,&parameter,XR_XIR_SOURCE_PARAMETER,symbol.declaration,
                (XrXirSourceRange){ctx->array_module,0,0,0,0}))return false;
            ((XrXirSourceDeclaration *)ctx->query.declarations)[parameter.declaration-1].type=parameters[p];
        }
    }
    return source_query_target_token_reference(ctx,node,
        ctx->array_members[operation], member->is_method ? XR_XIR_SOURCE_CALL : XR_XIR_SOURCE_READ);
}
#include "xxir_source_native_calls.inc.c"
static bool source_array_static_receiver(SourceContext *ctx, SourceNode *node) {
    return node && source_is_construction(ctx, node) && source_new_expr_form(ctx, node).is_type_namespace &&
        source_new_expr_form(ctx, node).class_name && source_text_same(ctx, NULL, source_new_expr_form(ctx, node).class_name, "Array") &&
        !source_native_type_shadowed(ctx, "Array");
}
static bool source_array_contextual_receiver(SourceContext *ctx, SourceNode *node, SourceExpectedType expected) {
    if (!expected.present || !node || !source_is_name(node) ||
        !xr_xir_type_is_array(&ctx->types, expected.type) || !source_text_same(ctx,node,source_variable_form(ctx, node).name,"Array"))
        return false;
    /* A binding inferred from its initializer has a fixed type at reassignment.
     * Inferred hints from other collection elements cannot select the owner. */
    if (expected.inferred) {
        const SourceExpression *site = ctx->active_expression, *assignment = site ? site->parent : NULL;
        if (!assignment || !source_is_name_assignment(ctx, assignment->syntax) ||
            source_assignment_form(ctx, assignment->syntax).value != site->syntax) return false;
        const SourceName *binding = visible_name(ctx, source_assignment_form(ctx, assignment->syntax).name);
        if (!binding || binding->type != expected.type) return false;
    }
    return !source_native_type_shadowed(ctx, "Array");
}
static bool source_array_static_type(SourceContext *ctx, SourceNode *node, XrXirType context, XrXirType *type) {
    XrXirType element = XR_XIR_UNIT;
    if (source_is_name(node)) {
        element = xr_xir_array_element(&ctx->types, context);
    } else {
        SourceNewExprForm space = source_new_expr_form(ctx, node);
        if (space.module_name || space.arg_count || space.type_arg_count != 1 || !space.type_args)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array static namespace requires one element type");
        if (!source_type(ctx, space.type_args[0], &element)) return false;
    }
    return source_array_element_type(ctx, element, type) &&
        source_native_array_declaration(ctx) && source_query_target_token_reference(ctx,node, ctx->array_declaration, XR_XIR_SOURCE_TYPE_USE);
}
static bool source_array_static_call(SourceContext *ctx, SourceNode *node, XrXirType context, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    const XrNativeMemberDeclaration *member = source_array_member(ctx, call.callee, access.name);
    if (!member || member->operation != XR_NATIVE_OPERATION_ARRAY_WITH_CAPACITY ||
        !member->is_static || !member->is_method || call.type_arg_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0355: this Array function takes other arguments");
    XrXirType type = XR_XIR_UNIT,parameter=XR_XIR_I64; SourceValue capacity;uint32_t supplied;
    if (!source_array_static_type(ctx, access.object, context, &type) ||
        !source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&parameter,.minimum=1,.maximum=1,
        .values=&capacity,.supplied=&supplied,.diagnostic="E0355: this Array function takes other arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
    if (capacity.type != XR_XIR_I64)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "the capacity of an array must be i64");
    return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_WITH_CAPACITY, type,
        {capacity.id, 0}, {0}, 0, {0}}, value) && source_array_member_reference(ctx, node, member) &&
        source_array_call_signature(ctx,node,&(SourceNativeCallShape){type,&capacity.type,1},value->type);
}
static SourceName *source_array_root(SourceContext *ctx, SourceNode *node) {
    if (!node || !source_is_name(node)) return NULL;
    SourceName *root = visible_name(ctx, source_variable_form(ctx, node).name);
    return root && (root->kind == SOURCE_LOCAL || root->kind == SOURCE_SLOT) &&
        xr_xir_type_is_array(&ctx->types, root->type) ? root : NULL;
}
static bool source_array_read_place(SourceContext *ctx, SourceNode *node, SourceName *root, SourceValue *place) {
    if(root&&root->kind==SOURCE_SLOT&&root->module!=ctx->bodies[ctx->function].module&&ctx->history)
        return source_query_reference(ctx,node,root,root,XR_XIR_SOURCE_READ)&&source_binding_read(ctx,root,place);
    XrXirTypedBodyBinding binding={0};if(root&&!source_hir_binding_receive(ctx,node,root,&binding))return false;
    XrXirTypedPlaceAction action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_BORROW_ROOT,.root=binding},&action))return false;
    if(!source_query_reference(ctx,node,root,root,XR_XIR_SOURCE_READ))return false;
    uint32_t before=ctx->bodies[ctx->function].count;bool ok;
    if(action.operation==XR_XIR_SLOT_PLACE)
        ok=source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{0},{0},action.immediate,{0}},place);
    else if (!root->mutable && !root->lent) {
        /* The read-only place action already proved that this local has
         * storage. It cannot provide a mutable binding reference. */
        *place = (SourceValue){.id=action.location, .type=action.type};
        ok = true;
    } else {
        SourceValue storage={0};ok=source_binding_root(ctx,root,&storage);
        *place=(SourceValue){.id=storage.id,.type=action.type};
        before=ctx->bodies[ctx->function].count;
    }
    if(!ok||!source_hir_place_emitted(ctx,&action,place,before))return false;
    place->place=action.place;return true;
}
static bool source_array_plain_index(SourceContext *ctx, SourceNode *index) {
    if (!index) return false;
    if (source_is(index, XR_HIR_NODE_INT)) return true;
    if (source_operator(index) == XR_HIR_NEGATE && source_only(ctx, index) &&
        source_is(source_only(ctx, index), XR_HIR_NODE_INT)) return true;
    if (!source_is_name(index)) return false;
    SourceName *name = visible_name(ctx, source_variable_form(ctx, index).name);
    /* A module slot can still be uninitialized in a call made by its initializer. */
    return name && name->kind == SOURCE_LOCAL && name->type == XR_XIR_I64;
}
static bool source_array_receiver(SourceContext *ctx, SourceNode *node, SourceNode *index,
    bool writable, SourceValue *value) {
    SourceName *root = source_array_root(ctx, node);
    if (writable) return source_value_place(ctx,node,value);
    if (root && (root->mutable || root->lent || root->kind == SOURCE_SLOT) &&
        (!index || source_array_plain_index(ctx, index)))
        return source_array_read_place(ctx, node, root, value);
    return expression(ctx, node, value);
}
static bool source_array_spread_literal(SourceContext *ctx, SourceNode *node,
    SourceExpectedType expected, SourceValue *value);
/* The program tree chose the element type from all elements. */
static bool source_array_known_element(SourceContext *ctx, const SourceNode *node, SourceExpectedType *output) {
    SourceExpectedType known;
    if (!source_known_type(ctx, node, &known)) return false;
    if (known.present && xr_xir_type_is_array(&ctx->types, known.type))
        *output = (SourceExpectedType){true, xr_xir_array_element(&ctx->types, known.type), true};
    return true;
}
/* A fixed array owns its length in the type, so a literal either repeats one
 * value exactly length times or lists exactly length elements. Both spellings
 * evaluate every element against the element type before one construction. */
static bool source_fixed_array_literal(SourceContext *ctx, SourceNode *node,
    SourceExpectedType expected, SourceValue *value) {
    SourceArrayLiteralForm literal = source_array_literal_form(ctx, node);
    uint32_t length = xr_xir_fixed_array_length(&ctx->types, expected.type);
    XrXirType element = xr_xir_fixed_array_element(&ctx->types, expected.type);
    if (expected.present && (!length || !xr_xir_fixed_array_value_element(&ctx->types,element)))
        return source_fail_feature(ctx, node, XR_XIR_BAD_TYPE, "this fixed array element");
    SourceExpectedType element_type = {expected.present, element, expected.inferred};
    if (literal.is_repeat) {
        uint32_t count;
        if (!source_fixed_count(ctx, literal.repeat_count, &count)) return false;
        if (expected.present && count != length)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "fixed array repeat length does not match its type");
        SourceValue fill = {0};
        if (!source_collection_expression(ctx, literal.repeat_value, element_type,
            !expected.present || expected.inferred, &fill)) return false;
        if (!expected.present) {
            if (!xr_xir_fixed_array_value_element(&ctx->types,fill.type))
                return source_fail_feature(ctx, node, XR_XIR_BAD_TYPE, "this fixed array element");
            if (!source_fixed_type(ctx, node, fill.type, count, &expected.type)) return false;
            length = count;
        } else if (fill.type != element)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "fixed array repeat value must have the element type");
        SourceValue *elements = source_alloc(ctx, length, sizeof(*elements));
        if (!elements) return false;
        for (uint32_t i = 0; i < length; ++i) elements[i] = fill;
        return source_recipe_group(ctx, (XrXirInstruction){.op = XR_XIR_FIXED_ARRAY_NEW,
            .type = expected.type}, elements, length, value);
    }
    if (literal.count < 0 || (literal.count && !literal.elements))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this form of fixed array literal is not supported");
    if ((uint32_t)literal.count != length)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "fixed array literal element count does not match its length");
    SourceValue *elements = source_alloc(ctx, length, sizeof(*elements));
    if (!elements) return false;
    for (uint32_t i = 0; i < length; ++i) {
        if (!source_collection_expression(ctx, literal.elements[i], element_type, expected.inferred, &elements[i]))
            return false;
        if (elements[i].type != element)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "fixed array literal element must have the element type");
    }
    return source_recipe_group(ctx, (XrXirInstruction){.op = XR_XIR_FIXED_ARRAY_NEW,
        .type = expected.type}, elements, length, value);
}
static bool source_array_literal(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, SourceValue *value) {
    SourceArrayLiteralForm literal = source_array_literal_form(ctx, node);
    if ((!expected.present && literal.is_repeat) ||
        (expected.present && xr_xir_type_is_fixed_array(&ctx->types, expected.type)))
        return source_fixed_array_literal(ctx, node, expected, value);
    if (literal.is_repeat || literal.count < 0 ||
        (literal.count && !literal.elements))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this form of array literal is not supported");
    if (expected.present && !xr_xir_type_is_array(&ctx->types, expected.type))
        return source_fail_types(ctx, node, XR_XIR_BAD_TYPE,
            "E0352: an array literal cannot be a value of the type that this place needs", expected.type, NULL, expected.type);
    for (int i = 0; i < literal.count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (literal.elements[i] && source_is(literal.elements[i], XR_HIR_NODE_SPREAD))
            return source_array_spread_literal(ctx,node,expected,value);
    }
    SourceExpectedType element = {expected.present,XR_XIR_UNIT, expected.inferred};
    if (expected.present) element.type = xr_xir_array_element(&ctx->types,expected.type);
    else if (!source_array_known_element(ctx, node, &element)) return false;
    if (!literal.count && !element.present)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0365: empty Array literal needs an element context");
    SourceValue *elements = literal.count ? source_alloc(ctx, (size_t) literal.count, sizeof(*elements)) : NULL;
    XrXirTypedCollectionEntry *entries=literal.count?source_alloc(ctx,(size_t)literal.count,sizeof(*entries)):NULL;
    if (literal.count && (!elements || !entries)) return false;
    for (int i = 0; i < literal.count; ++i) {
        if (!source_collection_expression(ctx,literal.elements[i],element,!expected.present || expected.inferred,&elements[i])) return false;
        if (!i && !element.present) {
            element = (SourceExpectedType){true,elements[i].type, true};
            if (!source_settle(ctx, &element.type) ||
                !source_expression_convert(ctx, literal.elements[i], element, &elements[i])) return false;
        }
        if(!i && expected.inferred && elements[i].type!=element.type) {
            element=(SourceExpectedType){true,elements[i].type,true};expected.present=false;
        }
        entries[i]=(XrXirTypedCollectionEntry){.value=elements[i].type};
    }
    XrXirTypedCollectionInput input={.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=expected.type,.has_expected=expected.present,
        .entries=entries,.count=(uint32_t)literal.count};
    XrXirTypedCollection checked={0};XrXirTypedCollectionError error={0};
    XrXirStatus status=xr_xir_typed_collection_check(&ctx->compile,&ctx->types,&input,ctx->request,&checked,&error);
    if(status==XR_XIR_BAD_TYPE && (!expected.present || expected.inferred) && error.kind==XR_XIR_TYPED_COLLECTION_VALUE_TYPE) {
        if(!expected.present && xr_xir_type_is_class(&ctx->types,error.expected) &&
            xr_xir_type_is_class(&ctx->types,error.actual)) {
            XrXirTypedArrayInterface shared={0};
            status=xr_xir_typed_array_shared_interface(&ctx->compile,&ctx->types,&ctx->implementations,&input,ctx->request,&shared);
            if(status!=XR_XIR_OK)return source_fail(ctx,node,status,status==XR_XIR_UNSUPPORTED?
                "interface array requires a non-exported interface without parents and non-exported classes without subclasses":
                "Array interface witness lookup failed");
            if(shared.declaration) {
                bool converted=source_interface_array(ctx,node,&shared,elements,entries);
                xr_xir_typed_array_interface_free(&shared);
                if(!converted)return false;
                status=xr_xir_typed_collection_check(&ctx->compile,&ctx->types,&input,ctx->request,&checked,&error);
            } else status=XR_XIR_BAD_TYPE;
        }
        if(status==XR_XIR_BAD_TYPE)return source_collection_type_failure(ctx,node,&input,error);
    }
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"the elements of an array literal need one type");
    element.type=checked.value;
    XrXirType array = XR_XIR_UNIT;
    if (!source_array_element_type(ctx, element.type, &array) || !source_native_array_declaration(ctx)) return false;
    if (!source_collection_construct(ctx,node,&input,array,elements,(uint32_t)literal.count,0,value)) return false;
    /* Literal brackets imply Array without spelling a type name. */
    return source_query_target_selected_reference(ctx,source_query_range(ctx,node,NULL),
        (XrXirSourceRange){ctx->module,0,0,0,0},ctx->array_declaration,XR_XIR_SOURCE_TYPE_USE);
}
static bool source_default_value(SourceContext *ctx, SourceNode *node, XrXirType type, SourceValue *value);
/* `Array<T>()` is empty, `Array<T>(n)` and `Array<T>(n, fill)` hold n copies of the fill or of the
 * element default, and `Array<T>([...])` is the literal. Only governed Array declarations use these recipes. */
static bool source_array_construct(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceNewExprForm call = source_new_expr_form(ctx, node);
    if (call.is_type_namespace || call.module_name || !call.class_name ||
        !source_text_same(ctx, NULL, call.class_name, "Array") || source_native_type_shadowed(ctx, "Array"))
        return source_fail_feature(ctx, node, XR_XIR_BAD_STRUCTURE, "this built-in construction syntax");
    if (call.type_arg_count != 1 || !call.type_args || call.arg_count < 0 || call.arg_count > 2 ||
        (call.arg_count && !call.arguments))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array construction takes one element type and at most a length and a fill");
    for (int a = 0; a < call.arg_count; ++a) {
        /* A name such as `capacity` would promise something else than n values. */
        if (call.arg_labels && call.arg_labels[a].name)
            return source_fail_at(ctx, call.arg_labels[a].span.line, call.arg_labels[a].span.column, XR_XIR_BAD_TYPE,
                "E0327: the length and the fill of an Array construction have no names; "
                "`Array<T>.withCapacity(n)` makes an empty Array with room for n values");
        if (call.arg_accesses && call.arg_accesses[a] != XR_CALL_ARG_PLAIN)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array construction arguments are values");
    }
    XrXirType element, array;
    if (!source_type(ctx, call.type_args[0], &element) || !source_array_element_type(ctx, element, &array) ||
        !source_native_array_declaration(ctx)) return false;
    if (call.arg_count == 1 && source_is_array(call.arguments[0])) {
        if (!source_array_literal(ctx, call.arguments[0], (SourceExpectedType){true, array, false}, value)) return false;
        if (value->type != array) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0352: an element has another type than the array");
        return true;
    }
    bool ok;
    if (!call.arg_count) ok = source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_ARRAY_NEW, array, {0}, {0}, 0, {0}}, NULL, 0, value);
    else {
        SourceValue length, fill;
        if (!source_expression(ctx, call.arguments[0], (SourceExpectedType){true, XR_XIR_I64, false}, &length)) return false;
        if (length.type != XR_XIR_I64) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array length must be i64");
        if (call.arg_count == 2) {
            if (!source_expression(ctx, call.arguments[1], (SourceExpectedType){true, element, false}, &fill)) return false;
            if (fill.type != element) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array fill must have the element type");
        } else if (!source_default_value(ctx, node, element, &fill)) return false;
        ok = source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_REPEAT, array, {length.id, fill.id}, {0}, 0, {0}}, value);
    }
    return ok && source_query_target_token_reference(ctx,node,
        ctx->array_declaration, XR_XIR_SOURCE_TYPE_USE);
}
static bool source_array_get_values(SourceContext *ctx, SourceNode *node, SourceValue array,
    SourceValue at, const XrNativeMemberDeclaration *member, SourceValue *value) {
    if (!member) member = source_array_member(ctx, node, "get");
    if (!member || member->operation != XR_NATIVE_OPERATION_ARRAY_GET) return false;
    XrXirTypedPlaceAction action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_INDEX_READ,.parent=array.place,
        .type=array.type,.base=array.id,.key=at.type,.selector=at.id},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{array.id,at.id},{0},0,{0}},value)&&
        source_hir_place_emitted(ctx,&action,value,before)&&source_array_member_reference(ctx,node,member)&&
        source_array_call_signature(ctx,node,&(SourceNativeCallShape){array.type,&at.type,1},value->type);
}
static bool source_array_get(SourceContext *ctx, SourceNode *node, SourceNode *receiver, SourceNode *index,
    const SourceValue *evaluated, const XrNativeMemberDeclaration *member, SourceValue *value) {
    SourceValue array = {0}, at;
    if (evaluated) array = *evaluated;
    else if (!source_array_receiver(ctx, receiver, index, false, &array)) return false;
    XrXirTypedPlaceAction shape;
    return source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_ARRAY_SHAPE,
            .failure=array.type==XR_XIR_STRING?SOURCE_STRING_INDEX:NULL,
            .parent=array.place,.type=array.type,.base=array.id},&shape) &&
        source_hir_place_emitted(ctx,&shape,NULL,ctx->bodies[ctx->function].count) &&
        source_expression(ctx,index,(SourceExpectedType){true,shape.key,false},&at) &&
        source_array_get_values(ctx,node,array,at,member,value);
}
static bool source_array_set_values(SourceContext *ctx,SourceNode *node,SourceValue *args,
    const XrXirTypedPlaceAction *action) {
    const XrNativeMemberDeclaration *member=source_array_member(ctx,node,"set");
    if(!member||member->operation!=XR_NATIVE_OPERATION_ARRAY_SET)return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_recipe_group(ctx,(XrXirInstruction){action->operation,action->type,{0},{0},0,{0}},args,3,NULL)&&
        source_hir_place_emitted(ctx,action,NULL,before)&&source_array_member_reference(ctx,node,member)&&
        source_array_call_signature(ctx,node,&(SourceNativeCallShape){args[0].type,
            (XrXirType[]){args[1].type,args[2].type},2},XR_XIR_UNIT);
}
#include "xxir_source_byte_array.inc.c"
#include "xxir_source_library_members.inc.c"
/* The text of an element is what `print` shows, for the types without parts. */
static bool source_array_joins(SourceContext *ctx, SourceNode *node, XrXirType element) {
    XrXirTypeDescription enumeration = {0};
    if (element == XR_XIR_STRING || element == XR_XIR_BOOL || element == XR_XIR_RUNE || xr_xir_type_is_number(element))
        return true;
    if (xr_xir_type_is_enum(&ctx->types, element) && !source_interface_value(ctx, element)) {
        const XrXirStatus status = xr_xir_compile_type_description(&ctx->compile, &ctx->types, element, &enumeration);
        if (status != XR_XIR_OK) return source_fail(ctx, node, status, "enum identity requires a declared enum type");
        if (!enumeration.field_count && !enumeration.instance->argument_count) return true;
    }
    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "join requires string, number, bool, rune or plain enum elements");
}
static const XrHirDefinition *source_comparison_owner(SourceContext *, XrXirType);

/* The elements that have an order of their own. */
static bool source_array_sorts(SourceContext *ctx, SourceNode *node, XrXirType element) {
    if (element == XR_XIR_STRING || element == XR_XIR_BOOL || element == XR_XIR_RUNE || xr_xir_type_is_number(element))
        return true;
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    /* A nominal implementation can have conditions on its arguments.
     * Ask for the same proof as a call to the ordering selector. */
    const XrHirDefId less = ctx->tree->view.library[XR_HIR_LIBRARY_LESS];
    const SourceName *selector = less ? source_tree_name(ctx, less) : NULL;
    XrXirStatus status;
    const XrXirTypeNode *row = xr_xir_type_node(&ctx->types, element);
    if (selector && row && (row->kind == XR_XIR_TYPE_NOMINAL || row->kind == XR_XIR_TYPE_TUPLE)) {
        XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_FUNCTION, ctx->function, 0}};
        XrXirConstraintUse use = {&module, {XR_XIR_CONTEXT_FUNCTION, selector->index, 0}, 0, &element, 1};
        status = xir_compile_constraints_prove_controlled(&ctx->compile, &proof, &use, ctx->request);
    } else {
        status = xr_xir_compile_type_constraints(&ctx->compile, &module, ctx->function, element,
            (XrXirConstraint){.markers = XR_XIR_CONSTRAINT_COMPARABLE});
    }
    if (status == XR_XIR_BAD_TYPE && row && row->kind == XR_XIR_TYPE_NOMINAL && row->nominal.argument_count) {
        const XrHirDefinition *owner = source_comparison_owner(ctx, element);
        if (owner && (owner->comparisons & (XR_HIR_HAS_LESS | XR_HIR_DERIVES_LESS)))
            return source_fail_types(ctx, node, status, "E0358: sorting requires 'Comparable', which includes 'Equal'",
                element, NULL, element);
    }
    return status == XR_XIR_OK || source_fail(ctx, node, status,
        "`sort` without a comparison function needs string, number, bool or rune elements, or a type with 'operator <'");
}
static bool source_array_comparator(SourceContext *ctx, SourceNode *argument) {
    if (!argument || !argument->row.type) return true;
    const XrXirTypeNode *signature = xr_xir_callable_signature(ctx->tree->view.pool,
        xr_hir_type_of(argument->row.type));
    if (signature && signature->parameter_count == 2 && xr_xir_type_is_integer(signature->result))
        return source_fail(ctx, argument, XR_XIR_BAD_TYPE,
            "E0324: the comparison function of `sort` must return `bool`, for example `a.age < b.age`");
    return true;
}
static bool source_array_call(SourceContext *ctx, SourceNode *node, const SourceValue *evaluated,
    SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    const XrNativeMemberDeclaration *member = source_array_member(ctx, call.callee, access.name);
    if (!member) return false;
    if (member->is_static || !member->is_method)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array call requires an instance method");
    if (member->function) {
        SourceValue array;
        if (member->receiver == XR_NATIVE_RECEIVER_REF) {
            if (!source_lent_receiver(ctx, access.object, &array)) return false;
        } else if (evaluated) array = *evaluated;
        else if (!expression(ctx, access.object, &array)) return false;
        const XrXirType element = xr_xir_array_element(&ctx->types, xr_xir_contents(&ctx->types, array.type));
        return (!source_text_same(ctx, node, member->name, "join") || source_array_joins(ctx, node, element)) &&
            (!source_text_same(ctx, node, member->name, "sort") || (call.arg_count ?
                call.arg_count != 1 || source_array_comparator(ctx, call.arguments[0]) :
                source_array_sorts(ctx, node, element))) &&
            source_library_member_call(ctx, node, &array, (SourceSubstitution){&element, 1}, value);
    }
    if (call.type_arg_count || call.arg_count<0 ||
        (call.arg_count && !call.arguments))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this Array method takes other arguments");
    switch (member->operation) {
    case XR_NATIVE_OPERATION_ARRAY_TO_STRING: {
        if (call.arg_count)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array toString takes no arguments");
        SourceValue array;
        if (evaluated) array = *evaluated;
        else if (!expression(ctx, access.object, &array)) return false;
        return source_scalar_text(ctx, node, array, XR_XIR_TYPED_CAST_TEXT, value) &&
            source_array_member_reference(ctx, node, member) &&
            source_array_call_signature(ctx, node, &(SourceNativeCallShape){array.type, NULL, 0}, value->type);
    }
    case XR_NATIVE_OPERATION_ARRAY_BYTE_APPEND: case XR_NATIVE_OPERATION_ARRAY_BYTE_REPEAT:
        return source_byte_array_call(ctx,node,member,value);
    case XR_NATIVE_OPERATION_ARRAY_CUT: {
        SourceValue args[3]; uint32_t supplied;
        const XrXirType parameters[] = {XR_XIR_I64, XR_XIR_I64};
        return source_value_place(ctx, access.object, &args[0]) &&
            source_native_read_arguments(ctx, node, &(SourceNativeReadInput){.parameters = parameters, .minimum = 2,
                .maximum = 2, .values = &args[1], .supplied = &supplied,
                .diagnostic = "this Array method takes other arguments", .native_owner = XR_NATIVE_DECLARATION_ARRAY}) &&
            source_recipe_group(ctx, (XrXirInstruction){XR_XIR_ARRAY_CUT, XR_XIR_UNIT, {0}, {0}, 0, {0}}, args, 3, value) &&
            source_array_member_reference(ctx, node, member) &&
            source_array_call_signature(ctx, node, &(SourceNativeCallShape){args[0].type, parameters, 2}, value->type);
    }
    case XR_NATIVE_OPERATION_ARRAY_CHECK_RANGE: {
        SourceValue array, range[3]; uint32_t supplied;
        const XrXirType parameters[] = {XR_XIR_I64, XR_XIR_I64};
        return expression(ctx, access.object, &array) &&
            source_native_read_arguments(ctx, node, &(SourceNativeReadInput){.parameters = parameters, .minimum = 2,
                .maximum = 2, .values = range, .supplied = &supplied,
                .diagnostic = "this Array method takes other arguments", .native_owner = XR_NATIVE_DECLARATION_ARRAY}) &&
            source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_ARRAY_LEN, .type = XR_XIR_I64,
                .args = {array.id}}, &range[2]) &&
            source_recipe_group(ctx, (XrXirInstruction){.op = XR_XIR_RANGE_CHECK, .type = XR_XIR_UNIT}, range, 3, value) &&
            source_array_member_reference(ctx, node, member) &&
            source_array_call_signature(ctx, node, &(SourceNativeCallShape){array.type, parameters, 2}, value->type);
    }
    case XR_NATIVE_OPERATION_ARRAY_RESERVE: {
        SourceValue root, capacity, current, candidate;XrXirType parameter=XR_XIR_I64;uint32_t supplied;
        if (!source_value_place(ctx, access.object, &root) ||
            !source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&parameter,.minimum=1,.maximum=1,
        .values=&capacity,.supplied=&supplied,.diagnostic="this Array method takes other arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
        if (!xr_xir_type_is_array(&ctx->types, root.type) || capacity.type != XR_XIR_I64)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "`reserve` takes an i64");
        /* Arguments may rebind the root, so read the current value only after them. */
        return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_READ, root.type,
                {root.id, 0}, {0}, 0, {0}}, &current) &&
            source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_RESERVE, root.type,
                {current.id, capacity.id}, {0}, 0, {0}}, &candidate) &&
            source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_WRITE, XR_XIR_UNIT,
                {root.id, candidate.id}, {0}, 0, {0}}, NULL) &&
            source_array_member_reference(ctx, node, member) && (*value = candidate, true) &&
            source_array_call_signature(ctx,node,&(SourceNativeCallShape){root.type,&capacity.type,1},value->type);
    }
    case XR_NATIVE_OPERATION_ARRAY_GET: case XR_NATIVE_OPERATION_ARRAY_SET: {
        bool setting=member->operation==XR_NATIVE_OPERATION_ARRAY_SET;
        SourceValue args[3];uint32_t supplied;
        if (setting) {
            if (!source_array_receiver(ctx,access.object,NULL,true,&args[0])) return false;
        } else if (evaluated) args[0]=*evaluated;
        else if (call.arg_count==1 && call.arguments[0] && !source_is(call.arguments[0], XR_HIR_NODE_SPREAD)) {
            if (!source_array_receiver(ctx,access.object,call.arguments[0],false,&args[0])) return false;
        } else if (!expression(ctx,access.object,&args[0])) return false;
        XrXirTypedPlaceAction shape;
        if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_ARRAY_SHAPE,.parent=args[0].place,
            .type=args[0].type,.base=args[0].id,.failure="Array method receiver is not an Array"},&shape)||
            !source_hir_place_emitted(ctx,&shape,NULL,ctx->bodies[ctx->function].count))return false;
        XrXirType parameters[]={shape.key,shape.type};
        uint32_t count=setting ? 2u : 1u;
        if (member->parameter_count!=count || !source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=parameters,.minimum=count,.maximum=count,
        .values=&args[1],.supplied=&supplied,.diagnostic="this Array method takes other arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
        XrXirTypedPlaceAction action;
        if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=setting?XR_XIR_TYPED_PLACE_INDEX_WRITE:XR_XIR_TYPED_PLACE_INDEX_READ,
            .parent=args[0].place,.type=args[0].type,.base=args[0].id,.key=args[1].type,.selector=args[1].id,
            .value=setting?args[2].type:XR_XIR_UNIT,.value_id=setting?args[2].id:0},&action))return false;
        uint32_t before=ctx->bodies[ctx->function].count;
        return (setting?source_recipe_group(ctx,(XrXirInstruction){action.operation,action.type,{0},{0},0,{0}},args,3,value):
            source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{args[0].id,args[1].id},{0},0,{0}},value))&&
            source_hir_place_emitted(ctx,&action,setting?NULL:value,before)&&source_array_member_reference(ctx,node,member);
    }
    case XR_NATIVE_OPERATION_ARRAY_PUSH: {
        SourceValue place, input;uint32_t supplied;
        SourceName *root=source_array_root(ctx,access.object);
        if(root && root->kind==SOURCE_SLOT && root->module!=ctx->bodies[ctx->function].module && ctx->history) {
            if(!root->mutable)return source_fail(ctx,access.object,XR_XIR_BAD_TYPE,"push requires a mutable Array binding");
            SourceName saved=*root;XrXirType element=xr_xir_array_element(&ctx->types,saved.type);
            return source_query_reference(ctx,access.object,root,root,XR_XIR_SOURCE_READ_WRITE) &&
                source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&element,.minimum=1,.maximum=1,
        .values=&input,.supplied=&supplied,.diagnostic="this Array method takes other arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY}) &&
                source_history_binding_push(ctx,&saved,input,value) && source_array_member_reference(ctx,node,member);
        }
        if (!source_array_receiver(ctx, access.object, NULL, true, &place)) return false;
        XrXirType parameter=xr_xir_array_element(&ctx->types,place.type);
        if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&parameter,.minimum=1,.maximum=1,
        .values=&input,.supplied=&supplied,.diagnostic="this Array method takes other arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
        return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_PUSH, XR_XIR_UNIT, {place.id, input.id}, {0}, 0, {0}}, value) &&
            source_array_member_reference(ctx, node, member) &&
            source_array_call_signature(ctx,node,&(SourceNativeCallShape){place.type,&input.type,1},value->type);
    }
    default: return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array member operation is not implemented");
    }
}
static bool source_length(SourceContext *ctx, SourceNode *node,
    const XrCoreIntrinsicDesc *descriptor, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (!descriptor || descriptor->id != XR_CORE_BUILTIN_LEN || !xr_core_intrinsic_descriptor_validate(descriptor) ||
        call.arg_count != 1 || call.type_arg_count ||
        (call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "len takes one value");
    SourceValue array;
    const SourceNode *previous = ctx->byte_length_operand;
    ctx->byte_length_operand = call.arguments[0];
    bool received = source_array_receiver(ctx, call.arguments[0], NULL, false, &array);
    ctx->byte_length_operand = previous;
    if (!received) return false;
    uint32_t view_kind=0;XrXirType view_element=XR_XIR_UNIT;
    bool view=source_view_shape(ctx,array.type,&view_kind,&view_element);
    bool range=source_range_is(ctx,array.type);
    if(ctx->diagnostic.status!=XR_XIR_OK) return false;
    if (array.type != XR_XIR_STRING && !xr_xir_type_is_array(&ctx->types, array.type) &&
        !xr_xir_type_is_map(&ctx->types, array.type) && !xr_xir_type_is_set(&ctx->types, array.type) &&
        !xr_xir_type_is_fixed_array(&ctx->types,array.type) && !view && !range)
        return source_mem_length(ctx,node,array,value);
    const uint32_t declaration = source_intrinsic_declaration(ctx, descriptor, XR_XIR_I64, 1);
    if (!declaration) return false;
    return (range?source_range_length(ctx,node,array,value):source_recipe_record(ctx, (XrXirInstruction) {array.type == XR_XIR_STRING ? XR_XIR_STRING_LEN : xr_xir_type_is_fixed_array(&ctx->types,array.type) ? XR_XIR_FIXED_ARRAY_LEN : view || xr_xir_type_is_array(&ctx->types, array.type) ? XR_XIR_ARRAY_LEN : XR_XIR_HASH_LEN, XR_XIR_I64, {array.id, 0}, {0}, 0, {0}}, value)) &&
        source_query_target_token_reference(ctx,call.callee,
            declaration, XR_XIR_SOURCE_CALL);
}
