/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_task_call.inc.c - Direct Task creation and owned await successors
 *
 * KEY CONCEPT:
 *   Creation prepares ordinary arguments once; awaiting never executes a synchronous call.
 */
/* What `go` or a thread starts: a declaration that the call names, a method, or
 * a function value whose function is known here. */
typedef struct SourceSpawn {
    SourceNode *site;               /* The `go` or the call that starts the thread. */
    SourceNode *callee;             /* What the call names. */
    SourceNode *call;               /* NULL for a function value that takes no arguments. */
    bool thread;
    SourceName *binding, *target;   /* The name of a function, and its declaration. */
    SourceName *method;
    uint32_t function;
    SourceDirectArguments prepared;
} SourceSpawn;
/* The declaration a spawned call names directly, or none when its callee is a
 * method or a value. */
static void source_spawn_target(SourceContext *ctx, SourceSpawn *spawn) {
    if (source_is_name(spawn->callee)) {
        spawn->binding = visible_name(ctx, source_variable_form(ctx, spawn->callee).name);
        spawn->target = spawn->binding;
        if (spawn->target && spawn->target->kind == SOURCE_IMPORT)
            spawn->target = imported_declaration(ctx, spawn->target, spawn->target->imported);
    } else if (source_is_member(ctx, spawn->callee)) {
        const SourceMemberAccessForm member = source_member_access_form(ctx, spawn->callee);
        if (!source_is_name(member.object)) return;
        spawn->binding = visible_name(ctx, source_variable_form(ctx, member.object).name);
        if (spawn->binding && spawn->binding->kind == SOURCE_MODULE)
            spawn->target = imported_declaration(ctx, spawn->binding, member.name);
    }
    if (spawn->target && spawn->target->kind != SOURCE_FUNCTION) spawn->target = NULL;
}
/* Proves a type that crosses to or from the started body, named by LEAD. */
static bool source_spawn_sendable(SourceContext *ctx, SourceNode *node, uint32_t function, XrXirType type, const char *lead) {
    if (!source_applied_fields(ctx)) return false;
    XrXirDeclarations declarations; XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_FUNCTION, function, 0}};
    XrXirStatus status = xr_xir_compile_type_markers_prove(&ctx->compile, &proof, type, XR_XIR_CONSTRAINT_SENDABLE);
    if (status == XR_XIR_OK) return true;
    char message[sizeof(ctx->diagnostic.message)];
    return source_fail(ctx, node, status, status == XR_XIR_BAD_TYPE &&
        source_obligation_message(ctx, &proof, type, XR_XIR_CONSTRAINT_SENDABLE, lead, message, sizeof(message)) ? message : lead);
}
/* The method that a spawned call runs. Its object is evaluated here, once, and
 * goes to the task as the first argument. A call of a field answers with the
 * value of the field in CALLEE instead. */
static bool source_spawn_method(SourceContext *ctx, SourceSpawn *spawn, SourceValue *callee, bool *evaluated) {
    const SourceMemberAccessForm member = source_member_access_form(ctx, spawn->callee);
    SourceName *base = source_is_name(member.object) ? visible_name(ctx, source_variable_form(ctx, member.object).name) : NULL;
    SourceStaticMethod selected = {0};
    if ((base && base->kind == SOURCE_MODULE) || source_constructor_receiver(ctx, member.object)) return true;
    if (!source_static_select(ctx, spawn->callee, base, false, &selected)) return false;
    SourceDirectRequest direct = {.fixed_generic_values = true, .prefix = selected.substitution};
    SourceValue receiver;
    if (!selected.method) {
        if (!expression(ctx, member.object, &receiver)) return false;
        const uint32_t parameter = (uint32_t) receiver.type - XR_XIR_TYPE_PARAMETER_BASE;
        if (parameter < XR_XIR_TYPE_PARAMETER_LIMIT - XR_XIR_TYPE_PARAMETER_BASE) {
            SourceTypeArguments none = {0};
            const SourceRequirementValueRequest request = {receiver, &none, {0}};
            return *evaluated = source_requirement_value(ctx, spawn->callee, &request, callee) &&
                source_callee_recorded(ctx, spawn->callee, *callee);
        }
        selected.method = source_method_find(ctx, receiver.type, member.name);
        if (!selected.method && xr_xir_type_is_nominal(&ctx->types, receiver.type))
            return *evaluated = source_struct_get_value(ctx, spawn->callee, receiver, callee) &&
                source_callee_recorded(ctx, spawn->callee, *callee);
        if (!selected.method)
            return source_fail(ctx, spawn->site, XR_XIR_UNSUPPORTED,
                "a member of a built-in type cannot be started on its own; call it in a function and start that");
        const XrXirFunctionIdentity *identity = source_called_method(ctx, spawn->call, receiver.type, selected.method);
        if (!identity) return false;
        if (xr_xir_type_is_cell(&ctx->types, ctx->functions[selected.method->index].parameters[0]))
            return source_fail(ctx, spawn->site, XR_XIR_BAD_TYPE, "a method that changes its object cannot be started, because the task gets a copy");
        if (!source_spawn_sendable(ctx, spawn->site, ctx->function, receiver.type, spawn->thread ?
                "E0358: the object whose method a Thread runs must be Sendable" :
                "E0358: the object whose method a Task runs must be Sendable")) return false;
        const XrXirTypeNode *type = xr_xir_type_node(&ctx->types, receiver.type);
        direct.prefix = (SourceSubstitution){type->nominal.arguments, type->nominal.argument_count};
        direct.receiver = &receiver;
    }
    spawn->method = selected.method;
    spawn->function = direct.function = selected.method->index;
    return source_direct_arguments(ctx, spawn->call, &direct, &spawn->prepared);
}
static bool source_started_capture(SourceContext *, SourceNode *, uint32_t, uint32_t, const SourceMethodObject *);
/* Lowering a function value to its target and arguments loses the value's
 * declared thread requirement. Check it here even if the target itself can
 * run anywhere. A Thread is pinned but never runs on the main thread. */
static bool source_spawn_domain(SourceContext *ctx, const SourceSpawn *spawn, uint32_t flags) {
    if (!(flags & (XR_XIR_CALLABLE_ROOT_REQUIRED | XR_XIR_CALLABLE_ROOT_PINNED)))
        return true;
    const SourceGoExprForm go = spawn->thread ? (SourceGoExprForm){.pinned = true} : source_go_expr_form(ctx, spawn->site);
    if (go.main_domain)
        return true;
    if (flags & XR_XIR_CALLABLE_ROOT_REQUIRED)
        return source_fail(ctx, spawn->site, XR_XIR_BAD_TYPE, "a main function value can only be started with go(main)");
    return go.pinned || source_fail(ctx, spawn->site, XR_XIR_BAD_TYPE,
        "a pinned function value needs go(pinned) or go(main)");
}
/* Resolve the evaluated value, never a callable type or a declaration name.
 * Copy its physical environment before argument evaluation grows recipe pools.
 * Without a call the value runs with no arguments: a thread's body. */
static bool source_spawn_value(SourceContext *ctx, SourceSpawn *spawn, SourceValue callee) {
    SourceNode *const site = spawn->site, *const call = spawn->call;
    uint32_t *const target = &spawn->function;
    if (call && source_call_expr_form(ctx, call).type_arg_count)
        return source_fail(ctx,site,XR_XIR_BAD_TYPE,"E0357: a function value takes no type arguments");
    const XrXirTypeNode *found = xr_xir_callable_signature(&ctx->types, callee.type);
    if (!found)
        return source_fail(ctx,site,XR_XIR_BAD_TYPE,"a spawned body is a function value with no parameters or a direct call");
    const XrXirTypeNode signature = *found;
    uint32_t id=callee.id;
    const SourceFunction *body=&ctx->bodies[ctx->function];
    uint32_t parameters=ctx->functions[ctx->function].parameter_count;
    XrXirInstruction producer={0};
    for (uint32_t depth=0;;++depth) {
        if (!(depth%64u) && !source_request_poll(ctx,site)) return false;
        if (id<parameters || id-parameters>=body->count)
            return source_fail(ctx,site,XR_XIR_BAD_TYPE,"go value has no statically owned function reference");
        producer=body->recipes[id-parameters].instruction;
        if (producer.op!=XR_XIR_COPY && producer.op!=XR_XIR_OWNED_RETAIN && producer.op!=XR_XIR_FUNCTION_WEAKEN) break;
        if (producer.args[0]>=id)
            return source_fail(ctx,site,XR_XIR_BAD_STRUCTURE,"go reference alias is not an earlier value");
        id=producer.args[0];
    }
    if (producer.op!=XR_XIR_FUNCTION_REF || producer.immediate<0 || (uint64_t)producer.immediate>=ctx->function_count)
        return source_fail(ctx,site,XR_XIR_BAD_TYPE,"`go` must be given the function that it runs");
    *target=(uint32_t)producer.immediate;
    XrXirFunction function=ctx->functions[*target];
    if (!source_spawn_domain(ctx, spawn, signature.flags)) return false;
    uint32_t captures=producer.args[1],count=function.parameter_count;
    XrXirGeneric generic=ctx->generics[ctx->function];
    if (captures>count || signature.parameter_count!=count-captures ||
        producer.args[0]>body->operand_count || captures>body->operand_count-producer.args[0] ||
        producer.type_arguments[0]>generic.argument_count ||
        producer.type_arguments[1]>generic.argument_count-producer.type_arguments[0] ||
        producer.type_arguments[1]!=ctx->generics[*target].parameter_count)
        return source_fail(ctx,site,XR_XIR_BAD_STRUCTURE,"go reference environment disagrees with its declaration");
    if (signature.flags&XR_XIR_CALLABLE_REST)
        return source_fail(ctx,site,XR_XIR_UNSUPPORTED,"`go` cannot start a function value with a rest parameter yet");
    SourceCallStorage storage={0};
    if (!source_call_storage(ctx,producer.type_arguments[1],count,&storage)) return false;
    SourceSubstitution substitution={storage.types,producer.type_arguments[1]};
    if (substitution.count && !source_copy_bytes(ctx,site,storage.types,generic.arguments+producer.type_arguments[0],
        substitution.count*sizeof(*storage.types))) return false;
    for (uint32_t p=0;p<count;++p) {
        if (!(p%64u) && !source_request_poll(ctx,site)) return false;
        XrXirType type;
        if (!source_substitute(ctx,&substitution,function.parameters[p],0,&type)) return false;
        if (p<captures) {
            uint32_t capture=body->operands[producer.args[0]+p];
            if (capture>=parameters && capture-parameters>=body->count)
                return source_fail(ctx,site,XR_XIR_BAD_STRUCTURE,"go capture has no actual producer");
            XrXirType actual=capture<parameters ? ctx->functions[ctx->function].parameters[capture] :
                body->recipes[capture-parameters].instruction.type;
            if (actual!=type) return source_fail(ctx,site,XR_XIR_BAD_TYPE,"go capture type disagrees with its declaration");
            /* The report is about the function, not about what starts it. */
            if (!source_started_capture(ctx,call ? call : spawn->callee,*target,p,
                    body->recipes[id-parameters].root.object)) return false;
            storage.values[p]=(SourceValue){.id=capture,.type=actual};
        }
        else {
            uint32_t mode=xr_xir_declared_parameter_mode(&ctx->types,type,function.consume_parameters,
                function.consume_parameter_count,p);
            if(mode==XR_PARAM_REF || signature.parameters[p-captures].type!=type ||
                signature.parameters[p-captures].mode!=mode)
                return source_fail(ctx,site,XR_XIR_BAD_TYPE,"go callable tail disagrees with its physical declaration");
        }
    }
    XrXirType result,error;
    if (!source_substitute(ctx,&substitution,function.result,0,&result) ||
        !source_substitute(ctx,&substitution,function.error_type,0,&error)) return false;
    if (result!=signature.result || error!=signature.element)
        return source_fail(ctx,site,XR_XIR_BAD_TYPE,"go callable result disagrees with its declaration");
    SourceCallSyntax syntax;
    SourceCallPlan plan={.family=SOURCE_CALL_FUNCTION,.prefix=substitution,.substitution=substitution,
        .function_parameters=function.parameters,.values=storage.values,
        .parameter_offset=captures,.fixed_arguments=true};
    plan.declaration.function=*target;plan.declaration.callable=callee.type;plan.declaration.callee_value=callee.id;
    if (!source_hir_call_prepare(ctx,site,&plan,count)) return false;
    plan.value_offset=captures;
    if (call) {
        if (!source_call_syntax(ctx,call,&syntax) || !source_call_expand(ctx,call,&syntax,&plan,count-captures)) return false;
        if ((uint32_t)syntax.arg_count!=count-captures)
            return source_fail(ctx,site,XR_XIR_BAD_TYPE,"`go` needs all arguments of the function it starts");
        if (!source_call_plan_arguments(ctx,call,&plan,&syntax,NULL)) return false;
    } else if (count!=captures)
        return source_fail(ctx,site,XR_XIR_BAD_TYPE,"sys.Thread.spawn body takes no parameters");
    if (!source_instantiation_prove(ctx,site,(XrXirDeclarationContext){XR_XIR_CONTEXT_FUNCTION,*target,0},substitution))
        return false;
    SourceCallConversions conversions={SOURCE_CALL_FUNCTION,substitution,function.parameters,NULL,storage.values,count,0,true};
    if (!source_call_conversions(ctx,site,&conversions) || !source_hir_call_commit(ctx,site,&plan,storage.values,count,count))
        return false;
    spawn->prepared=(SourceDirectArguments){substitution,storage.values,count,result,0,plan.signature,
        plan.display_argument_formals,plan.display_argument_count,plan.display_argument_binding_known};return true;
}
/* Prepares what is started and its arguments, once. */
static bool source_spawn_arguments(SourceContext *ctx, SourceSpawn *spawn) {
    if (spawn->call) {
        SourceCallSyntax syntax;
        if (!source_call_syntax(ctx, spawn->call, &syntax)) return false;
        for (int a = 0; a < syntax.arg_count; ++a)
            if (syntax.arg_accesses && syntax.arg_accesses[a]!=XR_CALL_ARG_PLAIN && syntax.arg_accesses[a]!=XR_CALL_ARG_MOVE)
                return source_fail(ctx, spawn->site, XR_XIR_BAD_TYPE, spawn->thread ?
                    "a Thread cannot take this argument by `ref`" : "`go` cannot pass this argument by `ref`");
        source_spawn_target(ctx, spawn);
    }
    if (spawn->target) {
        spawn->function=spawn->target->index;
        if (ctx->identities[spawn->function].promises & XR_XIR_FUNCTION_PACKAGE_C)
            return source_fail(ctx, spawn->site, XR_XIR_BAD_TYPE, "foreign declaration requires a direct call");
        const SourceDirectRequest direct = {.function=spawn->function,.fixed_generic_values=true};
        return source_direct_arguments(ctx, spawn->call, &direct, &spawn->prepared);
    }
    SourceValue callee = {0};
    bool evaluated = false;
    if (spawn->call && source_is_member(ctx, spawn->callee) && !source_spawn_method(ctx, spawn, &callee, &evaluated)) return false;
    return spawn->method || ((evaluated || expression(ctx, spawn->callee, &callee)) && source_spawn_value(ctx, spawn, callee));
}
/* The worker's declared error and its instantiated result cross to the
 * observer, so both must be Sendable. Proving the result here locates the
 * failure at the spawn instead of the type pool. */
static bool source_spawn_prove(SourceContext *ctx, const SourceSpawn *spawn, XrXirType *error) {
    const XrXirType declared = ctx->functions[spawn->function].error_type;
    SourceNode *const node = spawn->call ? spawn->call : spawn->callee;
    return source_substitute(ctx, &spawn->prepared.substitution, declared, 0, error) &&
        source_spawn_sendable(ctx, node, spawn->function, declared, spawn->thread ?
            "E0358: a Thread error must be Sendable" : "E0358: a Task error must be Sendable") &&
        source_spawn_sendable(ctx, node, ctx->function, spawn->prepared.result, spawn->thread ?
            "E0358: a Thread result must be Sendable" : "E0358: a Task result must be Sendable");
}
static bool source_spawn_reference(SourceContext *ctx, const SourceSpawn *spawn) {
    return spawn->method ? source_query_target_token_reference(ctx, spawn->callee, spawn->method->declaration, XR_XIR_SOURCE_CALL) :
        !spawn->target || source_query_reference(ctx, spawn->callee, spawn->binding, spawn->target, XR_XIR_SOURCE_CALL);
}
static bool source_go_call(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    const SourceGoExprForm go = source_go_expr_form(ctx, node);
    SourceNode *call = go.expr;
    if (go.linked || go.thread || !call || !source_is_call(ctx, call))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "go takes a direct call of a function");
    SourceSpawn started = {.site = node, .call = call, .callee = source_call_expr_form(ctx, call).callee};
    XrXirType error;
    if (!source_spawn_arguments(ctx,&started) || !source_spawn_prove(ctx,&started,&error)) return false;
    SourceDirectArguments prepared = started.prepared;
    const bool main_domain = go.main_domain, background = go.background, pinned = go.pinned;
    /* A task of the main domain runs where the script runs. */
    if (!main_domain && !source_captures_share(ctx, node, started.function, "a task")) return false;
    uint32_t name = 0;
    if (go.name && !source_literal_append(ctx, node, go.name, strlen(go.name), &name)) return false;
    /* The parser refuses main together with pinned. */
    XrXirOp spawn = pinned ? (background ? XR_XIR_GO_PINNED_BACKGROUND : XR_XIR_GO_PINNED) :
        background ? (main_domain ? XR_XIR_GO_MAIN_BACKGROUND : XR_XIR_GO_BACKGROUND) :
        main_domain ? XR_XIR_GO_MAIN : XR_XIR_GO;
    XrXirInstruction op = {spawn, XR_XIR_UNIT, {0}, {go.name ? name + 1 : 0}, started.function, {0}};
    if(ctx->task_scope&&ctx->task_scope->function==ctx->function) {
        SourceTaskScope *scope=ctx->task_scope;
        if (background)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,
                "go(background) has no effect in a task scope, which waits for every member");
        XrXirCallableParameter errors[2]={{scope->child_error,XR_PARAM_READ,0},{error,XR_PARAM_READ,0}};
        if(!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,
            .parameters=errors,.parameter_count=2},&scope->child_error))return false;
        if(prepared.count==UINT32_MAX)return source_fail(ctx,node,XR_XIR_OVERFLOW,"scoped argument count overflow");
        SourceValue *arguments=source_alloc(ctx,(size_t)prepared.count+1,sizeof(*arguments));if(!arguments)return false;
        arguments[0]=ctx->task_scope->group;
        if(!source_copy_bytes(ctx,node,arguments+1,prepared.values,(size_t)prepared.count*sizeof(*arguments)))return false;
        prepared.values=arguments;
        op.op=pinned ? XR_XIR_SCOPED_GO_PINNED : main_domain ? XR_XIR_SCOPED_GO_MAIN : XR_XIR_SCOPED_GO;
    }
    return source_task_type(ctx, call, prepared.result, error, &op.type) &&
        source_type_arguments(ctx, call, prepared.substitution.types, prepared.substitution.count, &op) &&
        source_spawn_reference(ctx, &started) &&
        source_hir_call_group(ctx,prepared.signature,op,prepared.values,value);
}
static bool source_task_invoke(SourceContext *ctx, SourceNode *node, XrXirInstruction op,
    XrXirType element, XrXirType declared_error, SourceValue *value) {
    if (!source_local_accept(ctx,node,declared_error,ctx->bodies[ctx->function].local_handler,
        ctx->bodies[ctx->function].error_context && ctx->bodies[ctx->function].error_context->asserted)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t origin = body->count, error = body->block_count;
    if (error == UINT32_MAX) return source_fail(ctx, node, XR_XIR_BUDGET, "await block identity exhausted");
    op.targets[0] = error + 1;
    op.targets[1] = error;
    if (!source_recipe_append(ctx, op, NULL) || !begin_block(ctx)) return false;
    SourceValue caught;
    if (!source_recipe_append(ctx, (XrXirInstruction) {XR_XIR_INVOKE_ERROR, XR_XIR_ERROR, {0}, {0}, origin, {0}}, &caught))
        return false;
    if (body->error_context) {
        if (!source_error_edge(ctx, caught) || !source_handler_site(ctx,origin,caught.id)) return false;
    } else if (!source_error_leaves(ctx, caught))
        return false;
    body->recipes[origin].instruction.targets[0]=body->block_count;
    if (!begin_block(ctx)) return false;
    if (element == XR_XIR_UNIT) { *value = (SourceValue){.id=UINT32_MAX, .type=XR_XIR_UNIT,.place={0}}; return true; }
    return source_recipe_append(ctx,
        (XrXirInstruction) {XR_XIR_INVOKE_RESULT, element, {0}, {0}, origin, {0}}, value);
}
static bool source_task_await_value(SourceContext *ctx, SourceNode *node, SourceValue task, SourceValue *value) {
    const XrXirTypeNode *type = xr_xir_type_node(&ctx->types, task.type);
    if (!type || type->kind != XR_XIR_TYPE_TASK)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0364: `await` needs a Task");
    if (xr_xir_type_is_thread(&ctx->types, task.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "a Thread is waited for with join(), not await");
    if (type->result==XR_XIR_UNIT)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Task error declaration is not yet supported");
    XrXirInstruction op = {.op=XR_XIR_TASK_AWAIT,.type=XR_XIR_UNIT,.args={task.id}};
    return source_task_invoke(ctx,node,op,type->element,type->result,value);
}
static bool source_task_await(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceAwaitExprForm await = source_await_expr_form(ctx, node);
    if (!await.expr || await.timeout || await.into || await.is_any || await.is_all || await.is_any_success)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0364: `await` takes one Task");
    SourceValue task;
    return source_expression(ctx, await.expr, (SourceExpectedType){0}, &task) &&
        source_task_await_value(ctx,node,task,value);
}

static bool source_task_result_type(SourceContext *ctx,XrXirType element,XrXirType error,XrXirType *type) {
    SourceName *symbol=source_prelude_name(ctx,"TaskResult");
    if (!symbol || symbol->kind!=SOURCE_NOMINAL ||
        ctx->nominals.declarations[symbol->index].native.native_id!=XR_NATIVE_DECLARATION_TASK_RESULT)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Task outcome requires the governed TaskResult declaration");
    XrXirType *arguments=source_alloc(ctx,2,sizeof(*arguments));if (!arguments) return false;
    arguments[0]=element;arguments[1]=error;
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,
        .nominal={symbol->index,arguments,2,NULL,0}},type);
}
static bool source_task_member_reference(SourceContext *ctx,SourceNode *node,
    const XrNativeMemberDeclaration *member) {
    if (!member->id || member->id>3)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"E0380: a Task has no such member");
    uint32_t slot=member->id-1;
    if (!ctx->task_members[slot]) {
        XrXirSourceType result;
        if (!source_native_shape(ctx,ctx->task_declaration,member->result,&result)) return false;
        SourceName symbol={0};symbol.name=source_owned_text(ctx,member->name);
        if (!symbol.name || !source_query_declare(ctx,&symbol,XR_XIR_SOURCE_MEMBER,ctx->task_declaration,
            (XrXirSourceRange){ctx->task_module,(int)member->line,(int)member->column,
                (int)member->line,(int)(member->column+source_text_size(ctx,member->name))})) return false;
        ctx->task_members[slot]=symbol.declaration;
        const char *signature=source_owned_text(ctx,member->signature);
        if (!signature) return false;
        XrXirSourceDeclaration *record=(XrXirSourceDeclaration *)&ctx->query.declarations[symbol.declaration-1];
        record->native_identity=member->id;record->signature=signature;
        record->type=result;
        record->exported=true;record->mutable=true;
        record->generic_parent=ctx->task_declaration;record->generic_parent_count=2;
    }
    return source_query_target_token_reference(ctx,node,ctx->task_members[slot],XR_XIR_SOURCE_CALL);
}
/* These members act on the task, so they ask for a place that may be changed.
 * They leave the place as it is and only read its handle. */
static bool source_task_receiver(SourceContext *ctx, SourceNode *object, SourceValue *task) {
    SourceValue place = {0};
    XrXirTypedPlaceAction action;
    if (!source_value_place(ctx, object, &place)) return false;
    const XrXirTypeNode *shape = xr_xir_type_node(&ctx->types, place.type);
    if (!shape || shape->kind != XR_XIR_TYPE_TASK)
        return source_fail(ctx, object, XR_XIR_BAD_TYPE, "Task member requires a mutable Task binding");
    if (!source_hir_place_check(ctx, object, (XrXirTypedPlaceInput){.kind = XR_XIR_TYPED_PLACE_READ, .parent = place.place},
            &action)) return false;
    uint32_t before = ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx, (XrXirInstruction){action.operation, action.type, {action.location}, {0},
        action.immediate, {0}}, task) && source_hir_place_emitted(ctx, &action, task, before);
}
static bool source_task_member_call(SourceContext *ctx,SourceNode *node,SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceNode *callee=call.callee;
    if (!source_native_task_declaration(ctx)) return false;
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_TASK);
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,source_member_access_form(ctx, callee).name);
    if (!member || !member->is_public || !member->is_method || member->is_static ||
        member->receiver!=XR_NATIVE_RECEIVER_REF ||
        (member->operation!=XR_NATIVE_OPERATION_TASK_CANCEL && member->operation!=XR_NATIVE_OPERATION_TASK_POLL &&
         member->operation!=XR_NATIVE_OPERATION_TASK_AWAIT_RESULT) || member->parameter_count ||
        call.arg_count || call.type_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"this member of Task takes no arguments");
    SourceValue task;
    if (!source_task_receiver(ctx,source_member_access_form(ctx, callee).object,&task)) return false;
    const XrXirTypeNode *shape=xr_xir_type_node(&ctx->types,task.type);
    XrXirType element=shape->element,error=shape->result;
    if (member->operation==XR_NATIVE_OPERATION_TASK_CANCEL)
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_TASK_CANCEL,XR_XIR_UNIT,{task.id,0},{0},0,{0}},value) &&
            source_task_member_reference(ctx,callee,member);
    XrXirType result=XR_XIR_UNIT;
    if (!source_task_result_type(ctx,element,error,&result)) return false;
    if (member->operation==XR_NATIVE_OPERATION_TASK_POLL) {
        if (!source_nullable_type(ctx,result,&result) ||
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_TASK_POLL,result,{task.id,0},{0},0,{0}},value)) return false;
    } else {
        SourceFunction *body=&ctx->bodies[ctx->function];
        if (!body->block_count && !begin_block(ctx)) return false;
        uint32_t origin=body->count,next=body->block_count;
        if (!source_recipe_append(ctx,(XrXirInstruction){XR_XIR_TASK_AWAIT_RESULT,XR_XIR_UNIT,{task.id,0},{next,0},0,{0}},NULL) ||
            !begin_block(ctx) || !source_recipe_append(ctx,
                (XrXirInstruction){XR_XIR_INVOKE_RESULT,result,{0},{0},origin,{0}},value)) return false;
    }
    return source_task_member_reference(ctx,callee,member);
}
