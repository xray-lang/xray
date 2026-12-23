/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Match exact JSON arms and construct concrete records through ordinary HIR. */
typedef struct SourceJsonDecodeEdge {
    struct SourceJsonDecodeEdge *next;
    uint32_t branch;
} SourceJsonDecodeEdge;

typedef struct SourceJsonDecodeRecord {
    XrXirType object, record_array, record_map, root_enum;
    SourceValue reject, map_row_policy;
    bool explicit_policy, nested_collections;
    SourceJsonDecodeEdge *failures;
    SourceJsonClassSchema *classes;
} SourceJsonDecodeRecord;

static bool source_json_decode_test(SourceContext *ctx, SourceValue condition, SourceJsonDecodeRecord *decode) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    SourceJsonDecodeEdge *edge = source_alloc(ctx, 1, sizeof(*edge));
    if (!edge) return false;
    *edge = (SourceJsonDecodeEdge){decode->failures,body->count};
    decode->failures = edge;
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
        .args={condition.id},.targets={body->block_count,0}}, NULL) && begin_block(ctx);
}

static bool source_json_decode_count(SourceContext *ctx, SourceJsonDecodeRecord *decode,
    SourceValue object, SourceValue expected) {
    SourceGuard strict;
    if (decode->explicit_policy && !source_guard_open(ctx, decode->reject, false, &strict)) return false;
    SourceValue length, equal;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_HASH_LEN,.type=XR_XIR_I64,
            .args={object.id}}, &length) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_EQ_INT,.type=XR_XIR_BOOL,
            .args={length.id,expected.id}}, &equal) ||
        !source_json_decode_test(ctx, equal, decode)) return false;
    return !decode->explicit_policy || source_guard_close(ctx, &strict);
}

static bool source_json_decode_value(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue input, unsigned depth, SourceValue *output, SourceJsonPendingRecord **deferred);

static bool source_json_decode_member(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue object, SourceValue key, unsigned depth, SourceValue *output,
    SourceJsonPendingRecord **deferred) {
    SourceValue member;
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_MAP_INDEX,.type=XR_XIR_JSON_VALUE,
        .args={object.id,key.id}}, &member) &&
        source_json_decode_value(ctx, node, decode, type, member, depth, output, deferred);
}

static bool source_json_decode_nullable_record(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue input, unsigned depth, SourceJsonPendingRecord **deferred) {
    if (!depth) return source_fail(ctx, node, XR_XIR_BUDGET, "JSON record decoding schema depth exhausted");
    SourceValue is_null, payload;
    SourceGuard guard;
    return source_json_test_arm(ctx, input, XR_XIR_JSON_NULL_ARM, &is_null) &&
        source_guard_open(ctx, is_null, true, &guard) &&
        source_json_decode_value(ctx, node, decode, xr_xir_nullable_element(&ctx->types, type), input,
            depth - 1, &payload, deferred) &&
        source_json_stage_optional(ctx, node, guard, type, is_null, *deferred);
}

static bool source_json_decode_can_stage(SourceContext *ctx, const SourceJsonDecodeRecord *decode,
    XrXirType type) {
    return xr_xir_type_is_struct(&ctx->types, type) || source_json_find_class(decode->classes, type) ||
        (decode->nested_collections && source_json_collection_element(&ctx->types, type, true));
}

static bool source_json_decode_optional_member(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, bool defaulted, SourceValue object, SourceValue key, SourceValue present, unsigned depth,
    SourceValue *expected, SourceValue *output, SourceJsonPendingRecord **deferred) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceValue one, fewer;
    SourceGuard guard;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=1}, &one) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_SUB_INT,.type=XR_XIR_I64,
            .args={expected->id,one.id}}, &fewer)) return false;

    XrXirType payload = xr_xir_nullable_element(&ctx->types, type);
    if (deferred && source_json_decode_can_stage(ctx, decode, payload ? payload : type)) {
        SourceValue null, member, input;
        if (!source_json_null(ctx, node, &null)) return false;
        uint32_t absent = body->current_block.identity;
        if (!source_guard_open(ctx, present, false, &guard) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_MAP_INDEX,.type=XR_XIR_JSON_VALUE,
                .args={object.id,key.id}}, &member)) return false;
        uint32_t found = body->current_block.identity;
        if (!source_guard_close(ctx, &guard) ||
            !source_json_decode_phi(ctx, absent, null, found, member, &input) ||
            !source_json_decode_phi(ctx, absent, fewer, found, *expected, expected)) return false;
        if (payload && !source_json_decode_nullable_record(ctx, node, decode, type, input, depth, deferred))
            return false;
        if (!defaulted) return true;
        SourceValue no, missing;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_BOOL,.type=XR_XIR_BOOL}, &no) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_EQUAL,.type=XR_XIR_BOOL,
                .args={present.id,no.id}}, &missing)) return false;
        if (payload) {
            (*deferred)->missing = missing;
            return true;
        }
        XrXirType guarded;
        if (!source_nullable_type(ctx, type, &guarded) || !source_guard_open(ctx, missing, true, &guard) ||
            !source_json_decode_value(ctx, node, decode, type, input, depth, &member, deferred) ||
            !source_json_stage_optional(ctx, node, guard, guarded, missing, *deferred)) return false;
        (*deferred)->required_default = true;
        return true;
    }

    SourceValue none, value;
    XrXirType staged = type;
    if ((defaulted && !source_nullable_type(ctx, type, &staged)) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=staged}, &none)) return false;
    uint32_t absent = body->current_block.identity;
    if (!source_guard_open(ctx, present, false, &guard) ||
        !source_json_decode_member(ctx, node, decode, type, object, key, depth, &value, NULL)) return false;
    /* A staged Some(None) is an explicitly supplied null, not an omission. */
    if (defaulted && !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=staged,
            .args={value.id}}, &value)) return false;
    uint32_t found = body->current_block.identity;
    /* An explicit null has a key and counts as a declared field. */
    return source_guard_close(ctx, &guard) &&
        source_json_decode_phi(ctx, absent, none, found, value, output) &&
        source_json_decode_phi(ctx, absent, fewer, found, *expected, expected);
}

static bool source_json_decode_default_member(SourceContext *ctx, SourceNode *node, XrXirType record,
    uint32_t field, SourceValue *staged) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    XrXirType type = xr_xir_nullable_element(&ctx->types, staged->type);
    SourceValue present, fallback, supplied;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_IS_SOME,.type=XR_XIR_BOOL,
            .args={staged->id}}, &present)) return false;
    uint32_t choose = body->count, omitted = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
            .args={present.id},.targets={0,omitted}}, NULL) ||
        !begin_block(ctx) ||
        !source_hir_nominal_helper(ctx, node, record, field, &fallback, NULL)) return false;
    uint32_t omitted_end = body->current_block.identity, omitted_jump = body->count;
    uint32_t found = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) ||
        !begin_block(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_UNWRAP,.type=type,
            .args={staged->id}}, &supplied)) return false;
    uint32_t join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT,.targets={join,0}}, NULL) ||
        !begin_block(ctx)) return false;
    body->recipes[choose].instruction.targets[0] = found;
    body->recipes[omitted_jump].instruction.targets[0] = join;
    return source_json_decode_phi(ctx, omitted_end, fallback, found, supplied, staged);
}

static bool source_json_decode_fields(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue object, unsigned depth, SourceValue *output,
    SourceJsonPendingRecord **deferred) {
    const SourceJsonDecodeClass *class_plan = source_json_find_class(decode->classes, type);
    if (!class_plan && xr_xir_type_is_class(&ctx->types, type))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON class lost its constructor plan");
    if (class_plan && !deferred)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON class decoding requires a staged field without a declaration default");
    XrXirTypedNominalShape shape = {0};
    XrXirTypedNominalInfo info = {0};
    SourceValue expected;
    if (!source_hir_nominal_shape(ctx, node, type, &shape, &info) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,
            .immediate=info.count}, &expected)) return false;
    const XrXirTypedNominalDefaults defaults = source_hir_nominal_defaults(ctx, info.declaration);
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (defaults.count != info.count || (info.count && !defaults.fields))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON record lost its field defaults");
    SourceValue *fields = info.count ? source_alloc(ctx, info.count, sizeof(*fields)) : NULL;
    SourceJsonPendingRecord **children = deferred && info.count ?
        source_alloc(ctx, info.count, sizeof(*children)) : NULL;
    if (info.count && (!fields || (deferred && !children))) return false;
    for (uint32_t i = 0; i < info.count; ++i) {
        XrXirTypedNominalField field;
        XrXirConstantKey name;
        SourceValue key, present;
        if (!source_request_poll(ctx, node) || !source_hir_nominal_field(ctx, node, shape, i, &field) ||
            !source_collection_key_copy(ctx, (XrXirConstantKey){.kind=XR_XIR_KEY_STRING,.string=field.name}, &name) ||
            !source_string_literal(ctx, node, name.string.bytes, name.string.length, &key) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_HASH_CONTAINS,.type=XR_XIR_BOOL,
                .args={object.id,key.id}}, &present)) return false;
        bool defaulted = defaults.fields[i] != 0;
        if (defaulted || xr_xir_type_is_nullable(&ctx->types, field.type)) {
            if (!source_json_decode_optional_member(ctx, node, decode, field.type, defaulted, object, key, present,
                depth - 1, &expected, &fields[i], children ? &children[i] : NULL)) return false;
        } else if (!source_json_decode_test(ctx, present, decode) ||
            !source_json_decode_member(ctx, node, decode, field.type, object, key, depth - 1, &fields[i],
                children ? &children[i] : NULL))
            return false;
    }
    if (!source_json_decode_count(ctx, decode, object, expected)) return false;
    if (deferred) {
        SourceJsonPendingRecord *record = source_alloc(ctx, 1, sizeof(*record));
        if (!record) return false;
        *record = (SourceJsonPendingRecord){.type=type,.count=info.count,.fields=fields,.children=children,
            .class_plan=class_plan,.defaults=defaults.fields};
        *deferred = record;
        return true;
    }
    /* Omitted default expressions run after the supplied fields, in declaration order. */
    for (uint32_t i = 0; i < info.count; ++i) {
        if (!source_request_poll(ctx, node) ||
            (defaults.fields[i] && !source_json_decode_default_member(ctx, node, type, i, &fields[i]))) return false;
    }
    return source_hir_nominal_construct(ctx, node, &(SourceNominalEmission){type,0,fields,info.count}, output);
}

static bool source_json_decode_optional_value(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, XrXirType element, SourceValue input, unsigned depth, SourceValue *output) {
    /* A present JSON null is itself a valid JSON.Value. */
    if (element == XR_XIR_JSON_VALUE)
        return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=type,
            .args={input.id}}, output);
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceValue null, none, payload, some;
    SourceGuard guard;
    if (!source_json_test_arm(ctx, input, XR_XIR_JSON_NULL_ARM, &null) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=type}, &none)) return false;
    uint32_t empty = body->current_block.identity;
    if (!source_guard_open(ctx, null, true, &guard) ||
        !source_json_decode_value(ctx, node, decode, element, input, depth - 1, &payload, NULL) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=type,
            .args={payload.id}}, &some)) return false;
    uint32_t present = body->current_block.identity;
    return source_guard_close(ctx, &guard) && source_json_decode_phi(ctx, empty, none, present, some, output);
}

static bool source_json_plain_enum(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && xr_xir_type_is_enum(types, type) && !node->nominal.argument_count && !node->nominal.field_count;
}

static bool source_json_schema_decoding(const XrXirTypes *types, XrXirType type, bool class_arrays) {
    XrXirType element = xr_xir_array_element(types, type);
    return xr_xir_type_is_struct(types, type) || xr_xir_type_is_class(types, type) || xr_xir_type_is_nullable(types, type) ||
        source_json_plain_enum(types, type) || source_json_plain_enum(types, element) ||
        xr_xir_json_scalar_map_element(types, type) || xir_json_record_map_element(types, type) ||
        xr_xir_json_implicit_scalar(element) || xir_json_nullable_scalar_array_element(types, type) ||
        xr_xir_type_is_struct(types, element) ||
        (class_arrays && xr_xir_type_is_class(types, element)) ||
        xr_xir_nested_i64_array_element(types, type);
}

static bool source_json_decode_array_input(SourceContext *ctx, SourceJsonDecodeRecord *decode,
    SourceValue input, SourceValue *values) {
    XrXirType array;
    SourceValue matches;
    return source_array_element_type(ctx, XR_XIR_JSON_VALUE, &array) && source_native_array_declaration(ctx) &&
        source_json_test_arm(ctx, input, XR_XIR_JSON_ARRAY_ARM, &matches) &&
        source_json_decode_test(ctx, matches, decode) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_GET,.type=array,
            .args={input.id},.immediate=XR_XIR_JSON_ARRAY_ARM}, values);
}

static bool source_json_decode_scalar_map_row(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue input, SourceValue *output) {
    XrXirType scalar = xr_xir_json_scalar_map_element(&ctx->types, type);
    const char *name = scalar == XR_XIR_I64 ? "jsonDecodeIntegerMapValue" :
        scalar == XR_XIR_STRING ? "jsonDecodeStringMapValue" :
        scalar == XR_XIR_BOOL ? "jsonDecodeBoolMapValue" : "jsonDecodeFloatMapValue";
    SourceName *reader = ctx->module + 1 == ctx->json_parse_module ?
        find_name(ctx, ctx->names[ctx->module], name) : source_json_declaration(ctx, ctx->json_parse_module, name);
    if (!reader || reader->kind != SOURCE_FUNCTION || !source_declaration_exported(ctx, reader))
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON array decoding requires its scalar Map reader");

    const uint32_t index = reader->index;
    const XrXirFunction *function = &ctx->functions[index];
    if (ctx->identities[index].module + 1 != ctx->json_parse_module || ctx->identities[index].nominal_owner ||
        ctx->identities[index].native_callable || ctx->generics[index].parameter_count ||
        function->error_type != XR_XIR_NEVER || function->parameter_count != 2 ||
        function->consume_parameter_count || function->escaping_parameter_count ||
        function->parameters[0] != XR_XIR_JSON_VALUE || function->parameters[1] != decode->map_row_policy.type ||
        xr_xir_nullable_element(&ctx->types, function->result) != type)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON scalar Map reader has an invalid signature");

    SourceValue arguments[2] = {input,decode->map_row_policy}, value, present;
    return source_json_record_call(ctx, node, index, arguments, 2, &value, NULL) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_IS_SOME,.type=XR_XIR_BOOL,
            .args={value.id}}, &present) &&
        source_json_decode_test(ctx, present, decode) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_UNWRAP,.type=type,
            .args={value.id}}, output);
}

/* Publish the array only after every input element has matched. The shared
 * decode failure edge retires the private cell and any constructed elements. */
static bool source_json_decode_array(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, XrXirType element, SourceValue input, unsigned depth, SourceValue *output) {
    XrXirType cell;
    SourceValue values, seed, store, place, zero, length;
    XrXirTypedCollectionInput literal = {.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=type,.has_expected=true};
    SourceCounter counter;
    if (!source_json_decode_array_input(ctx, decode, input, &values) || !source_cell_type(ctx, type, &cell) ||
        !source_collection_construct(ctx, node, &literal, type, NULL, 0, 0, &seed) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_NEW,.type=cell,.args={seed.id}}, &store) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_PLACE,.type=type,.args={store.id}}, &place) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,.args={values.id}}, &length) ||
        !source_counter_open(ctx, zero, length, false, &counter)) return false;
    SourceValue item, value;
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=XR_XIR_JSON_VALUE,
            .args={values.id,counter.index.id}}, &item) &&
        (decode->map_row_policy.type && xir_json_scalar_map_array_element(&ctx->types, type) ?
            source_json_decode_scalar_map_row(ctx, node, decode, element, item, &value) :
            source_json_decode_value(ctx, node, decode, element, item, depth, &value, NULL)) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_PUSH,.type=XR_XIR_UNIT,
            .args={place.id,value.id}}, NULL) &&
        source_counter_close(ctx, &counter) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_READ,.type=type,.args={store.id}}, output);
}

static bool source_json_decode_record_array(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, XrXirType element, SourceValue input, unsigned depth, SourceValue *output,
    SourceJsonPendingRecord **deferred) {
    SourceValue values, item, row;
    SourceJsonArrayStage stage = {.layout={.classes=decode->classes}};
    SourceJsonPendingRecord *pending = NULL;
    bool nested_collections = decode->nested_collections;
    decode->nested_collections = false;
    bool matched = source_json_decode_array_input(ctx, decode, input, &values) &&
        source_json_array_stage_open(ctx, node, &stage, element, values, depth) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=XR_XIR_JSON_VALUE,
            .args={values.id,stage.prepare.index.id}}, &item) &&
        source_json_decode_value(ctx, node, decode, element, item, depth, &row, &pending);
    decode->nested_collections = nested_collections;
    SourceValue entries = {0};
    return matched && (deferred ? source_json_stage_pending_collection(ctx, node, &stage, type, entries, pending, deferred) :
        source_json_record_stage_publish(ctx, node, &stage, type, entries, pending, output));
}

static bool source_json_decode_map_keys(SourceContext *ctx, SourceJsonDecodeRecord *decode,
    SourceValue input, XrXirType *array, SourceValue *object, SourceValue *keys) {
    if (!source_native_array_declaration(ctx) || !source_array_element_type(ctx, XR_XIR_STRING, array)) return false;
    if (input.type == decode->object) *object = input;
    else {
        SourceValue matches;
        if (!source_json_test_arm(ctx, input, XR_XIR_JSON_OBJECT_ARM, &matches) ||
            !source_json_decode_test(ctx, matches, decode) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_GET,.type=decode->object,
                .args={input.id},.immediate=XR_XIR_JSON_OBJECT_ARM}, object)) return false;
    }
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_HASH_KEYS,.type=*array,
        .args={object->id}}, keys);
}

/* Snapshot key order, then validate every row before applying any default. */
static bool source_json_decode_record_map(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, XrXirType element, SourceValue input, unsigned depth, SourceValue *output,
    SourceJsonPendingRecord **deferred) {
    XrXirType key_array;
    SourceValue object, keys, key, row;
    SourceJsonArrayStage stage = {.layout={.classes=decode->classes}};
    SourceJsonPendingRecord *pending = NULL;
    bool nested_collections = decode->nested_collections;
    decode->nested_collections = false;
    bool matched = source_json_decode_map_keys(ctx, decode, input, &key_array, &object, &keys) &&
        source_json_array_stage_open(ctx, node, &stage, element, keys, depth) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=XR_XIR_STRING,
            .args={keys.id,stage.prepare.index.id}}, &key) &&
        source_json_decode_member(ctx, node, decode, element, object, key, depth, &row, &pending);
    decode->nested_collections = nested_collections;
    return matched && (deferred ? source_json_stage_pending_collection(ctx, node, &stage, type, keys, pending, deferred) :
        source_json_record_stage_publish(ctx, node, &stage, type, keys, pending, output));
}

/* Walk the source Object's ordered keys and build into a private mutable
 * binding. Only the fully matched result leaves the decoder. */
static bool source_json_decode_i64_map(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue input, unsigned depth, SourceValue *output) {
    XrXirType key_array, cell;
    const XrNativeTypeDeclaration *native = source_hash_native(ctx, type);
    uint32_t declaration;
    SourceValue object, keys, seed, store, place, zero, length;
    SourceCounter counter;
    if (!native || !source_native_hash_declaration(ctx, native, &declaration) ||
        !source_json_decode_map_keys(ctx, decode, input, &key_array, &object, &keys) ||
        !source_cell_type(ctx, type, &cell) ||
        !source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_MAP_NEW,.type=type}, NULL, 0, &seed) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_NEW,.type=cell,.args={seed.id}}, &store) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_PLACE,.type=type,.args={store.id}}, &place) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,.args={keys.id}}, &length) ||
        !source_counter_open(ctx, zero, length, false, &counter)) return false;

    SourceValue key, value;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=XR_XIR_STRING,
            .args={keys.id,counter.index.id}}, &key) ||
        !source_json_decode_member(ctx, node, decode, XR_XIR_I64, object, key, depth, &value, NULL)) return false;
    const SourceValue operands[] = {place, key, value};
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_MAP_SET,.type=XR_XIR_UNIT}, operands, 3, NULL) &&
        source_counter_close(ctx, &counter) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_READ,.type=type,.args={store.id}}, output);
}

/* Stage typed values in the same order as the owned key snapshot. The
 * completed vectors are the only inputs to Map publication. */
static bool source_json_decode_scalar_map(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, XrXirType element, SourceValue input, unsigned depth, SourceValue *output) {
    XrXirType key_array, array, cell;
    SourceValue object, keys, seed, store, place, zero, length;
    SourceCounter counter;
    const XrNativeTypeDeclaration *native = source_hash_native(ctx, type);
    uint32_t declaration;
    if (!native || !source_native_hash_declaration(ctx, native, &declaration) ||
        !source_json_decode_map_keys(ctx, decode, input, &key_array, &object, &keys) ||
        !source_array_element_type(ctx, element, &array) ||
        !source_cell_type(ctx, array, &cell)) return false;

    XrXirTypedCollectionInput literal = {.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=array,.has_expected=true};
    if (!source_collection_construct(ctx, node, &literal, array, NULL, 0, 0, &seed) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_NEW,.type=cell,.args={seed.id}}, &store) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_PLACE,.type=array,.args={store.id}}, &place) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &zero) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,.args={keys.id}}, &length) ||
        !source_counter_open(ctx, zero, length, false, &counter)) return false;

    SourceValue key, value, values;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_GET,.type=XR_XIR_STRING,
            .args={keys.id,counter.index.id}}, &key) ||
        !source_json_decode_member(ctx, node, decode, element, object, key, depth, &value, NULL) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ARRAY_PUSH,.type=XR_XIR_UNIT,
            .args={place.id,value.id}}, NULL) ||
        !source_counter_close(ctx, &counter) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CELL_READ,.type=array,.args={store.id}}, &values))
        return false;
    SourceValue vectors[] = {keys, values};
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_MAP_NEW,.type=type}, vectors, 2, output);
}

/* The concrete Decodable proof excludes payloads. Only the selected
 * declaration name constructs a value, through the ordinary nominal action. */
static bool source_json_decode_enum(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue spelling, SourceValue *output) {
    XrXirTypeDescription description = {0};
    XrXirStatus status = xr_xir_compile_type_description(&ctx->compile, &ctx->types, type, &description);
    if (status != XR_XIR_OK) return source_fail(ctx, node, status, "JSON enum declaration is unavailable");
    uint32_t count = description.variant_count;
    if (!source_json_enum_declaration(ctx, node, &description)) return false;
    if (count > UINT32_MAX / 2)
        return source_fail(ctx, node, XR_XIR_BUDGET, "JSON enum member count exhausted");
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceValue *inputs = count > 1 ? source_alloc(ctx, 2 * count, sizeof(*inputs)) : NULL;
    uint32_t *jumps = count > 1 ? source_alloc(ctx, count, sizeof(*jumps)) : NULL;
    if (count > 1 && (!inputs || !jumps)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        SourceValue name, matches;
        if (!source_request_poll(ctx, node) ||
            !source_enum_text_literal(ctx, node, &description, i, false, &name) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_EQUAL,.type=XR_XIR_BOOL,
                .args={spelling.id,name.id}}, &matches)) return false;
        uint32_t branch = body->count;
        if (i + 1 < count) {
            if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
                .args={matches.id},.targets={body->block_count,0}}, NULL) || !begin_block(ctx)) return false;
        } else if (!source_json_decode_test(ctx, matches, decode)) return false;
        SourceValue member;
        if (!source_hir_nominal_construct(ctx, node, &(SourceNominalEmission){.type=type,.variant=i}, &member))
            return false;
        if (count == 1) {
            *output = member;
            return true;
        }
        inputs[2 * i] = (SourceValue){.id=body->current_block.identity,.type=XR_XIR_UNIT};
        inputs[2 * i + 1] = member;
        jumps[i] = body->count;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL)) return false;
        if (i + 1 < count) body->recipes[branch].instruction.targets[1] = body->block_count;
        if (!begin_block(ctx)) return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!source_request_poll(ctx, node)) return false;
        body->recipes[jumps[i]].instruction.targets[0] = body->current_block.identity;
    }
    source_retire_array(ctx, jumps);
    bool ok = source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_PHI,.type=type}, inputs, 2 * count, output);
    source_retire_array(ctx, inputs);
    return ok;
}

static bool source_json_decode_value(SourceContext *ctx, SourceNode *node, SourceJsonDecodeRecord *decode,
    XrXirType type, SourceValue input, unsigned depth, SourceValue *output,
    SourceJsonPendingRecord **deferred) {
    if (!depth) return source_fail(ctx, node, XR_XIR_BUDGET, "JSON record decoding schema depth exhausted");
    if (type == XR_XIR_JSON_VALUE) {
        *output = input;
        return true;
    }
    XrXirType element = xr_xir_nullable_element(&ctx->types, type);
    if (element) {
        if (deferred && source_json_decode_can_stage(ctx, decode, element))
            return source_json_decode_nullable_record(ctx, node, decode, type, input, depth, deferred);
        if (input.type != decode->object)
            return source_json_decode_optional_value(ctx, node, decode, type, element, input, depth, output);
        /* A borrowed Object is present. Publish the nullable Map only after its entries match. */
        SourceValue value;
        return source_json_decode_value(ctx, node, decode, element, input, depth - 1, &value, NULL) &&
            source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=type,
                .args={value.id}}, output);
    }
    element = xr_xir_array_element(&ctx->types, type);
    if (xr_xir_json_implicit_scalar(element) || xir_json_nullable_scalar_array_element(&ctx->types, type) ||
        (decode->root_enum && decode->root_enum == element))
        return source_json_decode_array(ctx, node, decode, type, element, input, depth, output);
    if (xir_json_nested_scalar_array_element(&ctx->types, type) ||
        xir_json_scalar_map_array_element(&ctx->types, type))
        return source_json_decode_array(ctx, node, decode, type, element, input, depth - 1, output);
    if (decode->record_array && type == decode->record_array) {
        /* This transaction owns the root array. Nested arrays cannot publish
         * their record defaults ahead of its remaining elements. */
        decode->record_array = XR_XIR_UNIT;
        return source_json_decode_record_array(ctx, node, decode, type, element, input, depth - 1, output, NULL);
    }
    if (decode->nested_collections && deferred && xir_json_record_array_element(&ctx->types, type))
        return source_json_decode_record_array(ctx, node, decode, type, element, input, depth - 1, output, deferred);
    if (xr_xir_type_is_array(&ctx->types, type) && !xr_xir_json_array_type(&ctx->types, type))
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON record field has no admitted value decoder");
    element = xr_xir_json_scalar_map_element(&ctx->types, type);
    if (element == XR_XIR_I64)
        return source_json_decode_i64_map(ctx, node, decode, type, input, depth, output);
    if (element == XR_XIR_STRING || element == XR_XIR_BOOL || element == XR_XIR_F64)
        return source_json_decode_scalar_map(ctx, node, decode, type, element, input, depth, output);
    element = xir_json_record_map_element(&ctx->types, type);
    if (decode->record_map && type == decode->record_map) {
        /* Only the root Map may publish defaults after its whole input matches. */
        decode->record_map = XR_XIR_UNIT;
        return source_json_decode_record_map(ctx, node, decode, type, element, input, depth - 1, output, NULL);
    }
    if (element && decode->nested_collections && deferred)
        return source_json_decode_record_map(ctx, node, decode, type, element, input, depth - 1, output, deferred);
    const bool record = xr_xir_type_is_struct(&ctx->types, type) || xr_xir_type_is_class(&ctx->types, type);
    const bool enumeration = decode->root_enum && decode->root_enum == type;
    const XrXirType payload = record ? decode->object : enumeration ? XR_XIR_STRING : type;
    const XrXirJsonArm arm = xr_xir_json_inject_arm(&ctx->types, payload);
    if (arm == XR_XIR_JSON_ARM_COUNT)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON record field has no admitted value decoder");
    SourceValue matches, value;
    if (!source_json_test_arm(ctx, input, arm, &matches) ||
        !source_json_decode_test(ctx, matches, decode) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_GET,.type=payload,
            .args={input.id},.immediate=arm}, &value)) return false;
    if (record) return source_json_decode_fields(ctx, node, decode, type, value, depth, output, deferred);
    if (enumeration) return source_json_decode_enum(ctx, node, decode, type, value, output);
    *output = value;
    return true;
}

static bool source_json_decode_checked(SourceContext *ctx, SourceNode *node, XrXirType type, SourceValue input,
    const SourceValue *policy, bool direct_array, bool checked_reader, SourceValue *output) {
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    SourceJsonDecodeRecord decode = {0};
    XrXirType payload = xr_xir_nullable_element(&ctx->types, type);
    const XrXirType root = payload ? payload : type;
    if (direct_array) {
        if (input.type != XR_XIR_JSON_VALUE || !xir_json_direct_materialized_array(&ctx->types, type))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON nested array decoding requires a Value and exact target");
    } else if (!source_json_concrete_schema(ctx, node, type, &proof, &decode.classes)) return false;
    XrXirType optional;
    if (!source_json_object_type(ctx, &decode.object) || !source_nullable_type(ctx, type, &optional)) return false;
    bool direct_record = input.type == decode.object && xr_xir_type_is_struct(&ctx->types, type);
    if (!source_json_has_record_collection(ctx, node, root, true, &decode.nested_collections)) return false;
    XrXirType record_element = xr_xir_array_element(&ctx->types, root);
    /* A direct Value can contain JSON null or an array. Object-only and
     * checked generic readers retain their existing result constraints. */
    bool class_rows = root == type || (!checked_reader && input.type == XR_XIR_JSON_VALUE);
    if (xr_xir_type_is_struct(&ctx->types, record_element) ||
        (class_rows && source_json_find_class(decode.classes, record_element)))
        decode.record_array = root;
    if (xir_json_record_map_element(&ctx->types, root)) decode.record_map = root;
    if (source_json_plain_enum(&ctx->types, root)) decode.root_enum = root;
    else if (source_json_plain_enum(&ctx->types, record_element)) decode.root_enum = record_element;
    bool direct_map = input.type == decode.object &&
        (decode.record_map || xr_xir_json_scalar_map_element(&ctx->types, root));
    if (!direct_record && !direct_map && !source_json_carrier(ctx, node, &input)) return false;
    if (checked_reader && policy) decode.map_row_policy = *policy;
    if (policy && !direct_array) {
        /* The governed UnknownFields enum assigns Reject ordinal zero. */
        SourceValue tag, reject;
        decode.explicit_policy = true;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_TAG,.type=XR_XIR_I64,
                .args={policy->id}}, &tag) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64}, &reject) ||
            !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_EQ_INT,.type=XR_XIR_BOOL,
                .args={tag.id,reject.id}}, &decode.reject)) return false;
    }
    SourceValue decoded, present, missing;
    SourceJsonPendingRecord *pending = NULL;
    SourceJsonPendingRecord **deferred = decode.classes || decode.nested_collections ? &pending : NULL;
    bool matched;
    if (direct_record)
        matched = source_json_decode_fields(ctx, node, &decode, type, input, 128, &decoded, deferred);
    else matched = source_json_decode_value(ctx, node, &decode, type, input, 128, &decoded, deferred);
    if (!matched ||
        (pending && !source_json_finish_record(ctx, node, pending, &decoded)) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_SOME,.type=optional,
            .args={decoded.id}}, &present)) return false;
    if (!decode.failures) {
        *output = present;
        return true;
    }
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t present_block = body->current_block.identity, present_jump = body->count;
    uint32_t missing_block = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) ||
        !begin_block(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_NONE,.type=optional}, &missing))
        return false;
    uint32_t missing_jump = body->count, join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT}, NULL) || !begin_block(ctx))
        return false;
    for (SourceJsonDecodeEdge *edge = decode.failures; edge; edge = edge->next) {
        if (!source_request_poll(ctx, node)) return false;
        body->recipes[edge->branch].instruction.targets[1] = missing_block;
    }
    body->recipes[present_jump].instruction.targets[0] = join;
    body->recipes[missing_jump].instruction.targets[0] = join;
    return source_json_decode_phi(ctx, present_block, present, missing_block, missing, output);
}

static SourceName *source_json_record_match_reader(SourceContext *ctx, SourceNode *node, XrXirType error) {
    SourceName *check = source_json_declaration(ctx, ctx->json_require_module, "jsonRequireRecordMatch");
    if (check && check->kind == SOURCE_FUNCTION && source_declaration_exported(ctx, check)) {
        const uint32_t index = check->index;
        const XrXirFunction *function = &ctx->functions[index];
        const XrXirDefaultBinding *defaulted = NULL;
        if (function->parameter_count == 1 && function->parameters[0] == XR_XIR_BOOL &&
            function->result == XR_XIR_UNIT && function->error_type == error &&
            !function->consume_parameter_count && !function->escaping_parameter_count &&
            !ctx->generics[index].parameter_count &&
            !(ctx->identities[index].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST))) {
            if (!source_default_binding_get(ctx, node, index, 0, &defaulted)) return NULL;
            if (!defaulted) return check;
        }
    }
    source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON.require needs its exported record match check");
    return NULL;
}

static bool source_json_require_checked(SourceContext *ctx, SourceNode *node, XrXirType target, XrXirType error,
    SourceName *reader, bool deferred, SourceValue *value) {
    SourceName *check = source_json_record_match_reader(ctx, node, error);
    SourceValue raw, decoded, matched, result;
    const bool direct_array = xir_json_direct_materialized_array(&ctx->types, target);
    if (!check || !source_function_call(ctx, node, reader, reader, (SourceExpectedType){0}, &raw) ||
        !(deferred ? source_json_deferred_projection(ctx, node, target, raw, NULL, &decoded) :
            source_json_decode_checked(ctx, node, target, raw, NULL, direct_array, false, &decoded)) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_IS_SOME,.type=XR_XIR_BOOL,
            .args={decoded.id}}, &matched) ||
        !source_json_record_call(ctx, node, check->index, &matched, 1, &result, NULL)) return false;
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_NULLABLE_UNWRAP,.type=target,
        .args={decoded.id}}, value);
}
