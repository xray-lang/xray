/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Authenticate declaration-owned materialized class array readers. */

static bool json_class_array_decode_key(const XrXirModule *module, const XrXirInstruction *key, XrXirLiteral name) {
    if (key->op != XR_XIR_CONST_STRING || key->type != XR_XIR_STRING || key->immediate < 0 ||
        (uint64_t)key->immediate >= module->declarations->literal_count || !module->declarations->literals)
        return false;
    XrXirLiteral literal = module->declarations->literals[key->immediate];
    return name.bytes && literal.bytes && name.length == literal.length &&
        !memcmp(name.bytes, literal.bytes, name.length);
}

static bool json_class_array_decode_guard(const XrXirInstruction *op,
    uint32_t tested, uint32_t success, uint32_t failure) {
    return op->op == XR_XIR_BRANCH && op->args[0] == tested && op->targets[0] == success && op->targets[1] == failure;
}

static XrXirStatus json_class_array_decode_capture(const XrXirModule *module, const XrXirFunction *body,
    const XrXirNominalDeclaration *nominal, JsonRecordArrayLoop prepare, const XrXirInstruction *seed,
    uint32_t reject, uint32_t mismatch, XrCompileRequestControl *control) {
    uint32_t fields = nominal->field_count;
    uint32_t start = prepare.row + 1;
    if ((uint64_t)start + (uint64_t)fields * 2 + 4 > prepare.step) return XR_XIR_BAD_TYPE;
    uint32_t test_count = prepare.step - 4;
    uint32_t capture_at = prepare.step - 1;
    const XrXirInstruction *entry = json_array_reader_block(body, prepare.row, 5);
    const XrXirInstruction *object = json_array_reader_block(body, start, fields ? 5 : 3);
    const XrXirInstruction *capture = json_array_reader_block(body, capture_at, 3);
    if (!entry || entry->op != XR_XIR_ARRAY_GET || entry->type != XR_XIR_JSON_VALUE ||
        entry->args[0] != json_array_reader_id(body, seed) || entry->args[1] != prepare.index ||
        !json_materialized_array_test(body, prepare.row, 1, json_array_reader_id(body, entry), XR_XIR_JSON_OBJECT_ARM, mismatch) ||
        !object || object->op != XR_XIR_ENUM_GET || !xr_xir_json_object_type(module->types, object->type) ||
        object->args[0] != json_array_reader_id(body, entry) || object->immediate != XR_XIR_JSON_OBJECT_ARM ||
        object[1].op != XR_XIR_CONST_INT || object[1].type != XR_XIR_I64 || object[1].immediate != fields ||
        !capture || capture[0].op != XR_XIR_TUPLE_NEW ||
        capture[0].type != xir_json_array_element(module->types, seed[1].type) ||
        !json_array_reader_arguments(body, capture, fields ? fields : 1) ||
        capture[1].op != XR_XIR_ARRAY_PUSH || capture[1].args[0] != json_array_reader_id(body, seed + 2) ||
        capture[1].args[1] != json_array_reader_id(body, capture) ||
        capture[2].op != XR_XIR_JUMP || capture[2].targets[0] != prepare.step) return XR_XIR_BAD_TYPE;

    uint32_t object_id = json_array_reader_id(body, object);
    const uint32_t *values = body->operands + capture->args[0];
    uint32_t progress = 0;
    uint32_t block = start;
    for (uint32_t f = 0; f < fields; ++f) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        if (block >= test_count || test_count - block < 2) return XR_XIR_BAD_TYPE;
        const XrXirNominalField *field = &nominal->fields[f];
        XrXirType type = field->type;
        uint32_t offset = f ? 1 : 2;
        const XrXirInstruction *check = json_array_reader_block(body, block, offset + 3);
        const XrXirInstruction *read = json_array_reader_block(body, block + 1, 5);
        if (!check || !read || !json_class_array_decode_key(module, check + offset, field->name)) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *contains = check + offset + 1;
        uint32_t key = json_array_reader_id(body, contains - 1);
        if (contains->op != XR_XIR_HASH_CONTAINS || contains->args[0] != object_id || contains->args[1] != key ||
            !json_class_array_decode_guard(contains + 1, json_array_reader_id(body, contains), block + 1, mismatch) ||
            read->op != XR_XIR_MAP_INDEX || read->type != XR_XIR_JSON_VALUE || read->args[0] != object_id ||
            read->args[1] != key) return XR_XIR_BAD_TYPE;

        /* The tuple can capture only the field's checked projection or the
         * result of its private typed array transaction. */
        uint32_t input = json_array_reader_id(body, read), finished = block + 2;
        const XrXirInstruction *value = json_class_reader_value(body, values[f], (uint32_t)(capture - body->instructions));
        if (!value || value->type != type) return XR_XIR_BAD_TYPE;
        if (xr_xir_json_scalar_array_element(module->types, type)) {
            status = json_materialized_array_rows(module->types, body, block + 1, 1, input, type,
                test_count + 1, mismatch, 1, &finished, NULL, control, &progress);
            if (status != XR_XIR_OK) return status;
        } else {
            XrXirJsonArm arm = xr_xir_json_inject_arm(module->types, type);
            if (!xr_xir_json_implicit_scalar(type) ||
                !json_materialized_array_test(body, block + 1, 1, input, arm, mismatch) ||
                value->op != XR_XIR_ENUM_GET || value->immediate != (int64_t)arm || value->args[0] != input)
                return XR_XIR_BAD_TYPE;
        }
        if (value != &body->instructions[body->blocks[finished].first]) return XR_XIR_BAD_TYPE;
        block = finished;
    }
    if (block != test_count || (!fields && values[0] != json_array_reader_id(body, seed + 4))) return XR_XIR_BAD_TYPE;

    const XrXirInstruction *count_guard = json_array_reader_block(body, test_count, fields ? 2 : 3);
    const XrXirInstruction *count = json_array_reader_block(body, test_count + 1, 3);
    const XrXirInstruction *jump = json_array_reader_block(body, test_count + 2, 1);
    if (!count_guard || !json_class_array_decode_guard(count_guard + (fields ? 1 : 2), reject, test_count + 1, capture_at) ||
        !count || count[0].op != XR_XIR_HASH_LEN || count[0].type != XR_XIR_I64 || count[0].args[0] != object_id ||
        count[1].op != XR_XIR_EQ_INT || count[1].args[0] != json_array_reader_id(body, count) ||
        count[1].args[1] != json_array_reader_id(body, object + 1) ||
        !json_class_array_decode_guard(count + 2, json_array_reader_id(body, count + 1), test_count + 2, mismatch) ||
        !jump || jump->op != XR_XIR_JUMP || jump->targets[0] != capture_at) return XR_XIR_BAD_TYPE;
    return XR_XIR_OK;
}

static XrXirStatus json_class_array_decode_verify(const XrXirCompileContext *context,
    const XrXirProofContext *proof, const XrXirConstruction *construction, const XrXirFunction *body,
    XrXirType schema, XrXirType target, XrCompileRequestControl *control) {
    XrXirStatus status = json_materialized_array_blocks(body, control);
    if (status != XR_XIR_OK) return status;
    const XrXirTypes *types = proof->module->types;
    const XrXirTypeNode *node = xr_xir_type_node(types, schema);
    const XrXirNominalDeclaration *nominal = &types->nominals->declarations[node->nominal.declaration];
    uint32_t fields = nominal->field_count;
    if (fields > UINT32_MAX - 4 || (fields && !nominal->fields) || body->block_count < 16) return XR_XIR_BAD_TYPE;
    uint32_t join = body->block_count - 1;
    uint32_t mismatch = join - 1;
    uint32_t complete = mismatch - 1;
    const XrXirInstruction *entry = json_array_reader_block(body, 0, 7);
    const XrXirInstruction *seed = json_array_reader_block(body, 1, 7);
    if (!entry || entry[0].op != XR_XIR_ENUM_TAG || entry[0].type != XR_XIR_I64 || entry[0].args[0] != 1 ||
        entry[1].op != XR_XIR_CONST_INT || entry[1].type != XR_XIR_I64 || entry[1].immediate ||
        entry[2].op != XR_XIR_EQ_INT || entry[2].args[0] != json_array_reader_id(body, entry) ||
        entry[2].args[1] != json_array_reader_id(body, entry + 1) ||
        !json_materialized_array_test(body, 0, 3, 0, XR_XIR_JSON_ARRAY_ARM, mismatch) ||
        !seed || seed[0].op != XR_XIR_ENUM_GET || seed[0].args[0] || seed[0].immediate != XR_XIR_JSON_ARRAY_ARM ||
        !xr_xir_json_array_type(types, seed[0].type) || !json_array_reader_place(types, body, seed + 1) ||
        seed[3].op != XR_XIR_CONST_INT || seed[3].type != XR_XIR_I64 || seed[3].immediate ||
        seed[4].op != XR_XIR_ARRAY_LEN || seed[4].type != XR_XIR_I64 ||
        seed[4].args[0] != json_array_reader_id(body, seed) ||
        !json_array_reader_cell(types, body, seed + 5, seed + 3) ||
        seed[6].op != XR_XIR_JUMP || seed[6].targets[0] != 2) return XR_XIR_BAD_TYPE;

    uint32_t length = json_array_reader_id(body, seed + 4);
    JsonRecordArrayLoop prepare, publish;
    if (!json_array_reader_loop(body, 2, json_array_reader_id(body, seed + 5), length, &prepare) || prepare.done >= complete)
        return XR_XIR_BAD_TYPE;
    status = json_class_array_decode_capture(proof->module, body, nominal, prepare, seed,
        json_array_reader_id(body, entry + 2), mismatch, control);
    if (status != XR_XIR_OK) return status;

    const XrXirInstruction *output = json_array_reader_block(body, prepare.done, 5);
    if (!output || output[0].op != XR_XIR_PLACE_READ || output[0].args[0] != json_array_reader_id(body, seed + 2) ||
        output[0].type != seed[1].type || output[1].type != target || !json_array_reader_place(types, body, output + 1) ||
        !json_array_reader_cell(types, body, output + 3, seed + 3) || output[4].op != XR_XIR_JUMP ||
        output[4].targets[0] != prepare.done + 1 ||
        !json_array_reader_loop(body, prepare.done + 1, json_array_reader_id(body, output + 3), length, &publish) ||
        publish.done != complete || publish.step != publish.row + 1) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *row = json_array_reader_block(body, publish.row, fields + 4);
    if (!row || row[0].op != XR_XIR_ARRAY_GET || row[0].type != xir_json_array_element(types, output[0].type) ||
        row[0].args[0] != json_array_reader_id(body, output) || row[0].args[1] != publish.index ||
        row[fields + 2].op != XR_XIR_ARRAY_PUSH || row[fields + 2].args[0] != json_array_reader_id(body, output + 2) ||
        row[fields + 2].args[1] != json_array_reader_id(body, row + fields + 1) ||
        row[fields + 3].op != XR_XIR_JUMP || row[fields + 3].targets[0] != publish.step) return XR_XIR_BAD_TYPE;

    const XrXirInstruction *some = json_array_reader_block(body, complete, 3);
    const XrXirInstruction *none = json_array_reader_block(body, mismatch, 2);
    const XrXirInstruction *result = json_array_reader_block(body, join, 2);
    if (!some || some[0].op != XR_XIR_PLACE_READ || some[0].type != target ||
        some[0].args[0] != json_array_reader_id(body, output + 2) || !json_materialized_array_wrap(body, some, body->result, join) ||
        !none || none[0].op != XR_XIR_NULLABLE_NONE || none[0].type != body->result ||
        none[1].op != XR_XIR_JUMP || none[1].targets[0] != join || !result ||
        !json_materialized_array_phi(body, result, body->result, complete, some + 1, mismatch, none) ||
        result[1].op != XR_XIR_RETURN || result[1].args[0] != json_array_reader_id(body, result)) return XR_XIR_BAD_TYPE;
    return json_class_array_constructor_fields(context, proof, construction, body, schema, row, nominal, control);
}
