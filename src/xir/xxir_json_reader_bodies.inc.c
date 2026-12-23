/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_json_reader_bodies.inc.c - Generated readers without their releases
 *
 * KEY CONCEPT:
 *   A generated reader is authenticated by the exact place of every operation.
 *   A release computes nothing, and the release rules have a check of their
 *   own, so the comparison reads a copy of the reader that leaves them out.
 */
typedef struct JsonReaderBodies {
    XrXirModule module;
    XrXirFunction *functions;
    void **storage; /* By reader. */
    uint32_t count;
} JsonReaderBodies;

static void json_reader_bodies_free(JsonReaderBodies *view) {
    for (uint32_t r = 0; view->storage && r < view->count; ++r) xr_compile_resources_free(view->storage[r]);
    xr_compile_resources_free(view->storage);
    xr_compile_resources_free(view->functions);
    *view = (JsonReaderBodies) {0};
}

/* The body has not been verified yet, so what the copy follows is checked first. */
static bool json_reader_closed(const XrXirFunction *body) {
    if (body->operand_count && !body->operands) return false;
    for (uint32_t b = 0; b < body->block_count; ++b)
        if (!json_class_reader_end(body, b)) return false;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        if (op->op <= XR_XIR_INVALID || op->op >= XR_XIR_OP_COUNT) return false;
        if (xr_xir_op_uses_operand_table(op->op) && (op->args[0] > body->operand_count ||
            op->args[1] > body->operand_count - op->args[0])) return false;
        if ((op->op == XR_XIR_INVOKE_RESULT || op->op == XR_XIR_INVOKE_ERROR || op->op == XR_XIR_INVOKE_DISCARD) &&
            (op->immediate < 0 || (uint64_t) op->immediate >= body->instruction_count)) return false;
    }
    return true;
}

/* MAP gives each instruction its number without the releases before it. */
static uint32_t json_reader_value(const XrXirFunction *body, const uint32_t *map, uint32_t value) {
    if (value < body->parameter_count || value - body->parameter_count >= body->instruction_count) return value;
    return body->parameter_count + map[value - body->parameter_count];
}

static XrXirStatus json_reader_without_releases(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirFunction *body, uint32_t releases, XrXirFunction *out, void **storage) {
    uint32_t kept = body->instruction_count - releases;
    uint64_t bytes = (uint64_t) kept * sizeof(XrXirInstruction) + (uint64_t) body->block_count * sizeof(XrXirBlock) +
        ((uint64_t) body->operand_count + body->instruction_count) * sizeof(uint32_t);
    XrXirStatus status = XR_XIR_OK;
    if (bytes > SIZE_MAX) return XR_XIR_BUDGET;
    if (!json_reader_closed(body)) return XR_XIR_BAD_STRUCTURE;
    _Static_assert(_Alignof(XrXirInstruction) >= _Alignof(XrXirBlock) && _Alignof(XrXirBlock) >= _Alignof(uint32_t),
        "one allocation keeps the arrays in the order of their alignment");
    XrXirInstruction *instructions = *storage = xir_compile_alloc(context, (size_t) bytes, &status);
    if (!instructions) return status;
    XrXirBlock *blocks = (XrXirBlock *) (instructions + kept);
    uint32_t *operands = (uint32_t *) (blocks + body->block_count), *map = operands + body->operand_count;
    for (uint32_t i = 0, next = 0; i < body->instruction_count; ++i) {
        map[i] = next;
        next += body->instructions[i].op != XR_XIR_RELEASE;
    }
    if (body->operand_count) memcpy(operands, body->operands, body->operand_count * sizeof(*operands));
    for (uint32_t b = 0; b < body->block_count; ++b) {
        const XrXirBlock *block = &body->blocks[b];
        blocks[b] = *block;
        blocks[b].first = map[block->first];
        blocks[b].count = map[block->first + block->count - 1] + 1 - blocks[b].first;
    }
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        XrXirInstruction op = body->instructions[i];
        if (op.op == XR_XIR_RELEASE) continue;
        uint32_t count = xir_instruction_operand_count(body, &op, module);
        uint32_t *ids = xr_xir_op_uses_operand_table(op.op) ? operands + op.args[0] : op.args;
        for (uint32_t a = op.op == XR_XIR_PHI; a < count; a += op.op == XR_XIR_PHI ? 2 : 1)
            ids[a] = json_reader_value(body, map, ids[a]);
        if (op.op == XR_XIR_CALL_INDIRECT || op.op == XR_XIR_INVOKE_INDIRECT)
            op.immediate = json_reader_value(body, map, (uint32_t) op.immediate);
        if (op.op == XR_XIR_INVOKE_RESULT || op.op == XR_XIR_INVOKE_ERROR || op.op == XR_XIR_INVOKE_DISCARD)
            op.immediate = map[op.immediate];
        instructions[map[i]] = op;
    }
    *out = *body;
    out->instructions = instructions;
    out->instruction_count = kept;
    out->blocks = blocks;
    out->operands = body->operand_count ? operands : body->operands;
    return XR_XIR_OK;
}

/* The module with those readers in place of its own; without any release it
 * is the module itself. */
static XrXirStatus json_reader_bodies(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirJsonRecordReader *rows, uint32_t count, JsonReaderBodies *view) {
    XrXirStatus status = XR_XIR_OK;
    *view = (JsonReaderBodies) {.module = *module, .count = count};
    for (uint32_t r = 0; r < count && status == XR_XIR_OK; ++r) {
        if (rows[r].function >= module->function_count) return XR_XIR_BAD_STRUCTURE;
        const XrXirFunction *body = &module->functions[rows[r].function];
        uint32_t releases = 0;
        if (!body->instructions || !body->blocks) return XR_XIR_BAD_TYPE;
        for (uint32_t i = 0; i < body->instruction_count; ++i) releases += body->instructions[i].op == XR_XIR_RELEASE;
        if (!releases) continue;
        if (!view->functions) {
            view->storage = xir_compile_calloc(context, count, sizeof(*view->storage), &status);
            view->functions = view->storage ? xir_compile_calloc(context, module->function_count,
                sizeof(*view->functions), &status) : NULL;
            if (!view->functions) return status;
            memcpy(view->functions, module->functions, module->function_count * sizeof(*view->functions));
            view->module.functions = view->functions;
        }
        status = json_reader_without_releases(context, module, body, releases, &view->functions[rows[r].function],
            &view->storage[r]);
    }
    return status;
}
