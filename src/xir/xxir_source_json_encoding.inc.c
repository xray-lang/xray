/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Nominal fields are projected through ordinary HIR into the canonical JSON carrier. */
static bool source_json_carrier(SourceContext *ctx, AstNode *site, SourceValue *input) {
    XrHirConversion conversion;
    const SourceExpectedType expected = {.present=true,.type=XR_XIR_JSON_VALUE};
    const char *reason = NULL;
    XrXirStatus status = source_conversion_check_bound(ctx, site, input->type, expected, false, true,
        &conversion, &reason);
    return status == XR_XIR_OK ? source_conversion_emit(ctx, &conversion, input) :
        source_fail(ctx, site, status, reason);
}

static bool source_json_encode_record(SourceContext *ctx, AstNode *site, SourceValue input,
    unsigned budget, SourceValue *result) {
    if (!budget)
        return source_fail(ctx, site, XR_XIR_BUDGET, "JSON encoding schema depth exhausted");
    XrHirNominalShape shape = {0};
    XrHirNominalInfo info = {0};
    if (!source_hir_nominal_shape(ctx, site, input.type, &shape, &info)) return false;
    if (info.kind == XR_XIR_NOMINAL_CLASS && !(info.flags & XR_XIR_NOMINAL_DERIVE_JSON))
        return source_fail(ctx, site, XR_XIR_BAD_TYPE, "JSON encoding of a class requires @derive(JSON)");
    if (info.count > 32768)
        return source_fail(ctx, site, XR_XIR_BUDGET, "JSON object operands exceed format limit");

    XrXirType object;
    uint32_t declaration;
    if (!source_json_object_type(ctx, &object)) return false;
    const XrNativeTypeDeclaration *native = source_hash_native(ctx, object);
    if (!native || !source_native_hash_declaration(ctx, native, &declaration)) return false;

    SourceValue *operands = info.count ? source_alloc(ctx, (size_t)info.count * 2, sizeof(*operands)) : NULL;
    XrHirCollectionEntry *entries = info.count ? source_alloc(ctx, info.count, sizeof(*entries)) : NULL;
    XrXirMapLiteralOrigin *origins = info.count ? source_alloc(ctx, info.count, sizeof(*origins)) : NULL;
    if (info.count && (!operands || !entries || !origins)) return false;

    uint32_t count = 0;
    XrXirSourceRange location = source_query_range(ctx, site, NULL);
    for (uint32_t index = 0; index < info.count; ++index) {
        XrHirNominalField field;
        if (!source_request_poll(ctx, site) || !source_hir_nominal_field(ctx, site, shape, index, &field))
            return false;
        if (field.flags & (XR_XIR_FIELD_PRIVATE | XR_XIR_FIELD_PROTECTED)) {
            if (info.flags & XR_XIR_NOMINAL_DERIVE_JSON) continue;
            return source_fail(ctx, site, XR_XIR_BAD_TYPE, "JSON encoding requires an accessible field");
        }
        XrXirConstantKey key = {.kind=XR_XIR_KEY_STRING,.string=field.name};
        XrXirConstantKey owned;
        SourceValue *entry = &operands[2 * count];
        if (!source_collection_key_copy(ctx, key, &owned) ||
            !source_string_literal(ctx, site, owned.string.bytes, owned.string.length, &entry[0]) ||
            !source_hir_nominal_get(ctx, site, input, index, 0, &entry[1])) return false;
        if (xr_xir_type_is_struct(&ctx->types, entry[1].type) &&
            !source_json_encode_record(ctx, site, entry[1], budget - 1, &entry[1])) return false;
        if (!source_json_carrier(ctx, site, &entry[1])) return false;
        entries[count] = (XrHirCollectionEntry){.key=XR_XIR_STRING,.value=XR_XIR_JSON_VALUE,.constant=owned};
        origins[count++] = (XrXirMapLiteralOrigin){0,(uint32_t)location.line,(uint32_t)location.column};
    }

    const char *path = ctx->graph->specs[ctx->module].source_path;
    size_t length = path ? source_text_size(ctx, path) : 0;
    if (length > UINT32_MAX) return source_fail(ctx, site, XR_XIR_BUDGET, "Map source path exceeds format limit");
    uint32_t ordinal;
    XrXirMapLiteral provenance = {{path,(uint32_t)length},origins,count,ctx->module};
    XrHirCollectionInput literal = {.kind=XR_HIR_COLLECTION_MAP,.expected=object,.has_expected=true,
        .entries=entries,.count=count};
    return source_map_literal_append(ctx, site, &provenance, &ordinal) &&
        source_collection_construct(ctx, site, &literal, object, operands, 2 * count, ordinal, result);
}

static bool source_json_encoding_operand(SourceContext *ctx, AstNode *site, SourceValue *input) {
    if ((xr_xir_type_is_struct(&ctx->types, input->type) || xr_xir_type_is_class(&ctx->types, input->type)) &&
        !source_json_encode_record(ctx, site, *input, 128, input)) return false;
    return source_json_carrier(ctx, site, input);
}
