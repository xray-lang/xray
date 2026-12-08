/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Indexed matrix fields bind the completed array to its declared field path. */

typedef struct JsonRestMatrixStage {
    const XrXirInstruction *capture, *replay;
    uint32_t offset;
} JsonRestMatrixStage;

typedef struct JsonRestMatrixProof {
    const XrXirModule *module;
    const XrXirConstruction *construction;
    const XrXirFunction *body;
    const uint32_t *document;
    const JsonRestMatrixStage *stage;
    uint32_t owner, remaining, progress;
    XrCompileRequestControl *control;
} JsonRestMatrixProof;

typedef struct JsonRestMatrixField {
    const struct JsonRestMatrixField *parent;
    XrXirType record;
    uint32_t ordinal;
} JsonRestMatrixField;

static XrXirStatus json_rest_matrix_step(JsonRestMatrixProof *proof) {
    if (!proof->remaining) return XR_XIR_BUDGET;
    --proof->remaining;
    return xir_receive_step(proof->control, &proof->progress);
}

static XrXirStatus json_rest_matrix_field_token(JsonRestMatrixProof *proof, const JsonRestMatrixField *field,
    uint32_t token, uint32_t before) {
    const XrXirFunction *body = proof->body;
    while (field) {
        XrXirStatus status = json_rest_matrix_step(proof);
        if (status != XR_XIR_OK) return status;
        const XrXirInstruction *selected = json_class_reader_value(body, token, before);
        if (!selected || selected->op != XR_XIR_ARRAY_GET || selected->type != XR_XIR_I64) return XR_XIR_BAD_TYPE;
        uint32_t point = (uint32_t)(selected - body->instructions);
        const XrXirInstruction *ordinal = json_class_reader_value(body, selected->args[1], point);
        if (!ordinal || ordinal->op != XR_XIR_CONST_INT || ordinal->type != XR_XIR_I64 ||
            ordinal->immediate != field->ordinal) return XR_XIR_BAD_TYPE;
        uint32_t vector = selected->args[0];
        if (!field->parent && !proof->stage) return vector == proof->document[2] ? XR_XIR_OK : XR_XIR_BAD_TYPE;
        const XrXirInstruction *scanner = json_class_reader_value(body, vector, point);
        if (!scanner || scanner->type != body->instructions[1].type || !json_rest_reader_call(proof->module,
                body, scanner, proof->owner, "jsonParseRestNestedTokens", 6)) return XR_XIR_BAD_TYPE;
        const uint32_t *inputs = body->operands + scanner->args[0];
        if (inputs[0] != proof->document[0] || inputs[1] != proof->document[1] || inputs[5] != 1)
            return XR_XIR_BAD_TYPE;
        const XrXirTypeNode *record = xr_xir_type_node(proof->module->types, field->record);
        const XrXirNominalTable *nominals = proof->module->types->nominals;
        if (!record || !nominals || !nominals->declarations || record->nominal.declaration >= nominals->count) return XR_XIR_BAD_TYPE;
        uint32_t count = nominals->declarations[record->nominal.declaration].field_count;
        if (count > proof->remaining) return XR_XIR_BUDGET;
        proof->remaining -= count;
        status = json_array_reader_fields(proof->module, proof->construction, body, scanner, 3,
            field->record, proof->control);
        if (status != XR_XIR_OK) return status;
        if (!field->parent) return inputs[2] == proof->stage->offset ? XR_XIR_OK : XR_XIR_BAD_TYPE;
        token = inputs[2];
        before = vector - body->parameter_count;
        field = field->parent;
    }
    return XR_XIR_BAD_TYPE;
}

/* Both matrix and Map preparation use an empty array and an exact cursor. */
static bool json_rest_array_stage(const XrXirTypes *types, const XrXirFunction *body, const XrXirInstruction *scan,
    XrXirType type, JsonRecordArrayLoop *loop) {
    uint32_t first = (uint32_t)(scan - body->instructions);
    uint32_t block = json_class_reader_block(body, first);
    if (block >= body->block_count) return false;
    const XrXirInstruction *end = json_class_reader_end(body, block);
    if (!end || end - scan != 7) return false;
    const XrXirInstruction *seed = scan + 1;
    return seed->type == type && json_array_reader_place(types, body, seed) &&
        seed[3].op == XR_XIR_CONST_INT && seed[3].type == XR_XIR_I64 && !seed[3].immediate &&
        seed[4].op == XR_XIR_ARRAY_LEN && seed[4].type == XR_XIR_I64 && seed[4].args[0] == json_array_reader_id(body, scan) &&
        json_array_reader_cell(types, body, seed + 5, seed + 3) && end->op == XR_XIR_JUMP && end->targets[0] == block + 1 &&
        json_array_reader_loop(body, block + 1, json_array_reader_id(body, seed + 5), json_array_reader_id(body, seed + 4), loop) &&
        loop->row < loop->step;
}

/* The cursor, store and appended value are the ones used by the returned
 * array. The leaf reader feeds one row at the current cursor. */
static XrXirStatus json_rest_matrix_rows(JsonRestMatrixProof *proof, const XrXirInstruction *scan,
    uint32_t token, XrXirType matrix, unsigned depth, const XrXirInstruction **output) {
    XrXirStatus status = json_rest_matrix_step(proof);
    if (status != XR_XIR_OK) return status;
    const XrXirModule *module = proof->module;
    const XrXirFunction *body = proof->body;
    const XrXirTypes *types = module->types;
    XrXirType element = xr_xir_array_element(types, matrix);
    if (!depth || !element) return XR_XIR_BAD_TYPE;
    const char *reader = "jsonParseRestArrayEntries";
    switch (element) {
    case XR_XIR_I64: reader = "jsonParseRestIntArray"; break;
    case XR_XIR_STRING: reader = "jsonParseRestStringArray"; break;
    case XR_XIR_BOOL: reader = "jsonParseRestBoolArray"; break;
    case XR_XIR_F64: reader = "jsonParseRestFloatArray"; break;
    default: break;
    }
    bool leaf = xr_xir_json_implicit_scalar(element);
    if (scan->type != (leaf ? matrix : body->instructions[1].type) ||
        !json_rest_reader_call(module, body, scan, proof->owner, reader, 3)) return XR_XIR_BAD_TYPE;
    const uint32_t *inputs = body->operands + scan->args[0];
    if (inputs[0] != proof->document[0] || inputs[1] != proof->document[1] || inputs[2] != token)
        return XR_XIR_BAD_TYPE;
    if (leaf) {
        *output = scan;
        return XR_XIR_OK;
    }

    JsonRecordArrayLoop loop;
    if (!json_rest_array_stage(types, body, scan, matrix, &loop)) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *seed = scan + 1;
    const XrXirBlock *row = &body->blocks[loop.row];
    if (row->count < 2 || row->first > body->instruction_count || row->count > body->instruction_count - row->first)
        return XR_XIR_BAD_TYPE;
    const XrXirInstruction *selected = &body->instructions[row->first];
    if (selected->op != XR_XIR_ARRAY_GET || selected->type != XR_XIR_I64 ||
        selected->args[0] != json_array_reader_id(body, scan) || selected->args[1] != loop.index)
        return XR_XIR_BAD_TYPE;
    const XrXirInstruction *item;
    status = json_rest_matrix_rows(proof, selected + 1, json_array_reader_id(body, selected), element, depth - 1, &item);
    if (status != XR_XIR_OK) return status;
    const XrXirInstruction *end = json_class_reader_end(body, loop.step - 1);
    if (!end || end - item != 2 || end[-1].op != XR_XIR_ARRAY_PUSH ||
        end[-1].args[0] != json_array_reader_id(body, seed + 2) ||
        end[-1].args[1] != json_array_reader_id(body, item) || end->op != XR_XIR_JUMP || end->targets[0] != loop.step)
        return XR_XIR_BAD_TYPE;
    const XrXirBlock *done = &body->blocks[loop.done];
    if (!done->count || done->first >= body->instruction_count) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *value = &body->instructions[done->first];
    if (value->op != XR_XIR_CELL_READ || value->type != matrix || value->args[0] != json_array_reader_id(body, seed + 1))
        return XR_XIR_BAD_TYPE;
    *output = value;
    return XR_XIR_OK;
}

/* Defaults and nullable fields stage the same decoded payload beneath their
 * synthesized joins. Only the declaration's own fallback can replace it. */
static const XrXirInstruction *json_rest_matrix_supplied(const XrXirFunction *body, const XrXirInstruction *value,
    uint32_t fallback) {
    for (unsigned step = 0; value && step < 8; ++step) {
        uint32_t before = (uint32_t)(value - body->instructions);
        if (value->op == XR_XIR_NULLABLE_SOME || value->op == XR_XIR_NULLABLE_UNWRAP) {
            value = json_class_reader_value(body, value->args[0], before);
            continue;
        }
        if (value->op != XR_XIR_PHI) return value;
        if (!json_array_reader_arguments(body, value, 4)) return NULL;
        const XrXirInstruction *present = NULL;
        for (uint32_t arm = 1; arm < 4; arm += 2) {
            const XrXirInstruction *input = json_class_reader_value(body, body->operands[value->args[0] + arm], before);
            if (!input) return NULL;
            if (input->op == XR_XIR_NULLABLE_NONE || (fallback && input->op == XR_XIR_CALL &&
                    input->immediate == fallback - 1 && !input->args[1])) continue;
            if (present) return NULL;
            present = input;
        }
        value = present;
    }
    return NULL;
}

static XrXirStatus json_rest_matrix_fields(JsonRestMatrixProof *, const XrXirInstruction *,
    const JsonRestMatrixField *, const uint32_t *, unsigned);

#include "xxir_json_rest_staged_map_verify.inc.c"

static XrXirStatus json_rest_matrix_fields(JsonRestMatrixProof *proof, const XrXirInstruction *record,
    const JsonRestMatrixField *parent, const uint32_t *parameters, unsigned depth) {
    XrXirStatus status = json_rest_matrix_step(proof);
    if (status != XR_XIR_OK) return status;
    const XrXirTypes *types = proof->module->types;
    const XrXirFunction *body = proof->body;
    bool derived = xr_xir_type_is_class(types, record->type);
    if (!depth || record->op != (derived ? XR_XIR_CALL : XR_XIR_STRUCT_NEW) ||
        (!derived && !xr_xir_type_is_struct(types, record->type))) return XR_XIR_BAD_TYPE;
    const XrXirTypeNode *node = xr_xir_type_node(types, record->type);
    if (!node) return XR_XIR_BAD_TYPE;
    const XrXirConstructionRow *row = xr_xir_compile_construction_row(proof->construction, node->nominal.declaration);
    if (!row || (row->field_count && (!row->field_initializers || (derived && !parameters))) ||
        !json_array_reader_arguments(body, record, row->field_count)) return XR_XIR_BAD_TYPE;
    uint32_t before = (uint32_t)(record - body->instructions);
    for (uint32_t ordinal = 0; ordinal < row->field_count; ++ordinal) {
        status = json_rest_matrix_step(proof);
        if (status != XR_XIR_OK) return status;
        uint32_t operand = parameters ? parameters[ordinal] : ordinal;
        if (operand >= row->field_count) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *value = json_class_reader_value(body, body->operands[record->args[0] + operand], before);
        if (!value) return XR_XIR_BAD_TYPE;
        XrXirType type = xr_xir_nullable_element(types, value->type);
        if (!type) type = value->type;
        XrXirType leaf = xir_json_scalar_tree_leaf(types, type);
        if (xr_xir_type_is_nullable(types, leaf)) return XR_XIR_BAD_TYPE;
        bool matrix = leaf != XR_XIR_UNIT;
        XrXirType map = xir_json_record_map_element(types, type);
        if (map) {
            bool needs_stage = false;
            status = json_rest_staged_has_matrix(proof, map, depth - 1, &needs_stage);
            if (status != XR_XIR_OK) return status;
            if (!needs_stage) continue;
        }
        if (!matrix && !map && !xr_xir_type_is_struct(types, type)) continue;
        value = json_rest_matrix_supplied(body, value, row->field_initializers[ordinal]);
        if (!value || (!matrix && value->type != type)) return XR_XIR_BAD_TYPE;
        JsonRestMatrixField field = {parent, record->type, ordinal};
        if (map) {
            status = json_rest_indexed_map_fields(proof, value, map, &field, depth - 1);
            if (status != XR_XIR_OK) return status;
            continue;
        }
        if (!matrix) {
            status = json_rest_matrix_fields(proof, value, &field, NULL, depth - 1);
            if (status != XR_XIR_OK) return status;
            continue;
        }
        if (proof->stage) {
            value = json_rest_staged_matrix_capture(proof, value);
            if (!value) return XR_XIR_BAD_TYPE;
        }
        if (value->op != XR_XIR_CELL_READ || value->type != type) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *store = json_class_reader_value(body, value->args[0], (uint32_t)(value - body->instructions));
        if (!store || store - body->instructions < 2) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *scan = store - 2, *output;
        if (!json_rest_reader_call(proof->module, body, scan, proof->owner, "jsonParseRestArrayEntries", 3))
            return XR_XIR_BAD_TYPE;
        uint32_t token = body->operands[scan->args[0] + 2];
        status = json_rest_matrix_rows(proof, scan, token, type, depth - 1, &output);
        if (status != XR_XIR_OK) return status;
        if (output != value) return XR_XIR_BAD_TYPE;
        status = json_rest_matrix_field_token(proof, &field, token, (uint32_t)(scan - body->instructions));
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
