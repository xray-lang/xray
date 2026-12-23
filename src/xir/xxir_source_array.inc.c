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
    if (!member || !member->is_public || member->operation == XR_NATIVE_OPERATION_NONE) {
        source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array member has no admitted value-operation contract");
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
    return node && source_form(ctx, node) == AST_NEW_EXPR && source_new_expr_form(ctx, node).is_type_namespace &&
        source_new_expr_form(ctx, node).class_name && source_text_same(ctx, NULL, source_new_expr_form(ctx, node).class_name, "Array") &&
        !source_native_type_shadowed(ctx, "Array");
}
static bool source_array_contextual_receiver(SourceContext *ctx, SourceNode *node, SourceExpectedType expected) {
    if (!expected.present || expected.infer_result || !node || source_form(ctx, node) != AST_VARIABLE ||
        !xr_xir_type_is_array(&ctx->types, expected.type) || !source_text_same(ctx,node,source_variable_form(ctx, node).name,"Array"))
        return false;
    /* A binding inferred from its initializer has a fixed type at reassignment.
     * Inferred hints from other collection elements cannot select the owner. */
    if (expected.inferred) {
        const SourceExpressionPlan *site = ctx->active_expression;
        while (site && site->parent && source_form(ctx, site->parent->syntax) == AST_GROUPING) site = site->parent;
        const SourceExpressionPlan *assignment = site ? site->parent : NULL;
        if (!assignment || source_form(ctx, assignment->syntax) != AST_ASSIGNMENT || assignment->left != site ||
            !assignment->binding || assignment->binding->type != expected.type) return false;
    }
    return !source_native_type_shadowed(ctx, "Array");
}
static bool source_array_static_type(SourceContext *ctx, SourceNode *node, XrXirType context, XrXirType *type) {
    XrXirType element = XR_XIR_UNIT;
    if (source_form(ctx, node) == AST_VARIABLE) {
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
        !member->is_static || !member->is_method || call.type_arg_count || call.default_arg_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array static member requires its declared ordinary arguments");
    XrXirType type = XR_XIR_UNIT,parameter=XR_XIR_I64; SourceValue capacity;uint32_t supplied;
    if (!source_array_static_type(ctx, access.object, context, &type) ||
        !source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&parameter,.minimum=1,.maximum=1,
        .values=&capacity,.supplied=&supplied,.diagnostic="Array static member requires its declared ordinary arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
    if (capacity.type != XR_XIR_I64)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array capacity must be exact i64");
    return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_WITH_CAPACITY, type,
        {capacity.id, 0}, {0}, 0, {0}}, value) && source_array_member_reference(ctx, node, member) &&
        source_array_call_signature(ctx,node,&(SourceNativeCallShape){type,&capacity.type,1},value->type);
}
static SourceName *source_array_root(SourceContext *ctx, SourceNode *node) {
    if (!node || source_form(ctx, node) != AST_VARIABLE) return NULL;
    SourceName *root = visible_name(ctx, source_variable_form(ctx, node).name);
    return root && (root->kind == SOURCE_LOCAL || root->kind == SOURCE_SLOT) &&
        xr_xir_type_is_array(&ctx->types, root->type) ? root : NULL;
}
static bool source_array_read_place(SourceContext *ctx, SourceNode *node, SourceName *root, SourceValue *place) {
    if(root&&root->kind==SOURCE_SLOT&&root->module!=ctx->bodies[ctx->function].module&&ctx->history)
        return source_query_reference(ctx,node,root,root,XR_XIR_SOURCE_READ)&&source_binding_read(ctx,root,place);
    XrXirTypedBodyBinding binding={0};if(root&&!source_hir_binding_receive(ctx,root,&binding))return false;
    XrXirTypedPlaceAction action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_BORROW_ROOT,.root=binding},&action))return false;
    if(!source_query_reference(ctx,node,root,root,XR_XIR_SOURCE_READ))return false;
    uint32_t before=ctx->bodies[ctx->function].count;bool ok;
    if(action.operation==XR_XIR_SLOT_PLACE)
        ok=source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{0},{0},action.immediate,{0}},place);
    else {
        SourceValue cell={0};ok=source_binding_cell(ctx,root,&cell)&&
            source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{cell.id,0},{0},0,{0}},place);
    }
    if(!ok||!source_hir_place_emitted(ctx,&action,place,before))return false;
    place->place=action.place;return true;
}
static bool source_array_plain_index(SourceContext *ctx, SourceNode *index) {
    if (!index) return false;
    if (source_form(ctx, index) == AST_LITERAL_INT) return true;
    if (source_form(ctx, index) == AST_UNARY_NEG && source_unary_form(ctx, index).operand &&
        source_form(ctx, source_unary_form(ctx, index).operand) == AST_LITERAL_INT) return true;
    if (source_form(ctx, index) != AST_VARIABLE) return false;
    SourceName *name = visible_name(ctx, source_variable_form(ctx, index).name);
    /* A module slot can still be uninitialized in a call made by its initializer. */
    return name && name->kind == SOURCE_LOCAL && name->type == XR_XIR_I64;
}
static bool source_array_receiver(SourceContext *ctx, SourceNode *node, SourceNode *index,
    bool writable, SourceValue *value) {
    SourceName *root = source_array_root(ctx, node);
    if (writable) return source_value_place(ctx,node,value);
    if (root && (root->mutable || root->kind == SOURCE_SLOT) &&
        (!index || source_array_plain_index(ctx, index)))
        return source_array_read_place(ctx, node, root, value);
    return expression(ctx, node, value);
}
static bool source_array_spread_literal(SourceContext *ctx, SourceNode *node,
    SourceExpectedType expected, SourceValue *value);
/* The complete element type is chosen before any element is evaluated.
 * Calls still pass their ordinary argument, visibility and ownership checks. */
static bool source_array_class_context(SourceContext *ctx,SourceArrayLiteralForm *literal,SourceExpectedType *output) {
    XrXirType common=XR_XIR_UNIT;
    for(int i=0;i<literal->count;++i) {
        SourceNode *node=literal->elements[i];
        if(!source_request_poll(ctx,node))return false;
        while(node && source_form(ctx, node)==AST_GROUPING)node=source_grouping_form(ctx, node);
        SourceExpectedType type={0};
        if(!source_ground_type(ctx,node,0,&type))return false;
        if(!type.present && node && source_form(ctx, node)==AST_CALL_EXPR) {
            SourceNode *callee=source_call_expr_form(ctx, node).callee;SourceName *symbol=NULL;
            if(callee && source_form(ctx, callee)==AST_VARIABLE)symbol=visible_name(ctx,source_variable_form(ctx, callee).name);
            else if(callee && source_form(ctx, callee)==AST_MEMBER_ACCESS && source_form(ctx, source_member_access_form(ctx, callee).object)==AST_VARIABLE) {
                SourceName *module=visible_name(ctx,source_variable_form(ctx, source_member_access_form(ctx, callee).object).name);
                if(module && module->kind==SOURCE_MODULE)symbol=imported_declaration(ctx,module,source_member_access_form(ctx, callee).name);
            }
            if(symbol && symbol->kind==SOURCE_IMPORT)symbol=imported_declaration(ctx,symbol,symbol->imported);
            if(symbol && symbol->kind==SOURCE_NOMINAL && !ctx->nominals.declarations[symbol->index].parameter_count)
                type=(SourceExpectedType){true,symbol->type,false,true};
            else if(symbol && symbol->kind==SOURCE_FUNCTION && !ctx->generics[symbol->index].parameter_count)
                type=(SourceExpectedType){true,ctx->functions[symbol->index].result,false,true};
        }
        if(!type.present || !xr_xir_type_is_class(&ctx->types,type.type))return true;
        if(!i)common=type.type;
        else {
            XrXirStatus status=xir_compile_class_common_base(&ctx->types,common,type.type,&common,ctx->request);
            /* A failed ancestry join supplies no context. Check every child
             * before diagnosing the complete set of actual element types. */
            if(status==XR_XIR_BAD_TYPE)return true;
            if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"Array class elements require one complete common ancestor");
        }
    }
    if(literal->count)*output=(SourceExpectedType){true,common,false,true};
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
    if (expected.present && (!length || !xr_xir_fixed_array_element_admitted(element)))
        return source_fail_feature(ctx, node, XR_XIR_BAD_TYPE, "this fixed array element");
    SourceExpectedType element_type = {expected.present, element, false, expected.inferred};
    if (literal.is_repeat) {
        uint32_t count;
        if (!source_fixed_count(ctx, literal.repeat_count, &count)) return false;
        if (expected.present && count != length)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "fixed array repeat length does not match its type");
        SourceValue fill = {0};
        if (!source_collection_expression(ctx, literal.repeat_value, element_type,
            !expected.present || expected.inferred, &fill)) return false;
        if (!expected.present) {
            if (!xr_xir_fixed_array_element_admitted(fill.type))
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
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "fixed array literal needs an admitted element list");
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
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array literal needs an admitted explicit element list");
    if (expected.present && !xr_xir_type_is_array(&ctx->types, expected.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array literal cannot satisfy a non-Array context");
    for (int i = 0; i < literal.count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (literal.elements[i] && source_form(ctx, literal.elements[i]) == AST_SPREAD_EXPR)
            return source_array_spread_literal(ctx,node,expected,value);
    }
    SourceExpectedType element = {expected.present,XR_XIR_UNIT, false, expected.inferred};
    if (expected.present) element.type = xr_xir_array_element(&ctx->types,expected.type);
    else if(!source_array_class_context(ctx,&literal,&element))return false;
    if (!literal.count && !element.present)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "empty Array literal needs an element context");
    SourceValue *elements = literal.count ? source_alloc(ctx, (size_t) literal.count, sizeof(*elements)) : NULL;
    XrXirTypedCollectionEntry *entries=literal.count?source_alloc(ctx,(size_t)literal.count,sizeof(*entries)):NULL;
    if (literal.count && (!elements || !entries)) return false;
    for (int i = 0; i < literal.count; ++i) {
        if (!source_collection_expression(ctx,literal.elements[i],element,!expected.present || expected.inferred,&elements[i])) return false;
        if (!i && !element.present) element = (SourceExpectedType){true,elements[i].type, false, true};
        if(!i && expected.inferred && elements[i].type!=element.type) {
            element=(SourceExpectedType){true,elements[i].type,false,true};expected.present=false;
        }
        if ((!expected.present || expected.inferred) && !source_root_join_record(ctx,&elements[i])) return false;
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
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"Array literal elements require one exact type");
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
    for (int a = 0; a < call.arg_count; ++a)
        if (call.arg_accesses && call.arg_accesses[a] != XR_CALL_ARG_PLAIN)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array construction arguments are values");
    XrXirType element, array;
    if (!source_type(ctx, call.type_args[0], &element) || !source_array_element_type(ctx, element, &array) ||
        !source_native_array_declaration(ctx)) return false;
    if (call.arg_count == 1 && source_form(ctx, call.arguments[0]) == AST_ARRAY_LITERAL) {
        if (!source_array_literal(ctx, call.arguments[0], (SourceExpectedType){true, array, false, false}, value)) return false;
        if (value->type != array) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array literal does not match the constructed element type");
        return true;
    }
    bool ok;
    if (!call.arg_count) ok = source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_ARRAY_NEW, array, {0}, {0}, 0, {0}}, NULL, 0, value);
    else {
        SourceValue length, fill;
        if (!source_plan_expression(ctx, call.arguments[0], (SourceExpectedType){true, XR_XIR_I64, false, false}, &length)) return false;
        if (length.type != XR_XIR_I64) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array length must be i64");
        if (call.arg_count == 2) {
            if (!source_plan_expression(ctx, call.arguments[1], (SourceExpectedType){true, element, false, false}, &fill)) return false;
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
            .parent=array.place,.type=array.type,.base=array.id},&shape) &&
        source_hir_place_emitted(ctx,&shape,NULL,ctx->bodies[ctx->function].count) &&
        source_plan_expression(ctx,index,(SourceExpectedType){true,shape.key,false,false},&at) &&
        source_array_get_values(ctx,node,array,at,member,value);
}
static bool source_array_set_values(SourceContext *ctx,SourceNode *node,SourceValue *args,
    const XrXirTypedPlaceAction *action,SourceValue *value) {
    const XrNativeMemberDeclaration *member=source_array_member(ctx,node,"set");
    if(!member||member->operation!=XR_NATIVE_OPERATION_ARRAY_SET)return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    if(!source_recipe_group(ctx,(XrXirInstruction){action->operation,action->type,{0},{0},0,{0}},args,3,NULL)||
        !source_hir_place_emitted(ctx,action,NULL,before)||!source_array_member_reference(ctx,node,member)||
        !source_array_call_signature(ctx,node,&(SourceNativeCallShape){args[0].type,
            (XrXirType[]){args[1].type,args[2].type},2},XR_XIR_UNIT))return false;
    *value=args[2];return true;
}
#include "xxir_source_byte_array.inc.c"
static bool source_array_call(SourceContext *ctx, SourceNode *node, const SourceValue *evaluated, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    const XrNativeMemberDeclaration *member = source_array_member(ctx, call.callee, access.name);
    if (!member) return false;
    if (member->is_static || !member->is_method)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array call requires an instance method");
    SourceArrayRecipe recipe = source_array_recipe(member->operation);
    if (recipe != SOURCE_ARRAY_NONE)
        return source_array_member_reference(ctx, node, member) &&
            source_array_recipe_call(ctx, node, recipe, evaluated, value);
    if (call.type_arg_count || call.default_arg_count || call.arg_count<0 ||
        (call.arg_count && !call.arguments))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array method requires its declared arguments");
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
    case XR_NATIVE_OPERATION_ARRAY_RESERVE: {
        SourceValue root, capacity, current, candidate;XrXirType parameter=XR_XIR_I64;uint32_t supplied;
        if (!source_value_place(ctx, access.object, &root) ||
            !source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&parameter,.minimum=1,.maximum=1,
        .values=&capacity,.supplied=&supplied,.diagnostic="Array method requires its declared arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
        if (!xr_xir_type_is_array(&ctx->types, root.type) || capacity.type != XR_XIR_I64)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array reserve requires an Array place and exact i64");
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
        else if (call.arg_count==1 && call.arguments[0] && source_form(ctx, call.arguments[0])!=AST_SPREAD_EXPR) {
            if (!source_array_receiver(ctx,access.object,call.arguments[0],false,&args[0])) return false;
        } else if (!expression(ctx,access.object,&args[0])) return false;
        XrXirTypedPlaceAction shape;
        if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_ARRAY_SHAPE,.parent=args[0].place,
            .type=args[0].type,.base=args[0].id,.failure="Array method receiver is not an Array"},&shape)||
            !source_hir_place_emitted(ctx,&shape,NULL,ctx->bodies[ctx->function].count))return false;
        XrXirType parameters[]={shape.key,shape.type};
        uint32_t count=setting ? 2u : 1u;
        if (member->parameter_count!=count || !source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=parameters,.minimum=count,.maximum=count,
        .values=&args[1],.supplied=&supplied,.diagnostic="Array method requires its declared arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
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
        .values=&input,.supplied=&supplied,.diagnostic="Array method requires its declared arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY}) &&
                source_history_binding_push(ctx,&saved,input,value) && source_array_member_reference(ctx,node,member);
        }
        if (!source_array_receiver(ctx, access.object, NULL, true, &place)) return false;
        XrXirType parameter=xr_xir_array_element(&ctx->types,place.type);
        if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&parameter,.minimum=1,.maximum=1,
        .values=&input,.supplied=&supplied,.diagnostic="Array method requires its declared arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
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
        call.arg_count != 1 || call.type_arg_count || call.default_arg_count ||
        (call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "len requires one ordinary value operand");
    SourceValue array;
    SourceNode *operand = call.arguments[0];
    while (operand && source_form(ctx, operand) == AST_GROUPING) {
        if (!source_request_poll(ctx, operand)) return false;
        operand = source_grouping_form(ctx, operand);
    }
    const SourceNode *previous = ctx->byte_length_operand;
    ctx->byte_length_operand = operand;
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
    if (!ctx->length_declaration) {
        XrXirSourceQueryModule *modules = source_query_append(ctx, ctx->query.modules,
            &ctx->query.module_count, &ctx->query_module_capacity, sizeof(*modules));
        if (!modules) return false;
        ctx->query.modules = modules;
        /* Core identity has no source-position/content-hash claim in this snapshot. */
        modules[ctx->query.module_count - 1] = (XrXirSourceQueryModule) {"xray-core:prelude", NULL, {{0}}};
        SourceName symbol = {0}; symbol.name = source_owned_text(ctx, descriptor->source_name);
        if (!symbol.name) return false;
        if (!source_query_declare(ctx, &symbol, XR_XIR_SOURCE_INTRINSIC, 0,
            (XrXirSourceRange) {ctx->query.module_count - 1, 0, 0, 0, 0})) return false;
        ctx->length_declaration = symbol.declaration;
        XrXirSourceType *parameter = source_alloc(ctx, 1, sizeof(*parameter));
        if (!parameter) return false;
        XrXirSourceDeclaration *record = (XrXirSourceDeclaration *) &ctx->query.declarations[symbol.declaration - 1];
        record->native_identity = (uint32_t) descriptor->id; record->exported = true;
        record->type = (XrXirSourceType) {XR_XIR_I64, 0, true};
        record->parameters = parameter; record->parameter_count = 1;
    }
    return (range?source_range_length(ctx,node,array,value):source_recipe_record(ctx, (XrXirInstruction) {view ? XR_XIR_VIEW_LEN : array.type == XR_XIR_STRING ? XR_XIR_STRING_LEN : xr_xir_type_is_fixed_array(&ctx->types,array.type) ? XR_XIR_FIXED_ARRAY_LEN : xr_xir_type_is_array(&ctx->types, array.type) ? XR_XIR_ARRAY_LEN : XR_XIR_HASH_LEN, XR_XIR_I64, {array.id, 0}, {0}, 0, {0}}, value)) &&
        source_query_target_token_reference(ctx,call.callee,
            ctx->length_declaration, XR_XIR_SOURCE_CALL);
}
