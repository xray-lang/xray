/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Project typed values through ordinary HIR into the canonical JSON carrier. */
static bool source_json_carrier(SourceContext *ctx, SourceNode *site, SourceValue *input) {
    if (input->type == XR_XIR_RUNE &&
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_TO_STRING,
            .type=XR_XIR_STRING,.args={input->id}}, input)) return false;
    XrXirTypedConversion conversion;
    const SourceExpectedType expected = {.present=true,.type=XR_XIR_JSON_VALUE};
    const char *reason = NULL;
    XrXirStatus status = source_conversion_check_bound(ctx, site, input->type, expected, false, true,
        &conversion, &reason);
    return status == XR_XIR_OK ? source_conversion_emit(ctx, &conversion, input) :
        source_fail(ctx, site, status, reason);
}

static bool source_json_encode_payload(SourceContext *, SourceNode *, unsigned, SourceValue *);

static bool source_json_encode_optional(SourceContext *ctx, SourceNode *site, SourceValue input,
    unsigned budget, SourceValue *output) {
    XrXirType element = xr_xir_nullable_element(&ctx->types, input.type);
    SourceValue present, null, payload;
    SourceGuard guard;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_IS_SOME,.type=XR_XIR_BOOL,
            .args={input.id}}, &present) ||
        !source_json_null(ctx, site, &null)) return false;
    uint32_t absent_block = ctx->bodies[ctx->function].current_block.identity;
    if (!source_guard_open(ctx, present, false, &guard) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_UNWRAP,.type=element,
            .args={input.id}}, &payload) ||
        !source_json_encode_payload(ctx, site, budget - 1, &payload)) return false;
    uint32_t present_block = ctx->bodies[ctx->function].current_block.identity;
    if (!source_guard_close(ctx, &guard)) return false;
    SourceValue inputs[] = {{.type=XR_XIR_UNIT,.id=absent_block}, null,
        {.type=XR_XIR_UNIT,.id=present_block}, payload};
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_PHI,.type=XR_XIR_JSON_VALUE}, inputs, 4, output);
}

static bool source_json_encode_array(SourceContext *ctx, SourceNode *site, SourceValue input,
    unsigned budget, SourceValue *output) {
    XrXirType array, cell;
    XrXirType element = xr_xir_array_element(&ctx->types, input.type);
    if (!source_array_element_type(ctx, XR_XIR_JSON_VALUE, &array) ||
        !source_cell_type(ctx, array, &cell) || !source_native_array_declaration(ctx)) return false;
    XrXirTypedCollectionInput literal = {.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=array,.has_expected=true};
    SourceValue seed, store, place, zero, length;
    SourceCounter counter;
    if (!source_collection_construct(ctx, site, &literal, array, NULL, 0, 0, &seed) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_NEW,.type=cell,.args={seed.id}}, &store) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_PLACE,.type=array,.args={store.id}}, &place) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,.args={input.id}}, &length) ||
        !source_counter_open(ctx, zero, length, false, &counter)) return false;

    SourceValue item;
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=element,
            .args={input.id,counter.index.id}}, &item) &&
        source_json_encode_payload(ctx, site, budget - 1, &item) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_PUSH,.type=XR_XIR_UNIT,
            .args={place.id,item.id}}, NULL) &&
        source_counter_close(ctx, &counter) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_READ,.type=array,.args={store.id}}, output);
}

static bool source_json_encode_map(SourceContext *ctx, SourceNode *site, SourceValue input,
    XrXirType element, unsigned budget, SourceValue *output) {
    XrXirType object, cell, key_array, optional = XR_XIR_UNIT;
    uint32_t declaration;
    const XrNativeTypeDeclaration *native = source_hash_native(ctx, input.type);
    if (!native || !source_native_hash_declaration(ctx, native, &declaration) ||
        !source_json_object_type(ctx, &object) || !source_cell_type(ctx, object, &cell) ||
        !source_array_element_type(ctx, XR_XIR_STRING, &key_array) || !source_native_array_declaration(ctx) ||
        (element == XR_XIR_STRING && !source_nullable_type(ctx, element, &optional))) return false;

    /* The ordered snapshot and lookups read the same still-owned Map value. */
    SourceValue keys, zero, length, seed, store, place;
    SourceCounter counter;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_HASH_KEYS,.type=key_array,.args={input.id}}, &keys) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,.args={keys.id}}, &length) ||
        !source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_MAP_NEW,.type=object}, NULL, 0, &seed) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_NEW,.type=cell,.args={seed.id}}, &store) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_PLACE,.type=object,.args={store.id}}, &place) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) ||
        !source_counter_open(ctx, zero, length, false, &counter)) return false;

    SourceValue key, value;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=XR_XIR_STRING,
            .args={keys.id,counter.index.id}}, &key)) return false;
    if (element == XR_XIR_STRING) {
        SourceValue found;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_MAP_GET,.type=optional,
                .args={input.id,key.id}}, &found) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_UNWRAP,.type=element,
                .args={found.id}}, &value)) return false;
    } else if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_MAP_INDEX,.type=element,
            .args={input.id,key.id}}, &value)) return false;
    if (xr_xir_json_implicit_scalar(element)) {
        if (!source_json_carrier(ctx, site, &value)) return false;
    } else if (!source_json_encode_payload(ctx, site, budget - 1, &value)) return false;
    SourceValue entry[] = {place, key, value};
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_MAP_SET,.type=XR_XIR_UNIT}, entry, 3, NULL) &&
        source_counter_close(ctx, &counter) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_READ,.type=object,.args={store.id}}, output);
}

static bool source_json_encode_tuple(SourceContext *ctx, SourceNode *site, SourceValue input,
    unsigned budget, SourceValue *output) {
    XrXirTypedTupleShape shape = {0};
    XrXirTypedTupleInfo info = {0};
    XrXirType array;
    if (!source_tuple_shape(ctx, site, input.type, &shape, &info) ||
        !source_array_element_type(ctx, XR_XIR_JSON_VALUE, &array) || !source_native_array_declaration(ctx))
        return false;
    SourceValue *values = source_alloc(ctx, info.count, sizeof(*values));
    XrXirTypedCollectionEntry *entries = source_alloc(ctx, info.count, sizeof(*entries));
    if (!values || !entries) return false;
    for (uint32_t i = 0; i < info.count; ++i) {
        if (!source_request_poll(ctx, site) || !source_tuple_projection(ctx, site, input, i, &values[i]) ||
            !source_json_encode_payload(ctx, site, budget - 1, &values[i])) return false;
        entries[i] = (XrXirTypedCollectionEntry){.value=XR_XIR_JSON_VALUE};
    }
    XrXirTypedCollectionInput literal = {.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=array,.has_expected=true,
        .entries=entries,.count=info.count};
    return source_collection_construct(ctx, site, &literal, array, values, info.count, 0, output);
}

static bool source_json_encode_record(SourceContext *ctx, SourceNode *site, SourceValue input,
    unsigned budget, SourceValue *result) {
    XrXirTypedNominalShape shape = {0};
    XrXirTypedNominalInfo info = {0};
    if (!source_hir_nominal_shape(ctx, site, input.type, &shape, &info)) return false;
    if (info.kind == XR_XIR_NOMINAL_CLASS && !(info.flags & XR_XIR_NOMINAL_DERIVE_JSON))
        return source_fail(ctx, site, XR_XIR_BAD_TYPE, "JSON encoding of a class requires @derive(JSON)");
    if (info.count > XIR_JSON_RECORD_FIELD_LIMIT)
        return source_fail(ctx, site, XR_XIR_BUDGET, "JSON object operands exceed format limit");

    XrXirType object;
    uint32_t declaration;
    if (!source_json_object_type(ctx, &object)) return false;
    const XrNativeTypeDeclaration *native = source_hash_native(ctx, object);
    if (!native || !source_native_hash_declaration(ctx, native, &declaration)) return false;

    SourceValue *operands = info.count ? source_alloc(ctx, (size_t)info.count * 2, sizeof(*operands)) : NULL;
    XrXirTypedCollectionEntry *entries = info.count ? source_alloc(ctx, info.count, sizeof(*entries)) : NULL;
    XrXirMapLiteralOrigin *origins = info.count ? source_alloc(ctx, info.count, sizeof(*origins)) : NULL;
    if (info.count && (!operands || !entries || !origins)) return false;

    uint32_t count = 0;
    XrXirSourceRange location = source_query_range(ctx, site, NULL);
    for (uint32_t index = 0; index < info.count; ++index) {
        XrXirTypedNominalField field;
        if (!source_request_poll(ctx, site) || !source_hir_nominal_field(ctx, site, shape, index, &field))
            return false;
        XirJsonFieldAccess access = xir_json_encoding_field(info.flags, field.flags);
        if (access == XIR_JSON_FIELD_OMIT) continue;
        if (access == XIR_JSON_FIELD_DENY)
            return source_fail(ctx, site, XR_XIR_BAD_TYPE, "JSON encoding requires an accessible field");
        XrXirConstantKey key = {.kind=XR_XIR_KEY_STRING,.string=field.name};
        XrXirConstantKey owned;
        SourceValue *entry = &operands[2 * count];
        if (!source_collection_key_copy(ctx, key, &owned) ||
            !source_string_literal(ctx, site, owned.string.bytes, owned.string.length, &entry[0]) ||
            !source_hir_nominal_get(ctx, site, input, index, 0, &entry[1])) return false;
        if (!source_json_encode_payload(ctx, site, budget - 1, &entry[1])) return false;
        entries[count] = (XrXirTypedCollectionEntry){.key=XR_XIR_STRING,.value=XR_XIR_JSON_VALUE,.constant=owned};
        origins[count++] = (XrXirMapLiteralOrigin){0,(uint32_t)location.line,(uint32_t)location.column};
    }

    const char *path = ctx->graph->specs[ctx->module].source_path;
    size_t length = path ? source_text_size(ctx, path) : 0;
    if (length > UINT32_MAX) return source_fail(ctx, site, XR_XIR_BUDGET, "Map source path exceeds format limit");
    uint32_t ordinal;
    XrXirMapLiteral provenance = {{path,(uint32_t)length},origins,count,ctx->module};
    XrXirTypedCollectionInput literal = {.kind=XR_XIR_TYPED_COLLECTION_MAP,.expected=object,.has_expected=true,
        .entries=entries,.count=count};
    return source_map_literal_append(ctx, site, &provenance, &ordinal) &&
        source_collection_construct(ctx, site, &literal, object, operands, 2 * count, ordinal, result);
}

static bool source_json_encode_union(SourceContext *ctx, SourceNode *site, SourceValue input,
    unsigned budget, SourceValue *output) {
    const XrXirTypeNode *shape = xr_xir_type_node(&ctx->types, input.type);
    uint32_t count = shape->parameter_count;
    if (count > XIR_JSON_UNION_MEMBER_LIMIT || !xr_xir_data_union_shape(&ctx->types, input.type))
        return source_fail(ctx, site, XR_XIR_BAD_TYPE, "JSON encoding requires a bounded data union");
    SourceValue *arms = source_alloc(ctx, (size_t)count * 2, sizeof(*arms));
    uint32_t *jumps = source_alloc(ctx, count, sizeof(*jumps));
    if (!arms || !jumps) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    for (uint32_t i = 0; i < count; ++i) {
        if (!source_request_poll(ctx, site)) return false;
        XrXirType member = xr_xir_type_node(&ctx->types, input.type)->parameters[i].type;
        uint32_t branch = UINT32_MAX;
        if (i + 1 < count) {
            SourceValue matches;
            if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_DATA_UNION_IS,.type=XR_XIR_BOOL,
                    .args={input.id},.immediate=member}, &matches)) return false;
            branch = body->count;
            if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
                    .args={matches.id},.targets={body->block_count,0}}, NULL) || !begin_block(ctx)) return false;
        }
        SourceValue payload;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_DATA_UNION_GET,.type=member,
                .args={input.id}}, &payload) || !source_json_encode_payload(ctx, site, budget - 1, &payload)) return false;
        arms[2 * i] = (SourceValue){.type=XR_XIR_UNIT,.id=body->current_block.identity};
        arms[2 * i + 1] = payload;
        jumps[i] = body->count;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL)) return false;
        if (branch != UINT32_MAX) {
            body->recipes[branch].instruction.targets[1] = body->block_count;
            if (!begin_block(ctx)) return false;
        }
    }
    uint32_t join = body->block_count;
    if (!begin_block(ctx)) return false;
    for (uint32_t i = 0; i < count; ++i) body->recipes[jumps[i]].instruction.targets[0] = join;
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_PHI,.type=XR_XIR_JSON_VALUE}, arms, count * 2, output);
}

static bool source_json_encode_payload(SourceContext *ctx, SourceNode *site, unsigned budget, SourceValue *input) {
    if (!budget)
        return source_fail(ctx, site, XR_XIR_BUDGET, "JSON encoding schema depth exhausted");
    if (xr_xir_type_is_nullable(&ctx->types, input->type))
        return source_json_encode_optional(ctx, site, *input, budget, input);
    if (source_json_plain_enum(&ctx->types, input->type))
        return source_enum_text(ctx, site, *input, SOURCE_ENUM_JSON_NAME, input) &&
            source_json_carrier(ctx, site, input);
    const XrXirTypeNode *shape = xr_xir_type_node(&ctx->types, input->type);
    if (shape && shape->kind == XR_XIR_TYPE_DATA_UNION)
        return source_json_encode_union(ctx, site, *input, budget, input);
    XrXirType map_element = xr_xir_json_scalar_map_element(&ctx->types, input->type);
    if (map_element == XR_XIR_UNIT) map_element = xir_json_record_map_element(&ctx->types, input->type);
    if (map_element != XR_XIR_UNIT)
        return source_json_encode_map(ctx, site, *input, map_element, budget, input) &&
            source_json_carrier(ctx, site, input);
    if ((xr_xir_type_is_struct(&ctx->types, input->type) || xr_xir_type_is_class(&ctx->types, input->type)) &&
        !source_json_encode_record(ctx, site, *input, budget, input)) return false;
    if (xr_xir_type_is_array(&ctx->types, input->type) &&
        xr_xir_array_element(&ctx->types, input->type) != XR_XIR_JSON_VALUE &&
        !source_json_encode_array(ctx, site, *input, budget, input)) return false;
    if (xr_xir_typed_tuple_kind(&ctx->types, input->type) == XR_XIR_TYPED_TUPLE_ORDERED &&
        !source_json_encode_tuple(ctx, site, *input, budget, input)) return false;
    return source_json_carrier(ctx, site, input);
}

static bool source_json_encoding_operand(SourceContext *ctx, SourceNode *site, SourceValue *input) {
    return source_json_encode_payload(ctx, site, XIR_JSON_ENCODING_DEPTH, input);
}
