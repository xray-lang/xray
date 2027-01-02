/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_requirement_values.inc.c - Owned statically bound requirements
 *
 * KEY CONCEPT:
 *   A real generic helper preserves original requirements until specialization.
 */
typedef struct SourceRequirementValueRequest {
    SourceValue receiver;
    SourceTypeArguments *arguments;
    SourceExpectedType expected;
} SourceRequirementValueRequest;
typedef struct SourceRequirementHelper {
    SourceRequirementSelection selected;
    SourceSubstitution substitution;
    XrXirType receiver, signature;
    const SourceName *library;
} SourceRequirementHelper;
/* A method value forwards the whole call. A dispatch witness has already
 * bound its receiver and forwards the remaining parameters. */
static bool source_requirement_forward(SourceContext *ctx, XrXirInstruction call) {
    const XrXirFunction *function = &ctx->functions[ctx->function];
    uint32_t first = call.op == XR_XIR_CALL_INDIRECT;
    XR_DCHECK(function->parameter_count, "a requirement always has a receiver");
    uint32_t count = function->parameter_count - first;
    SourceValue *arguments = count ? source_alloc(ctx, count, sizeof(*arguments)) : NULL;
    if (count && !arguments) return false;
    for (uint32_t p = 0; p < count; ++p) {
        if (!(p % 64) && !source_request_poll(ctx, NULL)) return false;
        arguments[p] = (SourceValue){.id=p + first, .type=function->parameters[p + first]};
    }
    SourceValue result;
    if (!source_recipe_group(ctx, call, arguments, count, &result) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_RETURN, .type=XR_XIR_UNIT,
            .args={call.type == XR_XIR_UNIT ? 0 : result.id}}, NULL)) return false;
    ctx->returned = true;
    return finish_body(ctx);
}
static bool source_requirement_helper_body(SourceContext *ctx, SourceNode *site,
    const SourceRequirementHelper *request) {
    XrXirType signature = request->signature;
    if (!request->library && !source_requirement_prove(ctx,site,request->selected.member,
        request->selected.application,request->substitution,&signature)) return false;
    if (signature != request->signature)
        return source_fail(ctx,site,XR_XIR_BAD_STRUCTURE,"bound requirement signature changed");
    XrXirInstruction call = {.type = ctx->functions[ctx->function].result,
        .op = request->library ? XR_XIR_CALL : XR_XIR_CALL_REQUIREMENT,
        .immediate = request->library ? request->library->index :
            xr_xir_requirement(request->selected.application.declaration, request->selected.member)};
    return source_type_arguments(ctx, site, request->substitution.types, request->substitution.count, &call) &&
        source_requirement_forward(ctx, call);
}
static bool source_requirement_helper(SourceContext *ctx, SourceNode *site,
    const SourceRequirementHelper *request, uint32_t *output) {
    if (ctx->function_count >= ctx->function_capacity || ctx->function_count >= ctx->compile.limits.functions)
        return source_fail(ctx,site,XR_XIR_BUDGET,"bound requirement function budget exhausted");
    XrXirTypeNode signature = *xr_xir_callable_signature(&ctx->types,request->signature);
    if (signature.parameter_count >= 65536)
        return source_fail(ctx,site,XR_XIR_BUDGET,"bound requirement parameter budget exhausted");
    uint32_t outer = ctx->function, index = ctx->function_count;
    SourceFunction *parent = &ctx->bodies[outer], *body = &ctx->bodies[index];
    uint32_t generic_count = ctx->generics[outer].parameter_count;
    XrXirConstraint *constraints = generic_count ? source_alloc(ctx,generic_count,sizeof(*constraints)) : NULL;
    XrXirType *parameters = source_alloc(ctx,signature.parameter_count+1,sizeof(*parameters));
    uint32_t *escapes = signature.parameter_count ? source_alloc(ctx,signature.parameter_count,sizeof(*escapes)) : NULL;
    uint32_t *consumes = signature.parameter_count ? source_alloc(ctx,signature.parameter_count,sizeof(*consumes)) : NULL;
    char *name = source_alloc(ctx,40,sizeof(*name));
    if (!parameters || !name || (generic_count && !constraints) || (signature.parameter_count && (!escapes || !consumes))) return false;
    for (uint32_t p = 0; p < generic_count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        constraints[p] = ctx->generics[outer].constraints[p];
    }
    parameters[0] = request->receiver;
    uint32_t escape_count = 0, consume_count = 0;
    for (uint32_t p = 0; p < signature.parameter_count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        parameters[p+1] = signature.parameters[p].type;
        if (signature.parameters[p].escaping) escapes[escape_count++] = p + 1;
        if (signature.parameters[p].mode == XR_PARAM_MOVE) consumes[consume_count++] = p + 1;
    }
    if (source_format(ctx, name, 40, "$requirement%u", index) != XR_DIAG_OK)
        return source_fail(ctx, site, XR_XIR_BUDGET, "requirement name formatting exhausted");
    SourceName declaration = {0}; declaration.name = name; declaration.node = site;
    if (!source_query_declare(ctx,&declaration,XR_XIR_SOURCE_FUNCTION,parent->declaration,
        source_query_range(ctx,site,NULL))) return false;
    body->node = site; body->module = ctx->module; body->parameters = parameters;
    body->type_owner = parent->type_owner;
    body->type_parameters = parent->type_parameters; body->type_parameter_count = parent->type_parameter_count;
    body->declaration = declaration.declaration;
    ctx->functions[index] = (XrXirFunction){name,(uint32_t)source_text_size(ctx, name),parameters,
        signature.parameter_count+1,signature.result,NULL,0,NULL,0,NULL,0, signature.element,
        consume_count,consume_count ? consumes : NULL,
        escape_count,escape_count ? escapes : NULL};
    ctx->generics[index].parameter_count = generic_count;
    ctx->generics[index].constraints = constraints;
    ctx->identities[index] = ctx->identities[outer];
    ctx->identities[index].test_role = XR_XIR_TEST_ROLE_NONE;
    ctx->identities[index].test_timeout_milliseconds = 0;
    ctx->identities[index].test_panic_code = 0;
    ctx->identities[index].exported = 0;
    ctx->identities[index].capture_owner = outer + 1; ctx->identities[index].capture_count = 1;
    ctx->identities[index].method_kind = ctx->identities[index].nominal_owner ? XR_XIR_MEMBER_HELPER : XR_XIR_NON_MEMBER;
    ctx->identities[index].promises = 0;
    ++ctx->function_count;
    SourceName *locals = ctx->locals, *scope = ctx->scope;
    SourceLoop *loop = ctx->loop; bool returned = ctx->returned;
    ctx->function = index; ctx->locals = ctx->scope = NULL; ctx->loop = NULL; ctx->returned = false;
    bool ok = source_requirement_helper_body(ctx,site,request);
    ctx->function = outer; ctx->locals = locals; ctx->scope = scope; ctx->loop = loop; ctx->returned = returned;
    if (ok) *output = index;
    return ok;
}
/* The name that a value is reached through, or NULL when it has none. */
static const char *source_root_name(const SourceContext *ctx, XrHirId root) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirNode *read = &view->nodes[root - 1];
    if (read->kind == XR_HIR_NODE_THIS) return "this";
    XrHirDefId definition = read->kind == XR_HIR_NODE_REFERENCE ? read->data : 0;
    while (definition && view->definitions[definition - 1].target) definition = view->definitions[definition - 1].target;
    return definition ? source_tree_text(ctx, view->definitions[definition - 1].name) : NULL;
}
/* Makes the value of a method and notes the object that it takes along. */
static bool source_method_value_record(SourceContext *ctx, SourceNode *object, XrXirInstruction op,
    SourceValue receiver, SourceValue *value) {
    const XrHirId read = object->row.flags & SOURCE_MADE ? 0 : source_row_ordinal(ctx, object) + 1;
    XrHirLent place = {0};
    SourceMethodObject *taken = source_alloc(ctx, 1, sizeof(*taken));
    if (!taken || !source_recipe_group(ctx, op, &receiver, 1, value)) return false;
    *taken = (SourceMethodObject){.type = receiver.type};
    if (read && xr_hir_tree_lent(&ctx->tree->view, read, &place))
        taken->lent = place.parts ? SOURCE_LENT_ELEMENTS : SOURCE_LENT_WHOLE;
    if (read && (taken->lent || xr_hir_tree_placed(&ctx->tree->view, read, &place)))
        taken->name = source_root_name(ctx, place.root);
    ctx->bodies[ctx->function].recipes[value->id - ctx->functions[ctx->function].parameter_count].note.object = taken;
    return true;
}
/* A method value owns its captured receiver. Keep the same capture route
 * for an interface call and a method selected by the standard library. */
static bool source_bind_requirement(SourceContext *ctx, SourceNode *node, SourceRequirementHelper *helper,
    uint32_t declaration, SourceValue receiver, SourceValue *value) {
    uint32_t function;
    if (!source_requirement_helper(ctx,node,helper,&function)) return false;
    uint32_t ambient = ctx->generics[ctx->function].parameter_count;
    XrXirType *arguments = ambient ? source_alloc(ctx,ambient,sizeof(*arguments)) : NULL;
    if (ambient && !arguments) return false;
    for (uint32_t p = 0; p < ambient; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        arguments[p] = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE+p);
    }
    XrXirInstruction op = {XR_XIR_FUNCTION_REF,helper->signature,{0},{0},function,{0}};
    return source_type_arguments(ctx,node,arguments,ambient,&op) &&
        source_observe_token(ctx, node, declaration) &&
        source_method_value_record(ctx,source_member_access_form(ctx,node).object,op,receiver,value);
}

static bool source_requirement_value(SourceContext *ctx, SourceNode *node,
    const SourceRequirementValueRequest *request, SourceValue *value) {
    SourceRequirementHelper helper = {0}; helper.receiver = request->receiver.type;
    if (source_hashable_member(ctx, node)) {
        if (request->arguments->count)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "the Hashable method takes no type arguments");
        helper.library = source_library_member(ctx, node);
        if (!helper.library || helper.library->kind != SOURCE_FUNCTION)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "missing Hashable implementation");
        helper.substitution = (SourceSubstitution){&helper.receiver, 1};
        return source_signature(ctx, NULL, 0, XR_XIR_I64, XR_XIR_NEVER, &helper.signature) &&
            source_settle(ctx, &helper.signature) &&
            source_bind_requirement(ctx, node, &helper, helper.library->declaration, request->receiver, value);
    }
    if (!source_requirement_select(ctx,node,request->receiver,source_member_access_form(ctx, node).name,&helper.selected)) return false;
    XrXirInterfaceApplication application = helper.selected.application;
    const XrXirInterfaceMethod *method = &ctx->interfaces.declarations[application.declaration].methods[helper.selected.member];
    uint32_t parent = application.argument_count, own = method->own_parameter_count;
    if (parent > 65536 || own > 65536-parent || request->arguments->count != own ||
        (own && !request->arguments->refs))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"interface method value requires its complete explicit type arguments");
    uint32_t count = parent+own;
    XrXirType *types = count ? source_alloc(ctx,count,sizeof(*types)) : NULL;
    if (count && !types) return false;
    for (uint32_t p = 0; p < parent; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        types[p] = application.arguments[p];
    }
    for (uint32_t p = 0; p < own; ++p)
        if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_type(ctx,request->arguments->refs[p],&types[parent+p])) return false;
    helper.substitution = (SourceSubstitution){types,count};
    if (!source_requirement_prove(ctx,node,helper.selected.member,application,helper.substitution,&helper.signature)) return false;
    return source_bind_requirement(ctx, node, &helper,
        ctx->interface_member_declarations[application.declaration][helper.selected.member], request->receiver, value);
}
