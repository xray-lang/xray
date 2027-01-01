/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_hash.inc.c - Governed hash construction, queries and mutations
 */
static const XrNativeTypeDeclaration *source_hash_native(SourceContext *ctx, XrXirType type) {
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
    return xr_native_declaration_by_id(xr_xir_type_is_map(&ctx->types, type) ?
        XR_NATIVE_DECLARATION_MAP : xr_xir_type_is_set(&ctx->types, type) ? XR_NATIVE_DECLARATION_SET : 0);
}
static bool source_hash_call(SourceContext *ctx, SourceNode *node, const SourceValue *evaluated,
    XrXirType receiver_type, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    const XrNativeTypeDeclaration *native = source_hash_native(ctx, receiver_type);
    const XrNativeMemberDeclaration *member = native ? source_native_member(ctx, native, access.name) : NULL;
    if (member && member->function) {
        SourceValue container;
        if (evaluated) container = *evaluated;
        else if (!expression(ctx, access.object, &container)) return false;
        const XrXirTypeNode *type = xr_xir_type_node(&ctx->types, container.type);
        const XrXirType types[] = {type->element, type->result};
        return source_library_member_call(ctx, node, &container, (SourceSubstitution){types, native->parameter_count},
            value);
    }
    if (!member || member->operation == XR_NATIVE_OPERATION_NONE || !member->is_method || member->is_static || !member->is_public)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0380: a Map or Set has no such member");
    if (call.type_arg_count || call.arg_count < 0 || member->parameter_count>2)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "hash method requires its declared ordinary arguments");
    if (member->operation == XR_NATIVE_OPERATION_HASH_TO_STRING) {
        if (call.arg_count) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "toString takes no arguments");
        SourceValue container;
        if (evaluated) container = *evaluated;
        else if (!expression(ctx, access.object, &container)) return false;
        return source_scalar_text(ctx, node, container, XR_XIR_TYPED_CAST_TEXT, value);
    }
    SourceValue operands[3] = {{0}};
    bool write = member->receiver == XR_NATIVE_RECEIVER_REF;
    if (evaluated && !write) operands[0] = *evaluated;
    else if (!source_array_receiver(ctx, access.object, NULL, write, &operands[0])) return false;
    if (operands[0].type != receiver_type) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "hash receiver type changed during planning");
    const XrXirTypeNode *container = xr_xir_type_node(&ctx->types, receiver_type);
    /* Planning an argument can grow the type pool. Copy both identities first. */
    XrXirType key = container->element, element = container->result;
    const XrXirType parameters[2] = {key, element};
    uint32_t supplied=0;
    if(!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=parameters,
        .minimum=member->parameter_count,.maximum=member->parameter_count,.native_owner=native->id,
        .values=operands+1,.supplied=&supplied,.diagnostic="hash method requires its declared ordinary arguments"}))return false;
    XrXirOp op; XrXirType result = XR_XIR_UNIT;
    switch (member->operation) {
    case XR_NATIVE_OPERATION_MAP_GET:
        op = XR_XIR_MAP_GET;
        if (!source_intern_type(ctx, (XrXirTypeNode){.kind = XR_XIR_TYPE_NULLABLE, .element = element}, &result)) return false;
        break;
    case XR_NATIVE_OPERATION_MAP_SET: op = XR_XIR_MAP_SET; break;
    case XR_NATIVE_OPERATION_SET_ADD: op = XR_XIR_SET_ADD; break;
    case XR_NATIVE_OPERATION_HASH_CONTAINS: op = XR_XIR_HASH_CONTAINS; result = XR_XIR_BOOL; break;
    case XR_NATIVE_OPERATION_HASH_DELETE: op = XR_XIR_HASH_DELETE; result = XR_XIR_BOOL; break;
    case XR_NATIVE_OPERATION_HASH_CLEAR: op = XR_XIR_HASH_CLEAR; break;
    case XR_NATIVE_OPERATION_HASH_KEYS: case XR_NATIVE_OPERATION_HASH_VALUES: {
        const bool values = member->operation == XR_NATIVE_OPERATION_HASH_VALUES && xr_xir_type_is_map(&ctx->types, receiver_type);
        op = member->operation == XR_NATIVE_OPERATION_HASH_KEYS ? XR_XIR_HASH_KEYS : XR_XIR_HASH_VALUES;
        if (!source_array_element_type(ctx, values ? element : key, &result)) return false;
        break;
    }
    default: return source_fail(ctx, node, XR_XIR_BAD_TYPE, "hash member operation is not executable");
    }
    return op == XR_XIR_MAP_SET ? source_recipe_group(ctx,
        (XrXirInstruction){op, result, {0}, {0}, 0, {0}}, operands, 3, value) :
        source_recipe_record(ctx, (XrXirInstruction){op, result, {operands[0].id, supplied ? operands[1].id : 0}, {0}, 0, {0}}, value);
}
#include "xxir_source_map_literal.inc.c"
static bool source_set_construct(SourceContext *ctx, SourceNode *node,
    SourceExpectedType expected, SourceValue *value);
static bool source_hash_construct(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceNewExprForm call = source_new_expr_form(ctx, node);
    const XrNativeTypeDeclaration *native = call.class_name ? source_native_find(ctx, call.class_name) : NULL;
    if (!native || native->id != XR_NATIVE_DECLARATION_MAP ||
        call.is_type_namespace || call.module_name || call.type_arg_count != (int)native->parameter_count ||
        !call.type_args || call.arg_count < 0 || call.arg_count > 1 || (call.arg_count && !call.arguments))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a Map or Set takes its type arguments and at most one literal to start from");
    SourceTypeRef *reference = source_make_type(ctx, call.class_name, call.type_args, call.type_arg_count, node);
    XrXirType type = XR_XIR_UNIT;
    if (!reference || !source_native_hash_type(ctx, reference, &type)) return false;
    if (call.arg_count) {
        if ((call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN) ||
            !source_is(call.arguments[0], XR_HIR_NODE_MAP))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "hash construction argument must be its literal");
        return source_map_literal(ctx, call.arguments[0], (SourceExpectedType){true, type, false}, value);
    }
    return source_recipe_group(ctx, (XrXirInstruction){XR_XIR_MAP_NEW,
        type, {0}, {0}, 0, {0}}, NULL, 0, value);
}
