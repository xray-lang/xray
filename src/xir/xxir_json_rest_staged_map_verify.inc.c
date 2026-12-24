/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Indexed Map publication passes each prepared row through its matching tuple. */

/* This receipt is needed for rows that carry a matrix through the staging
 * tuple. Ordinary Map fields keep their existing checked reader proof. */
static XrXirStatus json_rest_staged_has_matrix(JsonRestMatrixProof *proof, XrXirType type, unsigned depth, bool *found) {
    XrXirStatus status = json_rest_matrix_step(proof);
    if (status != XR_XIR_OK) return status;
    if (!depth) return XR_XIR_BUDGET;
    const XrXirTypes *types = proof->module->types;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    const XrXirNominalTable *nominals = types->nominals;
    if (!node || !nominals || !nominals->declarations || node->nominal.declaration >= nominals->count)
        return XR_XIR_BAD_TYPE;
    const XrXirNominalDeclaration *record = &nominals->declarations[node->nominal.declaration];
    if ((record->field_count && !record->fields) ||
        (node->nominal.field_count && (node->nominal.field_count != record->field_count || !node->nominal.fields)))
        return XR_XIR_BAD_TYPE;
    for (uint32_t field = 0; field < record->field_count && !*found; ++field) {
        status = json_rest_matrix_step(proof);
        if (status != XR_XIR_OK) return status;
        XrXirType member = json_array_reader_field_type(node, record, field);
        XrXirType payload = xr_xir_nullable_element(types, member);
        if (payload) member = json_array_reader_bound_type(node, payload);
        *found = xir_json_scalar_tree_leaf(types, member) || (xr_xir_type_span(types, member) &&
            xr_xir_array_element(types, xr_xir_array_element(types, member)));
        if (!*found && xr_xir_type_is_struct(types, member)) {
            status = json_rest_staged_has_matrix(proof, member, depth - 1, found);
            if (status != XR_XIR_OK) return status;
        }
    }
    return XR_XIR_OK;
}

static const XrXirInstruction *json_rest_staged_matrix_capture(const JsonRestMatrixProof *proof,
    const XrXirInstruction *field, JsonRestMatrixResultPath *path) {
    const XrXirFunction *body = proof->body;
    const JsonRestMatrixStage *stage = proof->stage;
    if (field->op != XR_XIR_TUPLE_FIELD || field->args[0] != json_array_reader_id(body, stage->replay) ||
        field->immediate < 0 || (uint64_t)field->immediate >= stage->capture->args[1]) return NULL;
    uint32_t input = body->operands[stage->capture->args[0] + (uint32_t)field->immediate];
    const XrXirInstruction *value = json_class_reader_value(body, input, (uint32_t)(stage->capture - body->instructions));
    if (!value || value->type != field->type) return NULL;
    if (path) path->replay = field;
    return json_rest_matrix_supplied(body, value, 0, path);
}

typedef struct JsonRestMapBuffer {
    const XrXirInstruction *raw;
    const XrXirInstruction *joins[32];
    uint32_t count;
} JsonRestMapBuffer;

static bool json_rest_map_buffer(const XrXirFunction *body, const XrXirInstruction *value,
    JsonRestMapBuffer *buffer) {
    while (value && value->op == XR_XIR_PHI) {
        if (buffer->count >= sizeof(buffer->joins) / sizeof(*buffer->joins) ||
            !json_array_reader_arguments(body, value, 4)) return false;
        buffer->joins[buffer->count++] = value;
        const uint32_t *arms = body->operands + value->args[0];
        value = json_class_reader_value(body, arms[1], (uint32_t)(value - body->instructions));
    }
    buffer->raw = value;
    return value != NULL;
}

static bool json_rest_map_buffer_arms(const XrXirFunction *body, const JsonRestMapBuffer *buffer,
    const JsonRestMatrixResultPath *path) {
    for (uint32_t n = 0; n < buffer->count; ++n) {
        const JsonRestMatrixAncestor *ancestor = &path->ancestors[path->ancestor_count - n - 1];
        const XrXirInstruction *phi = buffer->joins[n];
        const XrXirInstruction *present = n + 1 == buffer->count ? buffer->raw : buffer->joins[n + 1];
        const uint32_t *arms = body->operands + phi->args[0];
        uint32_t point = (uint32_t)(phi - body->instructions);
        const XrXirInstruction *empty = json_class_reader_value(body, arms[3], point);
        if (json_class_reader_block(body, point) != ancestor->join || !empty ||
            empty->op != XR_XIR_ARRAY_NEW || empty->args[1] || empty->type != present->type ||
            json_class_reader_block(body, (uint32_t)(empty - body->instructions)) != ancestor->omitted ||
            !json_materialized_array_phi(body, phi, empty->type, ancestor->supplied, present, ancestor->omitted, empty))
            return false;
    }
    return true;
}

static XrXirStatus json_rest_map_buffer_proof(JsonRestMatrixProof *proof, const JsonRestMatrixField *field,
    const XrXirInstruction *entries, uint32_t token, const JsonRestMapBuffer *keys, const JsonRestMapBuffer *rows,
    uint32_t publish_start, uint32_t publish_done) {
    const XrXirFunction *body = proof->body;
    JsonRestMatrixResultPath path = {0};
    XrXirStatus status = json_rest_matrix_ancestor_lift(proof, field, entries, token, &path);
    if (status != XR_XIR_OK) return status;
    status = json_rest_matrix_field_token(proof, field, token, (uint32_t)(entries - body->instructions), &path);
    if (status != XR_XIR_OK) return status;
    if (keys->count != path.ancestor_count || rows->count != path.ancestor_count ||
        !json_rest_map_buffer_arms(body, keys, &path) || !json_rest_map_buffer_arms(body, rows, &path))
        return XR_XIR_BAD_TYPE;
    for (uint32_t i = 0; i < path.ancestor_count; ++i) {
        uint32_t first, last;
        status = json_rest_matrix_ancestor_publication(proof, &path, i, &first, &last);
        if (status != XR_XIR_OK) return status;
        if (publish_start < first || publish_done > last) return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}

static XrXirStatus json_rest_indexed_map_fields(JsonRestMatrixProof *proof, const XrXirInstruction *output,
    XrXirType schema, const JsonRestMatrixField *field, unsigned depth) {
    XrXirStatus status = json_rest_matrix_step(proof);
    if (status != XR_XIR_OK) return status;
    const XrXirFunction *body = proof->body;
    const XrXirTypes *types = proof->module->types;
    if (!depth || proof->stage || output->op != XR_XIR_PLACE_READ) return XR_XIR_BAD_TYPE;
    uint32_t point = (uint32_t)(output - body->instructions);
    const XrXirInstruction *store = json_class_reader_value(body, output->args[0], point);
    if (!store || store - body->instructions < 3) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *seed = store - 1, *zero = seed - 2, *length = seed - 1;
    uint32_t seed_point = (uint32_t)(seed - body->instructions);
    uint32_t start = json_class_reader_block(body, seed_point);
    if (start >= body->block_count) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *jump = json_class_reader_end(body, start);
    if (!jump || jump - seed != 4 || seed->type != output->type ||
        !json_collection_reader_place(types, body, seed, XR_XIR_MAP_NEW) ||
        zero->op != XR_XIR_CONST_INT || zero->type != XR_XIR_I64 || zero->immediate ||
        length->op != XR_XIR_ARRAY_LEN || length->type != XR_XIR_I64 ||
        !json_array_reader_cell(types, body, seed + 3, zero) || jump->op != XR_XIR_JUMP || jump->targets[0] != start + 1)
        return XR_XIR_BAD_TYPE;
    JsonRecordArrayLoop publish;
    if (!json_array_reader_loop(body, start + 1, json_array_reader_id(body, seed + 3),
            json_array_reader_id(body, length), &publish) || publish.row >= publish.step ||
        body->blocks[publish.done].first != point) return XR_XIR_BAD_TYPE;
    const XrXirBlock *row = &body->blocks[publish.row];
    if (!row->count || row->first >= body->instruction_count) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *replay = &body->instructions[row->first];
    if (replay->op != XR_XIR_ARRAY_GET || replay->args[1] != publish.index) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *published_rows = json_class_reader_value(body, replay->args[0], seed_point);
    const XrXirInstruction *published_keys = json_class_reader_value(body, length->args[0], seed_point);
    const XrXirTypeNode *tuple = xr_xir_tuple_signature(types, replay->type);
    JsonRestMapBuffer keys = {0}, rows = {0};
    if (!tuple || !json_rest_map_buffer(body, published_keys, &keys) ||
        !json_rest_map_buffer(body, published_rows, &rows)) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *staged = rows.raw;
    if (staged->op != XR_XIR_PLACE_READ || xr_xir_array_element(types, staged->type) != replay->type)
        return XR_XIR_BAD_TYPE;
    uint32_t stage_point = (uint32_t)(staged - body->instructions);
    const XrXirInstruction *staging = json_class_reader_value(body, staged->args[0], stage_point);
    if (!staging || staging - body->instructions < 2) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *entries = staging - 2;
    if (keys.raw != entries ||
        !json_rest_reader_call(proof->module, body, entries, proof->owner, "jsonParseRestRecordMapEntries", 3))
        return XR_XIR_BAD_TYPE;
    const uint32_t *inputs = body->operands + entries->args[0];
    if (inputs[0] != proof->document[0] || inputs[1] != proof->document[1]) return XR_XIR_BAD_TYPE;
    status = json_rest_map_buffer_proof(proof, field, entries, inputs[2], &keys, &rows, start, publish.done);
    if (status != XR_XIR_OK) return status;

    JsonRecordArrayLoop prepare;
    if (!json_rest_array_stage(types, body, entries, staged->type, &prepare) ||
        body->blocks[prepare.done].first != stage_point) return XR_XIR_BAD_TYPE;
    row = &body->blocks[prepare.row];
    if (row->count < 2 || row->first >= body->instruction_count - 1) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *offset = &body->instructions[row->first + 1];
    if (json_rest_reader_map_entry(proof->module, body, proof->owner, offset) != entries) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *prepare_end = json_class_reader_end(body, prepare.step - 1);
    if (!prepare_end || prepare_end - body->instructions < 2) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *capture = prepare_end - 2;
    if (capture->op != XR_XIR_TUPLE_NEW || capture->type != replay->type ||
        !json_array_reader_arguments(body, capture, tuple->parameter_count) || prepare_end[-1].op != XR_XIR_ARRAY_PUSH ||
        prepare_end[-1].args[0] != json_array_reader_id(body, staging + 1) ||
        prepare_end[-1].args[1] != json_array_reader_id(body, capture) ||
        prepare_end->op != XR_XIR_JUMP || prepare_end->targets[0] != prepare.step) return XR_XIR_BAD_TYPE;

    const XrXirInstruction *publish_end = json_class_reader_end(body, publish.step - 1);
    if (!publish_end || publish_end - body->instructions < 4) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *record = publish_end - 4;
    if (record->op != XR_XIR_STRUCT_NEW || record->type != schema ||
        !json_map_reader_publish(types, body, record, published_keys, publish.index, json_array_reader_id(body, seed + 2)) ||
        publish_end->op != XR_XIR_JUMP || publish_end->targets[0] != publish.step) return XR_XIR_BAD_TYPE;

    status = json_rest_array_stage_flow(proof, entries + 1, prepare);
    if (status != XR_XIR_OK) return status;
    status = json_rest_array_stage_flow(proof, seed, publish);
    if (status != XR_XIR_OK) return status;

    JsonRestMatrixStage receipt = {capture, replay, json_array_reader_id(body, offset)};
    proof->stage = &receipt;
    status = json_rest_matrix_fields(proof, record, NULL, NULL, depth);
    proof->stage = NULL;
    return status;
}
