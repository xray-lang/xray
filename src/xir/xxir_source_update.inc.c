/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_update.inc.c - Prepared member updates and compound assignments
 *
 * KEY CONCEPT:
 *   Read the old field before RHS effects and commit to the current root value.
 */
static bool source_member_place(SourceContext *ctx, SourceNode *node, SourceNode *object,
    const char *name, unsigned access, SourceMemberPlace *member) {
    SourceName *self = source_constructor_receiver(ctx, object);
    if (self) {
        member->constructor = true;
        XrXirType receiver=self->type;
        XrXirTypedPlaceAction field;
        if(!source_struct_field(ctx,node,receiver,name,access,&member->field,&member->type)||
            !source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_CONSTRUCTOR,.value=receiver,
                .type=member->type,.field=member->field,.access=access},&field)||
            !source_hir_place_emitted(ctx,&field,NULL,ctx->bodies[ctx->function].count))return false;
        member->typed=field.place;member->type=field.type;return true;
    }
    XrXirType receiver_type;
    if (!source_path_type(ctx,object,&receiver_type)) return false;
    XrXirTypedPlaceAction route;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_ROUTE,.type=receiver_type},&route)||
        !source_hir_place_emitted(ctx,&route,NULL,ctx->bodies[ctx->function].count))return false;
    if(route.object_root) {
        if (!expression(ctx,object,&member->place)) return false;
        /* The path of a place ends at an element of a fixed array. */
        const SourceName *kept = source_ref_binding(ctx,object);
        if (kept && xr_xir_type_is_struct(&ctx->types,member->place.type))
            return !kept->mutable ? source_fail(ctx,node,XR_XIR_BAD_TYPE,source_read_only(ctx,kept)) :
                source_fail(ctx,node,XR_XIR_UNSUPPORTED,"a field of a fixed array element cannot be changed in place yet; "
                    "change a copy of the element and store it back");
        XrXirTypedPlaceAction identity,field;
        if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_TEMPORARY,
            .type=member->place.type,.base=member->place.id},&identity)||
            !source_hir_place_emitted(ctx,&identity,&member->place,ctx->bodies[ctx->function].count)||
            !source_struct_field(ctx,node,member->place.type,name,access,&member->field,&member->type)||
            !source_changed_field_imported(ctx,node,member->place.type)||
            !source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_MEMBER,.parent=identity.place,
                .type=member->type,.field=member->field,.access=access},&field)||
            !source_hir_place_emitted(ctx,&field,NULL,ctx->bodies[ctx->function].count))return false;
        member->typed=field.place;member->type=field.type;return true;
    }
    if (!source_value_place(ctx,object,&member->place) ||
        !source_struct_field(ctx,node,member->place.type,name,access,&member->field,&member->type) ||
        !source_changed_field_imported(ctx,node,member->place.type)) return false;
    XrXirTypedPlaceAction field;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_FIELD,.parent=member->place.place,
        .type=member->type,.field=member->field,.access=access},&field))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    if(!source_recipe_record(ctx,(XrXirInstruction){field.operation,field.type,{field.location},{0},field.immediate,{0}},&member->place)||
        !source_hir_place_emitted(ctx,&field,&member->place,before))return false;
    member->typed=field.place;member->type=field.type;return true;
}
static bool source_member_read(SourceContext *ctx,const SourceMemberPlace *member,SourceValue *value) {
    SourceNode *node=ctx->active_expression?ctx->active_expression->syntax:NULL;
    XrXirTypedPlaceAction action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_READ,.parent=member->typed},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    bool ok=member->constructor?source_constructor_read(ctx,action.field,value):
        source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{action.location},{0},action.immediate,{0}},value);
    return ok&&source_hir_place_emitted(ctx,&action,value,before);
}
static bool source_member_store(SourceContext *ctx,const SourceMemberPlace *member,SourceValue value,const char *failure) {
    SourceNode *node=ctx->active_expression?ctx->active_expression->syntax:NULL;
    XrXirTypedPlaceAction action;
    if(!source_hir_place_check(ctx,node,(XrXirTypedPlaceInput){.kind=XR_XIR_TYPED_PLACE_WRITE,.parent=member->typed,
        .value=value.type,.failure=failure},&action))return false;
    uint32_t before=ctx->bodies[ctx->function].count;
    bool ok=member->constructor?source_constructor_store(ctx,action.field,value):
        source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{action.location,value.id},{0},action.immediate,{0}},NULL);
    return ok&&source_hir_place_emitted(ctx,&action,NULL,before);
}
static bool source_struct_set(SourceContext *ctx, SourceNode *node) {
    SourceMemberSetForm set = source_member_set_form(ctx, node);
    SourceValue value;
    if (source_constructor_receiver(ctx, set.object)) return source_constructor_field(ctx, node, set.member, &value, set.value);
    SourceMemberPlace member = {0};
    if (!source_member_place(ctx, node, set.object, set.member, 1, &member) ||
        !source_expression(ctx, set.value, (SourceExpectedType){member.type != XR_XIR_UNIT,member.type, false}, &value)) return false;
    return source_member_store(ctx,&member,value,"field assignment type mismatch");
}
/* All three places read their left value before the right side runs. The
 * hidden binary expression carries the same selection as a written one. */
static bool source_update_result(SourceContext *ctx, SourceNode *node, SourceValue left, SourceValue *result) {
    SourceNode *combined = source_child(ctx, node, 1);
    const uint32_t operation = source_operator(combined);
    const bool shift = operation == XR_HIR_SHIFT_LEFT || operation == XR_HIR_SHIFT_RIGHT;
    const bool selected = combined->row.operator_call != 0;
    SourceValue right;
    SourceExpectedType expected = {0};
    if (!shift && !selected && left.type != XR_XIR_UNIT) expected = (SourceExpectedType){true, left.type, false};
    if (!source_expression(ctx, source_child(ctx, combined, 1), expected, &right)) return false;
    if (selected) {
        if (!source_operator_call(ctx, combined, left, right, result)) return false;
        if (result->type != left.type)
            return source_fail_types(ctx, combined, XR_XIR_BAD_TYPE, "E0324: compound assignment requires the same type",
                left.type, "but this operator returns", result->type);
    } else if (!source_binary_apply(ctx, node, operation, left, right, result)) return false;
    return result->type == left.type || source_fail(ctx, node, XR_XIR_BAD_TYPE, "compound assignment cannot narrow its result");
}

static bool source_member_compound(SourceContext *ctx, SourceNode *node) {
    SourceCompoundAssignmentForm assignment = source_compound_assignment_form(ctx, node);
    SourceMemberPlace member = {0}; SourceValue left, result;
    if (!source_member_place(ctx, node, assignment.object, assignment.name, 3, &member) ||
        !source_member_read(ctx, &member, &left) || !source_update_result(ctx, node, left, &result)) return false;
    return source_member_store(ctx, &member, result, "compound assignment cannot narrow its result");
}
static bool source_compound(SourceContext *ctx, SourceNode *node) {
    SourceCompoundAssignmentForm assignment = source_compound_assignment_form(ctx, node);
    if (!assignment.name) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "compound assignment requires a target");
    if (assignment.object) return source_member_compound(ctx, node);
    SourceName *symbol = visible_name(ctx, assignment.name);
    if(!symbol)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0351: there is no value with this name here");
    XrXirTypedBindingAction qualification;
    if(!source_hir_binding_use(ctx,node,symbol,XR_XIR_TYPED_BINDING_COMPOUND,(SourceValue){0},&qualification)||
        !source_hir_binding_emitted(ctx,&qualification,NULL,ctx->bodies[ctx->function].count))return false;
    if (!source_observe_symbol(ctx, node, symbol)) return false;
    SourceValue left, result;
    if (!source_binding_read(ctx, symbol, &left) || !source_update_result(ctx, node, left, &result)) return false;
    return source_binding_write_reason(ctx,node,symbol,result,"compound assignment cannot narrow its result");
}
/* Only scalar/string reads and literal template parts prove that the RHS
 * cannot rebind the receiver. Calls and member getters keep ordinary ordering. */
static bool source_string_append_rhs(SourceContext *ctx, SourceNode *node, unsigned depth) {
    if (!node || depth >= 64) return false;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (source_is(node, XR_HIR_NODE_STRING)) return true;
    if (source_is(node, XR_HIR_NODE_INT) || source_is(node, XR_HIR_NODE_FLOAT) ||
        source_is(node, XR_HIR_NODE_BOOL) || source_is(node, XR_HIR_NODE_RUNE))
        return depth != 0;
    if (source_is_name(node)) {
        SourceName *symbol = visible_name(ctx, source_variable_form(ctx, node).name);
        return symbol && (symbol->type == XR_XIR_STRING || (depth && (symbol->type == XR_XIR_BOOL ||
            symbol->type == XR_XIR_RUNE || xr_xir_type_is_number(symbol->type))));
    }
    if (!source_is(node, XR_HIR_NODE_CONCAT) || source_template_str_form(ctx, node).part_count < 0) return false;
    for (int part = 0; part < source_template_str_form(ctx, node).part_count; ++part)
        if (!source_string_append_rhs(ctx, source_template_str_form(ctx, node).parts[part], depth + 1)) return false;
    return true;
}
/* One scalar interpolation needs no temporary String. Multiple nonempty parts
 * still finish their complete RHS before the receiver is published once. */
static SourceNode *source_string_append_scalar(SourceContext *ctx, SourceNode *node) {
    if (!source_is(node, XR_HIR_NODE_CONCAT)) return NULL;
    SourceNode *scalar = NULL;
    for (int i = 0; i < source_template_str_form(ctx, node).part_count; ++i) {
        SourceNode *part = source_template_str_form(ctx, node).parts[i];
        if (source_is(part, XR_HIR_NODE_STRING) && !source_literal_form(ctx, part).string_length) continue;
        if (scalar) return NULL;
        scalar = part;
    }
    if (!scalar) return NULL;
    if (source_is_name(scalar)) {
        SourceName *symbol = visible_name(ctx, source_variable_form(ctx, scalar).name);
        return symbol && (symbol->type == XR_XIR_BOOL || symbol->type == XR_XIR_RUNE ||
            xr_xir_type_is_number(symbol->type)) ? scalar : NULL;
    }
    return source_is(scalar, XR_HIR_NODE_INT) || source_is(scalar, XR_HIR_NODE_FLOAT) ||
        source_is(scalar, XR_HIR_NODE_BOOL) ||
        source_is(scalar, XR_HIR_NODE_RUNE) ? scalar : NULL;
}
static bool source_string_append_scalar_query(SourceContext *ctx, SourceNode *node) {
    for (int i = 0; i < source_template_str_form(ctx, node).part_count; ++i) {
        SourceNode *part = source_template_str_form(ctx, node).parts[i];
        if (source_is(part, XR_HIR_NODE_STRING) && !source_literal_form(ctx, part).string_length &&
            !source_observe_value(ctx, part, XR_XIR_STRING)) return false;
    }
    return source_observe_value(ctx, node, XR_XIR_STRING);
}
/* A name that was given `ref` is appended to in place when it stands for a
 * whole variable. A part of a value is read, extended and stored. */
static bool source_lends_variable(const SourceContext *ctx, const SourceName *symbol) {
    const SourceFunction *body = &ctx->bodies[ctx->function];
    const uint32_t parameters = ctx->functions[ctx->function].parameter_count;
    uint32_t place = symbol->lent_place;
    while (place >= parameters && body->recipes[place - parameters].instruction.op == XR_XIR_LOAN_PLACE)
        place = body->recipes[place - parameters].instruction.args[0];
    return place >= parameters &&
        xr_xir_place_is_binding(xr_xir_place_op_kind(body->recipes[place - parameters].instruction.op));
}
static bool source_string_append_statement(SourceContext *ctx, SourceNode *node, bool *handled) {
    *handled = false;
    if (!node) return true;
    SourceNode *concat = NULL, *left = NULL, *right;
    const char *name;
    if (source_is_compound(node)) {
        SourceCompoundAssignmentForm assignment = source_compound_assignment_form(ctx, node);
        if (assignment.object || assignment.operation != XR_HIR_ADD) return true;
        name = assignment.name;
        right = assignment.value;
    } else if (source_is_name_assignment(ctx, node)) {
        name = source_assignment_form(ctx, node).name;
        concat = source_assignment_form(ctx, node).value;
        if (!concat || source_operator(concat) != XR_HIR_ADD) return true;
        left = source_binary_form(ctx, concat).left;
        if (!left || !source_is_name(left) || !source_variable_form(ctx, left).name) return true;
        right = source_binary_form(ctx, concat).right;
    } else return true;
    if (!name) return true;
    SourceName *symbol = visible_name(ctx, name);
    if (!symbol || !symbol->mutable || symbol->type != XR_XIR_STRING || symbol->construction ||
        (symbol->kind != SOURCE_LOCAL && symbol->kind != SOURCE_SLOT) ||
        (symbol->kind == SOURCE_LOCAL && symbol->index < ctx->functions[ctx->function].parameter_count) ||
        (symbol->lent && !source_lends_variable(ctx, symbol))) return true;
    /* Local identity and a non-rebinding RHS keep the old left value current
     * until append. In particular, a call may change the binding after its
     * old value was read and must keep the ordinary snapshot path. */
    if (left && (symbol->kind != SOURCE_LOCAL || symbol->direct_borrowed ||
        visible_name(ctx, source_variable_form(ctx, left).name) != symbol)) return true;
    if (!source_string_append_rhs(ctx, right, 0)) return ctx->diagnostic.status == XR_XIR_OK;
    *handled = true;
    SourceValue cell = {0}, suffix = {0};
    if (left) {
        XrXirTypedBindingAction assignment;
        if (!source_hir_binding_use(ctx, node, symbol, XR_XIR_TYPED_BINDING_ASSIGN, (SourceValue){0}, &assignment) ||
            !source_hir_binding_emitted(ctx, &assignment, NULL, ctx->bodies[ctx->function].count) ||
            !source_observe_symbol(ctx, left, symbol) ||
            !source_observe_value(ctx, left, XR_XIR_STRING)) return false;
    }
    if (!source_observe_symbol(ctx, node, symbol) ||
        !source_binding_root(ctx, symbol, &cell)) return false;
    SourceNode *scalar = source_string_append_scalar(ctx, right);
    if (scalar) {
        if (!expression(ctx, scalar, &suffix)) return false;
        if (suffix.type == XR_XIR_BOOL || suffix.type == XR_XIR_RUNE || xr_xir_type_is_number(suffix.type))
            return source_recipe_record(ctx, (XrXirInstruction){XR_XIR_STRING_APPEND, XR_XIR_UNIT,
                {cell.id, suffix.id}, {0}, 1, {0}}, NULL) &&
                source_string_append_scalar_query(ctx, right) &&
                (!concat || source_observe_value(ctx, concat, XR_XIR_STRING)) &&
                source_observe_value(ctx, node, XR_XIR_STRING);
    }
    return source_expression(ctx, right, (SourceExpectedType){true, XR_XIR_STRING, false}, &suffix) &&
        source_recipe_record(ctx, (XrXirInstruction){XR_XIR_STRING_APPEND, XR_XIR_UNIT,
            {cell.id, suffix.id}, {0}, 0, {0}}, NULL) &&
        (!concat || source_observe_value(ctx, concat, XR_XIR_STRING)) &&
        source_observe_value(ctx, node, XR_XIR_STRING);
}
