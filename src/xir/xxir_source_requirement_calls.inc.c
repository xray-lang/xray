/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_requirement_calls.inc.c - Definition-bound abstract method calls
 *
 * KEY CONCEPT:
 *   Incremental own evidence preserves original requirement authority and
 *   evaluates each argument once before complete tuple proof and publication.
 */
static bool source_reify_type(SourceContext *ctx, SourceNode *site,
    const XrXirTypes *pool, XrXirType input, XrXirType *output) {
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    const XrXirTypeNode *found = xr_xir_type_node(pool,input);
    if (!found) { *output = input; return true; }
    if (ctx->depth >= 128) return source_fail(ctx,site,XR_XIR_BUDGET,"requirement type depth exhausted");
    ++ctx->depth;
    XrXirTypeNode node = *found;
    bool ok = true;
    if (node.kind == XR_XIR_TYPE_CALLABLE || node.kind == XR_XIR_TYPE_TUPLE) {
        XrXirCallableParameter *parameters = node.parameter_count ? source_alloc(ctx,node.parameter_count,sizeof(*parameters)) : NULL;
        ok = !node.parameter_count || parameters;
        for (uint32_t p = 0; p < node.parameter_count && ok; ++p) {
            parameters[p].mode = node.parameters[p].mode;
            parameters[p].escaping = node.parameters[p].escaping;
            ok = source_reify_type(ctx,site,pool,node.parameters[p].type,&parameters[p].type);
        }
        node.parameters = parameters;
        if (ok && node.kind == XR_XIR_TYPE_CALLABLE) ok = source_reify_type(ctx,site,pool,node.result,&node.result);
        if (ok && node.kind == XR_XIR_TYPE_CALLABLE) ok = source_reify_type(ctx,site,pool,node.element,&node.element);
    } else if (node.kind == XR_XIR_TYPE_NOMINAL) {
        XrXirType *arguments = node.nominal.argument_count ? source_alloc(ctx,node.nominal.argument_count,sizeof(*arguments)) : NULL;
        ok = !node.nominal.argument_count || arguments;
        for (uint32_t a = 0; a < node.nominal.argument_count && ok; ++a)
            ok = source_reify_type(ctx,site,pool,node.nominal.arguments[a],&arguments[a]);
        node.nominal.arguments = arguments; node.nominal.fields = NULL; node.nominal.field_count = 0;
    } else ok = source_reify_type(ctx,site,pool,node.element,&node.element);
    --ctx->depth;
    return ok && source_intern_type(ctx,node,output);
}
static bool source_reify_application(SourceContext *ctx, SourceNode *site,
    const XrXirTypes *pool, const XrXirInterfaceApplication *input, XrXirInterfaceApplication *output) {
    XrXirType *arguments = input->argument_count ? source_alloc(ctx,input->argument_count,sizeof(*arguments)) : NULL;
    if (input->argument_count && !arguments) return false;
    for (uint32_t a = 0; a < input->argument_count; ++a)
        if (!source_reify_type(ctx,site,pool,input->arguments[a],&arguments[a])) return false;
    *output = (XrXirInterfaceApplication){input->declaration,arguments,input->argument_count};
    return true;
}
static bool source_requirement_prove(SourceContext *ctx, SourceNode *node,
    uint32_t member, XrXirInterfaceApplication application, SourceSubstitution substitution,
    XrXirType *signature) {
    const XrXirInterfaceMethod *method = &ctx->interfaces.declarations[application.declaration].methods[member];
    uint32_t own = method->own_parameter_count, parent = application.argument_count, count = substitution.count;
    const XrXirType *types = substitution.types;
    if (parent > 65536 || own > 65536-parent || count != parent+own)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"requirement substitution shape mismatch");
    SourceSubstitution prefix = {types,parent};
    if (!source_instantiation_prove(ctx,node,
        (XrXirDeclarationContext){XR_XIR_CONTEXT_INTERFACE,application.declaration,0},prefix)) return false;
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx,&declarations);
    XrXirProofContext context = {&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    for (uint32_t p = 0; p < own; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        XrXirConstraintUse use = {&module,
            {XR_XIR_CONTEXT_INTERFACE_METHOD,application.declaration,member},parent+p,types,count};
        XrXirStatus status = xir_compile_constraints_prove_controlled(&ctx->compile, &context, &use,ctx->request);
        if (status == XR_XIR_OK) status = xr_xir_compile_type_access(&ctx->compile, &module, ctx->function, types[parent+p]);
        if (status != XR_XIR_OK)
            return source_constraint_failure(ctx,node,use.declaration,p,types[parent+p],status);
    }
    return source_substitute(ctx,&substitution,method->signature,0,signature);
}
typedef struct SourceRequirementSelection {
    XrXirInterfaceApplication application;
    uint32_t member;
} SourceRequirementSelection;
static bool source_requirement_select(SourceContext *ctx, SourceNode *node,
    SourceValue receiver, const char *name, SourceRequirementSelection *output) {
    uint32_t parameter = (uint32_t)receiver.type - XR_XIR_TYPE_PARAMETER_BASE;
    const XrXirGeneric *generic = &ctx->generics[ctx->function];
    if (parameter >= generic->parameter_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"receiver has no declaration parameter context");
    const XrXirConstraint *constraint = &generic->constraints[parameter];
    if (!constraint->interface_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"no constraint of this type parameter gives its values members");
    XrXirTypes input = ctx->types;
    XrXirInterfaceClosure *closure = NULL;
    XrXirInterfaceClosureRoots roots = {&ctx->interfaces,&input,
        constraint->interfaces,constraint->interface_count,generic->parameter_count};
    XrXirStatus status = xr_xir_compile_interface_closure_build(&ctx->compile, &roots, &closure);
    if (status != XR_XIR_OK) return source_fail(ctx,node,status,"interface requirements are invalid");
    bool ok = false;
    const XrXirInterfaceRequirement *selected = NULL;
    size_t length = source_text_size(ctx, name);
    for (uint32_t r = 0; r < xr_xir_interface_closure_requirement_count(closure); ++r) {
        const XrXirInterfaceRequirement *requirement = xr_xir_interface_closure_requirement(closure,r);
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        if (length == requirement->name.length && source_span_same(ctx, NULL, name, requirement->name.bytes, length))
            if (!selected) selected = requirement;
    }
    if (!selected) { source_fail(ctx,node,XR_XIR_BAD_TYPE,"member is absent from declared interface requirements"); goto done; }
    if (!source_reify_application(ctx,node,xr_xir_interface_closure_types(closure),
        xr_xir_interface_closure_application(closure,selected->application),&output->application)) goto done;
    if (output->application.declaration != selected->origin_interface) {
        source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"requirement application origin mismatch"); goto done;
    }
    output->member = selected->member; ok = true;
done:
    xr_xir_compile_interface_closure_free(closure);
    return ok;
}
static bool source_requirement_call(SourceContext *ctx, SourceNode *node,
    SourceValue receiver, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.arg_count < 0 || (call.arg_count && !call.arguments))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"interface method arguments are malformed");
    SourceRequirementSelection selected = {0};
    if (!source_requirement_select(ctx,node,receiver,source_member_access_form(ctx, call.callee).name,&selected)) return false;
    XrXirInterfaceApplication application = selected.application;
    bool ok = false;
    XrXirType signature;
    const XrXirInterfaceMethod *method = &ctx->interfaces.declarations[application.declaration].methods[selected.member];
    /* Copy the node before argument expressions append to the descriptor arena. */
    XrXirTypeNode formal = *xr_xir_callable_signature(&ctx->types,method->signature);
    if ((formal.flags & XR_XIR_CALLABLE_LENDS_RECEIVER) &&
        !source_lending_receiver(ctx, source_member_access_form(ctx, call.callee).object, &receiver)) goto done;
    uint32_t own = method->own_parameter_count, parent = application.argument_count;
    const XrXirConstraint *own_constraints=method->constraints;
    if (parent > 65536 || own > 65536-parent || call.type_arg_count < 0 ||
        (call.type_arg_count && ((uint32_t)call.type_arg_count != own || !call.type_args))) {
        source_fail(ctx,node,XR_XIR_BAD_TYPE,"give all type arguments of the interface method or none"); goto done;
    }
    uint32_t count = parent+own;
    SourceCallStorage storage={0};
    if (!source_call_storage(ctx,count,(uint64_t)formal.parameter_count+1,&storage)) goto done;
    XrXirType *types=storage.types;
    for (uint32_t p = 0; p < parent; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        types[p] = application.arguments[p];
    }
    SourceSubstitution substitution = {types,count};
    SourceValue *arguments=storage.values;
    arguments[0] = receiver;
    SourceCallPlan plan = {.family=SOURCE_CALL_REQUIREMENT,.prefix={application.arguments,parent},.substitution=substitution,.function_parameters=NULL,
        .requirement_parameters=formal.parameters,.values=arguments,.parameter_offset=0,.value_offset=1,.parameter_kinds=NULL,.argument_contexts=NULL};
    plan.declaration.callable=method->signature;plan.declaration.interface_declaration=application.declaration;
    plan.declaration.interface_member=selected.member;
    plan.declaration.receiver_type=receiver.type;
    SourceCallSyntax syntax;
    if (!source_call_syntax(ctx,node,&syntax) || !source_call_expand(ctx,node,&syntax,&plan,formal.parameter_count)) goto done;
    if ((uint32_t)syntax.arg_count!=formal.parameter_count) {
        source_fail(ctx,node,XR_XIR_BAD_TYPE,"interface method argument arity mismatch"); goto done;
    }
    if (!source_call_plan_arguments(ctx,node,&plan,&syntax,own_constraints)) goto done;
    if (!source_requirement_prove(ctx,node,selected.member,application,substitution,&signature)) goto done;
    XrXirTypeNode callable = *xr_xir_callable_signature(&ctx->types,signature);
    SourceCallConversions conversions={SOURCE_CALL_REQUIREMENT,substitution,NULL,callable.parameters,
        arguments,callable.parameter_count,1,false};
    if (!source_call_conversions(ctx,node,&conversions)) goto done;
    if(!source_hir_call_commit(ctx,node,&plan,arguments,callable.parameter_count+1,callable.parameter_count+1))goto done;
    XrXirInstruction op = {XR_XIR_CALL_REQUIREMENT,callable.result,{0},{0},
        xr_xir_requirement(application.declaration,selected.member),{0}};
    ok = source_type_arguments(ctx,node,substitution.types,substitution.count,&op) &&
        source_query_target_token_reference(ctx,call.callee,
            ctx->interface_member_declarations[application.declaration][selected.member],XR_XIR_SOURCE_CALL) &&
        source_hir_call_group(ctx,plan.signature,op,arguments,value);
done:
    return ok;
}
