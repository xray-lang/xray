/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_expression.inc.c - Build one expression and give it the type of its place
 *
 * KEY CONCEPT:
 *   Every expression is built once, in the order of evaluation. The program
 *   tree already knows its type, so nothing here looks ahead.
 */

/* What the program tree says that an expression is. Absent where the tree
 * tells no type, and in a row that no program text wrote. */
static bool source_known_type(SourceContext *ctx, const SourceNode *node, SourceExpectedType *output) {
    *output = (SourceExpectedType){0};
    if (node) output->present = source_tree_type(ctx, node->row.type, 0, &output->type);
    if (!output->present) output->type = XR_XIR_UNIT;
    return ctx->diagnostic.status == XR_XIR_OK;
}

/* What the tree says of a value that no place asks for. A function keeps the
 * type that it was declared with, which also tells whether it may suspend. */
static bool source_known_context(SourceContext *ctx, const SourceNode *node, SourceExpectedType *context) {
    if (!source_known_type(ctx, node, context)) return false;
    if (context->present && xr_xir_callable_signature(&ctx->types, context->type)) *context = (SourceExpectedType){0};
    context->inferred = true;
    return true;
}

/* The place decides what an expression becomes. Without one, the tree does. */
static bool source_context_or_known(SourceContext *ctx, const SourceNode *node, SourceExpectedType *context) {
    return context->present || source_known_context(ctx, node, context);
}

static bool source_expression_body(SourceContext *ctx, const SourceExpression *self, SourceExpectedType context,
    SourceValue *value) {
    SourceNode *node = self->syntax;
    if (source_is(node, XR_HIR_NODE_SPREAD) && self->projection)
        return source_call_projection_value(ctx, node, self->projection, value);
    SourceInteger integer;
    SourceDecimal decimal;
    if (!source_direct_integer(ctx, node, &integer) || !source_direct_decimal(ctx, node, &decimal)) return false;
    if (integer.present || decimal.node) {
        if (!source_context_or_known(ctx, node, &context)) return false;
        return integer.present ? source_integer(ctx, node, &integer, context, value) :
            source_decimal(ctx, &decimal, context, value);
    }
    return expression_body(ctx, node, context, value);
}

/* The value as the expression itself makes it, before its place converts it. */
static bool source_expression_value(SourceContext *ctx, SourceExpression *self, SourceExpectedType context,
    SourceValue *value) {
    SourceNode *node = self->syntax;
    if (!source_request_poll(ctx, node)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!node || body->region_sealed)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "expression region is not open");
    if (ctx->depth >= 128) return source_fail(ctx, node, XR_XIR_BUDGET, "source expression depth exhausted");
    *value = (SourceValue){0};
    const SourceExpression *outer = ctx->active_expression;
    const bool attempt = source_is(node, XR_HIR_NODE_TRY);
    SourceTryRegion *region = attempt ? source_try_region_begin(ctx, node) : NULL;
    if (attempt && !region) return false;
    self->owner = ctx->function;
    self->parent = outer && outer->owner == ctx->function ? outer : NULL;
    ctx->active_expression = self;
    ++ctx->depth;
    const bool built = source_expression_body(ctx, self, context, value);
    --ctx->depth;
    ctx->active_expression = outer;
    if (region) ctx->bodies[self->owner].active_try = region->parent;
    return built;
}

/* The conversion rewrites the value's type. The type of the expression itself
 * stays available, because the storage of a module decides on it. */
static bool source_expression_finish(SourceContext *ctx, SourceNode *node,
    const XrXirTypedConversion *conversion, SourceValue *value) {
    const XrXirType own = value->type;
    if (!source_initializer_conversion(ctx, node, conversion, value)) return false;
    /* The written text has one type. A node without syntax of its own, such as
     * a link inside an optional chain, must not give it a second one. */
    const bool written = !(node->row.flags & XR_HIR_FLAG_SYNTHESIZED);
    if (written) {
        /* A conditional and its arms have the common signature of their
         * place. A more precise callback used to solve the call belongs to
         * the execution value, not to the written conditional. */
        const SourceExpression *argument = ctx->effect_argument;
        bool joined = conversion->root == XR_XIR_TYPED_CONVERSION_ROOT_ARGUMENT &&
            argument && argument->syntax == node && (source_is(node, XR_HIR_NODE_CONDITIONAL) ||
                (argument->parent && source_is(argument->parent->syntax, XR_HIR_NODE_CONDITIONAL)));
        if (!source_query_expression(ctx, node, joined ? conversion->declared_bound : value->type)) return false;
        if (!joined && source_root_type(ctx, value->type) &&
            !source_root_query_record(ctx, value->id, ctx->query.expression_count - 1, true)) return false;
    }
    value->static_type = own;
    return ctx->diagnostic.status == XR_XIR_OK;
}

static bool source_expression_convert(SourceContext *ctx, SourceNode *node, SourceExpectedType context,
    SourceValue *value) {
    XrXirTypedConversion conversion = {0};
    return source_conversion_plan(ctx, node, value->type, context, &conversion) &&
        source_expression_finish(ctx, node, &conversion, value);
}

static bool source_expression_in(SourceContext *ctx, SourceExpression *self, SourceExpectedType context,
    SourceValue *value) {
    return source_expression_value(ctx, self, context, value) &&
        source_expression_convert(ctx, self->syntax, context, value);
}

static bool source_expression(SourceContext *ctx, SourceNode *node, SourceExpectedType context, SourceValue *value) {
    SourceExpression self = {.syntax = node};
    return source_expression_in(ctx, &self, context, value);
}

/* An element whose type does not fit keeps its own. The check of the complete
 * literal then names both elements that disagree. */
static bool source_element_convert(SourceContext *ctx, SourceNode *node, SourceExpectedType expected,
    SourceValue *value) {
    XrXirTypedConversion conversion = {0};
    const char *reason = NULL;
    const XrXirStatus status = source_conversion_check_bound(ctx, node, value->type, expected, false, false,
        &conversion, &reason);
    if (status == XR_XIR_BAD_TYPE && value->type != expected.type)
        conversion = (XrXirTypedConversion){.source = value->type, .target = value->type};
    else if (status != XR_XIR_OK)
        return source_conversion_fail(ctx, node, status, reason, value->type, expected.type);
    return source_expression_finish(ctx, node, &conversion, value);
}

/* The context of an element that other elements imply. It says nothing to an
 * element of another type. */
static bool source_element_context(SourceContext *ctx, SourceNode *node, SourceExpectedType expected,
    SourceExpectedType *context) {
    *context = expected;
    if ((source_is_array(node) && !xr_xir_type_is_array(&ctx->types, expected.type)) ||
        (source_is(node, XR_HIR_NODE_MAP) && !xr_xir_type_is_map(&ctx->types, expected.type)))
        *context = (SourceExpectedType){0};
    SourceExpectedType known;
    if (!source_known_type(ctx, node, &known)) return false;
    if (!known.present || known.type == expected.type) return true;
    XrXirTypedConversion conversion;
    const char *reason = NULL;
    const XrXirStatus status = source_conversion_check_bound(ctx, node, known.type, expected, false, false,
        &conversion, &reason);
    if (status == XR_XIR_BAD_TYPE) *context = (SourceExpectedType){0};
    return status == XR_XIR_OK || status == XR_XIR_BAD_TYPE || source_fail(ctx, node, status, reason);
}

static bool source_collection_expression(SourceContext *ctx, SourceNode *node, SourceExpectedType expected,
    bool inferred, SourceValue *value) {
    if (!inferred || !expected.present) return source_expression(ctx, node, expected, value);
    if (!source_request_poll(ctx, node)) return false;
    SourceExpression self = {.syntax = node};
    SourceExpectedType context;
    return source_element_context(ctx, node, expected, &context) &&
        source_expression_value(ctx, &self, context, value) &&
        source_element_convert(ctx, node, expected, value);
}
