/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_direct_arguments.inc.c - Shared free and nominal method call operands
 *
 * KEY CONCEPT:
 *   Fixed owner arguments precede the type arguments of the call; defaults execute
 *   only after explicit value evidence and complete declaration proof.
 */
typedef struct SourceDirectRequest {
    uint32_t function;
    SourceSubstitution prefix;
    const SourceValue *receiver;
    bool fixed_generic_values;
    bool runs_member; /* a function of the library that a member of a built-in type runs */
    /* The place syntax of a ref receiver, NULL for a value receiver. */
    SourceNode *reference_receiver;
    SourceNode *read_receiver; /* The syntax of a value receiver, where it has one. */
    bool json_path_root;
} SourceDirectRequest;
typedef struct SourceDirectArguments {
    SourceSubstitution substitution;
    SourceValue *values;
    uint32_t count;
    XrXirType result;
    uint32_t receiver_count;
    XrXirTypedBodySignature signature;
} SourceDirectArguments;
static bool source_expectation_owner(const SourceContext *ctx,uint32_t index) {
    return (ctx->expect && index==ctx->expect->index) ||
        (ctx->expect_equal && index==ctx->expect_equal->index) ||
        (ctx->expect_throws && index==ctx->expect_throws->index);
}
/* Keep the caller's operands and labels in order. Two private, named literals
 * follow them so omission of the message still selects the ordinary default.
 * The binding pass rejects attempts to supply either coordinate twice. */
static bool source_expectation_coordinates(SourceContext *ctx,SourceNode *node,SourceCallSyntax *syntax) {
    const SourceNode *callee=source_is_call(ctx, node)?source_call_expr_form(ctx, node).callee:NULL;
    if (!callee || source_span(ctx, callee).line<=0 || source_span(ctx, callee).column<=0)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"test expectation has no call location");
    uint32_t count=(uint32_t)syntax->arg_count;
    if (count>3) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"too many test expectation arguments");
    SourceNode **arguments=source_alloc(ctx,count+2,sizeof(*arguments));
    XrCallArgAccess *accesses=source_alloc(ctx,count+2,sizeof(*accesses));
    SourceArgumentLabel *labels=source_alloc(ctx,count+2,sizeof(*labels));
    if (!arguments || !accesses || !labels) return false;
    for (uint32_t a=0;a<count;++a) {
        arguments[a]=syntax->arguments[a];
        if (syntax->arg_accesses) accesses[a]=syntax->arg_accesses[a];
        if (syntax->arg_labels) labels[a]=syntax->arg_labels[a];
    }
    for (uint32_t i=0;i<2;++i) {
        arguments[count+i]=source_make_integer(ctx,(uint64_t)(i?source_span(ctx, callee).column:source_span(ctx, callee).line));
        if (!arguments[count+i]) return false;
        labels[count+i].name=i?"__column":"__line";
    }
    syntax->arguments=arguments;syntax->arg_accesses=accesses;syntax->arg_labels=labels;
    syntax->arg_count+=2;
    return true;
}

static bool source_module_dependency(SourceContext *, uint32_t, uint32_t);

/* A module that has a value of a type of the JSON library depends on it as if
 * it wrote the name of the type. */
static bool source_result_dependency(SourceContext *ctx, XrXirType result) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, result);
    if (!ctx->json_types_module || !node || node->kind != XR_XIR_TYPE_NOMINAL) return true;
    const XrXirLiteral owner = ctx->nominals.declarations[node->nominal.declaration].module;
    const XrXirSourceModule *types = &ctx->modules[ctx->json_types_module - 1];
    return owner.length != types->name_length || memcmp(owner.bytes, types->name, owner.length) ||
        source_module_dependency(ctx, ctx->module, ctx->json_types_module - 1);
}
static bool source_direct_arguments(SourceContext *ctx, SourceNode *node,
    const SourceDirectRequest *request, SourceDirectArguments *output) {
    *output = (SourceDirectArguments){0};
    if (!source_unsafe_call(ctx,node,request->function)) return false;
    SourceCallSyntax syntax;if (!source_call_syntax(ctx,node,&syntax)) return false;
    bool expectation=source_expectation_owner(ctx,request->function);
    if (expectation && !source_expectation_coordinates(ctx,node,&syntax)) return false;
    syntax.reference_receiver=request->reference_receiver;
    if (request->receiver) {
        syntax.read_receiver=request->read_receiver;
        syntax.read_receiver_type=request->receiver->type;
    }
    const SourceCallSyntax *call=&syntax;
    uint32_t index = request->function, offset = request->receiver ? 1 : 0;
    XrXirFunction function = ctx->functions[index];
    uint32_t count = ctx->generics[index].parameter_count, prefix = request->prefix.count;
    if (prefix > count || count > 65536 || call->arg_count < 0 || call->type_arg_count < 0 ||
        (call->arg_count && !call->arguments) || (prefix && !request->prefix.types))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"direct call declaration shape mismatch");
    const XrXirFunctionIdentity *identity = &ctx->identities[index];
    /* A field reader takes the type's parameters as its own binders. */
    const bool reader = identity->method_kind == XR_XIR_MEMBER_HELPER && ctx->bodies[index].node &&
        source_item(ctx, ctx->bodies[index].node) == XR_HIR_DEF_FUNCTION &&
        (source_definition(ctx, ctx->bodies[index].node)->flags & XR_HIR_DEF_COMPARE_FIELDS);
    uint32_t declared_prefix = request->runs_member ? prefix : identity->nominal_owner && !reader ?
        ctx->nominals.declarations[identity->nominal_owner-1].parameter_count : 0;
    if (prefix != declared_prefix || (request->runs_member && identity->nominal_owner) ||
        !!request->receiver != (request->runs_member || identity->method_kind == XR_XIR_READ_METHOD))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"direct call parameter owner mismatch");
    uint32_t own = count-prefix, supplied = (uint32_t)call->arg_count+offset;
    const XrXirConstraint *constraints=ctx->generics[index].constraints;
    if (own && !constraints) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"direct call binder is missing");
    const XrXirConstraint *own_constraints=own ? constraints+prefix : NULL;
    if (call->type_arg_count && ctx->generics[index].parameter_kinds)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"this type argument follows from the callback and cannot be written");
    if (call->type_arg_count && ((uint32_t)call->type_arg_count != own || !call->type_args))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0357: give all type arguments of the call or none");
    SourceCallStorage storage={0};
    if (!source_call_storage(ctx,count,function.parameter_count,&storage)) return false;
    XrXirType *types=storage.types;
    SourceValue *values=storage.values;
    for (uint32_t p=0;p<prefix;++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        types[p]=request->prefix.types[p];
    }
    if (offset) values[0]=*request->receiver;
    bool ok = false;
    SourceSubstitution substitution = {types,count};
    SourceCallPlan plan = {.family=SOURCE_CALL_FUNCTION,.prefix=request->prefix,.substitution=substitution,.function_parameters=function.parameters,.requirement_parameters=NULL,
        .values=values,.parameter_offset=offset,.value_offset=offset,.parameter_kinds=ctx->generics[index].parameter_kinds,.argument_contexts=NULL,
        .fixed_arguments=request->fixed_generic_values,
        .json_path_root=request->json_path_root};
    plan.declaration.function=index;
    if (identity->promises & XR_XIR_FUNCTION_OVERRIDE) plan.declaration.declarer=source_default_declarer(ctx,index)+1;
    plan.declaration.runs_member=request->runs_member;
    plan.caller_coordinates=expectation;
    if(identity->promises&XR_XIR_FUNCTION_REST) {
        plan.rest_count=function.parameter_count;plan.rest_array=UINT32_MAX;
        if(plan.rest_count<=offset||!xr_xir_type_is_array(&ctx->types,function.parameters[plan.rest_count-1]))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"rest declaration has no final Array owner");
        plan.rest_element=xr_xir_array_element(&ctx->types,function.parameters[plan.rest_count-1]);
    }
    if (!source_call_expand(ctx,node,&syntax,&plan,function.parameter_count)) return false;
    supplied=(plan.rest_count?source_call_rest_prefix(&plan,&syntax):(uint32_t)syntax.arg_count)+offset;
    if(plan.rest_count && syntax.arg_count) {
        plan.values=source_recipe_storage(ctx,(uint32_t)syntax.arg_count+offset,sizeof(*plan.values));
        if(!plan.values)return false;
        if(offset)plan.values[0]=values[0];
    }
    if ((!plan.named_arguments && !source_argument_arity(ctx,node,index,supplied)) || !source_call_plan_arguments(ctx,node,&plan,&syntax,own_constraints)) return false;
    if (!source_instantiation_prove(ctx,node,(XrXirDeclarationContext){XR_XIR_CONTEXT_FUNCTION,index,0},substitution)) goto done;
    if(plan.rest_count&&!source_call_rest_pack(ctx,node,&plan,&syntax,values))goto done;
    for (uint32_t p=offset;p<function.parameter_count-(plan.rest_count?1u:0u);++p)
        if (source_call_default_needed(&plan,p,supplied) &&
            !source_argument_default(ctx,node,index,p,&substitution,plan.fixed_arguments,&values[p])) goto done;
    SourceCallConversions conversions={SOURCE_CALL_FUNCTION,substitution,function.parameters,NULL,
        values,function.parameter_count,0,request->fixed_generic_values};
    if (!source_call_conversions(ctx,node,&conversions)) goto done;
    XrXirType result;
    if (!source_substitute(ctx,&substitution,function.result,0,&result) ||
        !source_result_dependency(ctx,result)) goto done;
    if(!source_hir_call_commit(ctx,node,&plan,values,function.parameter_count,supplied))goto done;
    *output=(SourceDirectArguments){substitution,values,function.parameter_count,result,offset,plan.signature}; ok=true;
done:
    return ok;
}
