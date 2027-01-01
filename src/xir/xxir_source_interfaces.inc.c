/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_interfaces.inc.c - Abstract source declarations without bodies
 */
static bool source_interface_declare(SourceContext *ctx, SourceNode *node) {
    if (!node || source_item(ctx, node) != XR_HIR_DEF_INTERFACE)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "interface declaration required");
    SourceInterfaceDeclForm declaration = source_interface_decl_form(ctx, node);
    if (source_text_same(ctx,node,declaration.name,"Sendable"))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Sendable is a reserved intrinsic marker, not an ordinary interface");
    if (declaration.type_param_count < 0 || declaration.type_param_count > 65536 ||
        declaration.extends_count < 0 || declaration.method_count < 0 || declaration.property_count ||
        (declaration.type_param_count && !declaration.type_params) ||
        (declaration.extends_count && !declaration.extends) || (declaration.method_count && !declaration.methods))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this form of interface declaration is not supported");
    for (int p = 0; p < declaration.type_param_count; ++p) {
        const SourceGenericParameter *parameter = declaration.type_params[p];
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!parameter || !source_generic_parameter_form(ctx, parameter).name || !*source_generic_parameter_form(ctx, parameter).name)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "interface type parameter is malformed");
        for (int earlier = 0; earlier < p; ++earlier) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (source_text_same(ctx, NULL, source_generic_parameter_form(ctx, parameter).name, source_generic_parameter_form(ctx, declaration.type_params[earlier]).name))
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0302: this name is declared twice");
        }
    }
    SourceName *symbol = add_module_name(ctx, ctx->module, declaration.name, node);
    if (!symbol) return false;
    uint32_t count = (uint32_t)declaration.type_param_count;
    XrXirConstraint *constraints = count ? source_alloc(ctx, count, sizeof(*constraints)) : NULL;
    if (count && !constraints) return false;
    symbol->kind = SOURCE_INTERFACE; symbol->module = ctx->module; symbol->index = ctx->interfaces.count++;
    ctx->interface_sources[symbol->index] = symbol;
    const char *module = ctx->modules[ctx->module].name;
    XrXirInterfaceDeclaration *record = (XrXirInterfaceDeclaration *)&ctx->interfaces.declarations[symbol->index];
    *record = (XrXirInterfaceDeclaration){{module,(uint32_t)source_text_size(ctx, module)},
        {declaration.name,(uint32_t)source_text_size(ctx, declaration.name)},source_is_exported(ctx, node),constraints,count,NULL,0,NULL,0};
    if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_TYPE, 0,
        source_query_range(ctx, node, declaration.name))) return false;
    XrXirSourceDeclaration *query = (XrXirSourceDeclaration *)&ctx->query.declarations[symbol->declaration - 1];
    query->generic_parameter_count = count; query->generic_constraints = constraints;
    return true;
}
static void source_interface_scope(SourceContext *ctx, SourceName *owner) {
    SourceInterfaceDeclForm declaration = source_interface_decl_form(ctx, owner->node);
    ctx->module = owner->module;
    ctx->type_scope = (SourceTypeScope){true,owner->node,declaration.type_params,
        (uint32_t)declaration.type_param_count,declaration.type_param_count ? owner->declaration : 0,0};
}
static bool source_interface_constraints(SourceContext *ctx) {
    SourceTypeScope saved = ctx->type_scope;
    uint32_t module = ctx->module;
    bool ok = true;
    for (uint32_t d = 0; d < ctx->interfaces.count && ok; ++d) {
        SourceName *owner = ctx->interface_sources[d];
        if (owner->checked_library) continue;
        source_interface_scope(ctx, owner);
        XrXirConstraint *constraints = (XrXirConstraint *)ctx->interfaces.declarations[d].constraints;
        for (uint32_t p = 0; p < ctx->type_scope.count && ok; ++p)
            ok = source_parameter_constraints(ctx, owner->node, ctx->type_scope.parameters[p], &constraints[p]);
    }
    ctx->type_scope = saved; ctx->module = module; return ok;
}
static bool source_interface_method_scope(SourceContext *ctx, SourceName *owner, uint32_t member) {
    source_interface_scope(ctx,owner);
    SourceInterfaceDeclForm parent = source_interface_decl_form(ctx, owner->node);
    SourceNode *node = parent.methods[member];
    if (!node || !source_is_interface_method(ctx, node))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"interface method declaration required");
    SourceInterfaceMethodForm method = source_interface_method_form(ctx, node);
    uint32_t prefix = (uint32_t)parent.type_param_count;
    if (method.type_param_count < 0 || (uint32_t)method.type_param_count > 65536 - prefix ||
        (method.type_param_count && !method.type_params))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"interface method parameter scope is malformed");
    uint32_t own = (uint32_t)method.type_param_count, count = prefix + own;
    SourceGenericParameter **parameters = count ? source_alloc(ctx,count,sizeof(*parameters)) : NULL;
    if (count && !parameters) return false;
    for (uint32_t p = 0; p < count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        SourceGenericParameter *parameter = p < prefix ? parent.type_params[p] : method.type_params[p-prefix];
        if (!parameter || !source_generic_parameter_form(ctx, parameter).name || !*source_generic_parameter_form(ctx, parameter).name)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"interface method type parameter is malformed");
        for (uint32_t earlier = 0; earlier < p; ++earlier) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (source_text_same(ctx, NULL, source_generic_parameter_form(ctx, parameter).name, source_generic_parameter_form(ctx, parameters[earlier]).name))
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"interface method type parameter duplicates or shadows a parameter");
        }
        parameters[p] = parameter;
    }
    uint32_t identity = ctx->interface_member_declarations[owner->index][member];
    ctx->type_scope = (SourceTypeScope){true,owner->node,parameters,count,
        own ? identity : prefix ? owner->declaration : 0,member + 1};
    return true;
}
static bool source_interface_method_query(SourceContext *ctx, SourceName *owner,
    uint32_t member, const XrXirInterfaceMethod *method) {
    XrXirType signature = method->signature;
    const XrXirTypeNode *callable = xr_xir_callable_signature(&ctx->types, signature);
    if (!callable) return source_fail(ctx, owner->node, XR_XIR_BAD_TYPE, "interface method signature is missing");
    uint32_t count = callable->parameter_count;
    XrXirSourceType *parameters = count ? source_alloc(ctx, count, sizeof(*parameters)) : NULL;
    if (count && !parameters) return false;
    for (uint32_t p = 0; p < count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        parameters[p] = source_query_type(ctx, callable->parameters[p].type);
    }
    uint32_t id = ctx->interface_member_declarations[owner->index][member];
    XrXirSourceDeclaration *query = (XrXirSourceDeclaration *)&ctx->query.declarations[id - 1];
    query->type = source_query_type(ctx, callable->result);
    query->failure = source_query_type(ctx, callable->element);
    query->parameters = parameters; query->parameter_count = count;
    const XrXirInterfaceDeclaration *parent = &ctx->interfaces.declarations[owner->index];
    uint32_t total = parent->parameter_count + method->own_parameter_count;
    XrXirConstraint *constraints = total ? source_alloc(ctx,total,sizeof(*constraints)) : NULL;
    if (total && !constraints) return false;
    for (uint32_t p = 0; p < total; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        constraints[p] = p < parent->parameter_count ? parent->constraints[p] :
            method->constraints[p-parent->parameter_count];
    }
    query->generic_parent = parent->parameter_count ? owner->declaration : 0;
    query->generic_parent_count = parent->parameter_count;
    query->generic_parameter_count = total;
    query->generic_constraints = constraints;
    return true;
}
static bool source_interface_method(SourceContext *ctx, SourceName *owner,
    uint32_t member, XrXirInterfaceMethod *output) {
    SourceNode *node = source_interface_decl_form(ctx, owner->node).methods[member];
    if (!node || !source_is_interface_method(ctx, node))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "interface method declaration required");
    SourceInterfaceMethodForm method = source_interface_method_form(ctx, node);
    if (method.receiver_mode != XR_PARAM_READ || method.attr_count ||
        method.borrow_origin_count || method.borrow_origin_syntax || method.param_count < 0 ||
        method.param_count > 65536 || (method.param_count && !method.params))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this form of interface method is not supported");
    uint32_t parameter_scope=0;
    if(!source_method_parameter_scope(ctx,node,&parameter_scope))return false;
    SourceName *symbol = source_member_name(ctx,owner,&ctx->interface_members[owner->index],node,method.name);
    if (!symbol) return false;
    symbol->kind = SOURCE_INTERFACE; symbol->index = member; symbol->module = owner->module;
    if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_MEMBER, owner->declaration,
        source_query_range(ctx, node, NULL))) return false;
    if (!source_query_syntax_role(ctx, symbol->declaration, XR_XIR_SOURCE_SYNTAX_METHOD, 0)) return false;
    ctx->interface_member_declarations[owner->index][member] = symbol->declaration;
    if (!source_interface_method_scope(ctx,owner,member)) return false;
    uint32_t own = (uint32_t)method.type_param_count;
    XrXirConstraint *constraints = own ? source_alloc(ctx,own,sizeof(*constraints)) : NULL;
    if (own && !constraints) return false;
    for (uint32_t p = 0; p < own; ++p)
        if (!source_parameter_constraints(ctx,node,method.type_params[p],&constraints[p])) return false;
    uint32_t count = (uint32_t)method.param_count;
    XrXirCallableParameter *parameters = count ? source_alloc(ctx, count, sizeof(*parameters)) : NULL;
    if (count && !parameters) return false;
    for (uint32_t p = 0; p < count; ++p) {
        SourceParameter *parameter = method.params[p];
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!parameter || !source_parameter_form(ctx, parameter).name || !*source_parameter_form(ctx, parameter).name || source_text_same(ctx, NULL, source_parameter_form(ctx, parameter).name, "this") ||
            !source_parameter_form(ctx, parameter).type || source_parameter_form(ctx, parameter).pattern ||
            (source_parameter_form(ctx, parameter).passing_mode != XR_PARAM_READ && source_parameter_form(ctx, parameter).passing_mode != XR_PARAM_MOVE) ||
            source_parameter_form(ctx, parameter).is_rest || source_parameter_form(ctx, parameter).default_value)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this form of interface method parameter is not supported");
        uint32_t item=0;
        if(!source_parameter_item(ctx,node,parameter,parameter_scope,&item))return false;
        if (!source_type(ctx, source_parameter_form(ctx, parameter).type, &parameters[p].type)) return false;
        parameters[p].mode=source_parameter_form(ctx, parameter).passing_mode;
        parameters[p].escaping=source_type_ref_form(ctx, source_parameter_form(ctx, parameter).type).parameter_escaping;
        if (parameters[p].type == XR_XIR_UNIT)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "interface method parameter must be a value type");
    }
    XrXirType result, signature, error;
    if (!source_type(ctx, method.return_type, &result) ||
        !source_error_clause_type(ctx, &method.throws_clause, method.guarantees, &error) ||
        !source_method_signature(ctx, parameters, count, result, error, &signature)) return false;
    XrXirTypeNode declared = *xr_xir_callable_signature(&ctx->types, signature);
    declared.flags |= method.may_suspend ? XR_XIR_CALLABLE_SUSPENDS : XR_XIR_CALLABLE_NO_SUSPEND;
    if (method.thread) declared.flags = (declared.flags & ~XR_XIR_CALLABLE_THREAD) | xir_thread_flags(method.thread);
    if (!source_intern_type(ctx, declared, &signature)) return false;
    *output = (XrXirInterfaceMethod){{method.name,(uint32_t)source_text_size(ctx, method.name)},signature,0,own,constraints};
    return source_interface_method_query(ctx, owner, member, output);
}
static bool source_interface_signature(SourceContext *ctx, SourceName *owner) {
    SourceInterfaceDeclForm declaration = source_interface_decl_form(ctx, owner->node);
    uint32_t parents = (uint32_t)declaration.extends_count, methods = (uint32_t)declaration.method_count;
    XrXirInterfaceApplication *applications = parents ? source_alloc(ctx, parents, sizeof(*applications)) : NULL;
    XrXirInterfaceMethod *members = methods ? source_alloc(ctx, methods, sizeof(*members)) : NULL;
    uint32_t *identities = methods ? source_alloc(ctx, methods, sizeof(*identities)) : NULL;
    if ((parents && !applications) || (methods && (!members || !identities))) return false;
    ctx->interface_member_declarations[owner->index] = identities;
    for (uint32_t p = 0; p < parents; ++p)
        if (!((ctx)->diagnostic.status == XR_XIR_OK) ||
            !source_interface_application(ctx, owner->node, declaration.extends[p], &applications[p])) return false;
    for (uint32_t m = 0; m < methods; ++m)
        if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_interface_method(ctx, owner, m, &members[m])) return false;
    XrXirInterfaceDeclaration *record = (XrXirInterfaceDeclaration *)&ctx->interfaces.declarations[owner->index];
    record->parents = applications; record->parent_count = parents; record->methods = members; record->method_count = methods;
    return true;
}
static bool source_interface_signatures(SourceContext *ctx) {
    SourceTypeScope saved = ctx->type_scope;
    uint32_t module = ctx->module;
    bool ok = true;
    for (uint32_t d = 0; d < ctx->interfaces.count && ok; ++d) {
        SourceName *owner = ctx->interface_sources[d];
        if (owner->checked_library) continue;
        source_interface_scope(ctx, owner);
        ok = source_interface_signature(ctx, owner);
    }
    ctx->type_scope = saved; ctx->module = module; return ok;
}
