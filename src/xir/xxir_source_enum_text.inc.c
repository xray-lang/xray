/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_enum_text.inc.c - Variant names that the JSON codec reads
 *
 * KEY CONCEPT:
 *   Tag-only selection never reads payloads or grants construction authority.
 */
static bool source_enum_text_literal(SourceContext *ctx, SourceNode *node,
    const XrXirTypeDescription *description, uint32_t variant, SourceValue *value) {
    const XrXirLiteral *name = &description->variants[variant].name;
    return source_string_literal(ctx, node, name->bytes, name->length, value);
}
static bool source_json_enum_declaration(SourceContext *ctx, SourceNode *node,
    const XrXirTypeDescription *description) {
    if (description->nominal_kind != XR_XIR_NOMINAL_ENUM || !description->definition ||
        description->definition->native.native_id || description->field_count ||
        !description->variant_count || !description->variants || !description->instance ||
        description->instance->argument_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON enum conversion requires declared payload-free members");
    const SourceName *owner = ctx->nominal_sources[description->declaration];
    if (!owner || (owner->module != ctx->module && !description->definition->exported))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON enum conversion requires a visible declaration");
    return true;
}
