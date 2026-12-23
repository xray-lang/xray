/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_thread.inc.c - sys.Thread.spawn and the Thread<T> handle
 *
 * KEY CONCEPT:
 *   A thread is a pinned spawn whose handle type says so. Its body must not
 *   suspend, which the effect check proves once the body's effects are known.
 */
/* The real standard sys module; the governed OS-thread operations live there. */
static bool source_sys_module(SourceContext *ctx, uint32_t module) {
    if (module >= (uint32_t)ctx->graph->spec_count) return false;
    const XrModuleSpec *spec = &ctx->graph->specs[module];
    return spec->authority.kind == XR_MODULE_IDENTITY_STDLIB && spec->authority.namespace_id &&
        source_text_same(ctx, NULL, spec->authority.namespace_id, "sys") && spec->logical_path &&
        source_text_same(ctx, NULL, spec->logical_path, "sys/sys.xr");
}
/* True for the callee sys.Thread.spawn, where sys names the standard sys
 * module whatever the import calls it. */
static bool source_thread_spawn_callee(SourceContext *ctx, SourceNode *callee) {
    if (!callee || source_form(ctx, callee) != AST_MEMBER_ACCESS || !source_text_same(ctx, NULL, source_member_access_form(ctx, callee).name, "spawn"))
        return false;
    SourceNode *type = source_member_access_form(ctx, callee).object;
    if (!type || source_form(ctx, type) != AST_MEMBER_ACCESS || !source_text_same(ctx, NULL, source_member_access_form(ctx, type).name, "Thread"))
        return false;
    SourceNode *module = source_member_access_form(ctx, type).object;
    if (!module || source_form(ctx, module) != AST_VARIABLE) return false;
    SourceName *binding = visible_name(ctx, source_variable_form(ctx, module).name);
    return binding && binding->kind == SOURCE_MODULE && source_sys_module(ctx, binding->module);
}
static bool source_native_thread_declaration(SourceContext *ctx) {
    if (ctx->thread_declaration) return true;
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(XR_NATIVE_DECLARATION_THREAD);
    if (!source_native_admit(ctx, native)) return false;
    if (native->parameter_count != 1 || !native->parameter_names || !native->parameter_names[0])
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "Thread declaration requires one value parameter");
    XrXirSourceQueryModule *modules = source_query_append(ctx, ctx->query.modules,
        &ctx->query.module_count, &ctx->query_module_capacity, sizeof(*modules));
    if (!modules) return false;
    ctx->query.modules = modules; ctx->thread_module = ctx->query.module_count - 1;
    modules[ctx->thread_module] = (XrXirSourceQueryModule) {native->identity, native->source_path, native->source_fingerprint};
    SourceName symbol = {0}; symbol.name = source_owned_text(ctx, native->name);
    if (!symbol.name || !source_query_declare(ctx, &symbol, XR_XIR_SOURCE_TYPE, 0,
        (XrXirSourceRange) {ctx->thread_module, (int) native->line, (int) native->column,
            (int) native->line, (int) native->column + 6})) return false;
    ctx->thread_declaration = symbol.declaration;
    XrXirConstraint *constraints = source_alloc(ctx, 1, sizeof(*constraints));
    if (!constraints) return false;
    *constraints = (XrXirConstraint) {XR_XIR_CONSTRAINT_SENDABLE, NULL, 0};
    XrXirSourceDeclaration *record = (XrXirSourceDeclaration *) &ctx->query.declarations[symbol.declaration - 1];
    record->native_identity = native->id; record->exported = true;
    record->generic_parameter_count = 1; record->generic_constraints = constraints;
    SourceName parameter = {0}; parameter.name = source_owned_text(ctx, native->parameter_names[0]);
    if (!parameter.name || !source_query_declare(ctx, &parameter, XR_XIR_SOURCE_TYPE_PARAMETER,
        ctx->thread_declaration, (XrXirSourceRange) {ctx->thread_module, 0, 0, 0, 0})) return false;
    record = (XrXirSourceDeclaration *) &ctx->query.declarations[parameter.declaration - 1];
    record->type = (XrXirSourceType) {(XrXirType) XR_XIR_TYPE_PARAMETER_BASE, ctx->thread_declaration, true};
    return true;
}
static bool source_thread_type(SourceContext *ctx, SourceNode *node, XrXirType element, XrXirType *type) {
    if (xr_xir_type_is_cell(&ctx->types, element))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Thread element is not admitted in this source slice");
    return source_native_thread_declaration(ctx) && source_intern_type(ctx,
        (XrXirTypeNode) {.kind = XR_XIR_TYPE_TASK, .element = element, .result = XR_XIR_NEVER,
            .flags = XR_XIR_TASK_THREAD}, type);
}
static bool source_native_thread_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    const XrNativeTypeDeclaration *native = source_native_find(ctx, source_type_ref_form(ctx, ref).name);
    if (!native || native->id != XR_NATIVE_DECLARATION_THREAD || source_type_ref_form(ctx, ref).nchildren != 1 || !source_type_ref_form(ctx, ref).children ||
        source_native_type_shadowed(ctx, source_type_ref_form(ctx, ref).name))
        return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "type name does not bind the governed Thread declaration");
    if (ctx->depth >= 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "source type depth exhausted");
    ++ctx->depth;
    XrXirType element = XR_XIR_UNIT;
    bool ok = true;
    if (!source_type_ref_form(ctx, ref).children[0] || source_type_ref_form(ctx, source_type_ref_form(ctx, ref).children[0]).kind != XR_TREF_NULL) ok = source_type(ctx, source_type_ref_form(ctx, ref).children[0], &element);
    --ctx->depth;
    if (!ok || !source_thread_type(ctx, NULL, element, type)) return false;
    XrXirSourceRange range = {ctx->module, source_type_ref_form(ctx, ref).line, source_type_ref_form(ctx, ref).column, source_type_ref_form(ctx, ref).line, source_type_ref_form(ctx, ref).column};
    return source_query_target_reference(ctx, range, ctx->thread_declaration, XR_XIR_SOURCE_TYPE_USE);
}
static bool source_thread_member_reference(SourceContext *ctx, SourceNode *node, const XrNativeMemberDeclaration *member) {
    if (!member->id || member->id > sizeof(ctx->thread_members) / sizeof(ctx->thread_members[0]))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "Thread member identity is not admitted");
    uint32_t slot = member->id - 1;
    if (!ctx->thread_members[slot]) {
        XrXirSourceType result;
        if (!source_native_shape(ctx, ctx->thread_declaration, member->result, &result)) return false;
        SourceName symbol = {0}; symbol.name = source_owned_text(ctx, member->name);
        if (!symbol.name || !source_query_declare(ctx, &symbol, XR_XIR_SOURCE_MEMBER, ctx->thread_declaration,
            (XrXirSourceRange) {ctx->thread_module, (int) member->line, (int) member->column,
                (int) member->line, (int) (member->column + source_text_size(ctx, member->name))})) return false;
        ctx->thread_members[slot] = symbol.declaration;
        const char *signature = source_owned_text(ctx, member->signature);
        if (!signature) return false;
        XrXirSourceDeclaration *record = (XrXirSourceDeclaration *) &ctx->query.declarations[symbol.declaration - 1];
        record->native_identity = member->id; record->signature = signature;
        record->type = result;
        record->exported = true;
        record->generic_parent = ctx->thread_declaration; record->generic_parent_count = 1;
    }
    return source_query_target_token_reference(ctx, node, ctx->thread_members[slot],
        member->is_method ? XR_XIR_SOURCE_CALL : XR_XIR_SOURCE_READ);
}
/* join waits for the body and gives its result, or raises its panic; done
 * says whether the body has ended. Neither suspends. */
static bool source_thread_member(SourceContext *ctx, SourceNode *node, SourceValue receiver, bool method, SourceValue *value) {
    if (!source_native_thread_declaration(ctx)) return false;
    SourceNode *name_node = method ? source_call_expr_form(ctx, node).callee : node;
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(XR_NATIVE_DECLARATION_THREAD);
    const XrNativeMemberDeclaration *member = source_native_member(ctx, native, source_member_access_form(ctx, name_node).name);
    if (!member) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "unknown Thread member");
    if (member->is_method != method)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, member->is_method ?
            "Thread method must be called with parentheses" : "Thread property cannot be called as a method");
    if (method && (source_call_expr_form(ctx, node).arg_count || source_call_expr_form(ctx, node).type_arg_count || source_call_expr_form(ctx, node).default_arg_count))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Thread method accepts no arguments");
    const XrXirTypeNode *handle = xr_xir_type_node(&ctx->types, receiver.type);
    XrXirInstruction op = {.args = {receiver.id, 0}};
    if (member->operation == XR_NATIVE_OPERATION_THREAD_JOIN) {
        op.op = XR_XIR_THREAD_JOIN; op.type = handle->element;
    } else if (member->operation == XR_NATIVE_OPERATION_THREAD_DONE) {
        op.op = XR_XIR_THREAD_DONE; op.type = XR_XIR_BOOL;
    } else return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "Thread member operation identity is invalid");
    return source_recipe_record(ctx, op, value) && source_thread_member_reference(ctx, name_node, member);
}
/* sys.Thread.spawn(body) starts body on a thread of its own. The body is a
 * function value that takes no arguments, such as a function literal, or a
 * direct call whose arguments are evaluated here, as go evaluates them. It
 * may not throw; its result crosses to the joiner, so it is Sendable. */
static bool source_thread_spawn(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.type_arg_count || call.default_arg_count || call.arg_count != 1 || !call.arguments ||
        (call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE,
            "sys.Thread.spawn takes one body: a function value with no parameters or a direct call");
    SourceNode *body = call.arguments[0];
    for (uint32_t depth = 0; body && source_form(ctx, body) == AST_GROUPING; ++depth) {
        if (depth >= 128) return source_fail(ctx, node, XR_XIR_BUDGET, "sys.Thread.spawn body depth exhausted");
        body = source_grouping_form(ctx, body);
    }
    if (!body) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "sys.Thread.spawn lost its body");
    SourceExpectedType child = {0};
    const XrXirTypeNode *expected = context.present ? xr_xir_type_node(&ctx->types, context.type) : NULL;
    if (expected && xr_xir_type_is_thread(&ctx->types, context.type))
        child = (SourceExpectedType) {true, expected->element, context.infer_result, false};
    SourceName *binding = NULL, *target = NULL;
    SourceDirectArguments prepared = {0};
    uint32_t function = UINT32_MAX;
    if (source_form(ctx, body) == AST_CALL_EXPR) {
        if (!source_spawn_target(ctx, node, body, &binding, &target) ||
            !source_spawn_arguments(ctx, node, body, target, child,
                "sys.Thread.spawn argument access mode is not admitted", &function, &prepared)) return false;
    } else if (!source_go_value_arguments(ctx, body, body, NULL, &function, &prepared)) return false;
    XrXirType error;
    if (!source_spawn_prove(ctx, body, function, &prepared, true, &error)) return false;
    if (error != XR_XIR_NEVER)
        return source_fail(ctx, body, XR_XIR_BAD_TYPE, "sys.Thread.spawn body cannot throw; handle its errors inside it");
    XrXirInstruction op = {XR_XIR_GO_PINNED, XR_XIR_UNIT, {0}, {0}, function, {0}};
    return source_thread_type(ctx, body, prepared.result, &op.type) &&
        source_type_arguments(ctx, body, prepared.substitution.types, prepared.substitution.count, &op) &&
        (!target || source_query_reference(ctx, source_call_expr_form(ctx, body).callee, binding, target, XR_XIR_SOURCE_CALL)) &&
        source_hir_call_group(ctx, prepared.signature, op, prepared.values, value);
}
