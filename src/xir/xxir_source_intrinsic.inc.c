/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_intrinsic.inc.c - Built-in functions that are one instruction
 *
 * KEY CONCEPT:
 *   A direct call of `len` or `assert` needs no function.
 */
/* Arguments run in the order that they are written, named or not. */
static bool source_assert(SourceContext *ctx, SourceNode *node, const SourceCallExprForm *call,
    SourceValue *value) {
    if (call->arg_count < 1 || call->arg_count > 2 || call->type_arg_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "assert takes a bool and a string");
    SourceValue operands[2];
    bool given[2] = {false, false};
    for (int i = 0; i < call->arg_count; ++i) {
        const char *label = call->arg_labels ? call->arg_labels[i].name : NULL;
        const int slot = label ? source_text_same(ctx, node, label, "msg") : i;
        if (!source_argument_name(ctx, node, call->arg_labels, i, slot ? "msg" : "cond")) return false;
        const XrXirType type = slot ? XR_XIR_STRING : XR_XIR_BOOL;
        if (ctx->diagnostic.status != XR_XIR_OK || !source_expression(ctx, call->arguments[i],
            (SourceExpectedType) {true, type, false}, &operands[slot])) return false;
        if (given[slot] || operands[slot].type != type || (call->arg_accesses && call->arg_accesses[i] != XR_CALL_ARG_PLAIN))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "assert takes a bool and a string");
        given[slot] = true;
    }
    if (!given[0]) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "assert takes a bool and a string");
    if (!given[1] && !source_string_literal(ctx, node, "", 0, &operands[1])) return false;
    *value = (SourceValue) {.type = XR_XIR_UNIT};
    return source_recipe_record(ctx, (XrXirInstruction) {.op = XR_XIR_ASSERT_CONDITION,
        .type = XR_XIR_UNIT, .args = {operands[0].id, operands[1].id}}, NULL);
}
