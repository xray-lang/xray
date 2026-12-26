/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_optional_chain.inc.c - A chain that a null leaves early
 *
 * KEY CONCEPT:
 *   Every `?.` binds its receiver: a null leaves the whole chain, and anything
 *   else goes on as an ordinary value, or as the place that holds it when the
 *   chain changes it. The members, elements and calls behind it are therefore
 *   built like everywhere else, and what they contain is evaluated only when the
 *   chain gets that far.
 */
/* Leaves the chain of NODE when RECEIVER is null. The code behind it is built
 * where RECEIVER holds a value. */
static bool source_optional_leave(SourceContext *ctx, SourceNode *node, SourceValue receiver) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceOptionalScope *scope = body->optional_scope;
    if (!scope) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "optional access stands outside its chain");
    SourceValue present;
    SourceOptionalExit *exit = source_alloc(ctx, 1, sizeof(*exit));
    if (!exit || !source_nullable_value(ctx, node, (XrXirTypedNullableInput){.role = XR_XIR_TYPED_NULLABLE_UNEQUAL_NULL,
            .source = receiver.type}, receiver.id, &present) || (!body->block_count && !begin_block(ctx))) return false;
    *exit = (SourceOptionalExit){scope->exits, body->count};
    const uint32_t yes = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_BRANCH, .type = XR_XIR_UNIT, .args = {present.id}}, NULL) ||
        !begin_block(ctx)) return false;
    body->recipes[exit->branch].instruction.targets[0] = yes;
    scope->exits = exit;
    return true;
}
static bool source_optional_bind(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceValue receiver;
    if (!expression(ctx, source_only(ctx, node), &receiver)) return false;
    if (!xr_xir_type_is_nullable(&ctx->types, receiver.type)) { *value = receiver; return true; }
    return source_optional_leave(ctx, node, receiver) && source_unwrap_value(ctx, node, receiver, value);
}
/* PLACE, which is nullable, becomes what it holds. Its selectors have been
 * evaluated, so looking at it first evaluates none of them again. */
static bool source_optional_place(SourceContext *ctx, SourceNode *node, SourceValue *place) {
    SourceValue receiver;
    return source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_PLACE_READ, .type = place->type,
            .args = {place->id}}, &receiver) &&
        source_optional_leave(ctx, node, receiver) && source_unwrap_place(ctx, node, place);
}

static bool source_optional_scope(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceOptionalScope scope = {body->optional_scope, NULL};
    body->optional_scope = &scope;
    SourceValue some, none;
    const bool built = expression(ctx, source_only(ctx, node), &some);
    body->optional_scope = scope.outer;
    if (!built) return false;
    XrXirType result = some.type;
    if (!xr_xir_type_is_nullable(&ctx->types, result) && (!source_nullable_type(ctx, result, &result) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_NULLABLE_SOME, .type = result,
                .args = {some.type == XR_XIR_UNIT ? 0 : some.id}}, &some))) return false;
    if (!scope.exits) { *value = some; return true; }
    if (!source_root_join_record(ctx, &some)) return false;
    const XrXirInstruction jump = {.op = XR_XIR_JUMP, .type = XR_XIR_UNIT};
    const uint32_t some_end = body->current_block.identity, some_jump = body->count;
    if (!source_recipe_record(ctx, jump, NULL)) return false;
    const uint32_t absent = body->block_count;
    if (!begin_block(ctx) || !source_nullable_value(ctx, node, (XrXirTypedNullableInput){
            .role = XR_XIR_TYPED_NULLABLE_NULL, .has_expected = true, .expected = result}, 0, &none)) return false;
    const uint32_t none_end = body->current_block.identity, none_jump = body->count;
    if (!source_recipe_record(ctx, jump, NULL)) return false;
    const uint32_t join = body->block_count;
    if (!begin_block(ctx)) return false;
    for (const SourceOptionalExit *exit = scope.exits; exit; exit = exit->next) {
        if (!source_request_poll(ctx, node)) return false;
        body->recipes[exit->branch].instruction.targets[1] = absent;
    }
    body->recipes[some_jump].instruction.targets[0] = body->recipes[none_jump].instruction.targets[0] = join;
    SourceValue inputs[] = {{.id = some_end, .type = XR_XIR_UNIT}, some, {.id = none_end, .type = XR_XIR_UNIT}, none};
    return source_recipe_group(ctx, (XrXirInstruction){.op = XR_XIR_PHI, .type = result}, inputs, 4, value);
}
