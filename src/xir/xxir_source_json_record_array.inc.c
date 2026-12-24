/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Stage every typed record in the document before running its defaults. */
typedef struct SourceJsonStageLayout {
    XrXirCallableParameter *fields;
    uint32_t count, capacity;
    const SourceJsonClassSchema *classes;
} SourceJsonStageLayout;

static bool source_json_stage_type(SourceContext *ctx, SourceJsonStageLayout *layout, XrXirType type) {
    XrXirCallableParameter *fields = source_query_append(ctx, layout->fields, &layout->count, &layout->capacity, sizeof(*fields));
    if (!fields) return false;
    layout->fields = fields;
    fields[layout->count - 1] = (XrXirCallableParameter){.type=type};
    return true;
}

static bool source_json_stage_layout(SourceContext *ctx, SourceNode *node, XrXirType type, unsigned depth,
    bool lifted, bool has_default, SourceJsonStageLayout *layout) {
    if (!depth) return source_fail(ctx, node, XR_XIR_BUDGET, "JSON record array schema depth exhausted");
    bool nullable = xr_xir_type_is_nullable(&ctx->types, type);
    if (nullable) {
        type = xr_xir_nullable_element(&ctx->types, type);
        if (!source_json_stage_type(ctx, layout, XR_XIR_BOOL) ||
            (has_default && !source_json_stage_type(ctx, layout, XR_XIR_BOOL))) return false;
    } else if (has_default) {
        if (!source_json_stage_type(ctx, layout, XR_XIR_BOOL)) return false;
    }
    lifted |= nullable || has_default;

    XrXirTypedNominalShape shape = {0};
    XrXirTypedNominalInfo info = {0};
    if (!source_hir_nominal_shape(ctx, node, type, &shape, &info)) return false;
    XrXirTypedNominalDefaults defaults = source_hir_nominal_defaults(ctx, info.declaration);
    if (defaults.count != info.count || (info.count && !defaults.fields))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record array lost its field defaults");
    for (uint32_t field = 0; field < info.count; ++field) {
        XrXirTypedNominalField member;
        if (!source_request_poll(ctx, node) || !source_hir_nominal_field(ctx, node, shape, field, &member)) return false;
        XrXirType field_type = member.type;
        XrXirType payload = xr_xir_type_is_nullable(&ctx->types, field_type) ?
            xr_xir_nullable_element(&ctx->types, field_type) : field_type;
        bool defaulted = defaults.fields[field] != 0;
        if (xr_xir_type_is_struct(&ctx->types, payload) || source_json_find_class(layout->classes, payload)) {
            if (!source_json_stage_layout(ctx, node, field_type, depth - 1, lifted, defaulted, layout))
                return false;
        } else {
            bool wrap = defaulted || (lifted && field_type == payload);
            if ((wrap && !source_nullable_type(ctx, field_type, &field_type)) ||
                !source_json_stage_type(ctx, layout, field_type)) return false;
        }
    }
    return true;
}

typedef struct SourceJsonStageTransfer {
    const SourceJsonStageLayout *layout;
    SourceValue *fields, tuple;
    uint32_t next;
} SourceJsonStageTransfer;

static bool source_json_stage_transfer_field(SourceContext *ctx, SourceNode *node, SourceJsonStageTransfer *stage,
    SourceValue *field) {
    if (stage->next >= stage->layout->count || stage->layout->fields[stage->next].type != field->type)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record array staged field diverged from its layout");
    uint32_t index = stage->next++;
    if (stage->tuple.type) return source_tuple_projection(ctx, node, stage->tuple, index, field);
    stage->fields[index] = *field;
    return true;
}

static bool source_json_stage_transfer(SourceContext *ctx, SourceNode *node, SourceJsonStageTransfer *stage,
    SourceJsonPendingRecord *record) {
    if ((record->nullable && !source_json_stage_transfer_field(ctx, node, stage, &record->is_null)) ||
        (record->missing.type == XR_XIR_BOOL && !source_json_stage_transfer_field(ctx, node, stage, &record->missing)))
        return false;
    for (uint32_t field = 0; field < record->count; ++field) {
        if (!source_request_poll(ctx, node)) return false;
        if (record->children[field]) {
            if (!source_json_stage_transfer(ctx, node, stage, record->children[field])) return false;
        } else if (!source_json_stage_transfer_field(ctx, node, stage, &record->fields[field])) return false;
    }
    return true;
}

static bool source_json_record_array_storage(SourceContext *ctx, SourceNode *node, XrXirType array,
    SourceValue *store, SourceValue *place) {
    XrXirTypedCollectionInput literal = {.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=array,.has_expected=true};
    XrXirType cell;
    SourceValue seed;
    return source_cell_type(ctx, array, &cell) &&
        source_collection_construct(ctx, node, &literal, array, NULL, 0, 0, &seed) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_NEW,.type=cell,.args={seed.id}}, store) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_PLACE,.type=array,.args={store->id}}, place);
}

typedef struct SourceJsonArrayStage {
    SourceJsonStageLayout layout;
    SourceCounter prepare;
    XrXirType tuple, staged_array;
    SourceValue zero, length, store, place;
    bool empty;
} SourceJsonArrayStage;

static bool source_json_array_stage_open(SourceContext *ctx, SourceNode *node, SourceJsonArrayStage *stage,
    XrXirType element, SourceValue input, unsigned depth) {
    if (!source_json_stage_layout(ctx, node, element, depth, false, false, &stage->layout)) return false;
    stage->empty = !stage->layout.count;
    return (!stage->empty || source_json_stage_type(ctx, &stage->layout, XR_XIR_I64)) &&
        source_hir_tuple_type(ctx, stage->layout.fields, stage->layout.count, &stage->tuple) &&
        source_array_element_type(ctx, stage->tuple, &stage->staged_array) &&
        source_json_record_array_storage(ctx, node, stage->staged_array, &stage->store, &stage->place) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &stage->zero) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,
            .args={input.id}}, &stage->length) &&
        source_counter_open(ctx, stage->zero, stage->length, false, &stage->prepare);
}

static bool source_json_record_map_storage(SourceContext *ctx, XrXirType map, SourceValue *store, SourceValue *place) {
    const XrNativeTypeDeclaration *native = source_hash_native(ctx, map);
    uint32_t declaration;
    XrXirType cell;
    SourceValue seed;
    return native && source_native_hash_declaration(ctx, native, &declaration) && source_cell_type(ctx, map, &cell) &&
        source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_MAP_NEW,.type=map}, NULL, 0, &seed) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_NEW,.type=cell,.args={seed.id}}, store) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_PLACE,.type=map,.args={store->id}}, place);
}

static bool source_json_record_stage_capture(SourceContext *ctx, SourceNode *node, SourceJsonArrayStage *stage,
    SourceJsonPendingRecord *pending, SourceValue *staged) {
    if (!pending) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record collection lost its validated row");
    SourceJsonStageTransfer transfer = {.layout=&stage->layout,
        .fields=source_alloc(ctx, stage->layout.count, sizeof(SourceValue))};
    if (!transfer.fields || !source_json_stage_transfer(ctx, node, &transfer, pending)) return false;
    if (stage->empty) transfer.fields[transfer.next++] = stage->zero;
    if (transfer.next != stage->layout.count)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record array stage lost a field");
    SourceValue row;
    if (!source_tuple_construct(ctx, node, stage->tuple, transfer.fields, stage->layout.count, NULL, &row) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_PUSH,.type=XR_XIR_UNIT,
            .args={stage->place.id,row.id}}, NULL) ||
        !source_counter_close(ctx, &stage->prepare)) return false;

    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_PLACE_READ,.type=stage->staged_array,
        .args={stage->store.id}}, staged);
}

static bool source_json_record_stage_commit(SourceContext *ctx, SourceNode *node, const SourceJsonStageLayout *layout,
    XrXirType collection, SourceValue entries, SourceValue staged, SourceValue zero, SourceValue length,
    SourceJsonPendingRecord *pending, SourceValue *value) {
    SourceValue output, destination, record, row;
    SourceCounter publish;
    XrXirType tuple = xr_xir_array_element(&ctx->types, staged.type);
    if (!(entries.type ? source_json_record_map_storage(ctx, collection, &output, &destination) :
            source_json_record_array_storage(ctx, node, collection, &output, &destination)) ||
        !source_counter_open(ctx, zero, length, false, &publish) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=tuple,
            .args={staged.id,publish.index.id}}, &row)) return false;
    SourceJsonStageTransfer transfer = {.layout=layout,.tuple=row};
    if (!source_json_stage_transfer(ctx, node, &transfer, pending) ||
        !source_json_finish_record(ctx, node, pending, &record)) return false;
    if (entries.type) {
        SourceValue indexed;
        XrXirType item = xr_xir_array_element(&ctx->types, entries.type);
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=item,
                .args={entries.id,publish.index.id}}, &indexed)) return false;
        SourceValue key = indexed;
        if (item != XR_XIR_STRING && !source_tuple_projection(ctx, node, indexed, 0, &key)) return false;
        const SourceValue entry[] = {destination, key, record};
        if (!source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_MAP_SET,.type=XR_XIR_UNIT}, entry, 3, NULL))
            return false;
    } else if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_PUSH,.type=XR_XIR_UNIT,
            .args={destination.id,record.id}}, NULL)) return false;
    return source_counter_close(ctx, &publish) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_PLACE_READ,.type=collection,.args={output.id}}, value);
}

static bool source_json_record_stage_publish(SourceContext *ctx, SourceNode *node, SourceJsonArrayStage *stage,
    XrXirType collection, SourceValue entries, SourceJsonPendingRecord *pending, SourceValue *value) {
    SourceValue staged;
    return source_json_record_stage_capture(ctx, node, stage, pending, &staged) &&
        source_json_record_stage_commit(ctx, node, &stage->layout, collection, entries, staged,
            stage->zero, stage->length, pending, value);
}

/* Keep only validated rows (plus ordered entries for a Map) until the
 * outer record has validated all of its siblings. */
typedef struct SourceJsonPendingCollection {
    SourceJsonStageLayout layout;
    SourceJsonPendingRecord *row;
} SourceJsonPendingCollection;

static bool source_json_stage_pending_collection(SourceContext *ctx, SourceNode *node, SourceJsonArrayStage *stage,
    XrXirType collection, SourceValue entries, SourceJsonPendingRecord *row, SourceJsonPendingRecord **out) {
    SourceJsonPendingRecord *record = source_alloc(ctx, 1, sizeof(*record));
    SourceJsonPendingCollection *plan = source_alloc(ctx, 1, sizeof(*plan));
    uint32_t count = entries.type ? 2 : 1;
    SourceValue *fields = source_alloc(ctx, count, sizeof(*fields));
    if (!record || !plan || !fields || !source_json_record_stage_capture(ctx, node, stage, row, &fields[0]))
        return false;
    if (entries.type) fields[1] = entries;
    *plan = (SourceJsonPendingCollection){.layout=stage->layout,.row=row};
    *record = (SourceJsonPendingRecord){.type=collection,.count=count,.fields=fields,.collection=plan};
    *out = record;
    return true;
}

static bool source_json_finish_pending_collection(SourceContext *ctx, SourceNode *node,
    const SourceJsonPendingRecord *record, SourceValue *value) {
    SourceValue zero, length, staged = record->fields[0];
    SourceValue entries = record->count == 2 ? record->fields[1] : (SourceValue){0};
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,
            .args={entries.type ? entries.id : staged.id}}, &length) &&
        source_json_record_stage_commit(ctx, node, &record->collection->layout, record->type, entries, staged,
            zero, length, record->collection->row, value);
}

static const SourceName *source_json_array_reader(SourceContext *ctx, const char *name, XrXirType output,
    XrXirType error, XrXirType input) {
    const SourceName *scanner = ctx->module + 1 == ctx->json_parse_module ?
        find_name(ctx, ctx->names[ctx->module], name) : source_json_declaration(ctx, ctx->json_parse_module, name);
    if (scanner && scanner->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, scanner)) {
        const XrXirFunction *reader = &ctx->functions[scanner->index];
        const XrXirFunctionIdentity *identity = &ctx->identities[scanner->index];
        if (identity->module + 1 == ctx->json_parse_module && !identity->nominal_owner && !identity->native_callable &&
            !identity->capture_owner && !identity->promises &&
            !ctx->generics[scanner->index].parameter_count && reader->parameter_count == 1 && reader->parameters &&
            reader->parameters[0] == input && reader->result == output && !reader->consume_parameter_count &&
            !reader->escaping_parameter_count && reader->error_type == error)
            return scanner;
    }
    return NULL;
}

static const SourceName *source_json_array_document_reader(SourceContext *ctx, const char *name,
    XrXirType output, XrXirType error) {
    return source_json_array_reader(ctx, name, output, error, XR_XIR_STRING);
}

static const SourceName *source_json_record_array_scanner(SourceContext *ctx, SourceNode *node, XrXirType strings) {
    const SourceName *scanner = source_json_array_document_reader(ctx, "jsonParseRecordArrayTokens", strings,
        ctx->functions[ctx->json_parse.caller].error_type);
    if (!scanner) source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.parse requires its exported record array scanner");
    return scanner;
}

static bool source_json_parse_nested_rows(SourceContext *ctx, SourceNode *node, SourceValue input, XrXirType type,
    const SourceJsonNestedArrayReader *reader, XrXirTypedBodySignature bound, unsigned depth, SourceValue *value) {
    if (!depth) return source_fail(ctx, node, XR_XIR_BUDGET, "JSON array parsing schema depth exhausted");
    XrXirType element = xr_xir_array_element(&ctx->types, type);
    SourceValue indexed_arguments[] = {reader->bytes, reader->index, input};
    SourceValue *arguments = reader->indexed ? indexed_arguments : &input;
    uint32_t argument_count = reader->indexed ? 3u : 1u;
    if (type == reader->leaf ||
        (element == reader->leaf && !xr_xir_type_is_nullable(&ctx->types, reader->leaf)))
        return source_json_record_call(ctx, node, reader->scalar, arguments, argument_count, value, NULL);

    SourceValue tokens, store, place, zero, length, token, row;
    SourceCounter counter;
    XrXirTypedBodySignature expansion = {0};
    if (!source_json_record_call(ctx, node, reader->scanner, arguments, argument_count, &tokens, &expansion))
        return false;
    if (bound.owner) {
        XrXirStatus status = xr_xir_typed_body_json_record_arguments(ctx->typed_body, bound, expansion, type, ctx->request);
        if (status != XR_XIR_OK)
            return source_fail(ctx, node, status, "JSON nested array scanner lost its bound text");
    }
    return source_json_record_array_storage(ctx, node, type, &store, &place) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,
            .args={tokens.id}}, &length) &&
        source_counter_open(ctx, zero, length, false, &counter) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=input.type,
            .args={tokens.id,counter.index.id}}, &token) &&
        source_json_parse_nested_rows(ctx, node, token, element, reader, (XrXirTypedBodySignature){0}, depth - 1, &row) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_PUSH,.type=XR_XIR_UNIT,
            .args={place.id,row.id}}, NULL) &&
        source_counter_close(ctx, &counter) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_PLACE_READ,.type=type,.args={store.id}}, value);
}

static bool source_json_parse_scalar_map_array(SourceContext *ctx, SourceNode *node, const SourceDirectArguments *call,
    XrXirType map, SourceValue *output) {
    XrXirType bytes_type, index_type;
    if (!source_array_element_type(ctx, XR_XIR_U8, &bytes_type) ||
        !source_array_element_type(ctx, XR_XIR_I64, &index_type) || !source_native_array_declaration(ctx)) return false;
    XrXirType error = ctx->functions[ctx->json_parse.caller].error_type;
    const SourceName *scanner = source_json_array_reader(ctx, "jsonParseScalarMapArrayIndex", index_type, error, bytes_type);
    const SourceName *ordinals = source_json_array_reader(ctx, "jsonScalarMapArrayRows", index_type, XR_XIR_NEVER, index_type);
    const char *name = xir_json_indexed_scalar_map_reader_name(&ctx->types, map);
    const SourceName *reader = name ? find_name(ctx, ctx->names[ctx->module], name) : NULL;
    if (!scanner || !ordinals || !reader || reader->kind != SOURCE_FUNCTION || !source_declaration_exported(ctx, reader))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON array requires its exported indexed Map readers");
    uint32_t id = reader->index;
    const XrXirFunction *declaration = &ctx->functions[id];
    const XrXirFunctionIdentity *identity = &ctx->identities[id];
    if (identity->module + 1 != ctx->json_parse_module || identity->nominal_owner || identity->native_callable ||
        identity->capture_owner || identity->promises || ctx->generics[id].parameter_count ||
        declaration->parameter_count != 3 || !declaration->parameters || declaration->parameters[0] != bytes_type ||
        declaration->parameters[1] != index_type || declaration->parameters[2] != XR_XIR_I64 ||
        declaration->consume_parameter_count || declaration->escaping_parameter_count ||
        declaration->result != map || declaration->error_type != error)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON array Map reader has an invalid signature");

    SourceValue rows, store, place, zero, length, row;
    SourceValue arguments[3];
    SourceCounter counter;
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_STRING_COPY_BYTES,.type=bytes_type,
            .args={call->values[0].id}}, &arguments[0]) &&
        source_json_record_call(ctx, node, scanner->index, arguments, 1, &arguments[1], NULL) &&
        source_json_record_call(ctx, node, ordinals->index, arguments + 1, 1, &rows, NULL) &&
        source_json_record_array_storage(ctx, node, call->result, &store, &place) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,.args={rows.id}}, &length) &&
        source_counter_open(ctx, zero, length, false, &counter) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=XR_XIR_I64,.args={rows.id,counter.index.id}},
            &arguments[2]) &&
        source_json_record_call(ctx, node, id, arguments, 3, &row, NULL) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_PUSH,.type=XR_XIR_UNIT,.args={place.id,row.id}}, NULL) &&
        source_counter_close(ctx, &counter) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_PLACE_READ,.type=call->result,.args={store.id}}, output);
}

static bool source_json_parse_nested_array(SourceContext *ctx, SourceNode *node, const SourceDirectArguments *call,
    SourceValue *value) {
    if (call->count != 2 || !call->values)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON nested array reader lost its arguments");
    XrXirType map = xir_json_scalar_map_array_element(&ctx->types, call->result);
    if (map) return source_json_parse_scalar_map_array(ctx, node, call, map, value);
    XrXirType strings;
    if (!source_array_element_type(ctx, XR_XIR_STRING, &strings) || !source_native_array_declaration(ctx)) return false;
    const SourceName *scanner = source_json_record_array_scanner(ctx, node, strings);
    if (!scanner) return false;
    XrXirType leaf = xir_json_scalar_tree_leaf(&ctx->types, call->result);
    if (leaf == XR_XIR_UNIT)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON nested array reader requires an exact scalar leaf");
    XrXirType reader_result = leaf;
    if (!xr_xir_type_is_nullable(&ctx->types, leaf) &&
        !source_array_element_type(ctx, leaf, &reader_result)) return false;
    uint32_t scalar_reader;
    XrXirStatus status = xir_json_codec_select_reader(&ctx->types, &ctx->json_parse, reader_result, &scalar_reader);
    if (status != XR_XIR_OK)
        return source_fail(ctx, node, status, "JSON array lost its exact scalar reader");
    const SourceJsonNestedArrayReader reader = {.scanner=scanner->index,.scalar=scalar_reader,.leaf=leaf};
    return source_json_parse_nested_rows(ctx, node, call->values[0], call->result, &reader,
        call->signature, 128, value);
}

static bool source_json_parse_optional_collection(SourceContext *ctx, SourceNode *node, const SourceDirectArguments *call,
    XrXirType payload, XrXirType record_map, const SourceJsonClassSchema *classes, SourceValue *value) {
    const SourceName *probe = source_json_array_document_reader(ctx, "jsonIsNullDocument", XR_XIR_BOOL, XR_XIR_NEVER);
    if (!probe || call->count != 2 || !call->values)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON nullable collection requires its exact null document probe");
    SourceValue is_null, absent, decoded, present;
    if (!source_json_record_call(ctx, node, probe->index, call->values, 1, &is_null, NULL) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=call->result}, &absent)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t omitted = body->current_block.identity;
    SourceGuard guard;
    SourceDirectArguments inner = {.values=call->values,.count=call->count,.result=payload,.signature=call->signature};
    if (!source_guard_open(ctx, is_null, true, &guard)) return false;
    XrXirType row = record_map ? record_map : xir_json_lexical_record_array_element(&ctx->types, payload);
    bool parsed = row ? source_json_parse_record_collection(ctx, node, &inner, row, record_map != XR_XIR_UNIT, classes, &decoded) :
        source_json_parse_nested_array(ctx, node, &inner, &decoded);
    if (!parsed || !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=call->result,.args={decoded.id}},
        &present)) return false;
    uint32_t supplied = body->current_block.identity;
    return source_guard_close(ctx, &guard) && source_json_decode_phi(ctx, omitted, absent, supplied, present, value);
}

static bool source_json_prepare_record_collection(SourceContext *ctx, SourceNode *node, const SourceDirectArguments *call,
    XrXirType element, bool map, unsigned depth, SourceJsonArrayStage *stage, SourceValue *scanned,
    SourceJsonPendingRecord **pending) {
    if (call->count != 2 || !call->values)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record array reader lost its arguments");
    XrXirType strings, flags;
    if (!source_array_element_type(ctx, XR_XIR_STRING, &strings) ||
        !source_array_element_type(ctx, XR_XIR_I64, &flags) || !source_native_array_declaration(ctx)) return false;

    XrXirType scan_item = XR_XIR_STRING, scan_result = strings;
    const XrXirCallableParameter pair_fields[] = {{.type=XR_XIR_STRING}, {.type=XR_XIR_STRING}};
    if (map && (!source_hir_tuple_type(ctx, pair_fields, 2, &scan_item) ||
        !source_array_element_type(ctx, scan_item, &scan_result))) return false;
    const char *scanner_name = map ? "jsonParseRecordMapTokens" : "jsonParseRecordArrayTokens";
    const SourceName *scanner = source_json_array_document_reader(ctx, scanner_name, scan_result,
        ctx->functions[ctx->json_parse.caller].error_type);
    if (!scanner) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.parse requires its exported collection scanner");
    const SourceName *reader = source_json_record_reader(ctx, node, strings, flags, call->values[1].type);
    if (!reader) return false;
    SourceValue item, token, row;
    XrXirTypedBodySignature collection_signature = {0};
    if (!source_json_record_call(ctx, node, scanner->index, call->values, 1, scanned, &collection_signature) ||
        !source_json_array_stage_open(ctx, node, stage, element, *scanned, depth) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=scan_item,
            .args={scanned->id,stage->prepare.index.id}}, &item)) return false;
    token = item;
    if (map && !source_tuple_projection(ctx, node, item, 1, &token)) return false;

    const SourceJsonRecordDecoder decoder = {.strings=strings,.flags=flags,.scanner=reader->index,
        .unknown=call->values[1],.classes=stage->layout.classes,.defer_structs=true,.nested_arrays=true};
    const SourceJsonRecordInput input = {.type=element,.token=token,.depth=depth,.bound=call->signature,
        .deferred=pending,.collection_scanner=collection_signature};
    return source_json_parse_record_value(ctx, node, &decoder, &input, &row);
}

static bool source_json_parse_record_collection(SourceContext *ctx, SourceNode *node, const SourceDirectArguments *call,
    XrXirType element, bool map, const SourceJsonClassSchema *classes, SourceValue *value) {
    SourceJsonArrayStage stage = {.layout={.classes=classes}};
    SourceValue scanned;
    SourceJsonPendingRecord *pending = NULL;
    return source_json_prepare_record_collection(ctx, node, call, element, map, 128, &stage, &scanned, &pending) &&
        source_json_record_stage_publish(ctx, node, &stage, call->result, map ? scanned : (SourceValue){0}, pending, value);
}

static bool source_json_parse_pending_collection(SourceContext *ctx, SourceNode *node,
    const SourceJsonRecordDecoder *decoder, const SourceJsonFieldDecoder *field, SourceValue token,
    unsigned depth, SourceJsonPendingRecord **pending) {
    if (!pending) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record collection field lost its deferred result");
    SourceValue formals[] = {token, decoder->unknown}, scanned;
    const SourceDirectArguments call = {.values=formals,.count=2,.result=field->payload};
    bool map = !xr_xir_type_is_array(&ctx->types, field->payload);
    SourceJsonArrayStage stage = {.layout={.classes=decoder->classes}};
    SourceJsonPendingRecord *row = NULL;
    return source_json_prepare_record_collection(ctx, node, &call, field->record_element, map, depth, &stage, &scanned, &row) &&
        source_json_stage_pending_collection(ctx, node, &stage, field->payload,
            map ? scanned : (SourceValue){0}, row, pending);
}

static bool source_json_parse_pending_indexed_collection(SourceContext *ctx, SourceNode *node,
    const SourceJsonRecordDecoder *decoder, const SourceJsonFieldDecoder *field, SourceValue token,
    unsigned depth, SourceJsonPendingRecord **pending) {
    bool map = !xr_xir_type_is_array(&ctx->types, field->payload);
    uint32_t scanner = field->reader;
    if (!pending || scanner == UINT32_MAX)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON indexed collection field lost its staging plan");
    SourceValue args[] = {decoder->bytes, decoder->index, token};
    SourceJsonArrayStage stage = {.layout={.classes=decoder->classes}};
    SourceValue entries, entry, offset, row;
    SourceJsonPendingRecord *prepared = NULL;
    if (!source_json_record_call(ctx, node, scanner, args, 3, &entries, NULL) ||
        !source_json_array_stage_open(ctx, node, &stage, field->record_element, entries, depth) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,
            .type=xr_xir_array_element(&ctx->types, entries.type),.args={entries.id,stage.prepare.index.id}}, &entry)) return false;
    offset = entry;
    if (map && !source_tuple_projection(ctx, node, entry, 1, &offset)) return false;
    const SourceJsonRecordInput input = {.type=field->record_element,.token=offset,.depth=depth,.deferred=&prepared};
    return source_json_parse_record_value(ctx, node, decoder, &input, &row) &&
        source_json_stage_pending_collection(ctx, node, &stage, field->payload,
            map ? entries : (SourceValue){0}, prepared, pending);
}
