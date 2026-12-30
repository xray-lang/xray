/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_arguments.inc.c - Declaration-owned default argument functions
 *
 * KEY CONCEPT:
 *   Omission selects a checked declaration purpose, not a runtime missing value.
 */
/* The source arena owns the single sorted declaration relation. Import remapping
 * may reorder owners, so insertion never assumes producer traversal order. */
static bool source_default_binding_add(SourceContext *ctx, SourceNode *node,
    uint32_t owner, uint32_t ordinal, uint32_t helper) {
    uint32_t count = ctx->defaults.count, position = 0;
    const XrXirDefaultBinding *old = ctx->defaults.records;
    for (; position < count; ++position) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (old[position].owner > owner ||
            (old[position].owner == owner && old[position].ordinal >= ordinal)) break;
    }
    if (position < count && old[position].owner == owner && old[position].ordinal == ordinal)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "duplicate parameter default binding");
    if (count == UINT32_MAX)
        return source_fail(ctx, node, XR_XIR_BUDGET, "parameter default inventory exhausted");
    uint64_t moved = count - position;

    XrXirDefaultBinding *records = (XrXirDefaultBinding *)ctx->defaults.records;
    if (count == ctx->default_capacity) {
        uint32_t capacity = count > UINT32_MAX / 2 ? UINT32_MAX : count ? count * 2 : 8;

        records = source_alloc(ctx, capacity, sizeof(*records));
        if (!records) return false;
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (count) memcpy(records, old, (size_t)count * sizeof(*records));
        ctx->default_capacity = capacity;
    }
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (moved) memmove(records + position + 1, records + position, (size_t)moved * sizeof(*records));
    records[position] = (XrXirDefaultBinding){XR_XIR_DEFAULT_PARAMETER, owner, ordinal, helper};
    ctx->defaults = (XrXirDefaultTable){records, count + 1};
    return true;
}
static bool source_default_binding_get(SourceContext *ctx, SourceNode *node,
    uint32_t owner, uint32_t ordinal, const XrXirDefaultBinding **binding) {
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirStatus status = xr_xir_compile_default_lookup(&ctx->compile, &module, owner, ordinal, binding);
    return status == XR_XIR_OK || source_fail(ctx, node, status, "parameter default lookup failed");
}
static SourceName *source_overridden_method(SourceContext *, uint32_t);
static bool source_method_declaration_imported(SourceContext *, SourceNode *, uint32_t,
    const XrXirFunctionIdentity *, const char *, const char *);
/* The method whose declaration has the default arguments. An override has none
 * of its own, so a call does the same through every type of its receiver. */
static uint32_t source_default_declarer(SourceContext *ctx, uint32_t function) {
    while (ctx->identities[function].promises & XR_XIR_FUNCTION_OVERRIDE) {
        const SourceName *base = source_overridden_method(ctx, function);
        if (!base) break;
        function = base->index;
    }
    return function;
}
static bool source_argument_arity(SourceContext *ctx, SourceNode *node, uint32_t index, uint32_t supplied) {
    uint32_t count = ctx->functions[index].parameter_count;
    if (ctx->identities[index].promises & XR_XIR_FUNCTION_REST) --count;
    if (supplied > count) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0355: too many call arguments");
    const uint32_t declarer = supplied < count ? source_default_declarer(ctx, index) : index;
    for (uint32_t p = supplied; p < count; ++p) {
        const XrXirDefaultBinding *binding = NULL;
        if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_default_binding_get(ctx, node, declarer, p, &binding)) return false;
        if (!binding) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0355: missing required call argument");
    }
    return true;
}
/* As for an explicit argument, a nonescaping read can be bound at this
 * call. The shared effect checker still determines its final role. */
static bool source_default_callback(const SourceContext *ctx, uint32_t owner, uint32_t parameter) {
    const XrXirFunction *function = &ctx->functions[owner];
    XrXirType type = function->parameters[parameter];
    const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types,type);
    return signature && !(signature->flags & (XR_XIR_CALLABLE_THREAD | XR_XIR_CALLABLE_SENDABLE | XR_XIR_CALLABLE_C_ABI)) &&
        !xr_xir_function_parameter_escaping(function,parameter) &&
        xr_xir_declared_parameter_mode(&ctx->types,type,function->consume_parameters,function->consume_parameter_count,parameter) == XR_PARAM_READ;
}
static bool source_argument_default(SourceContext *ctx, SourceNode *node, uint32_t index, uint32_t parameter,
    const SourceSubstitution *substitution, bool fixed, SourceValue *value) {
    const XrXirDefaultBinding *binding = NULL;
    const uint32_t declarer = source_default_declarer(ctx, index);
    if (declarer != index && !source_method_declaration_imported(ctx, node, ctx->identities[index].nominal_owner,
            &ctx->identities[declarer],
            "omitting this argument requires importing the module that declares its default",
            "the default of this argument belongs to a method of a type that is not exported")) return false;
    if (!source_default_binding_get(ctx, node, declarer, parameter, &binding)) return false;
    if (!binding) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "parameter default binding is missing");
    XrXirInstruction op = {XR_XIR_CALL_DEFAULT, XR_XIR_UNIT, {0}, {declarer, parameter}, 0, {0}};
    if (ctx->diagnostic.status != XR_XIR_OK ||
        !source_substitute(ctx, substitution, ctx->functions[index].parameters[parameter], 0, &op.type) ||
        !source_type_arguments(ctx, node, substitution->types, substitution->count, &op) ||
        !source_recipe_record(ctx, op, value)) return false;
    if (fixed || !source_default_callback(ctx,declarer,parameter)) return true;
    XrXirTypedConversion conversion;
    return source_conversion_plan_bound(ctx,node,value->type,(SourceExpectedType){true,op.type,false},
            XR_XIR_TYPED_ARGUMENT_BOUND,&conversion) &&
        source_conversion_emit(ctx,&conversion,value);
}
static bool source_owner_argument_functions(SourceContext *ctx,uint32_t f,SourceParameter **parameters,
    uint32_t count,uint32_t offset,uint32_t *next) {
    SourceFunction *body=&ctx->bodies[f];SourceNode *node=body->node;
    bool seen = false;
        for (uint32_t p = 0; p < count; ++p) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            SourceNode *expression = source_parameter_form(ctx, parameters[p]).default_value;
            if (!expression) {
                if (source_parameter_form(ctx, parameters[p]).is_rest) continue;
                if (seen) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "default parameters must be a trailing suffix");
                continue;
            }
            seen = true;
            if (*next >= ctx->first_closure)
                return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "default argument function inventory mismatch");
            uint32_t helper = (*next)++;
            if (!source_default_binding_add(ctx, node, f, p + offset, helper)) return false;
            ctx->functions[helper] = (XrXirFunction) {"$argument_default", 17, NULL, 0,
                ctx->functions[f].parameters[p + offset], NULL, 0, NULL, 0, NULL, 0, XR_XIR_UNIT,0,NULL,0,NULL};
            SourceFunction *target = &ctx->bodies[helper];
            target->node = node; target->type_owner = body->type_owner; target->module = body->module;
            target->declaration = body->declaration; target->generic_owner = body->generic_owner;
            target->type_parameters = body->type_parameters; target->type_parameter_count = body->type_parameter_count;
            target->default_expression = expression;
            target->infer_errors = target->infer_initializer = true;
            ctx->generics[helper] = ctx->generics[f];
            ctx->identities[helper] = ctx->identities[f];
            ctx->identities[helper].test_role = XR_XIR_TEST_ROLE_NONE;
            ctx->identities[helper].test_timeout_milliseconds = 0;
            ctx->identities[helper].test_panic_code = 0;
            ctx->identities[helper].exported = false;
            ctx->identities[helper].promises = 0;
            ctx->identities[helper].capture_owner = ctx->identities[helper].capture_count = 0;
            ctx->identities[helper].method_kind = ctx->identities[helper].nominal_owner ? XR_XIR_MEMBER_HELPER : XR_XIR_NON_MEMBER;
        }
    return true;
}
static bool source_nested_argument_functions(SourceContext *ctx,uint32_t function) {
    SourceNode *node=ctx->bodies[function].node;
    return source_owner_argument_functions(ctx,function,source_function_decl_form(ctx, node).params,
        (uint32_t)source_function_decl_form(ctx, node).param_count,ctx->identities[function].capture_count,&ctx->next_nested_default);
}
static bool source_argument_functions(SourceContext *ctx, uint32_t *next) {
    uint32_t end = *next;
    for (uint32_t f = (uint32_t)ctx->graph->spec_count; f < end; ++f) {
        SourceFunction *body = &ctx->bodies[f];
        if (body->checked_library || ctx->identities[f].method_kind == XR_XIR_CONSTRUCTOR_FIELDS) continue;
        SourceNode *node = body->node;
        SourceParameter **parameters = NULL;
        uint32_t count = 0, offset = 0;
        if (source_item(ctx, node) == XR_HIR_DEF_FUNCTION) {
            parameters = source_function_decl_form(ctx, node).params; count = (uint32_t)source_function_decl_form(ctx, node).param_count;
        } else if (source_is_method(ctx, node)) {
            parameters = source_method_decl_form(ctx, node).params; count = (uint32_t)source_method_decl_form(ctx, node).param_count;
            offset = source_method_decl_form(ctx, node).is_constructor || source_method_decl_form(ctx, node).is_static ? 0 : 1;
        } else continue;
        if(!source_owner_argument_functions(ctx,f,parameters,count,offset,next))return false;
    }
    return true;
}
