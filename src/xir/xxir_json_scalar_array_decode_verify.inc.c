/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Verify the private materialized scalar array workers owned by JSON. */

static bool json_materialized_array_arm(const XrXirFunction *body, const XrXirInstruction *ops,
    uint32_t input, XrXirJsonArm arm) {
    return ops[0].op == XR_XIR_ENUM_TAG && ops[0].type == XR_XIR_I64 && ops[0].args[0] == input &&
        ops[1].op == XR_XIR_CONST_INT && ops[1].type == XR_XIR_I64 && ops[1].immediate == (int64_t)arm &&
        ops[2].op == XR_XIR_EQ_INT && ops[2].args[0] == json_array_reader_id(body, ops) &&
        ops[2].args[1] == json_array_reader_id(body, ops + 1);
}

static bool json_materialized_array_test(const XrXirFunction *body, uint32_t block, uint32_t offset,
    uint32_t input, XrXirJsonArm arm, uint32_t mismatch) {
    const XrXirInstruction *begin = json_array_reader_block(body, block, offset + 4);
    if (!begin) return false;
    const XrXirInstruction *ops = begin + offset;
    return json_materialized_array_arm(body, ops, input, arm) && ops[3].op == XR_XIR_BRANCH &&
        ops[3].args[0] == json_array_reader_id(body, ops + 2) && ops[3].targets[0] == block + 1 && ops[3].targets[1] == mismatch;
}

static bool json_materialized_array_phi(const XrXirFunction *body, const XrXirInstruction *phi, XrXirType type,
    uint32_t first_block, const XrXirInstruction *first, uint32_t second_block, const XrXirInstruction *second) {
    if (phi->op != XR_XIR_PHI || phi->type != type || !json_array_reader_arguments(body, phi, 4)) return false;
    const uint32_t *operands = body->operands + phi->args[0];
    return operands[0] == first_block && operands[1] == json_array_reader_id(body, first) &&
        operands[2] == second_block && operands[3] == json_array_reader_id(body, second);
}

static const XrXirInstruction *json_materialized_array_null_guard(const XrXirFunction *body, uint32_t block,
    uint32_t offset, uint32_t input, XrXirType target, uint32_t absent) {
    const XrXirInstruction *start = json_array_reader_block(body, block, offset + 5);
    if (!start) return NULL;
    const XrXirInstruction *guard = start + offset;
    return json_materialized_array_arm(body, guard, input, XR_XIR_JSON_NULL_ARM) &&
        guard[3].op == XR_XIR_NULLABLE_NONE && guard[3].type == target && guard[4].op == XR_XIR_BRANCH &&
        guard[4].args[0] == json_array_reader_id(body, guard + 2) && guard[4].targets[0] == absent &&
        guard[4].targets[1] == block + 1 ? guard + 3 : NULL;
}

static bool json_materialized_array_wrap(const XrXirFunction *body, const XrXirInstruction *ops, XrXirType type,
    uint32_t target) {
    return ops[1].op == XR_XIR_NULLABLE_SOME && ops[1].type == type && ops[1].args[0] == json_array_reader_id(body, ops) &&
        ops[2].op == XR_XIR_JUMP && ops[2].targets[0] == target;
}

static bool json_materialized_array_optional_item(const XrXirTypes *types, const XrXirFunction *body,
    uint32_t block, uint32_t input, XrXirType element, XrXirType payload, uint32_t mismatch, uint32_t *append) {
    if (!xr_xir_json_implicit_scalar(payload)) return false;
    uint32_t present = block + 2, join = block + 3;
    const XrXirInstruction *none = json_materialized_array_null_guard(body, block, 1, input, element, join);
    XrXirJsonArm arm = xr_xir_json_inject_arm(types, payload);
    if (!none || !json_materialized_array_test(body, block + 1, 0, input, arm, mismatch)) return false;
    const XrXirInstruction *some = json_array_reader_block(body, present, 3);
    const XrXirInstruction *phi = json_array_reader_block(body, join, 3);
    if (!some || !phi || some[0].op != XR_XIR_ENUM_GET || some[0].type != payload ||
        some[0].immediate != (int64_t)arm || some[0].args[0] != input ||
        !json_materialized_array_wrap(body, some, element, join) ||
        !json_materialized_array_phi(body, phi, element, block, none, present, some + 1)) return false;
    *append = join;
    return true;
}

/* Each inner loop reads a child from the checked Array arm of its parent.
 * Only a successful append changes the loop's private destination. */
static XrXirStatus json_materialized_array_rows(const XrXirTypes *types, const XrXirFunction *body,
    uint32_t block, uint32_t offset, uint32_t input, XrXirType type, uint32_t limit, uint32_t mismatch,
    unsigned depth, uint32_t *complete, const XrXirJsonDecodeProviders *map_readers,
    XrCompileRequestControl *control, uint32_t *progress) {
    XrXirStatus status = xir_receive_step(control, progress);
    if (status != XR_XIR_OK) return status;
    if (!depth || block >= limit || limit - block < 3 ||
        !json_materialized_array_test(body, block, offset, input, XR_XIR_JSON_ARRAY_ARM, mismatch)) return XR_XIR_BAD_TYPE;

    const XrXirInstruction *seed = json_array_reader_block(body, block + 1, 8);
    if (!seed || seed[0].op != XR_XIR_ENUM_GET || seed[0].immediate != XR_XIR_JSON_ARRAY_ARM || seed[0].args[0] != input ||
        !xr_xir_json_array_type(types, seed[0].type) || seed[1].type != type || !json_array_reader_place(types, body, seed + 1) ||
        seed[4].op != XR_XIR_CONST_INT || seed[4].type != XR_XIR_I64 || seed[4].immediate ||
        seed[5].op != XR_XIR_ARRAY_LEN || seed[5].type != XR_XIR_I64 || seed[5].args[0] != json_array_reader_id(body, seed) ||
        !json_array_reader_cell(types, body, seed + 6, seed + 4) || seed[7].op != XR_XIR_JUMP || seed[7].targets[0] != block + 2)
        return XR_XIR_BAD_TYPE;

    JsonRecordArrayLoop loop;
    if (!json_array_reader_loop(body, block + 2, json_array_reader_id(body, seed + 6), json_array_reader_id(body, seed + 5),
            &loop) || loop.done >= limit) return XR_XIR_BAD_TYPE;
    XrXirType element = xr_xir_array_element(types, type);
    XrXirType nullable = xr_xir_nullable_element(types, element);
    const bool scalar_map = xir_json_scalar_map_array_element(types, type) != XR_XIR_UNIT;
    const XrXirInstruction *row = json_array_reader_block(body, loop.row, scalar_map ? 4 : nullable ? 6 : 5);
    if (!row || row[0].op != XR_XIR_ARRAY_GET || row[0].type != XR_XIR_JSON_VALUE ||
        row[0].args[0] != json_array_reader_id(body, seed) || row[0].args[1] != loop.index) return XR_XIR_BAD_TYPE;
    uint32_t item = json_array_reader_id(body, row), child;
    const bool scalar = xr_xir_json_implicit_scalar(element);
    const XrXirJsonArm arm = xr_xir_json_inject_arm(types, element);
    if (scalar) {
        if (!json_materialized_array_test(body, loop.row, 1, item, arm, mismatch)) return XR_XIR_BAD_TYPE;
        child = loop.row + 1;
    } else if (nullable) {
        if (!json_materialized_array_optional_item(types, body, loop.row, item, element, nullable, mismatch, &child))
            return XR_XIR_BAD_TYPE;
    } else if (scalar_map) {
        const XrXirInstruction *call = row + 1;
        if (!map_readers || call->op != XR_XIR_CALL || !json_array_reader_arguments(body, call, 2) ||
            xr_xir_nullable_element(types, call->type) != element) return XR_XIR_BAD_TYPE;
        uint32_t reader = xir_json_decode_exact_provider(types, call->type, XR_XIR_JSON_DECODE_VALUE, map_readers);
        const uint32_t *operands = body->operands + call->args[0];
        if (reader == UINT32_MAX || call->immediate != reader || operands[0] != item || operands[1] != 1 ||
            row[2].op != XR_XIR_NULLABLE_IS_SOME || row[2].args[0] != json_array_reader_id(body, call) ||
            row[3].op != XR_XIR_BRANCH || row[3].args[0] != json_array_reader_id(body, row + 2) ||
            row[3].targets[0] != loop.row + 1 || row[3].targets[1] != mismatch) return XR_XIR_BAD_TYPE;
        child = loop.row + 1;
    } else {
        status = json_materialized_array_rows(types, body, loop.row, 1, item, element, loop.step, mismatch,
            depth - 1, &child, map_readers, control, progress);
        if (status != XR_XIR_OK) return status;
    }

    const XrXirInstruction *append = json_array_reader_block(body, child, 3);
    if (!append || child + 1 != loop.step || append[0].type != element ||
        (scalar && (append[0].op != XR_XIR_ENUM_GET || append[0].immediate != (int64_t)arm ||
            append[0].args[0] != item)) ||
        (scalar_map && (append[0].op != XR_XIR_NULLABLE_UNWRAP || append[0].args[0] != json_array_reader_id(body, row + 1))) ||
        append[1].op != XR_XIR_ARRAY_PUSH ||
        append[1].args[0] != json_array_reader_id(body, seed + 3) || append[1].args[1] != json_array_reader_id(body, append) ||
        append[2].op != XR_XIR_JUMP || append[2].targets[0] != loop.step) return XR_XIR_BAD_TYPE;

    const XrXirInstruction *result = &body->instructions[body->blocks[loop.done].first];
    if (result->op != XR_XIR_CELL_READ || result->type != type ||
        result->args[0] != json_array_reader_id(body, seed + 2)) return XR_XIR_BAD_TYPE;
    *complete = loop.done;
    return XR_XIR_OK;
}

static XrXirStatus json_materialized_array_blocks(const XrXirFunction *body, XrCompileRequestControl *control) {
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
    return XR_XIR_OK;
}

static XrXirStatus json_scalar_array_decode_verify(const XrXirTypes *types, const XrXirFunction *body,
    XrXirOp kind, XrXirType target, const XrXirJsonDecodeProviders *map_readers, XrCompileRequestControl *control) {
    XrXirStatus checked = json_materialized_array_blocks(body, control);
    if (checked != XR_XIR_OK) return checked;
    uint32_t progress = 0;
    if (kind == XR_XIR_JSON_DECODE_OBJECT) {
        const XrXirInstruction *none = json_array_reader_block(body, 0, 2);
        return body->block_count == 1 && none && none[0].op == XR_XIR_NULLABLE_NONE && none[0].type == body->result &&
            none[1].op == XR_XIR_RETURN && none[1].args[0] == json_array_reader_id(body, none) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    }
    if (kind != XR_XIR_JSON_DECODE_VALUE || body->block_count < 4) return XR_XIR_BAD_TYPE;

    XrXirType payload = xir_json_materialized_array_payload(types, target);
    bool nullable = payload != target;
    uint32_t join = body->block_count - 1, mismatch = join - 1, present = mismatch - 1;
    uint32_t first = nullable ? 1 : 0, done;
    const XrXirInstruction *explicit_null = nullable ?
        json_materialized_array_null_guard(body, 0, 0, 0, target, present) : NULL;
    if (nullable && !explicit_null) return XR_XIR_BAD_TYPE;
    XrXirStatus status = json_materialized_array_rows(types, body, first, 0, 0, payload, nullable ? present : mismatch,
        mismatch, 128, &done, map_readers, control, &progress);
    if (status != XR_XIR_OK) return status;

    const XrXirInstruction *wrap = json_array_reader_block(body, done, 3);
    if (!wrap || done + 1 != (nullable ? present : mismatch) ||
        !json_materialized_array_wrap(body, wrap, nullable ? target : body->result, nullable ? present : join)) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *publish = wrap;
    if (nullable) {
        publish = json_array_reader_block(body, present, 3);
        if (!publish || !json_materialized_array_phi(body, publish, target, 0, explicit_null, done, wrap + 1) ||
            !json_materialized_array_wrap(body, publish, body->result, join)) return XR_XIR_BAD_TYPE;
    }
    const XrXirInstruction *none = json_array_reader_block(body, mismatch, 2), *result = json_array_reader_block(body, join, 2);
    return none && result && none[0].op == XR_XIR_NULLABLE_NONE && none[0].type == body->result &&
        none[1].op == XR_XIR_JUMP && none[1].targets[0] == join &&
        json_materialized_array_phi(body, result, body->result, present, publish + 1, mismatch, none) &&
        result[1].op == XR_XIR_RETURN && result[1].args[0] == json_array_reader_id(body, result) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
