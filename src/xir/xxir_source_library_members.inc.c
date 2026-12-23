/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_library_members.inc.c - Members of built-in types that the language writes
 *
 * KEY CONCEPT:
 *   The program tree says which function of the library a member runs. The call
 *   is an ordinary direct call whose first argument is the receiver, and whose
 *   first type arguments are those of the receiver type.
 */
static SourceName *source_library_member(SourceContext *ctx, const SourceNode *callee) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirDefId target = callee->row.member ? view->members[callee->row.member - 1].target : 0;
    return source_tree_name(ctx, target);
}

static bool source_library_member_call(SourceContext *ctx, SourceNode *node, const SourceValue *receiver,
    SourceSubstitution types, SourceExpectedType expected, SourceValue *value) {
    SourceNode *callee = source_call_expr_form(ctx, node).callee;
    const SourceName *target = source_library_member(ctx, callee);
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (!target || target->kind != SOURCE_FUNCTION)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "arguments do not fit the member of a built-in type");
    const uint32_t function = target->index, declaration = target->declaration;
    const SourceDirectRequest request = {.function = function, .runs_member = true, .receiver = receiver,
        .prefix = types, .expected_result = expected};
    SourceDirectArguments prepared = {0};
    if (!source_direct_arguments(ctx, node, &request, &prepared)) return false;
    XrXirInstruction call = {.op = XR_XIR_CALL, .type = prepared.result, .immediate = function};
    const uint32_t before = ctx->query.reference_count;
    return source_type_arguments(ctx, node, prepared.substitution.types, prepared.substitution.count, &call) &&
        source_query_target_token_reference(ctx, callee, declaration, XR_XIR_SOURCE_CALL) &&
        source_direct_call_signature(ctx, node, function, &prepared, before) &&
        source_hir_call_group(ctx, prepared.signature, call, prepared.values, value);
}
