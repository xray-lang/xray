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
static bool source_hash_projection_type(SourceContext *ctx, XrXirType key, XrXirType element,
    bool entries, XrXirType *output) {
    if (entries) {
        XrXirCallableParameter *fields = source_alloc(ctx, 2, sizeof(*fields));
        if (!fields) return false;
        fields[0] = (XrXirCallableParameter){key, 0,0}; fields[1] = (XrXirCallableParameter){element, 0,0};
        if (!source_hir_tuple_type(ctx,fields,2,&element)) return false;
    }
    return source_intern_type(ctx, (XrXirTypeNode){.kind = XR_XIR_TYPE_ARRAY, .element = element}, output);
}
#include "xxir_source_hash_query.inc.c"
/* A type made from another type is only known to a query, which has a type
 * table of its own. */
static XrXirSourceType source_hash_shape(SourceContext *ctx, uint32_t type,
    uint32_t parent, SourceHashQueryTypes *query) {
    const XrNativeShape *shape = xr_native_shape(type), *part = xr_native_shape(shape->parts[0]);
    const XrXirType key = (XrXirType)XR_XIR_TYPE_PARAMETER_BASE, value = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + 1);
    XrXirType output = XR_XIR_UNIT;
    if (!shape->count) {
        XrXirSourceType plain = {0};
        return source_native_shape(ctx, parent, type, &plain) ? plain : (XrXirSourceType){0};
    }
    if (!query) return (XrXirSourceType){XR_XIR_UNIT, parent, false};
    switch (shape->kind) {
    case XR_NATIVE_SHAPE_FUNCTION: {
        const uint32_t count = shape->count - 1u;
        XrXirCallableParameter *parameters = source_alloc(ctx, count, sizeof(*parameters));
        if (!parameters) return (XrXirSourceType){0};
        for (uint32_t i = 0; i < count; ++i)
            parameters[i] = (XrXirCallableParameter){(XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i), XR_PARAM_READ,0};
        if (!source_hash_query_intern(ctx,query,(XrXirTypeNode){.kind=XR_XIR_TYPE_CALLABLE,
            .element=XR_XIR_NEVER,.parameters=parameters,.parameter_count=count,
            .flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED},&output)) return (XrXirSourceType){0};
        break;
    }
    case XR_NATIVE_SHAPE_SET: case XR_NATIVE_SHAPE_NULLABLE:
        if (!source_hash_query_intern(ctx,query,(XrXirTypeNode){
            .kind = shape->kind == XR_NATIVE_SHAPE_SET ? XR_XIR_TYPE_SET : XR_XIR_TYPE_NULLABLE,
            .element = part->detail ? value : key}, &output)) return (XrXirSourceType){0};
        break;
    case XR_NATIVE_SHAPE_ARRAY: {
        const bool entries = part->kind == XR_NATIVE_SHAPE_TUPLE;
        if (!source_hash_query_projection(ctx,query,key,entries || part->detail ? value : key,entries,&output))
            return (XrXirSourceType){0};
        break;
    }
    default: return (XrXirSourceType){XR_XIR_UNIT, parent, false};
    }
    return (XrXirSourceType){output, parent, true};
}
static bool source_hash_reference(SourceContext *ctx, SourceNode *node,
    const XrNativeTypeDeclaration *native, const XrNativeMemberDeclaration *member) {
    SourceHashDeclarations *owner = source_hash_declarations(ctx, native);
    if (!owner) return false;
    if (!member || !member->id || member->id > native->member_count || member != &native->members[member->id - 1])
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "hash member does not belong to its declaration");
    if (!owner->members) {
        owner->members = source_alloc(ctx, native->member_count, sizeof(*owner->members));
        if (!owner->members) return false;
    }
    uint32_t parent = owner->declaration, module = owner->module;
    uint32_t declaration = owner->members[member->id - 1];
    if (declaration) {
        if (!source_hash_declaration_matches(ctx, declaration, module, XR_XIR_SOURCE_MEMBER, parent, member->id))
            return false;
    } else {
        SourceName symbol = {0}; symbol.name = source_owned_text(ctx, member->name);
        if (!symbol.name || !source_query_declare(ctx, &symbol, XR_XIR_SOURCE_MEMBER, parent,
            (XrXirSourceRange){module, (int)member->line, (int)member->column,
                (int)member->line, (int)(member->column + source_text_size(ctx, member->name))})) return false;
        declaration = symbol.declaration;
        XrXirSourceType *parameters = member->parameter_count ? source_alloc(ctx, member->parameter_count, sizeof(*parameters)) : NULL;
        if (member->parameter_count && !parameters) return false;
        for (uint32_t p = 0; p < member->parameter_count; ++p) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            parameters[p] = source_hash_shape(ctx, member->parameters[p].type, parent, NULL);
        }
        const char *signature = source_owned_text(ctx, member->signature);
        if (!signature) return false;
        XrXirSourceDeclaration *record = (XrXirSourceDeclaration *)&ctx->query.declarations[declaration - 1];
        record->native_identity = member->id; record->signature = signature;
        record->parameters = parameters; record->parameter_count = member->parameter_count;
        record->type = source_hash_shape(ctx, member->result, parent, NULL);
        record->exported = true; record->mutable = member->receiver == XR_NATIVE_RECEIVER_REF;
        record->generic_parent = parent; record->generic_parent_count = native->parameter_count;
    }
    if (!source_query_target_token_reference(ctx, node, declaration, XR_XIR_SOURCE_CALL)) return false;
    owner->members[member->id - 1] = declaration;
    return true;
}
static bool source_hash_query_types(SourceContext *ctx) {
    SourceHashQueryTypes query={0};
    for (uint32_t i = 0; i < ctx->query.declaration_count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        XrXirSourceDeclaration *record = (XrXirSourceDeclaration *)&ctx->query.declarations[i];
        if (record->kind != XR_XIR_SOURCE_MEMBER || !record->parent || record->parent > ctx->query.declaration_count) continue;
        const XrXirSourceDeclaration *parent = &ctx->query.declarations[record->parent - 1];
        if (parent->kind != XR_XIR_SOURCE_TYPE || (parent->native_identity != XR_NATIVE_DECLARATION_MAP &&
            parent->native_identity != XR_NATIVE_DECLARATION_SET)) continue;
        if (!query.types) {
            query.types=source_alloc(ctx,1,sizeof(*query.types));
            if (!query.types) return false;
            *query.types=ctx->query.types?*ctx->query.types:ctx->types;
            query.capacity=query.types->count;
        }
        const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(parent->native_identity);
        if (!record->native_identity || record->native_identity > native->member_count) return false;
        record->type = source_hash_shape(ctx, native->members[record->native_identity - 1].result, record->parent, &query);
        if (!record->type.known) return false;
        XrXirSourceType *parameters = (XrXirSourceType *)record->parameters;
        for (uint32_t p = 0; p < record->parameter_count; ++p) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            parameters[p] = source_hash_shape(ctx, native->members[record->native_identity - 1].parameters[p].type, record->parent, &query);
            if (!parameters[p].known) return false;
        }
    }
    if (query.types) ctx->query.types=query.types;
    return true;
}
static bool source_hash_call(SourceContext *ctx, SourceNode *node, const SourceValue *evaluated,
    XrXirType receiver_type, SourceExpectedType expected, SourceValue *value) {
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
            expected, value);
    }
    if (!member || member->operation == XR_NATIVE_OPERATION_NONE || !member->is_method || member->is_static || !member->is_public)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "hash member has no admitted operation contract");
    if (call.type_arg_count || call.arg_count < 0 || member->parameter_count>2)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "hash method requires its declared ordinary arguments");
    SourceValue operands[3] = {{0}};
    bool write = member->receiver == XR_NATIVE_RECEIVER_REF;
    if (evaluated && !write) operands[0] = *evaluated;
    else if (!source_array_receiver(ctx, access.object, NULL, write, &operands[0])) return false;
    if (operands[0].type != receiver_type) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "hash receiver type changed during planning");
    const XrXirTypeNode *container = xr_xir_type_node(&ctx->types, receiver_type);
    /* Planning an argument can grow the type pool. Copy both identities first. */
    XrXirType key = container->element, element = container->result;
    bool binary_set = member->parameter_count &&
        xr_native_shape_is(member->parameters[0].type, XR_NATIVE_SHAPE_SET);
    XrXirType parameters[2]={XR_XIR_UNIT,XR_XIR_UNIT};
    for (uint32_t i = 0; i < member->parameter_count; ++i) {
        parameters[i] = binary_set ? receiver_type :
            member->operation == XR_NATIVE_OPERATION_MAP_CONTAINS_VALUE || i ? element : key;
    }
    uint32_t supplied=0;
    if(!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=parameters,
        .minimum=member->parameter_count,.maximum=member->parameter_count,.native_owner=native->id,
        .values=operands+1,.supplied=&supplied,.diagnostic="hash method requires its declared ordinary arguments"}))return false;
    XrXirOp op; XrXirType result = XR_XIR_UNIT;
    switch (member->operation) {
    case XR_NATIVE_OPERATION_MAP_CONTAINS_VALUE: op = XR_XIR_MAP_CONTAINS_VALUE; result = XR_XIR_BOOL; break;
    case XR_NATIVE_OPERATION_MAP_GET:
        op = XR_XIR_MAP_GET;
        if (!source_intern_type(ctx, (XrXirTypeNode){.kind = XR_XIR_TYPE_NULLABLE, .element = element}, &result)) return false;
        break;
    case XR_NATIVE_OPERATION_MAP_SET: op = XR_XIR_MAP_SET; break;
    case XR_NATIVE_OPERATION_SET_ADD: op = XR_XIR_SET_ADD; break;
    case XR_NATIVE_OPERATION_HASH_CONTAINS: op = XR_XIR_HASH_CONTAINS; result = XR_XIR_BOOL; break;
    case XR_NATIVE_OPERATION_HASH_DELETE: op = XR_XIR_HASH_DELETE; result = XR_XIR_BOOL; break;
    case XR_NATIVE_OPERATION_HASH_CLEAR: op = XR_XIR_HASH_CLEAR; break;
    case XR_NATIVE_OPERATION_HASH_KEYS:
        op = XR_XIR_HASH_KEYS;
        if (!source_hash_projection_type(ctx, key, key, false, &result)) return false;
        break;
    case XR_NATIVE_OPERATION_HASH_VALUES:
        op = XR_XIR_HASH_VALUES;
        if (!source_hash_projection_type(ctx, key,
            xr_xir_type_is_map(&ctx->types, receiver_type) ? element : key, false, &result)) return false;
        break;
    case XR_NATIVE_OPERATION_MAP_ENTRIES:
        op = XR_XIR_MAP_ENTRIES;
        if (!source_hash_projection_type(ctx, key, element, true, &result)) return false;
        break;
    case XR_NATIVE_OPERATION_SET_UNION: op = XR_XIR_SET_UNION; result = receiver_type; break;
    case XR_NATIVE_OPERATION_SET_INTERSECTION: op = XR_XIR_SET_INTERSECTION; result = receiver_type; break;
    case XR_NATIVE_OPERATION_SET_DIFFERENCE: op = XR_XIR_SET_DIFFERENCE; result = receiver_type; break;
    case XR_NATIVE_OPERATION_SET_SYMMETRIC_DIFFERENCE: op = XR_XIR_SET_SYMMETRIC_DIFFERENCE; result = receiver_type; break;
    case XR_NATIVE_OPERATION_SET_IS_SUBSET: op = XR_XIR_SET_IS_SUBSET; result = XR_XIR_BOOL; break;
    case XR_NATIVE_OPERATION_SET_IS_SUPERSET: op = XR_XIR_SET_IS_SUPERSET; result = XR_XIR_BOOL; break;
    default: return source_fail(ctx, node, XR_XIR_BAD_TYPE, "hash member operation is not executable");
    }
    bool ok = op == XR_XIR_MAP_SET ? source_recipe_group(ctx,
        (XrXirInstruction){op, result, {0}, {0}, 0, {0}}, operands, 3, value) :
        source_recipe_record(ctx, (XrXirInstruction){op, result, {operands[0].id, supplied ? operands[1].id : 0}, {0}, 0, {0}}, value);
    return ok && source_hash_reference(ctx, call.callee, native, member);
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
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "hash construction requires its exact type arguments and optional literal");
    SourceTypeRef *reference = source_make_type(ctx, call.class_name, call.type_args, call.type_arg_count, node);
    XrXirType type = XR_XIR_UNIT;
    if (!reference || !source_native_hash_type(ctx, reference, &type)) return false;
    if (call.arg_count) {
        if ((call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN) ||
            !source_is(call.arguments[0], XR_HIR_NODE_MAP))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "hash construction argument must be its literal");
        return source_map_literal(ctx, call.arguments[0], (SourceExpectedType){true, type, false, false}, value);
    }
    return source_recipe_group(ctx, (XrXirInstruction){XR_XIR_MAP_NEW,
        type, {0}, {0}, 0, {0}}, NULL, 0, value);
}
