/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Checked record collection readers stage every row before publishing any records. */
#include "xxir_type_match_internal.h"

typedef struct JsonRecordArrayLoop {
    uint32_t row, step, done, index;
} JsonRecordArrayLoop;

static uint32_t json_array_reader_id(const XrXirFunction *body, const XrXirInstruction *op) {
    return body->parameter_count + (uint32_t)(op - body->instructions);
}

static const XrXirInstruction *json_array_reader_block(const XrXirFunction *body, uint32_t block, uint32_t count) {
    if (block >= body->block_count || body->blocks[block].count != count || !json_class_reader_end(body, block))
        return NULL;
    return &body->instructions[body->blocks[block].first];
}

static bool json_array_reader_cell(const XrXirTypes *types, const XrXirFunction *body,
    const XrXirInstruction *cell, const XrXirInstruction *seed) {
    return cell->op == XR_XIR_CELL_NEW && cell->args[0] == json_array_reader_id(body, seed) &&
        xr_xir_cell_element(types, cell->type) == seed->type;
}

static bool json_collection_reader_place(const XrXirTypes *types, const XrXirFunction *body,
    const XrXirInstruction *ops, XrXirOp build) {
    return ops[0].op == build && !ops[0].args[1] && json_array_reader_cell(types, body, ops + 1, ops) &&
        ops[2].op == XR_XIR_CELL_PLACE && ops[2].type == ops[0].type && ops[2].args[0] == json_array_reader_id(body, ops + 1);
}

static bool json_array_reader_place(const XrXirTypes *types, const XrXirFunction *body,
    const XrXirInstruction *ops) {
    return json_collection_reader_place(types, body, ops, XR_XIR_ARRAY_NEW);
}

static bool json_array_reader_loop(const XrXirFunction *body, uint32_t head, uint32_t cursor, uint32_t length,
    JsonRecordArrayLoop *loop) {
    const XrXirInstruction *guard = json_array_reader_block(body, head, 3);
    if (!guard || guard[0].op != XR_XIR_CELL_READ || guard[0].type != XR_XIR_I64 || guard[0].args[0] != cursor ||
        guard[1].op != XR_XIR_LT_INT || guard[1].args[0] != json_array_reader_id(body, guard) || guard[1].args[1] != length ||
        guard[2].op != XR_XIR_BRANCH || guard[2].args[0] != json_array_reader_id(body, guard + 1) ||
        guard[2].targets[0] != head + 1 || guard[2].targets[1] <= head + 2 || guard[2].targets[1] >= body->block_count)
        return false;
    *loop = (JsonRecordArrayLoop){head + 1, guard[2].targets[1] - 1, guard[2].targets[1], json_array_reader_id(body, guard)};
    const XrXirInstruction *step = json_array_reader_block(body, loop->step, 4);
    return step && step[0].op == XR_XIR_CONST_INT && step[0].type == XR_XIR_I64 && step[0].immediate == 1 &&
        step[1].op == XR_XIR_ADD_INT && step[1].args[0] == loop->index && step[1].args[1] == json_array_reader_id(body, step) &&
        step[2].op == XR_XIR_CELL_WRITE && step[2].args[0] == cursor && step[2].args[1] == json_array_reader_id(body, step + 1) &&
        step[3].op == XR_XIR_JUMP && step[3].targets[0] == head;
}

static bool json_array_reader_arguments(const XrXirFunction *body, const XrXirInstruction *invoke,
    unsigned count) {
    return !invoke->type_arguments[0] && !invoke->type_arguments[1] && invoke->args[1] == count &&
        invoke->args[0] <= body->operand_count && count <= body->operand_count - invoke->args[0] &&
        (!count || body->operands);
}

static const XrXirInstruction *json_array_reader_seed(const XrXirTypes *types, const XrXirFunction *body,
    const XrXirInstruction *scan) {
    const XrXirInstruction *stage = json_array_reader_block(body, scan->targets[0], 8);
    return stage && stage[0].op == XR_XIR_INVOKE_RESULT && stage[0].type == scan->type &&
        stage[0].immediate == (uint32_t)(scan - body->instructions) && json_array_reader_place(types, body, stage + 1) &&
        stage[4].op == XR_XIR_CONST_INT && stage[4].type == XR_XIR_I64 && !stage[4].immediate &&
        stage[5].op == XR_XIR_ARRAY_LEN && stage[5].type == XR_XIR_I64 && stage[5].args[0] == json_array_reader_id(body, stage) &&
        json_array_reader_cell(types, body, stage + 6, stage + 4) && stage[7].op == XR_XIR_JUMP &&
        stage[7].targets[0] == scan->targets[0] + 1 ? stage : NULL;
}

static XrXirType json_array_reader_bound_type(const XrXirTypeNode *node, XrXirType type) {
    uint32_t parameter = (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE;
    return (uint32_t)type >= XR_XIR_TYPE_PARAMETER_BASE && (uint32_t)type < XR_XIR_TYPE_PARAMETER_LIMIT &&
        node->nominal.arguments && parameter < node->nominal.argument_count ? node->nominal.arguments[parameter] : type;
}

static XrXirType json_array_reader_field_type(const XrXirTypeNode *node, const XrXirNominalDeclaration *nominal,
    uint32_t ordinal) {
    return node->nominal.field_count ? node->nominal.fields[ordinal] :
        json_array_reader_bound_type(node, nominal->fields[ordinal].type);
}

static XrXirStatus json_array_reader_fields(const XrXirModule *module, const XrXirConstruction *construction,
    const XrXirFunction *body, const XrXirInstruction *scanner, unsigned key_argument, XrXirType schema,
    XrCompileRequestControl *control) {
    if (key_argument + 1 >= scanner->args[1] || !json_array_reader_arguments(body, scanner, scanner->args[1]) ||
        (!xr_xir_type_is_struct(module->types, schema) && !xr_xir_type_is_class(module->types, schema)))
        return XR_XIR_BAD_TYPE;
    const XrXirTypeNode *node = xr_xir_type_node(module->types, schema);
    const XrXirNominalTable *nominals = module->types->nominals;
    if (!node || !nominals || !nominals->declarations || node->nominal.declaration >= nominals->count)
        return XR_XIR_BAD_TYPE;
    const XrXirNominalDeclaration *nominal = &nominals->declarations[node->nominal.declaration];
    const XrXirConstructionRow *row = xr_xir_compile_construction_row(construction, node->nominal.declaration);
    if (!row || row->field_count != nominal->field_count || (row->field_count && (!row->field_initializers || !nominal->fields)) ||
        (node->nominal.field_count && (node->nominal.field_count != nominal->field_count || !node->nominal.fields)))
        return XR_XIR_BAD_TYPE;
    uint32_t before = (uint32_t)(scanner - body->instructions);
    const XrXirInstruction *keys = json_class_reader_value(body, body->operands[scanner->args[0] + key_argument], before);
    const XrXirInstruction *flags = json_class_reader_value(body, body->operands[scanner->args[0] + key_argument + 1], before);
    if (!keys || !flags || keys->op != XR_XIR_ARRAY_NEW || flags->op != XR_XIR_ARRAY_NEW ||
        xir_json_array_element(module->types, keys->type) != XR_XIR_STRING ||
        xir_json_array_element(module->types, flags->type) != XR_XIR_I64 ||
        !json_array_reader_arguments(body, keys, row->field_count) || !json_array_reader_arguments(body, flags, row->field_count))
        return XR_XIR_BAD_TYPE;
    uint32_t progress = 0;
    for (uint32_t f = 0; f < row->field_count; ++f) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirNominalField *field = &nominal->fields[f];
        const XrXirInstruction *name = json_class_reader_value(body, body->operands[keys->args[0] + f], before);
        const XrXirInstruction *flag = json_class_reader_value(body, body->operands[flags->args[0] + f], before);
        if (!name || name->op != XR_XIR_CONST_STRING || name->immediate < 0 ||
            (uint64_t)name->immediate >= module->declarations->literal_count || !module->declarations->literals ||
            !flag || flag->op != XR_XIR_CONST_INT || flag->type != XR_XIR_I64) return XR_XIR_BAD_TYPE;
        XrXirLiteral literal = module->declarations->literals[name->immediate];
        XrXirType field_type = json_array_reader_field_type(node, nominal, f);
        XrXirType payload = json_array_reader_bound_type(node, xr_xir_nullable_element(module->types, field_type));
        int64_t omission = row->field_initializers[f] || payload == XR_XIR_JSON_VALUE ? 2 : payload != XR_XIR_UNIT;
        if (literal.length != field->name.length || !literal.bytes || !field->name.bytes ||
            memcmp(literal.bytes, field->name.bytes, literal.length) || flag->immediate != omission) return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}

/* Every field string is selected by constant ordinal from the success of a
 * preceding row scanner. The forward walk authenticates that earlier INVOKE. */
static const XrXirInstruction *json_array_reader_field_token(const XrXirFunction *body, uint32_t row_first,
    uint32_t text, uint32_t before, uint32_t *field) {
    const XrXirInstruction *get = json_class_reader_value(body, text, before);
    if (!get || get->op != XR_XIR_ARRAY_GET || get->type != XR_XIR_STRING) return NULL;
    uint32_t get_point = (uint32_t)(get - body->instructions);
    const XrXirInstruction *tokens = json_class_reader_value(body, get->args[0], get_point);
    const XrXirInstruction *ordinal = json_class_reader_value(body, get->args[1], get_point);
    if (!tokens || tokens->op != XR_XIR_INVOKE_RESULT || tokens->immediate < row_first ||
        (uint64_t)tokens->immediate >= (uint32_t)(tokens - body->instructions) ||
        !ordinal || ordinal->op != XR_XIR_CONST_INT || ordinal->type != XR_XIR_I64 || ordinal->immediate < 0) return NULL;
    const XrXirInstruction *scan = &body->instructions[tokens->immediate];
    if (scan->op != XR_XIR_INVOKE || !json_array_reader_arguments(body, scan, 4)) return NULL;
    const XrXirInstruction *keys = json_class_reader_value(body, body->operands[scan->args[0] + 1], (uint32_t)tokens->immediate);
    if (!keys || keys->op != XR_XIR_ARRAY_NEW || (uint64_t)ordinal->immediate >= keys->args[1]) return NULL;
    if (field) *field = (uint32_t)ordinal->immediate;
    return scan;
}

static bool json_array_reader_nested_token(const XrXirModule *module, const XrXirFunction *body,
    uint32_t row_first, uint32_t text, uint32_t before) {
    if (json_array_reader_field_token(body, row_first, text, before, NULL)) return true;
    /* The only alternate input is an omitted nullable child normalized to
     * the literal null before the supplied arm descends to its scanner. */
    const XrXirInstruction *phi = json_class_reader_value(body, text, before);
    if (!phi || phi->op != XR_XIR_PHI || phi->type != XR_XIR_STRING || !json_array_reader_arguments(body, phi, 4)) return false;
    const uint32_t *operands = body->operands + phi->args[0];
    uint32_t point = (uint32_t)(phi - body->instructions);
    const XrXirInstruction *omitted = json_class_reader_value(body, operands[1], point);
    return omitted && omitted->op == XR_XIR_CONST_STRING && omitted->immediate >= 0 &&
        (uint64_t)omitted->immediate < module->declarations->literal_count && module->declarations->literals &&
        json_codec_text(module->declarations->literals[omitted->immediate], "null") &&
        json_array_reader_field_token(body, row_first, operands[3], point, NULL);
}

static XrXirStatus json_array_reader_default(const XrXirModule *module, const XrXirConstruction *construction,
    const XrXirInstruction *call, XrCompileRequestControl *control, uint32_t *progress) {
    if (call->immediate < 0 || (uint64_t)call->immediate >= module->function_count || call->args[1]) return XR_XIR_BAD_TYPE;
    uint32_t function = (uint32_t)call->immediate;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[function];
    if (!identity->nominal_owner || identity->method_kind != XR_XIR_MEMBER_HELPER ||
        identity->nominal_owner > module->types->nominals->count || module->functions[function].error_type != XR_XIR_NEVER)
        return XR_XIR_BAD_TYPE;
    const XrXirConstructionRow *row = xr_xir_compile_construction_row(construction, identity->nominal_owner - 1);
    const XrXirNominalDeclaration *nominal = &module->types->nominals->declarations[identity->nominal_owner - 1];
    if (nominal->kind != XR_XIR_NOMINAL_STRUCT || !row || !row->field_initializers) return XR_XIR_BAD_TYPE;
    for (uint32_t f = 0; f < row->field_count; ++f) {
        XrXirStatus status = xir_receive_step(control, progress);
        if (status != XR_XIR_OK) return status;
        if (row->field_initializers[f] == function + 1) return XR_XIR_OK;
    }
    return XR_XIR_BAD_TYPE;
}

static bool json_array_reader_forward(uint32_t from, uint32_t target, uint32_t step) {
    return target > from && target < step;
}

/* A nested scalar array is prepared in its own private backing. Its scanner
 * consumes the caller's selected token and each child consumes only its own
 * scanner result at the current cursor. No record is published in this loop. */
static XrXirStatus json_array_reader_scalar_tree(const XrXirTypes *types, const XrXirJsonCodecSite *site,
    const XrXirFunction *body, uint32_t block, uint32_t limit, unsigned depth, XrXirType matrix, uint32_t *finished,
    XrCompileRequestControl *control, uint32_t *progress) {
    XrXirStatus status = xir_receive_step(control, progress);
    if (status != XR_XIR_OK) return status;
    if (!depth || limit <= block || limit - block < 3) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *scan = json_class_reader_end(body, block);
    if (!scan || scan->op != XR_XIR_INVOKE || scan->targets[0] != block + 2 || scan->targets[1] != block + 1 ||
        !json_class_reader_error_exit(body, block, scan)) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *stage = json_array_reader_seed(types, body, scan);
    XrXirType scalar = xir_json_scalar_tree_leaf(types, matrix);
    if (!stage || !scalar || stage[1].type != matrix)
        return XR_XIR_BAD_TYPE;
    XrXirType element = xir_json_array_element(types, matrix);
    JsonRecordArrayLoop loop;
    if (element == XR_XIR_UNIT || !json_array_reader_loop(body, stage[7].targets[0],
            json_array_reader_id(body, stage + 6), json_array_reader_id(body, stage + 5), &loop) || loop.done >= limit)
        return XR_XIR_BAD_TYPE;

    const XrXirInstruction *row = json_array_reader_block(body, loop.row, 2);
    if (!row || row[0].op != XR_XIR_ARRAY_GET || row[0].type != XR_XIR_STRING ||
        row[0].args[0] != json_array_reader_id(body, stage) || row[0].args[1] != loop.index ||
        row[1].op != XR_XIR_INVOKE || !json_array_reader_arguments(body, row + 1, 1) ||
        body->operands[row[1].args[0]] != json_array_reader_id(body, row)) return XR_XIR_BAD_TYPE;
    uint32_t child;
    bool leaf = element == scalar || xr_xir_json_scalar_array_element(types, element) == scalar;
    if (leaf) {
        uint32_t reader;
        child = row[1].targets[0];
        if (row[1].type != element || child != loop.row + 2 || row[1].targets[1] != loop.row + 1 ||
            xir_json_codec_select_reader(types, site, element, &reader) != XR_XIR_OK || row[1].immediate != (int64_t)reader ||
            !json_class_reader_error_exit(body, loop.row, row + 1)) return XR_XIR_BAD_TYPE;
    } else {
        if (row[1].immediate != scan->immediate || row[1].type != scan->type) return XR_XIR_BAD_TYPE;
        status = json_array_reader_scalar_tree(types, site, body, loop.row, loop.step, depth - 1,
            element, &child, control, progress);
        if (status != XR_XIR_OK) return status;
    }
    const XrXirInstruction *append = json_array_reader_block(body, child, 3);
    if (!append || child + 1 != loop.step || append[0].type != element ||
        (leaf && (append[0].op != XR_XIR_INVOKE_RESULT || append[0].immediate != (uint32_t)(row + 1 - body->instructions))) ||
        append[1].op != XR_XIR_ARRAY_PUSH || append[1].args[0] != json_array_reader_id(body, stage + 3) ||
        append[1].args[1] != json_array_reader_id(body, append) || append[2].op != XR_XIR_JUMP || append[2].targets[0] != loop.step)
        return XR_XIR_BAD_TYPE;
    const XrXirInstruction *result = &body->instructions[body->blocks[loop.done].first];
    if (result->op != XR_XIR_CELL_READ || result->type != stage[1].type ||
        result->args[0] != json_array_reader_id(body, stage + 2)) return XR_XIR_BAD_TYPE;
    *finished = loop.done;
    return XR_XIR_OK;
}

static bool json_array_reader_prepare_op(const XrXirTypes *types, const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_ARRAY_NEW: {
        XrXirType element = xir_json_array_element(types, op->type);
        return element == XR_XIR_STRING || element == XR_XIR_I64;
    }
    case XR_XIR_ARRAY_GET: return op->type == XR_XIR_STRING;
    case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT: case XR_XIR_CONST_STRING:
    case XR_XIR_EQUAL: case XR_XIR_NULLABLE_NONE: case XR_XIR_NULLABLE_SOME:
    case XR_XIR_PHI: case XR_XIR_INVOKE_RESULT: return true;
    default: return false;
    }
}

static bool json_array_reader_publish_op(const XrXirTypes *types, const XrXirInstruction *op, uint32_t tuple) {
    switch (op->op) {
    case XR_XIR_TUPLE_FIELD: return op->args[0] == tuple;
    case XR_XIR_STRUCT_NEW: return xr_xir_type_is_struct(types, op->type);
    case XR_XIR_NULLABLE_NONE: case XR_XIR_NULLABLE_SOME: case XR_XIR_NULLABLE_IS_SOME:
    case XR_XIR_NULLABLE_UNWRAP: case XR_XIR_PHI: return true;
    default: return false;
    }
}

static bool json_map_reader_field(const XrXirFunction *body, const XrXirInstruction *field,
    const XrXirInstruction *pair, uint32_t ordinal) {
    return field->op == XR_XIR_TUPLE_FIELD && field->type == XR_XIR_STRING && field->immediate == ordinal &&
        field->args[0] == json_array_reader_id(body, pair);
}

static bool json_map_reader_publish(const XrXirTypes *types, const XrXirFunction *body,
    const XrXirInstruction *construct, const XrXirInstruction *entries, uint32_t index, uint32_t place) {
    const XrXirInstruction *pair = construct + 1, *key = construct + 2, *set = construct + 3;
    if (pair->op != XR_XIR_ARRAY_GET || pair->type != xir_json_array_element(types, entries->type) ||
        pair->args[0] != json_array_reader_id(body, entries) || pair->args[1] != index ||
        !json_map_reader_field(body, key, pair, 0) || set->op != XR_XIR_MAP_SET ||
        !json_array_reader_arguments(body, set, 3)) return false;
    const uint32_t *arguments = body->operands + set->args[0];
    return arguments[0] == place && arguments[1] == json_array_reader_id(body, key) &&
        arguments[2] == json_array_reader_id(body, construct);
}

/* Only the row tail can write its backing. A checked failure leaves the phase
 * by throwing the original error. Other branches only advance within the row. */
static XrXirStatus json_array_reader_rows(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirConstruction *construction,
    const XrXirJsonCodecSite *site, const XrXirFunction *body, JsonRecordArrayLoop loop,
    const XrXirInstruction *array_scanner, const XrXirInstruction *map_entries, uint32_t array,
    uint32_t place, XrXirType input, XrXirType element, XrXirType schema, bool publish,
    XrCompileRequestControl *control) {
    uint32_t row_first = body->blocks[loop.row].first;
    const XrXirInstruction *entry = &body->instructions[row_first];
    if (body->blocks[loop.row].count < 2 || entry->op != XR_XIR_ARRAY_GET || entry->args[0] != array ||
        entry->args[1] != loop.index || entry->type != input) return XR_XIR_BAD_TYPE;
    unsigned prefix = !publish && map_entries ? 2 : 1;
    if (prefix == 2 && (body->blocks[loop.row].count < 3 || !json_map_reader_field(body, entry + 1, entry, 1)))
        return XR_XIR_BAD_TYPE;
    const uint32_t entry_id = json_array_reader_id(body, entry);
    uint32_t progress = 0, resumed = UINT32_MAX;
    uint64_t type_budget = context->limits.instructions;
    for (uint32_t b = loop.row; b < loop.step; ++b) {
        const XrXirInstruction *end = json_class_reader_end(body, b), *first = &body->instructions[body->blocks[b].first];
        if (!end) return XR_XIR_BAD_STRUCTURE;
        if (b == loop.row) first += prefix;
        else if (b == resumed) ++first;
        const XrXirInstruction *stop = end;
        uint32_t next = b + 1;
        if (b + 1 == loop.step) {
            unsigned tail = publish && map_entries ? 4 : 2;
            if (end - first < (ptrdiff_t)tail || end->op != XR_XIR_JUMP || end->targets[0] != loop.step)
                return XR_XIR_BAD_TYPE;
            stop = end - tail;
            XrXirOp result = !publish ? XR_XIR_TUPLE_NEW :
                xr_xir_type_is_class(module->types, element) ? XR_XIR_CALL : XR_XIR_STRUCT_NEW;
            if (stop->type != element || stop->op != result)
                return XR_XIR_BAD_TYPE;
            if (tail == 4) {
                if (!json_map_reader_publish(module->types, body, stop, map_entries, loop.index, place))
                    return XR_XIR_BAD_TYPE;
            } else if (end[-1].op != XR_XIR_ARRAY_PUSH || end[-1].args[0] != place ||
                end[-1].args[1] != json_array_reader_id(body, stop)) return XR_XIR_BAD_TYPE;
        } else if (!publish && end->op == XR_XIR_THROW) {
            if (end - first != 1 || first->op != XR_XIR_INVOKE_ERROR || first->immediate < 0 ||
                (uint64_t)first->immediate >= (uint32_t)(first - body->instructions)) return XR_XIR_BAD_TYPE;
            const XrXirInstruction *invoke = &body->instructions[first->immediate];
            if (invoke->op != XR_XIR_INVOKE || invoke->targets[1] != b) return XR_XIR_BAD_TYPE;
            stop = first;
        } else if (!publish && end->op == XR_XIR_INVOKE) {
            if (!json_array_reader_forward(b, end->targets[0], loop.step) ||
                !json_array_reader_forward(b, end->targets[1], loop.step) ||
                !json_class_reader_error_exit(body, b, end)) return XR_XIR_BAD_TYPE;
            uint32_t selected;
            bool scan = json_array_reader_arguments(body, end, 4) &&
                json_record_reader_scan_input(module, site, body, b, body->operands[end->args[0]]);
            uint32_t point = (uint32_t)(end - body->instructions);
            if (scan) {
                if (b != loop.row && !json_array_reader_nested_token(module, body, row_first, body->operands[end->args[0]], point))
                    return XR_XIR_BAD_TYPE;
            } else {
                uint32_t field;
                if (!json_array_reader_arguments(body, end, 1)) return XR_XIR_BAD_TYPE;
                const XrXirInstruction *field_scan =
                    json_array_reader_field_token(body, row_first, body->operands[end->args[0]], point, &field);
                if (!field_scan) return XR_XIR_BAD_TYPE;
                const uint32_t owner = module->declarations->functions[site->caller].module;
                bool nested_array_scan = array_scanner ? end->immediate == array_scanner->immediate :
                    end->immediate >= 0 && (uint64_t)end->immediate < module->function_count &&
                    xir_json_array_element(module->types, end->type) == XR_XIR_STRING &&
                    json_codec_reader(module, (uint32_t)end->immediate, owner, end->type, body->error_type,
                        "jsonParseRecordArrayTokens");
                if (nested_array_scan) {
                    if (array_scanner && end->type != array_scanner->type) return XR_XIR_BAD_TYPE;
                    const XrXirTypes *types = module->types;
                    const XrXirInstruction *stage = json_array_reader_seed(types, body, end);
                    if (!stage) return XR_XIR_BAD_TYPE;
                    XrXirType matrix = stage[1].type;
                    if (field_scan == json_class_reader_end(body, loop.row)) {
                        const XrXirTypeNode *record = xr_xir_type_node(types, schema);
                        const XrXirNominalDeclaration *nominal = &types->nominals->declarations[record->nominal.declaration];
                        if (field >= nominal->field_count) return XR_XIR_BAD_TYPE;
                        XrXirType field_type = json_array_reader_field_type(record, nominal, field);
                        XrXirType payload = xr_xir_nullable_element(types, field_type);
                        if (payload) field_type = payload;
                        if (field_type != matrix) {
                            XirTypeMatchRead match = {types, types, record->nominal.arguments,
                                record->nominal.argument_count, field_type, matrix, NULL};
                            XrXirStatus status = xir_type_match_read_metered(context, &match, control, NULL, NULL, &type_budget);
                            if (status != XR_XIR_OK) return status;
                        }
                    }
                    XrXirStatus status = json_array_reader_scalar_tree(module->types, site, body, b, loop.step, 128,
                        matrix, &resumed, control, &progress);
                    if (status != XR_XIR_OK) return status;
                    next = resumed;
                } else if (xir_json_codec_select_reader(module->types, site, end->type, &selected) != XR_XIR_OK ||
                    (int64_t)selected != end->immediate) return XR_XIR_BAD_TYPE;
            }
        } else if ((end->op != XR_XIR_JUMP && end->op != XR_XIR_BRANCH) ||
            !json_array_reader_forward(b, end->targets[0], loop.step) ||
            (end->op == XR_XIR_BRANCH && !json_array_reader_forward(b, end->targets[1], loop.step))) {
            return XR_XIR_BAD_TYPE;
        }
        for (const XrXirInstruction *op = first; op < stop; ++op) {
            XrXirStatus status = xir_receive_step(control, &progress);
            if (status != XR_XIR_OK) return status;
            if (publish && op->op == XR_XIR_CALL) {
                status = json_array_reader_default(module, construction, op, control, &progress);
                if (status != XR_XIR_OK) return status;
            } else if (publish ? !json_array_reader_publish_op(module->types, op, entry_id) :
                !json_array_reader_prepare_op(module->types, op)) return XR_XIR_BAD_TYPE;
        }
        b = next - 1;
    }
    return XR_XIR_OK;
}

static bool json_map_reader_entry_type(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *entry = xr_xir_tuple_signature(types, type);
    return entry && entry->parameter_count == 2 && entry->parameters &&
        entry->parameters[0].type == XR_XIR_STRING && !entry->parameters[0].mode && !entry->parameters[0].escaping &&
        entry->parameters[1].type == XR_XIR_STRING && !entry->parameters[1].mode && !entry->parameters[1].escaping;
}

/* The absent edge accepts only the canonical whole-document null test on formal 0. */
static bool json_collection_reader_null_guard(const XrXirModule *module, uint32_t owner, const XrXirFunction *body,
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

static bool json_collection_reader_nullable_return(const XrXirFunction *body, XrXirType payload, uint32_t done, uint32_t join) {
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

/* An exact document reader consumes the field ordinal from the current row's
 * checked scanner. The collection proof has already validated both edges. */
static bool json_class_array_capture_field(const XrXirFunction *body, const XrXirInstruction *scan,
    const XrXirInstruction *capture, uint32_t field, XrXirType type, uint32_t block) {
    uint32_t before = (uint32_t)(capture - body->instructions);
    const XrXirInstruction *value = json_class_reader_value(body, body->operands[capture->args[0] + field], before);
    if (!value || value->type != type || value->op != XR_XIR_INVOKE_RESULT || value->immediate < 0 ||
        (uint64_t)value->immediate >= (uint32_t)(value - body->instructions)) return false;
    const XrXirInstruction *read = &body->instructions[value->immediate];
    if (read != json_class_reader_end(body, block) || read->op != XR_XIR_INVOKE || read->type != type ||
        read->targets[0] != block + 2 || read->targets[1] != block + 1 ||
        !json_array_reader_arguments(body, read, 1)) return false;
    const XrXirInstruction *get = json_class_reader_value(body, body->operands[read->args[0]], (uint32_t)value->immediate);
    if (!get || get->op != XR_XIR_ARRAY_GET || get->type != XR_XIR_STRING) return false;
    before = (uint32_t)(get - body->instructions);
    const XrXirInstruction *tokens = json_class_reader_value(body, get->args[0], before);
    const XrXirInstruction *ordinal = json_class_reader_value(body, get->args[1], before);
    return tokens && tokens->op == XR_XIR_INVOKE_RESULT && tokens->immediate == scan - body->instructions &&
        ordinal && ordinal->op == XR_XIR_CONST_INT && ordinal->type == XR_XIR_I64 && ordinal->immediate == field;
}

/* Both reader forms publish the exact ordinary constructor with the declared
 * field projections and its declaration-bound parameter permutation. */
static XrXirStatus json_class_array_constructor_fields(const XrXirCompileContext *context,
    const XrXirProofContext *proof, const XrXirConstruction *construction, const XrXirFunction *body,
    XrXirType schema, const XrXirInstruction *row, const XrXirNominalDeclaration *nominal,
    XrCompileRequestControl *control) {
    const XrXirModule *module = proof->module;
    uint32_t fields = nominal->field_count;
    const XrXirInstruction *call = row + fields + 1;
    if (call->op != XR_XIR_CALL || call->type != schema || !json_class_reader_constructor(module, call) ||
        !json_array_reader_arguments(body, call, fields)) return XR_XIR_BAD_TYPE;
    XrXirStatus status = XR_XIR_OK;
    uint32_t *parameters = fields ? xir_compile_calloc(context, fields, sizeof(*parameters), &status) : NULL;
    if (status != XR_XIR_OK) return status;
    status = json_class_constructor_prove(context, proof, construction, schema, (uint32_t)call->immediate,
        parameters, control);
    uint32_t progress = 0;
    for (uint32_t f = 0; status == XR_XIR_OK && f < fields; ++f) {
        status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) break;
        XrXirType type = nominal->fields[f].type;
        const XrXirInstruction *field = row + f + 1;
        if (field->op != XR_XIR_TUPLE_FIELD || field->type != type ||
            field->immediate != f || field->args[0] != json_array_reader_id(body, row) || parameters[f] >= fields ||
            body->operands[call->args[0] + parameters[f]] != json_array_reader_id(body, field)) status = XR_XIR_BAD_TYPE;
    }
    xr_compile_resources_free(parameters);
    return status;
}

static XrXirStatus json_class_array_reader_verify(const XrXirCompileContext *context, const XrXirProofContext *proof,
    const XrXirConstruction *construction, const XrXirFunction *body, XrXirType schema,
    JsonRecordArrayLoop prepare, JsonRecordArrayLoop publish, XrCompileRequestControl *control) {
    const XrXirModule *module = proof->module;
    const XrXirTypeNode *node = xr_xir_type_node(module->types, schema);
    const XrXirNominalDeclaration *nominal = &module->types->nominals->declarations[node->nominal.declaration];
    uint32_t fields = nominal->field_count;
    if (fields > UINT32_MAX - 4 || (fields && !nominal->fields)) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *row = json_array_reader_block(body, publish.row, fields + 4);
    if (!row || publish.step != publish.row + 1) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *capture = json_class_reader_end(body, prepare.step - 1) - 2;
    const XrXirInstruction *scan = json_class_reader_end(body, prepare.row);
    if (scan->targets[0] != prepare.row + 2 || scan->targets[1] != prepare.row + 1 ||
        scan->targets[0] >= prepare.step ||
        prepare.step - scan->targets[0] - 1 != (uint64_t)fields * 2 ||
        capture->op != XR_XIR_TUPLE_NEW || !json_array_reader_arguments(body, capture, fields ? fields : 1))
        return XR_XIR_BAD_TYPE;
    uint32_t progress = 0;
    for (uint32_t f = 0, block = scan->targets[0]; f < fields; ++f, block += 2) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        XrXirType type = nominal->fields[f].type;
        if ((!xr_xir_json_implicit_scalar(type) && !xr_xir_json_scalar_array_element(module->types, type)) ||
            !json_class_array_capture_field(body, scan, capture, f, type, block)) return XR_XIR_BAD_TYPE;
    }
    return json_class_array_constructor_fields(context, proof, construction, body, schema, row, nominal, control);
}

static XrXirStatus json_record_collection_reader_verify(const XrXirCompileContext *context,
    const XrXirProofContext *proof, const XrXirConstruction *construction,
    const XrXirJsonCodecSite *site, const XrXirFunction *body, XrXirType schema, bool map, XrCompileRequestControl *control) {
    const XrXirModule *module = proof->module;
    const XrXirTypes *types = module->types;
    const uint32_t owner = module->declarations->functions[site->caller].module;
    uint32_t progress = 0;
    for (uint32_t b = 0, next = 0; b < body->block_count; ++b) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirBlock *block = &body->blocks[b];
        if (!json_class_reader_end(body, b) || block->first != next || block->panic || block->frontier) return XR_XIR_BAD_STRUCTURE;
        next += block->count;
    }
    XrXirType optional = map ? xr_xir_nullable_element(types, body->result) : XR_XIR_UNIT;
    XrXirType payload = optional ? optional : body->result;
    uint32_t first = 0, join = body->block_count;
    if (optional) {
        if (!json_collection_reader_null_guard(module, owner, body, &join)) return XR_XIR_BAD_TYPE;
        first = 1;
    }
    const XrXirInstruction *outer = json_array_reader_block(body, first, 1);
    if (!outer || outer->op != XR_XIR_INVOKE || outer->immediate < 0 ||
        (uint64_t)outer->immediate >= module->function_count) return XR_XIR_BAD_TYPE;
    XrXirType item = xir_json_array_element(types, outer->type);
    if ((map ? !json_map_reader_entry_type(types, item) : item != XR_XIR_STRING) ||
        !json_codec_reader(module, (uint32_t)outer->immediate, owner, outer->type, body->error_type,
            map ? "jsonParseRecordMapTokens" : "jsonParseRecordArrayTokens") ||
        !json_array_reader_arguments(body, outer, 1) || body->operands[outer->args[0]] ||
        outer->targets[0] != first + 2 || outer->targets[1] != first + 1 || !json_class_reader_error_exit(body, first, outer))
        return XR_XIR_BAD_TYPE;
    const XrXirInstruction *stage = json_array_reader_seed(types, body, outer);
    if (!stage) return XR_XIR_BAD_TYPE;
    XrXirType tuple = xir_json_array_element(types, stage[1].type);
    uint32_t length = json_array_reader_id(body, stage + 5);
    JsonRecordArrayLoop prepare, publish;
    if (!xr_xir_tuple_signature(types, tuple) ||
        !json_array_reader_loop(body, first + 3, json_array_reader_id(body, stage + 6), length, &prepare) ||
        !json_record_reader_scan_input(module, site, body, prepare.row,
            body->parameter_count + body->blocks[prepare.row].first + (map ? 1 : 0))) return XR_XIR_BAD_TYPE;
    XrXirStatus status = json_array_reader_fields(module, construction, body, json_class_reader_end(body, prepare.row), 1, schema, control);
    if (status != XR_XIR_OK) return status;
    const XrXirInstruction *array_scanner = map ? NULL : outer, *map_entries = map ? stage : NULL;
    status = json_array_reader_rows(context, module, construction, site, body, prepare, array_scanner, map_entries,
        json_array_reader_id(body, stage), json_array_reader_id(body, stage + 3), item, tuple, schema, false, control);
    if (status != XR_XIR_OK) return status;

    const XrXirInstruction *output = json_array_reader_block(body, prepare.done, 6);
    if (!output || output[0].op != XR_XIR_CELL_READ || output[0].type != stage[1].type ||
        output[0].args[0] != json_array_reader_id(body, stage + 2) ||
        output[1].type != payload ||
        !json_collection_reader_place(types, body, output + 1, map ? XR_XIR_MAP_NEW : XR_XIR_ARRAY_NEW) ||
        !json_array_reader_cell(types, body, output + 4, stage + 4) ||
        output[5].op != XR_XIR_JUMP || output[5].targets[0] != prepare.done + 1 ||
        !json_array_reader_loop(body, prepare.done + 1, json_array_reader_id(body, output + 4), length, &publish) ||
        publish.done != join - 1) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *finish = json_array_reader_block(body, publish.done, optional ? 3 : 2);
    if (!finish || finish[0].op != XR_XIR_CELL_READ || finish[0].type != payload ||
        finish[0].args[0] != json_array_reader_id(body, output + 2)) return XR_XIR_BAD_TYPE;
    if (optional ? !json_collection_reader_nullable_return(body, payload, publish.done, join) :
        (finish[1].op != XR_XIR_RETURN || finish[1].args[0] != json_array_reader_id(body, finish))) return XR_XIR_BAD_TYPE;
    status = json_array_reader_rows(context, module, construction, site, body, publish, array_scanner, map_entries,
        json_array_reader_id(body, output), json_array_reader_id(body, output + 3), tuple, schema, schema, true, control);
    if (status != XR_XIR_OK || !xr_xir_type_is_class(types, schema)) return status;
    return json_class_array_reader_verify(context, proof, construction, body, schema, prepare, publish, control);
}
