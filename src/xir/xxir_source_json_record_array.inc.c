/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Stage every typed record in the document before running its defaults. */
typedef struct SourceJsonStageLayout {
    XrXirCallableParameter *fields;
    uint32_t count, capacity;
} SourceJsonStageLayout;

static bool source_json_stage_type(SourceContext *ctx, SourceJsonStageLayout *layout, XrXirType type) {
    XrXirCallableParameter *fields = source_query_append(ctx, layout->fields, &layout->count, &layout->capacity, sizeof(*fields));
    if (!fields) return false;
    layout->fields = fields;
    fields[layout->count - 1] = (XrXirCallableParameter){.type=type};
    return true;
}

static bool source_json_stage_layout(SourceContext *ctx, AstNode *node, XrXirType type, unsigned depth,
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

    XrHirNominalShape shape = {0};
    XrHirNominalInfo info = {0};
    if (!source_hir_nominal_shape(ctx, node, type, &shape, &info)) return false;
    XrHirNominalDefaults defaults = source_hir_nominal_defaults(ctx, info.declaration);
    if (defaults.count != info.count || (info.count && !defaults.fields))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record array lost its field defaults");
    for (uint32_t field = 0; field < info.count; ++field) {
        XrHirNominalField member;
        if (!source_request_poll(ctx, node) || !source_hir_nominal_field(ctx, node, shape, field, &member)) return false;
        XrXirType field_type = member.type;
        XrXirType payload = xr_xir_type_is_nullable(&ctx->types, field_type) ?
            xr_xir_nullable_element(&ctx->types, field_type) : field_type;
        bool defaulted = defaults.fields[field] != 0;
        if (xr_xir_type_is_struct(&ctx->types, payload)) {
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

static bool source_json_stage_transfer_field(SourceContext *ctx, AstNode *node, SourceJsonStageTransfer *stage,
    SourceValue *field) {
    if (stage->next >= stage->layout->count || stage->layout->fields[stage->next].type != field->type)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record array staged field diverged from its layout");
    uint32_t index = stage->next++;
    if (stage->tuple.type) return source_tuple_projection(ctx, node, stage->tuple, index, field);
    stage->fields[index] = *field;
    return true;
}

static bool source_json_stage_transfer(SourceContext *ctx, AstNode *node, SourceJsonStageTransfer *stage,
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

static bool source_json_record_array_storage(SourceContext *ctx, AstNode *node, XrXirType array,
    SourceValue *store, SourceValue *place) {
    XrHirCollectionInput literal = {.kind=XR_HIR_COLLECTION_ARRAY,.expected=array,.has_expected=true};
    XrXirType cell;
    SourceValue seed;
    return source_cell_type(ctx, array, &cell) &&
        source_collection_construct(ctx, node, &literal, array, NULL, 0, 0, &seed) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_NEW,.type=cell,.args={seed.id}}, store) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_PLACE,.type=array,.args={store->id}}, place);
}

static const SourceName *source_json_record_array_scanner(SourceContext *ctx, AstNode *node, XrXirType strings) {
    const SourceName *scanner = source_json_declaration(ctx, ctx->json_parse_module, "jsonParseRecordArrayTokens");
    if (scanner && scanner->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, scanner)) {
        const XrXirFunction *reader = &ctx->functions[scanner->index];
        const XrXirFunctionIdentity *identity = &ctx->identities[scanner->index];
        if (identity->module + 1 == ctx->json_parse_module && !identity->nominal_owner && !identity->native_callable &&
            !identity->capture_owner && !identity->cleanup_owner && !identity->promises &&
            !ctx->generics[scanner->index].parameter_count && reader->parameter_count == 1 && reader->parameters &&
            reader->parameters[0] == XR_XIR_STRING && reader->result == strings && !reader->consume_parameter_count &&
            !reader->escaping_parameter_count && reader->error_type == ctx->functions[ctx->json_parse.caller].error_type)
            return scanner;
    }
    source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.parse requires its exported record array scanner");
    return NULL;
}

static bool source_json_parse_record_array(SourceContext *ctx, AstNode *node, const SourceDirectArguments *call,
    XrXirType element, SourceValue *value) {
    enum { max_depth = 128 };
    if (call->count != 2 || !call->values)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record array reader lost its arguments");
    XrXirType strings, flags, tuple, staged_array;
    SourceJsonStageLayout layout = {0};
    if (!source_array_element_type(ctx, XR_XIR_STRING, &strings) ||
        !source_array_element_type(ctx, XR_XIR_I64, &flags) || !source_native_array_declaration(ctx) ||
        !source_json_stage_layout(ctx, node, element, max_depth, false, false, &layout)) return false;
    bool empty = !layout.count;
    if ((empty && !source_json_stage_type(ctx, &layout, XR_XIR_I64)) ||
        !source_hir_tuple_type(ctx, layout.fields, layout.count, &tuple) ||
        !source_array_element_type(ctx, tuple, &staged_array)) return false;

    const SourceName *scanner = source_json_record_array_scanner(ctx, node, strings);
    const SourceName *reader = source_json_record_reader(ctx, node, strings, flags, call->values[1].type);
    if (!scanner || !reader) return false;
    SourceValue tokens, zero, length, store, place;
    XrHirBodySignature array_signature = {0};
    SourceCounter prepare;
    if (!source_json_record_call(ctx, node, scanner->index, call->values, 1, &tokens, &array_signature) ||
        !source_json_record_array_storage(ctx, node, staged_array, &store, &place) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,.args={tokens.id}}, &length) ||
        !source_counter_open(ctx, zero, length, false, &prepare)) return false;

    SourceValue token, row;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=XR_XIR_STRING,
            .args={tokens.id,prepare.index.id}}, &token)) return false;
    SourceJsonPendingRecord *pending = NULL;
    const SourceJsonRecordDecoder decoder = {.strings=strings,.flags=flags,.scanner=reader->index,
        .unknown=call->values[1],.defer_structs=true};
    const SourceJsonRecordInput input = {.type=element,.token=token,.depth=max_depth,.bound=call->signature,
        .deferred=&pending,.array_scanner=array_signature};
    SourceJsonStageTransfer transfer = {.layout=&layout,.fields=source_alloc(ctx, layout.count, sizeof(SourceValue))};
    if (!transfer.fields || !source_json_parse_record_value(ctx, node, &decoder, &input, &row) ||
        !source_json_stage_transfer(ctx, node, &transfer, pending)) return false;
    if (empty) transfer.fields[transfer.next++] = zero;
    if (transfer.next != layout.count)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record array stage lost a field");
    if (!source_tuple_construct(ctx, node, tuple, transfer.fields, layout.count, NULL, &row) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_PUSH,.type=XR_XIR_UNIT,.args={place.id,row.id}}, NULL) ||
        !source_counter_close(ctx, &prepare)) return false;

    SourceValue staged, output, destination, record;
    SourceCounter publish;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_READ,.type=staged_array,.args={store.id}}, &staged) ||
        !source_json_record_array_storage(ctx, node, call->result, &output, &destination) ||
        !source_counter_open(ctx, zero, length, false, &publish) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=tuple,
            .args={staged.id,publish.index.id}}, &row)) return false;
    transfer.tuple = row;
    transfer.next = 0;
    return source_json_stage_transfer(ctx, node, &transfer, pending) &&
        source_json_finish_record(ctx, node, pending, &record) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_PUSH,.type=XR_XIR_UNIT,
            .args={destination.id,record.id}}, NULL) && source_counter_close(ctx, &publish) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_READ,.type=call->result,.args={output.id}}, value);
}
