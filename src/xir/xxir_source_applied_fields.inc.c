/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_applied_fields.inc.c - What the fields of an applied generic type hold
 *
 * KEY CONCEPT:
 *   Whether a value may cross to another task follows from its fields. Those
 *   of `Box<i64>` are known only once its arguments replace the parameters,
 *   and doing so can add more types, which the same walk takes up.
 */
/* A type that applies itself to an ever deeper argument has no last field.
 * The walk leaves such a type without fields, which admits nothing. */
#define SOURCE_APPLIED_DEPTH 32
static bool source_applied_depths(SourceContext *ctx) {
    if (ctx->types.count <= ctx->applied_capacity) return true;
    uint32_t capacity = ctx->type_capacity;
    uint8_t *depths = source_alloc(ctx, capacity, sizeof(*depths));
    if (!depths) return false;
    if (ctx->applied_capacity) memcpy(depths, ctx->applied_depths, ctx->applied_capacity * sizeof(*depths));
    source_retire_array(ctx, ctx->applied_depths);
    ctx->applied_depths = depths; ctx->applied_capacity = capacity;
    return true;
}
static bool source_applied_needs_fields(SourceContext *ctx, const XrXirTypeNode *node) {
    if (node->kind != XR_XIR_TYPE_NOMINAL || !node->nominal.argument_count || node->nominal.field_count) return false;
    const XrXirNominalDeclaration *d = &ctx->nominals.declarations[node->nominal.declaration];
    return d->field_count && d->fields && d->native.native_id != XR_NATIVE_DECLARATION_TASK_RESULT &&
        (d->kind != XR_XIR_NOMINAL_CLASS || (d->flags & XR_XIR_NOMINAL_SENDABLE));
}
/* Gives every type that joined the pool since the last call its fields. */
static bool source_applied_fields(SourceContext *ctx) {
    while (ctx->applied_next < ctx->types.count) {
        uint32_t index = ctx->applied_next++, before = ctx->types.count;
        if (ctx->diagnostic.status != XR_XIR_OK || !source_applied_depths(ctx)) return false;
        XrXirTypeNode node = ctx->types.nodes[index];
        if (!source_applied_needs_fields(ctx, &node) || ctx->applied_depths[index] == SOURCE_APPLIED_DEPTH) continue;
        uint32_t declaration = node.nominal.declaration, count = ctx->nominals.declarations[declaration].field_count;
        SourceSubstitution arguments = {node.nominal.arguments, node.nominal.argument_count};
        XrXirType *fields = source_alloc(ctx, count, sizeof(*fields));
        if (!fields) return false;
        for (uint32_t f = 0; f < count; ++f)
            if (!source_substitute(ctx, &arguments, ctx->nominals.declarations[declaration].fields[f].type, 0, &fields[f]))
                return false;
        /* The new types can have moved the pool. */
        XrXirTypeNode *owned = (XrXirTypeNode *) &ctx->types.nodes[index];
        owned->nominal.fields = fields; owned->nominal.field_count = count;
        if (!source_applied_depths(ctx)) return false;
        for (uint32_t t = before; t < ctx->types.count; ++t)
            ctx->applied_depths[t] = (uint8_t) (ctx->applied_depths[index] + 1);
    }
    return true;
}
/* Every type of the finished program, those of declarations included. */
static bool source_applied_fields_finish(SourceContext *ctx) {
    ctx->applied_next = 0;
    return source_applied_fields(ctx);
}
