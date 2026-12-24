/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_json_refusal.inc.c - Why a value has no JSON form
 *
 * KEY CONCEPT:
 *   The constraint proof only answers yes or no. This looks for the first part
 *   of a refused type that a reader has to change. It decides nothing.
 */
static const char *source_json_refusal(SourceContext *ctx, XrXirType type, uint32_t *steps) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (type == XR_XIR_U64) return "no number of a JSON document holds every u64";
    if (xr_xir_type_is_parameter(type)) {
        const uint32_t at = (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE;
        const XrXirGeneric *own = &ctx->generics[ctx->function];
        return at < own->parameter_count && own->constraints &&
            !(own->constraints[at].markers & XR_XIR_CONSTRAINT_JSON_ENCODABLE) ?
            "the type parameter needs the bound JSON.Encodable" : NULL;
    }
    if (!node || !*steps) return NULL;
    --*steps;
    const char *reason = NULL;
    XrXirTypeDescription whole;
    switch (node->kind) {
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_ARRAY:
        return source_json_refusal(ctx, node->element, steps);
    case XR_XIR_TYPE_SET:
        return "a Set has no JSON form; encode an Array of its elements";
    case XR_XIR_TYPE_MAP:
        return node->element != XR_XIR_STRING ?
            "the keys of a JSON object are strings" : source_json_refusal(ctx, node->result, steps);
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t i = 0; !reason && i < node->parameter_count; ++i)
            reason = source_json_refusal(ctx, node->parameters[i].type, steps);
        return reason;
    case XR_XIR_TYPE_CALLABLE:
        return "a function has no JSON form";
    case XR_XIR_TYPE_NOMINAL:
        break;
    default:
        return NULL;
    }
    if (xr_xir_compile_type_description(&ctx->compile, &ctx->types, type, &whole) != XR_XIR_OK) return NULL;
    const uint32_t flags = whole.definition ? whole.definition->flags : whole.identity->flags;
    if (whole.nominal_kind == XR_XIR_NOMINAL_ENUM)
        return whole.field_count ? "an enum with payloads has no JSON form" : NULL;
    if (whole.nominal_kind == XR_XIR_NOMINAL_CLASS && !(flags & XR_XIR_NOMINAL_DERIVE_JSON))
        return "JSON encoding of a class requires @derive(JSON)";
    for (uint32_t i = 0; !reason && i < whole.field_count; ++i) {
        XrXirFieldDescription field;
        if (xr_xir_compile_description_field(&ctx->compile, &whole, i, &field) != XR_XIR_OK) return NULL;
        const XirJsonFieldAccess access = xir_json_encoding_field(flags, field.flags);
        if (access == XIR_JSON_FIELD_DENY) reason = "JSON encoding of private fields requires @derive(JSON)";
        else if (access == XIR_JSON_FIELD_INCLUDE && field.resolved)
            reason = source_json_refusal(ctx, field.type, steps);
    }
    /* A field whose type the arguments decide is refused for one of them. */
    for (uint32_t i = 0; !reason && i < whole.instance->argument_count; ++i)
        reason = source_json_refusal(ctx, whole.instance->arguments[i], steps);
    return reason;
}

/* The type argument in this place is not one that the declaration takes. */
static bool source_constraint_failure(SourceContext *ctx, SourceNode *node, XrXirDeclarationContext callee,
    uint32_t parameter, XrXirType type, XrXirStatus status) {
    static const char refused[] = "type argument does not prove the declared constraint";
    const XrXirConstraint *constraints = callee.kind == XR_XIR_CONTEXT_FUNCTION ?
        ctx->generics[callee.declaration].constraints : NULL;
    uint32_t steps = 256;
    const char *reason = constraints && constraints[parameter].markers & XR_XIR_CONSTRAINT_JSON_ENCODABLE ?
        source_json_refusal(ctx, type, &steps) : NULL;
    if (!reason) return source_fail(ctx, node, status, refused);
    char message[192];
    source_format(ctx, message, sizeof(message), "%s: %s", refused, reason);
    return source_fail(ctx, node, status, message);
}
