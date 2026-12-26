/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_condition.inc.c - Conditions that only decide where to go next
 *
 * KEY CONCEPT:
 *   Each operand of `&&` and `||` leaves on its own as soon as it settles the
 *   answer. Nothing collects the answer in a value to test it a second time.
 */
/* A branch that still needs one of its two targets. */
typedef struct SourceBranchEnd {
    struct SourceBranchEnd *next;
    uint32_t instruction, target;
} SourceBranchEnd;

/* Goes on in a new block when the condition is `truth`, and leaves otherwise. */
static bool source_branch_test(SourceContext *ctx, SourceValue condition, bool truth, SourceBranchEnd **others) {
    SourceBranchEnd *other = source_alloc(ctx, 1, sizeof(*other));
    if (!other) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    *other = (SourceBranchEnd){*others, body->count, truth ? 1u : 0u};
    *others = other;
    XrXirInstruction branch = {XR_XIR_BRANCH, XR_XIR_UNIT, {condition.id, 0}, {0}, 0, {0}};
    branch.targets[truth ? 0 : 1] = body->block_count;
    return source_recipe_record(ctx, branch, NULL) && begin_block(ctx);
}

static void source_branch_arrive(SourceContext *ctx, const SourceBranchEnd *ends, uint32_t block) {
    for (const SourceBranchEnd *end = ends; end; end = end->next)
        ctx->bodies[ctx->function].recipes[end->instruction].instruction.targets[end->target] = block;
}

static bool source_condition_node(SourceContext *ctx, SourceNode *site, SourceNode *node, XrXirTypedBooleanOperation use,
    bool truth, SourceBranchEnd **same, SourceBranchEnd **others) {
    const uint32_t operation = source_operator(node);
    if (operation != XR_HIR_NOT && operation != XR_HIR_AND && operation != XR_HIR_OR) {
        SourceValue value;
        XrXirTypedBoolean typed;
        return expression(ctx, node, &value) && source_boolean_check(ctx, site, node, use, &value, &typed) &&
            source_branch_test(ctx, value, truth, others);
    }
    if (!source_request_poll(ctx, node)) return false;
    if (ctx->depth >= 128) return source_fail(ctx, node, XR_XIR_BUDGET, "source expression depth exhausted");
    ++ctx->depth;
    bool built;
    if (operation == XR_HIR_NOT) {
        built = source_condition_node(ctx, node, source_only(ctx, node), XR_XIR_TYPED_BOOLEAN_NOT, !truth, same, others);
    } else {
        const SourceBinaryForm form = source_binary_form(ctx, node);
        const XrXirTypedBooleanOperation operand = source_boolean_operation(operation);
        /* The right side is asked when the left one leaves the answer open. */
        const bool open = operation == XR_HIR_AND;
        SourceBranchEnd *asked = NULL;
        built = open == truth ?
            source_condition_node(ctx, node, form.left, operand, open, &asked, others) :
            source_condition_node(ctx, node, form.left, operand, open, &asked, same);
        if (built) source_branch_arrive(ctx, asked, ctx->bodies[ctx->function].current_block.identity);
        built = built && source_condition_node(ctx, node, form.right, operand, truth, same, others);
    }
    --ctx->depth;
    return built && (node->row.flags & XR_HIR_FLAG_SYNTHESIZED || source_query_expression(ctx, node, XR_XIR_BOOL));
}

/* Leaves the function in a new block for the time that the condition is `true`.
 * `others` gets the branches that are taken when it is not. */
static bool source_condition(SourceContext *ctx, SourceNode *site, SourceNode *node, XrXirTypedBooleanOperation use,
    SourceBranchEnd **others) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceBranchEnd *same = NULL;
    if ((!body->block_count && !begin_block(ctx)) || !source_condition_node(ctx, site, node, use, true, &same, others))
        return false;
    source_branch_arrive(ctx, same, ctx->bodies[ctx->function].current_block.identity);
    return true;
}
