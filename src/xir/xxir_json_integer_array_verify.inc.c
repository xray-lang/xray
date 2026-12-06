/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Admit the closed lexical integer array worker owned by JSON.parse. */
static bool json_integer_array_null_guard(const XrXirModule *module, uint32_t owner, const XrXirFunction *body,
    uint32_t *join) {
    const XrXirInstruction *entry = json_array_reader_block(body, 0, 3);
    if (!entry || entry[0].op != XR_XIR_CALL || entry[0].type != XR_XIR_BOOL || entry[0].immediate < 0 ||
        (uint64_t)entry[0].immediate >= module->function_count ||
        !json_codec_reader(module, (uint32_t)entry[0].immediate, owner, XR_XIR_BOOL, XR_XIR_NEVER, "jsonIsNullDocument") ||
        !json_array_reader_arguments(body, entry, 1) || body->operands[entry[0].args[0]] ||
        entry[1].op != XR_XIR_NULLABLE_NONE || entry[1].type != body->result || entry[2].op != XR_XIR_BRANCH ||
        entry[2].args[0] != json_array_reader_id(body, entry) || entry[2].targets[1] != 1 ||
        entry[2].targets[0] <= 1 || entry[2].targets[0] != body->block_count - 1) return false;
    *join = entry[2].targets[0];
    return true;
}

static bool json_integer_array_nullable_return(const XrXirFunction *body, XrXirType payload, uint32_t done, uint32_t join) {
    const XrXirInstruction *wrap = json_array_reader_block(body, done, 3);
    const XrXirInstruction *result = json_array_reader_block(body, join, 2);
    if (!wrap || !result || done + 1 != join || wrap[0].type != payload ||
        wrap[1].op != XR_XIR_NULLABLE_SOME || wrap[1].type != body->result || wrap[1].args[0] != json_array_reader_id(body, wrap) ||
        wrap[2].op != XR_XIR_JUMP || wrap[2].targets[0] != join || result[0].op != XR_XIR_PHI ||
        result[0].type != body->result || !json_array_reader_arguments(body, result, 4) || result[1].op != XR_XIR_RETURN ||
        result[1].args[0] != json_array_reader_id(body, result)) return false;
    const uint32_t *incoming = body->operands + result[0].args[0];
    return !incoming[0] && incoming[1] == body->parameter_count + 1 && incoming[2] == done &&
        incoming[3] == json_array_reader_id(body, wrap + 1);
}

static XrXirStatus json_integer_array_reader_verify(const XrXirModule *module, const XrXirJsonCodecSite *site,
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
    XrXirType payload = xir_json_integer_tree_payload(module->types, body->result);
    uint32_t first = 0, limit = body->block_count;
    if (payload != body->result) {
        if (!json_integer_array_null_guard(module, owner, body, &limit)) return XR_XIR_BAD_TYPE;
        first = 1;
    }
    const XrXirInstruction *scan = json_array_reader_block(body, first, 1);
    if (!scan || scan->op != XR_XIR_INVOKE || scan->immediate < 0 || (uint64_t)scan->immediate >= module->function_count ||
        xir_json_array_element(module->types, scan->type) != XR_XIR_STRING ||
        !json_codec_reader(module, (uint32_t)scan->immediate, owner, scan->type, body->error_type, "jsonParseRecordArrayTokens") ||
        !json_array_reader_arguments(body, scan, 1) || body->operands[scan->args[0]]) return XR_XIR_BAD_TYPE;

    uint32_t done;
    XrXirStatus status = json_array_reader_integer_tree(module->types, site, body, first, limit, 128, &done, control, &progress);
    if (status != XR_XIR_OK) return status;
    if (first) return json_integer_array_nullable_return(body, payload, done, limit) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    const XrXirInstruction *finish = json_array_reader_block(body, done, 2);
    return done == body->block_count - 1 && finish && finish[0].type == body->result && finish[1].op == XR_XIR_RETURN &&
        finish[1].args[0] == json_array_reader_id(body, finish) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
