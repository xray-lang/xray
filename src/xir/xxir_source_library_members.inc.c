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
 *   first type arguments are those of the receiver type. A member that changes
 *   its receiver borrows the place of it. A static member has no receiver.
 */
static SourceName *source_library_member(SourceContext *ctx, const SourceNode *callee) {
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirDefId target = callee->row.member ? view->members[callee->row.member - 1].target : 0;
    return source_tree_name(ctx, target);
}

/* The function that a member of JSON is where it stands as a value. */
static SourceName *source_json_function(SourceContext *ctx, SourceNode *member) {
    if (!source_json_space(ctx, member)) return NULL;
    SourceName *target = source_library_member(ctx, member);
    if (!target && ctx->diagnostic.status == XR_XIR_OK)
        source_fail(ctx, member, XR_XIR_BAD_TYPE, "JSON has no member of this name that can be used as a value");
    return target;
}

/* The function may have another name than the member that it is. */
static bool source_library_member_written(SourceContext *ctx, SourceNode *callee, uint32_t reference) {
    if (!ctx->call_observations || ctx->query.reference_count == reference) return true;
    const char *name = source_owned_text(ctx, source_member_access_form(ctx, callee).name);
    if (!name) return false;
    ((XrXirSourceReference *) ctx->query.references)[reference].member = name;
    return true;
}
static bool source_library_member_call(SourceContext *ctx, SourceNode *node, const SourceValue *receiver,
    SourceSubstitution types, SourceValue *value) {
    SourceNode *callee = source_call_expr_form(ctx, node).callee;
    const SourceName *target = source_library_member(ctx, callee);
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (!target || target->kind != SOURCE_FUNCTION)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, source_json_space(ctx, callee) ?
            "JSON has no member of this name" : "arguments do not fit the member of a built-in type");
    const SourceCallExprForm form = source_call_expr_form(ctx, node);
    for (int a = 0; !receiver && form.arg_accesses && a < form.arg_count; ++a)
        if (form.arg_accesses[a] == XR_CALL_ARG_REF && source_json_space(ctx, callee))
            return source_fail(ctx, form.arguments[a], XR_XIR_BAD_TYPE, "E0356: a member of JSON takes its arguments without `ref`");
    const uint32_t function = target->index, declaration = target->declaration;
    const SourceDirectRequest request = {.function = function, .runs_member = receiver != NULL, .receiver = receiver,
        .reference_receiver = receiver && xr_xir_type_is_cell(&ctx->types, receiver->type) ?
            source_member_access_form(ctx, callee).object : NULL,
        .prefix = types, .json_path_root = !receiver && (source_json_member(ctx, callee, "get") ||
            source_json_member(ctx, callee, "require") || source_json_member(ctx, callee, "containsPath"))};
    SourceDirectArguments prepared = {0};
    if (!source_direct_arguments(ctx, node, &request, &prepared)) return false;
    XrXirInstruction call = {.op = XR_XIR_CALL, .type = prepared.result, .immediate = function};
    const uint32_t before = ctx->query.reference_count;
    return source_type_arguments(ctx, node, prepared.substitution.types, prepared.substitution.count, &call) &&
        source_query_target_token_reference(ctx, callee, declaration, XR_XIR_SOURCE_CALL) &&
        source_library_member_written(ctx, callee, before) &&
        source_direct_call_signature(ctx, node, function, &prepared, before) &&
        source_hir_call_group(ctx, prepared.signature, call, prepared.values, value);
}
