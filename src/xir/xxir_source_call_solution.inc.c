/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_call_solution.inc.c - Type arguments a call does not write
 *
 * KEY CONCEPT:
 *   The program tree solves them. A call only reads the answer, and says so
 *   when the program does not tell one.
 */
/* What the type parameters of the callee stand for, as the program tree solved
 * them. The tree leaves one open when nothing in the program tells. */
typedef struct SourceCallSolution {
    XrXirType *types;
    const bool *solved;
    uint32_t count;
} SourceCallSolution;

static bool source_call_solve(SourceContext *ctx, const SourceNode *node, uint32_t prefix,
    XrXirType *types, uint32_t count, SourceCallSolution *output) {
    bool *solved = source_recipe_storage(ctx, count, sizeof(*solved));
    if (!solved) return false;
    if (source_is(node, XR_HIR_NODE_OPTIONAL_SCOPE)) node = source_only(ctx, node);
    const bool written = source_is(node, XR_HIR_NODE_CALL) && !source_made(node) && node->row.data;
    const XrHirCall call = written ? ctx->tree->view.calls[node->row.data - 1] : (XrHirCall){0};
    for (uint32_t p = 0; p < count; ++p) {
        solved[p] = p < prefix || (call.type_count == count &&
            source_tree_type(ctx, ctx->tree->view.call_types[call.first_type + p], 0, &types[p]));
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
    }
    *output = (SourceCallSolution){types, solved, count};
    return true;
}

static bool source_call_known(const SourceContext *ctx, const SourceCallSolution *solution, XrXirType type) {
    if (!solution) return true;
    if (xr_xir_type_is_parameter(type)) {
        const uint32_t p = (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE;
        return p < solution->count && solution->solved[p];
    }
    const XrXirTypeNode *row = xr_xir_type_node(&ctx->types, type);
    if (!row) return true;
    bool known = source_call_known(ctx, solution, row->element) && source_call_known(ctx, solution, row->result);
    for (uint32_t p = 0; known && p < xr_xir_type_parameter_slots(row); ++p)
        known = source_call_known(ctx, solution, row->parameters[p].type);
    for (uint32_t a = 0; known && a < row->nominal.argument_count; ++a)
        known = source_call_known(ctx, solution, row->nominal.arguments[a]);
    return known;
}

/* Every type parameter needs an answer, and one that a value of it can have. */
static bool source_call_solved(SourceContext *ctx, SourceNode *node, const SourceCallPlan *plan,
    const SourceCallSolution *solution) {
    for (uint32_t p = plan->prefix.count; p < solution->count; ++p) {
        const XrXirType type = solution->types[p];
        const bool result = plan->parameter_kinds && plan->parameter_kinds[p] == XR_XIR_BINDER_RESULT_VARIABLE;
        uint32_t borrowed = 0;
        if (!solution->solved[p])
            return source_fail(ctx, node, XR_XIR_BAD_TYPE,
                "E0365: the call does not tell what every type parameter stands for; write the type arguments");
        if (type == XR_XIR_UNIT && !result)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "the function returns nothing, but this place needs a value");
        const XrXirStatus status = xr_xir_compile_view_type_flags(&ctx->compile, &ctx->types, type, &borrowed);
        if (status != XR_XIR_OK) return source_fail(ctx, node, status, "the type of a call argument is not valid");
        if (borrowed) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0383: a type parameter cannot stand for a borrowed view");
    }
    return true;
}
