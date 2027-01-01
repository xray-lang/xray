/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_observe_call.inc.c - Which parameter each written argument of a call filled
 *
 * KEY CONCEPT:
 *   The accepted plan says it, for a function, a method, a value and a built-in
 *   member alike. Nothing is compared by the name of an argument here.
 */
/* The declaration in the text that a function carries out. */
static uint32_t source_called_declaration(const SourceContext *ctx, uint32_t function) {
    const SourceFunction *body = &ctx->bodies[function];
    return body->call_declaration ? body->call_declaration : body->declaration;
}
/* Zero for a value and for a built-in member, which the program does not declare. */
static uint32_t source_plan_declaration(const SourceContext *ctx, const SourceCallPlan *plan) {
    switch (plan->family) {
    case SOURCE_CALL_FUNCTION:
    case SOURCE_CALL_CONSTRUCTOR:
        return source_called_declaration(ctx, plan->declaration.function);
    case SOURCE_CALL_REQUIREMENT:
        return ctx->interface_member_declarations[plan->declaration.interface_declaration][plan->declaration.interface_member];
    case SOURCE_CALL_INDIRECT:
        return plan->declaration.declaration_binding.owner ? source_called_declaration(ctx, plan->bound_function) : 0;
    case SOURCE_CALL_NATIVE:
        break;
    }
    return 0;
}
/* A spread stands for several arguments of the plan, and not for one parameter
 * once they fill more than one. */
static bool source_observe_plan(SourceContext *ctx, const SourceCallPlan *plan) {
    if (!ctx->observe || !plan->written) return true;
    SourceNode *node = plan->written_node;
    /* `make()(1)` calls what another call gave, which has no name to compare at. */
    if (source_is_call(ctx, node) && source_is_call(ctx, source_call_expr_form(ctx, node).callee)) return true;
    SourceCallSyntax original = {0};
    if (!source_call_syntax(ctx, node, &original)) return false;
    const uint32_t count = (uint32_t)original.arg_count;
    uint32_t planned = (uint32_t)plan->written->arg_count;
    uint32_t *formals = count ? source_alloc(ctx, count, sizeof(*formals)) : NULL;
    bool *filled = count ? source_alloc(ctx, count, sizeof(*filled)) : NULL;
    uint32_t *parameters = planned ? source_alloc(ctx, planned, sizeof(*parameters)) : NULL;
    if ((count && (!formals || !filled)) || (planned && !parameters)) return false;
    const XrXirStatus status = xr_xir_typed_body_call_argument_formals(ctx->typed_body, plan->signature, ctx->request,
        parameters, planned);
    if (status != XR_XIR_OK) return source_fail(ctx, node, status, "an observed call has no typed argument");
    if (plan->caller_coordinates) planned -= 2;
    for (uint32_t a = 0; a < count; ++a) formals[a] = UINT32_MAX;
    for (uint32_t a = 0, written = 0; a < planned; ++a) {
        if (!(a % 64) && !source_request_poll(ctx, node)) return false;
        while (written < count && original.arguments[written] != source_call_argument_syntax(plan->written, a)) ++written;
        if (written == count) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "an observed call has an argument that nobody wrote");
        formals[written] = filled[written] && formals[written] != parameters[a] ? UINT32_MAX : parameters[a];
        filled[written] = true;
    }
    return source_observe_call(ctx, (XrXirObservedCall){.at = source_query_token_range(ctx, node),
        .target = source_plan_declaration(ctx, plan), .receiver_count = plan->parameter_offset,
        .argument_count = count, .formals = formals});
}
