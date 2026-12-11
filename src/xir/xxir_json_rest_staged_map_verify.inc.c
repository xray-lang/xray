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
    const XrXirInstruction *field) {
    const XrXirFunction *body = proof->body;
    const JsonRestMatrixStage *stage = proof->stage;
    if (field->op != XR_XIR_TUPLE_FIELD || field->args[0] != json_array_reader_id(body, stage->replay) ||
        field->immediate < 0 || (uint64_t)field->immediate >= stage->capture->args[1]) return NULL;
    uint32_t input = body->operands[stage->capture->args[0] + (uint32_t)field->immediate];
    const XrXirInstruction *value = json_class_reader_value(body, input, (uint32_t)(stage->capture - body->instructions));
    return json_rest_matrix_supplied(body, value, 0);
}

static XrXirStatus json_rest_indexed_map_fields(JsonRestMatrixProof *proof, const XrXirInstruction *output,
    XrXirType schema, const JsonRestMatrixField *field, unsigned depth) {
    XrXirStatus status = json_rest_matrix_step(proof);
    if (status != XR_XIR_OK) return status;
    const XrXirFunction *body = proof->body;
    const XrXirTypes *types = proof->module->types;
    if (!depth || proof->stage || output->op != XR_XIR_CELL_READ) return XR_XIR_BAD_TYPE;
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
    const XrXirInstruction *staged = json_class_reader_value(body, replay->args[0], seed_point);
    const XrXirTypeNode *tuple = xr_xir_tuple_signature(types, replay->type);
    if (!staged || staged->op != XR_XIR_CELL_READ || xr_xir_array_element(types, staged->type) != replay->type || !tuple)
        return XR_XIR_BAD_TYPE;
    uint32_t stage_point = (uint32_t)(staged - body->instructions);
    const XrXirInstruction *staging = json_class_reader_value(body, staged->args[0], stage_point);
    if (!staging || staging - body->instructions < 2) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *entries = staging - 2;
    if (!json_rest_reader_call(proof->module, body, entries, proof->owner, "jsonParseRestRecordMapEntries", 3) ||
        length->args[0] != json_array_reader_id(body, entries)) return XR_XIR_BAD_TYPE;
    const uint32_t *inputs = body->operands + entries->args[0];
    if (inputs[0] != proof->document[0] || inputs[1] != proof->document[1]) return XR_XIR_BAD_TYPE;
    status = json_rest_matrix_field_token(proof, field, inputs[2], (uint32_t)(entries - body->instructions));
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
        !json_map_reader_publish(types, body, record, entries, publish.index, json_array_reader_id(body, seed + 2)) ||
        publish_end->op != XR_XIR_JUMP || publish_end->targets[0] != publish.step) return XR_XIR_BAD_TYPE;
    JsonRestMatrixStage receipt = {capture, replay, json_array_reader_id(body, offset)};
    proof->stage = &receipt;
    status = json_rest_matrix_fields(proof, record, NULL, NULL, depth);
    proof->stage = NULL;
    return status;
}
