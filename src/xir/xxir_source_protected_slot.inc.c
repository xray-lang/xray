/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_protected_slot.inc.c - Exclusive slot loan for one ordinary call
 *
 * The callback stays visible to effect and root analysis. Only the immediate
 * ref argument can use the logical loan, which has no storable address.
 */
static bool source_protected_slot_call(SourceContext *ctx, SourceNode *node, SourceValue slot, SourceValue *output) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.type_arg_count != 1 || !call.type_args || call.arg_count != 1 ||
        !call.arguments || (call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN) ||
        (call.arg_labels && call.arg_labels[0].name))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "private slot write requires its payload type and callback");
    XrXirType payload = XR_XIR_UNIT, reference = XR_XIR_UNIT;
    SourceValue callback = {0}, contents = {0}, loan = {0};
    if (!source_type(ctx, call.type_args[0], &payload) || !source_cell_type(ctx, payload, &reference) ||
        !expression(ctx, call.arguments[0], &callback)) return false;
    const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types, callback.type);
    if (!signature || signature->parameter_count != 1 || !signature->parameters ||
        signature->parameters[0].mode != XR_PARAM_REF || signature->parameters[0].escaping ||
        signature->parameters[0].type != reference || signature->element != XR_XIR_NEVER ||
        (signature->flags & (XR_XIR_CALLABLE_REST | XR_XIR_CALLABLE_C_ABI)))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this method takes one function with one ref parameter that cannot throw");
    XrXirType result = signature->result;
    SourceCallPlan invoke = {.family=SOURCE_CALL_INDIRECT,.function_parameters=&reference,.values=&loan};
    invoke.declaration.callable = callback.type;
    invoke.declaration.callee_value = callback.id;
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_OBJECT_PLACE,.type=payload,.args={slot.id}}, &contents) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_PLACE_BORROW,.type=reference,.args={contents.id}}, &loan) &&
        source_hir_call_prepare(ctx, node, &invoke, 1) &&
        source_hir_call_use(ctx, node, &invoke, (XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_PLAN,.formal=0}, NULL, NULL) &&
        source_hir_call_use(ctx, node, &invoke, (XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_ACCESS,.formal=0,.argument=0,
            .access=XR_CALL_ARG_REF}, NULL, NULL) &&
        source_hir_call_use(ctx, node, &invoke, (XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_VALUE,.formal=0,.argument=0}, &loan, NULL) &&
        source_hir_call_commit(ctx, node, &invoke, &loan, 1, 1) &&
        source_hir_call_group(ctx, invoke.signature, (XrXirInstruction){.op=XR_XIR_CALL_INDIRECT,.type=result,
            .immediate=callback.id}, &loan, output);
}
