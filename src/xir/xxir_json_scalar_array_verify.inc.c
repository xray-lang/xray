/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Admit the closed lexical scalar array worker owned by JSON.parse. */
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
    XrXirType payload = xir_json_scalar_tree_payload(module->types, body->result);
    uint32_t first = 0, limit = body->block_count;
    if (payload != body->result) {
        if (!json_collection_reader_null_guard(module, owner, body, &limit)) return XR_XIR_BAD_TYPE;
        first = 1;
    }
    const XrXirInstruction *scan = json_array_reader_block(body, first, 1);
    if (!scan || scan->op != XR_XIR_INVOKE || scan->immediate < 0 || (uint64_t)scan->immediate >= module->function_count ||
        xir_json_array_element(module->types, scan->type) != XR_XIR_STRING ||
        !json_codec_reader(module, (uint32_t)scan->immediate, owner, scan->type, body->error_type, "jsonParseRecordArrayTokens") ||
        !json_array_reader_arguments(body, scan, 1) || body->operands[scan->args[0]]) return XR_XIR_BAD_TYPE;

    uint32_t done;
    XrXirType scalar = xir_json_scalar_tree_leaf(module->types, payload);
    XrXirStatus status = json_array_reader_scalar_tree(module->types, site, body, first, limit, 128,
        scalar, &done, control, &progress);
    if (status != XR_XIR_OK) return status;
    if (first) return json_collection_reader_nullable_return(body, payload, done, limit) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    const XrXirInstruction *finish = json_array_reader_block(body, done, 2);
    return done == body->block_count - 1 && finish && finish[0].type == body->result && finish[1].op == XR_XIR_RETURN &&
        finish[1].args[0] == json_array_reader_id(body, finish) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
