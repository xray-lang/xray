/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Admit the closed lexical array workers owned by JSON.parse. */

static bool json_map_array_index_call(const XrXirModule *module, uint32_t owner, const XrXirFunction *body,
    const XrXirInstruction *call, XrXirType input, XrXirType error, uint32_t value, const char *name) {
    if (call->immediate < 0 || (uint64_t)call->immediate >= module->function_count ||
        !json_codec_function(module, (uint32_t)call->immediate, owner, name) ||
        !json_array_reader_arguments(body, call, 1) || body->operands[call->args[0]] != value) return false;
    const XrXirFunction *reader = &module->functions[call->immediate];
    return !module->generics[call->immediate].parameter_count && reader->parameter_count == 1 &&
        reader->parameters && reader->parameters[0] == input && reader->result == call->type && reader->error_type == error;
}

static XrXirStatus json_map_array_reader_rows(const XrXirModule *module, uint32_t owner,
    const XrXirFunction *body, uint32_t first, uint32_t limit, XrXirType array, XrXirType map, uint32_t *done) {
    const XrXirTypes *types = module->types;
    const XrXirInstruction *bytes = json_array_reader_block(body, first, 2);
    if (!bytes || bytes->op != XR_XIR_STRING_COPY_BYTES || bytes->args[0] ||
        xir_json_array_element(types, bytes->type) != XR_XIR_U8) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *scan = bytes + 1;
    if (scan->op != XR_XIR_INVOKE || xir_json_array_element(types, scan->type) != XR_XIR_I64 ||
        !json_map_array_index_call(module, owner, body, scan, bytes->type, body->error_type,
            json_array_reader_id(body, bytes), "jsonParseScalarMapArrayIndex") ||
        scan->targets[0] != first + 2 || scan->targets[1] != first + 1 ||
        !json_class_reader_error_exit(body, first, scan)) return XR_XIR_BAD_TYPE;

    const XrXirInstruction *seed = json_array_reader_block(body, first + 2, 9);
    if (!seed || seed[0].op != XR_XIR_INVOKE_RESULT || seed[0].type != scan->type ||
        seed[0].immediate != (uint32_t)(scan - body->instructions) ||
        seed[1].op != XR_XIR_CALL || seed[1].type != scan->type ||
        !json_map_array_index_call(module, owner, body, seed + 1, scan->type, XR_XIR_NEVER,
            json_array_reader_id(body, seed), "jsonScalarMapArrayRows") ||
        seed[2].type != array || !json_array_reader_place(types, body, seed + 2) ||
        seed[5].op != XR_XIR_CONST_INT || seed[5].type != XR_XIR_I64 || seed[5].immediate ||
        seed[6].op != XR_XIR_ARRAY_LEN || seed[6].type != XR_XIR_I64 || seed[6].args[0] != json_array_reader_id(body, seed + 1) ||
        !json_array_reader_cell(types, body, seed + 7, seed + 5) ||
        seed[8].op != XR_XIR_JUMP || seed[8].targets[0] != first + 3) return XR_XIR_BAD_TYPE;
    JsonRecordArrayLoop loop;
    if (!json_array_reader_loop(body, first + 3, json_array_reader_id(body, seed + 7),
            json_array_reader_id(body, seed + 6), &loop) || loop.done >= limit) return XR_XIR_BAD_TYPE;

    const XrXirInstruction *row = json_array_reader_block(body, loop.row, 2);
    const char *name = xir_json_indexed_scalar_map_reader_name(types, map);
    if (!row || row[0].op != XR_XIR_ARRAY_GET || row[0].type != XR_XIR_I64 ||
        row[0].args[0] != json_array_reader_id(body, seed + 1) || row[0].args[1] != loop.index ||
        row[1].op != XR_XIR_INVOKE || row[1].type != map || row[1].immediate < 0 ||
        (uint64_t)row[1].immediate >= module->function_count || !name ||
        !json_codec_function(module, (uint32_t)row[1].immediate, owner, name) ||
        !json_array_reader_arguments(body, row + 1, 3) || row[1].targets[0] != loop.row + 2 ||
        row[1].targets[1] != loop.row + 1 || !json_class_reader_error_exit(body, loop.row, row + 1))
        return XR_XIR_BAD_TYPE;
    const XrXirFunction *reader = &module->functions[row[1].immediate];
    const uint32_t *arguments = body->operands + row[1].args[0];
    if (module->generics[row[1].immediate].parameter_count || reader->parameter_count != 3 ||
        !reader->parameters || reader->parameters[0] != bytes->type || reader->parameters[1] != scan->type ||
        reader->parameters[2] != XR_XIR_I64 || reader->result != map || reader->error_type != body->error_type ||
        arguments[0] != json_array_reader_id(body, bytes) || arguments[1] != json_array_reader_id(body, seed) ||
        arguments[2] != json_array_reader_id(body, row)) return XR_XIR_BAD_TYPE;

    uint32_t child = row[1].targets[0];
    const XrXirInstruction *append = json_array_reader_block(body, child, 3);
    if (!append || child + 1 != loop.step || append[0].type != map || append[0].op != XR_XIR_INVOKE_RESULT ||
        append[0].immediate != (uint32_t)(row + 1 - body->instructions) || append[1].op != XR_XIR_ARRAY_PUSH ||
        append[1].args[0] != json_array_reader_id(body, seed + 4) || append[1].args[1] != json_array_reader_id(body, append) ||
        append[2].op != XR_XIR_JUMP || append[2].targets[0] != loop.step) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *result = &body->instructions[body->blocks[loop.done].first];
    if (result->op != XR_XIR_CELL_READ || result->type != array ||
        result->args[0] != json_array_reader_id(body, seed + 3)) return XR_XIR_BAD_TYPE;
    *done = loop.done;
    return XR_XIR_OK;
}
static XrXirStatus json_scalar_array_reader_verify(const XrXirModule *module, const XrXirJsonCodecSite *site,
    uint32_t owner, const XrXirFunction *body, XrCompileRequestControl *control) {
    uint32_t progress = 0, next = 0;
    for (uint32_t b = 0; b < body->block_count; ++b) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirBlock *block = &body->blocks[b];
        if (!json_class_reader_end(body, b) || block->first != next || block->panic || block->frontier)
            return XR_XIR_BAD_STRUCTURE;
        next += block->count;
    }
    if (next != body->instruction_count) return XR_XIR_BAD_STRUCTURE;
    XrXirType payload = xir_json_codec_array_payload(module->types, body->result);
    uint32_t first = 0, limit = body->block_count;
    if (payload != body->result) {
        if (!json_collection_reader_null_guard(module, owner, body, &limit)) return XR_XIR_BAD_TYPE;
        first = 1;
    }
    uint32_t done;
    XrXirStatus status;
    XrXirType map = xir_json_scalar_map_array_element(module->types, payload);
    if (map) {
        status = json_map_array_reader_rows(module, owner, body, first, limit, payload, map, &done);
    } else {
        const XrXirInstruction *scan = json_array_reader_block(body, first, 1);
        if (!scan || scan->op != XR_XIR_INVOKE || scan->immediate < 0 ||
            (uint64_t)scan->immediate >= module->function_count ||
            xir_json_array_element(module->types, scan->type) != XR_XIR_STRING ||
            !json_codec_reader(module, (uint32_t)scan->immediate, owner, scan->type, body->error_type, "jsonParseRecordArrayTokens") ||
            !json_array_reader_arguments(body, scan, 1) || body->operands[scan->args[0]]) return XR_XIR_BAD_TYPE;
        status = json_array_reader_scalar_tree(module->types, site, body, first, limit, 128,
            payload, &done, control, &progress);
    }
    if (status != XR_XIR_OK) return status;
    if (first) return json_collection_reader_nullable_return(body, payload, done, limit) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    const XrXirInstruction *finish = json_array_reader_block(body, done, 2);
    return done == body->block_count - 1 && finish && finish[0].type == body->result && finish[1].op == XR_XIR_RETURN &&
        finish[1].args[0] == json_array_reader_id(body, finish) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
