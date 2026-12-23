/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_direct_arguments.inc.c - Shared free and nominal method call operands
 *
 * KEY CONCEPT:
 *   Fixed owner arguments precede the sole own inference state; defaults execute
 *   only after explicit value evidence and complete declaration proof.
 */
#include "xxir_type_inference.h"
typedef struct SourceJsonClassSchema SourceJsonClassSchema;
static bool source_json_concrete_schema(SourceContext *, SourceNode *, XrXirType,
    const XrXirProofContext *, SourceJsonClassSchema **);
static bool source_json_class_parse_default(SourceContext *, SourceNode *, uint32_t);

typedef struct SourceDirectRequest {
    uint32_t function;
    SourceSubstitution prefix;
    const SourceValue *receiver;
    SourceExpectedType expected_result;
    bool fixed_generic_values;
    bool runs_member; /* a function of the library that a member of a built-in type runs */
    /* The place syntax of a ref receiver, NULL for a value receiver. */
    SourceNode *reference_receiver;
    bool json_encoding, json_path_root, json_path_projection;
    SourceJsonClassSchema **json_parse_classes;
    SourceJsonEditRoot *json_edit_root;
} SourceDirectRequest;
typedef struct SourceDirectArguments {
    SourceSubstitution substitution;
    SourceValue *values;
    uint32_t count;
    XrXirType result;
    uint32_t receiver_count;
    XrXirTypedBodySignature signature;
    const uint32_t *display_argument_formals;
    uint32_t display_argument_count;
    bool display_argument_binding_known;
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
static bool source_direct_arguments(SourceContext *ctx, SourceNode *node,
    const SourceDirectRequest *request, SourceDirectArguments *output) {
    *output = (SourceDirectArguments){0};
    if (!source_unsafe_call(ctx,node,request->function)) return false;
    SourceCallSyntax syntax;if (!source_call_syntax(ctx,node,&syntax)) return false;
    bool expectation=source_expectation_owner(ctx,request->function);
    if (expectation && !source_expectation_coordinates(ctx,node,&syntax)) return false;
    syntax.reference_receiver=request->reference_receiver;
    SourceExpectedType json_input = {0};
    if (request->json_encoding && syntax.type_arg_count) {
        if (syntax.type_arg_count != 1 || !syntax.type_args[0])
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.stringify expects one explicit type argument");
        json_input.present = true;
        if (!source_type(ctx, syntax.type_args[0], &json_input.type)) return false;
        syntax.type_arg_count = 0;
        syntax.type_args = NULL;
    }
    if (request->json_path_projection) {
        /* The public target belongs to the projection after the private call. */
        syntax.type_arg_count = 0;
        syntax.type_args = NULL;
    }
    const SourceCallSyntax *call=&syntax;
    uint32_t index = request->function, offset = request->receiver ? 1 : 0;
    XrXirFunction function = ctx->functions[index];
    uint32_t count = ctx->generics[index].parameter_count, prefix = request->prefix.count;
    if (prefix > count || count > 65536 || call->arg_count < 0 || call->type_arg_count < 0 ||
        (call->arg_count && !call->arguments) || (prefix && !request->prefix.types))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"direct call declaration shape mismatch");
    const XrXirFunctionIdentity *identity = &ctx->identities[index];
    uint32_t declared_prefix = request->runs_member ? prefix : identity->nominal_owner ?
        ctx->nominals.declarations[identity->nominal_owner-1].parameter_count : 0;
    if (prefix != declared_prefix || (request->runs_member && identity->nominal_owner) ||
        !!request->receiver != (request->runs_member || identity->method_kind == XR_XIR_READ_METHOD))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"direct call parameter owner mismatch");
    uint32_t own = count-prefix, supplied = (uint32_t)call->arg_count+offset;
    const XrXirConstraint *constraints=ctx->generics[index].constraints;
    if (own && !constraints) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"direct call binder is missing");
    const XrXirConstraint *own_constraints=own ? constraints+prefix : NULL;
    if (call->type_arg_count && ctx->generics[index].parameter_kinds)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"callback result variables require inferred callable evidence");
    if (call->type_arg_count && ((uint32_t)call->type_arg_count != own || !call->type_args))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"call requires its exact explicit type arguments or an omitted list");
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
    SourceSubstitution default_types = substitution;
    const XrXirType scalar_default_type = XR_XIR_STRING;
    SourceCallPlan plan = {.family=SOURCE_CALL_FUNCTION,.prefix=request->prefix,.substitution=substitution,.function_parameters=function.parameters,.requirement_parameters=NULL,
        .result=function.result,.expected_result=request->expected_result,.values=values,.parameter_offset=offset,.value_offset=offset,.parameter_kinds=ctx->generics[index].parameter_kinds,.argument_contexts=NULL,
        .fixed_arguments=request->fixed_generic_values, .json_encoding=request->json_encoding,
        .json_path_root=request->json_path_root,.json_edit_root=request->json_edit_root,
        .json_input=json_input};
    plan.declaration.function=index;
    plan.declaration.runs_member=request->runs_member;
    plan.caller_coordinates=expectation;
    if(identity->promises&XR_XIR_FUNCTION_REST) {
        plan.rest_count=function.parameter_count;plan.rest_array=UINT32_MAX;
        if(!plan.rest_count||offset||!xr_xir_type_is_array(&ctx->types,function.parameters[plan.rest_count-1]))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"rest declaration has no final Array owner");
        plan.rest_element=xr_xir_array_element(&ctx->types,function.parameters[plan.rest_count-1]);
    }
    const XrXirTypeNode *task=xr_xir_type_node(&ctx->types,function.result);
    if (!plan.expected_result.present && ctx->active_expression &&
        ctx->active_expression->task_element_context.present && task && task->kind==XR_XIR_TYPE_TASK) {
        /* Await contributes result-element evidence only. It says nothing
         * about the error parameter of the returned Task handle. */
        plan.result=task->element;plan.expected_result=ctx->active_expression->task_element_context;
    }
    if (!source_call_expand(ctx,node,&syntax,&plan,function.parameter_count)) return false;
    supplied=plan.rest_count?source_call_rest_prefix(&plan,&syntax):(uint32_t)syntax.arg_count+offset;
    if(plan.rest_count && syntax.arg_count) {
        plan.values=source_recipe_storage(ctx,(uint32_t)syntax.arg_count,sizeof(*plan.values));
        if(!plan.values)return false;
    }
    if ((!plan.named_arguments && !source_argument_arity(ctx,node,index,supplied)) || !source_call_plan_arguments(ctx,node,&plan,&syntax,own_constraints)) return false;
    XrXirType payload = request->json_parse_classes && count == 1 ?
        xr_xir_nullable_element(&ctx->types, types[0]) : XR_XIR_UNIT;
    XrXirType record_element = request->json_parse_classes && count == 1 ?
        xir_json_lexical_record_array_element(&ctx->types, payload ? payload : types[0]) : XR_XIR_UNIT;
    const bool lexical_record = request->json_parse_classes && count == 1 &&
        (xr_xir_type_is_class(&ctx->types, types[0]) || xr_xir_type_is_struct(&ctx->types, types[0]) ||
         source_json_optional_record_payload(ctx, types[0]) != XR_XIR_UNIT ||
         record_element != XR_XIR_UNIT || xir_json_record_map_element(&ctx->types, payload ? payload : types[0]) ||
         xr_xir_nested_i64_array_element(&ctx->types, types[0]) != XR_XIR_UNIT);
    const bool lexical_scalar_tree = request->json_parse_classes && count == 1 &&
        (xir_json_direct_array_tree_leaf(&ctx->types, types[0]) ||
            xir_json_nullable_scalar_array_element(&ctx->types, types[0]));
    if (lexical_record || lexical_scalar_tree) {
        /* Only the governed source expansion can discharge this bound by
         * constructing from an authentic schema. No generic call is emitted. */
        if (!ctx->json_parse_module || index != ctx->json_parse.caller || prefix ||
            function.result != (XrXirType)XR_XIR_TYPE_PARAMETER_BASE ||
            xr_xir_binder_kind(&ctx->generics[index], 0) != XR_XIR_BINDER_TYPE ||
            constraints[0].markers != XR_XIR_CONSTRAINT_JSON_DECODABLE || constraints[0].interface_count)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class parser declaration has no exact Decodable bound");
        XrXirDeclarations declarations;
        XrXirModule module = source_module_view(ctx, &declarations);
        XrXirProofContext proof = {&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
        XrXirStatus visibility = xr_xir_compile_type_access(&ctx->compile, &module, ctx->function, types[0]);
        if (visibility != XR_XIR_OK)
            return source_fail(ctx, node, visibility, "JSON parser requires an accessible nominal type");
        if (!lexical_scalar_tree &&
            !source_json_concrete_schema(ctx, node, types[0], &proof, request->json_parse_classes)) goto done;
        const bool concrete_expansion = *request->json_parse_classes || lexical_scalar_tree;
        if (!concrete_expansion &&
            !source_instantiation_prove(ctx, node, (XrXirDeclarationContext){XR_XIR_CONTEXT_FUNCTION,index,0},
                substitution)) goto done;
        if (concrete_expansion && source_call_default_needed(&plan, 1, supplied)) {
            if (!source_json_class_parse_default(ctx, node, index)) goto done;
            /* The verified Reject initializer does not use the result binder. */
            default_types = (SourceSubstitution){&scalar_default_type,1};
            if (!source_instantiation_prove(ctx, node, (XrXirDeclarationContext){XR_XIR_CONTEXT_FUNCTION,index,0},
                    default_types)) goto done;
        }
    } else if (!source_instantiation_prove(ctx,node,(XrXirDeclarationContext){XR_XIR_CONTEXT_FUNCTION,index,0},substitution)) goto done;
    if(plan.rest_count&&!source_call_rest_pack(ctx,node,&plan,&syntax,values))goto done;
    for (uint32_t p=offset;p<function.parameter_count-(plan.rest_count?1u:0u);++p)
        if (source_call_default_needed(&plan,p,supplied) &&
            !source_argument_default(ctx,node,index,p,&default_types,&values[p])) goto done;
    SourceCallConversions conversions={SOURCE_CALL_FUNCTION,substitution,function.parameters,NULL,
        values,function.parameter_count,0,request->fixed_generic_values};
    if (!source_call_conversions(ctx,node,&conversions)) goto done;
    XrXirType result;
    if (!source_substitute(ctx,&substitution,function.result,0,&result)) goto done;
    /* The scanner binds text and policy, both independent of the result
     * binder. Preserve the actual default-call specialization in HIR. */
    plan.substitution = default_types;
    if(!source_hir_call_commit(ctx,node,&plan,values,function.parameter_count,supplied))goto done;
    *output=(SourceDirectArguments){substitution,values,function.parameter_count,result,offset,plan.signature,
        plan.display_argument_formals,plan.display_argument_count,plan.display_argument_binding_known}; ok=true;
done:
    return ok;
}

static bool source_direct_signature_names(SourceContext *ctx,SourceNode *node,XrXirSourceCallSignature *signature) {
    uint32_t owner=signature->owner_type.generic_owner;
    if(owner&&signature->result.generic_owner&&owner!=signature->result.generic_owner)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call signature result owner diverged");
    if(signature->result.generic_owner)owner=signature->result.generic_owner;
    for(uint32_t p=0;p<signature->parameter_count;++p) {
        if(!((ctx)->diagnostic.status == XR_XIR_OK))return false;
        uint32_t candidate=signature->parameters[p].generic_owner;
        if(owner&&candidate&&owner!=candidate)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call signature generic owners diverged");
        if(candidate)owner=candidate;
    }
    if(!owner)return true;
    SourceFunction body=ctx->bodies[ctx->function];
    uint32_t count=ctx->type_scope.active?ctx->type_scope.count:body.type_parameter_count;
    uint32_t actual=ctx->type_scope.active?ctx->type_scope.generic_owner:body.generic_owner;
    SourceGenericParameter **parameters=ctx->type_scope.active?ctx->type_scope.parameters:body.type_parameters;
    if(owner!=actual||owner>ctx->query.declaration_count||!parameters||!count||
        count!=ctx->query.declarations[owner-1].generic_parameter_count)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call signature generic names have no owner");
    const char **names=source_alloc(ctx,count,sizeof(*names));if(!names)return false;
    for(uint32_t p=0;p<count;++p) {
        size_t length=0;
        if(!parameters[p])return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call signature generic parameter is missing");
        if(!source_text_length(ctx,node,source_generic_parameter_form(ctx, parameters[p]).name,&length))return false;
        if(!length)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call signature generic name is empty");
        char *name=source_alloc(ctx,length+1,1);
        if(!name||!source_copy_bytes(ctx,node,name,source_generic_parameter_form(ctx, parameters[p]).name,length+1))return false;
        names[p]=name;
    }
    signature->type_parameters=names;signature->type_parameter_count=count;signature->type_parameter_owner=owner;
    return true;
}

/* The CALL reference is appended only after nested arguments have finished.
 * Retain its ordinal, never an array element pointer across metadata growth. */
static bool source_direct_call_signature(SourceContext *ctx,SourceNode *node,uint32_t function,
    const SourceDirectArguments *prepared,uint32_t reference_before) {
    if (!ctx->call_observations) return true;
    if(ctx->query.reference_count==reference_before)return true;
    if(reference_before==UINT32_MAX||ctx->query.reference_count!=reference_before+1||!ctx->calls.count||
        ctx->calls.items[ctx->calls.count-1].reference!=reference_before||function>=ctx->function_count)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"direct call observation identity diverged");
    XrXirFunction declaration=ctx->functions[function];
    if(prepared->count!=declaration.parameter_count||prepared->receiver_count>prepared->count)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"direct call signature arity diverged");
    XrXirSourceType *parameters=prepared->count?source_alloc(ctx,prepared->count,sizeof(*parameters)):NULL;
    if(prepared->count&&!parameters)return false;
    for(uint32_t p=0;p<prepared->count;++p) {
        if(!((ctx)->diagnostic.status == XR_XIR_OK))return false;
        XrXirType shown;
        if(!source_substitute(ctx,&prepared->substitution,declaration.parameters[p],0,&shown))return false;
        if(xr_xir_type_is_cell(&ctx->types,shown))shown=xr_xir_cell_element(&ctx->types,shown);
        parameters[p]=source_query_type(ctx,shown);
    }
    uint32_t visible=prepared->count-(source_expectation_owner(ctx,function)?2:0);
    XrXirSourceCallSignature signature={.parameters=parameters,.parameter_count=visible,
        .receiver_count=prepared->receiver_count,.result=source_query_type(ctx,prepared->result),.known=true};
    if(ctx->identities[function].promises&XR_XIR_FUNCTION_REST) {
        uint32_t *flags=source_alloc(ctx,prepared->count,sizeof(*flags));if(!flags)return false;
        flags[prepared->count-1]=XR_XIR_SOURCE_CALL_VARIADIC;signature.parameter_flags=flags;
    }
    uint32_t declaration_id=ctx->bodies[function].declaration;
    uint32_t owner=declaration_id?ctx->query.declarations[declaration_id-1].parent:0;
    if(owner&&ctx->query.declarations[owner-1].kind==XR_XIR_SOURCE_TYPE) {
        XrXirType actual;
        if(!ctx->query.declarations[owner-1].type.known)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"method signature owner type is unknown");
        if(!source_substitute(ctx,&prepared->substitution,ctx->query.declarations[owner-1].type.type,0,&actual))return false;
        signature.owner_type=source_query_type(ctx,actual);
    }
    if(!source_direct_signature_names(ctx,node,&signature))return false;
    XrXirSourceCall *call=(XrXirSourceCall *)&ctx->calls.items[ctx->calls.count-1];
    call->argument_formals=prepared->display_argument_formals;
    call->argument_count=prepared->display_argument_count;
    call->argument_binding_known=prepared->display_argument_binding_known;
    return source_copy_bytes(ctx,node,&call->signature,&signature,sizeof(signature));
}
