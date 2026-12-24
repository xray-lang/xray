/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Indexed matrix fields bind the completed array to its declared field path. */

typedef struct JsonRestMatrixStage {
    const XrXirInstruction *capture, *replay;
    uint32_t offset;
} JsonRestMatrixStage;

typedef struct JsonRestMatrixProof {
    const XrXirCompileContext *context;
    const XrXirModule *module;
    const XrXirConstruction *construction;
    const XrXirFunction *body;
    const uint32_t *document;
    const JsonRestMatrixStage *stage;
    uint8_t *uses;
    uint32_t owner, remaining, progress;
    XrCompileRequestControl *control;
} JsonRestMatrixProof;

typedef struct JsonRestMatrixField {
    const struct JsonRestMatrixField *parent;
    XrXirType record;
    const XrXirInstruction *published, *constructed;
    uint32_t ordinal, fallback;
    bool nullable;
} JsonRestMatrixField;

typedef struct JsonRestMatrixAncestor {
    const JsonRestMatrixField *field;
    uint32_t token, condition, supplied, omitted, join;
} JsonRestMatrixAncestor;

typedef struct JsonRestMatrixResultPath {
    const XrXirInstruction *steps[32], *replay, *unwrap, *wrap;
    JsonRestMatrixAncestor ancestors[32];
    uint32_t count, ancestor_count, ancestor_lifts, wrap_ancestor;
} JsonRestMatrixResultPath;

static XrXirStatus json_rest_matrix_step(JsonRestMatrixProof *proof) {
    if (!proof->remaining) return XR_XIR_BUDGET;
    --proof->remaining;
    return xir_receive_step(proof->control, &proof->progress);
}

static XrXirStatus json_rest_matrix_flow(JsonRestMatrixProof *proof, XirInstructionFlowVisitor visit, void *state) {
    const XrXirFunction *body = proof->body;
    for (uint32_t b = 0; b < body->block_count; ++b) {
        XrXirStatus status = json_rest_matrix_step(proof);
        if (status != XR_XIR_OK) return status;
        const XrXirInstruction *end = json_class_reader_end(body, b);
        if (!end) return XR_XIR_BAD_STRUCTURE;
        status = xr_xir_instruction_flow_visit(body, (uint32_t)(end - body->instructions), b,
            XIR_INSTRUCTION_FLOW_TARGET, visit, state);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

typedef struct JsonRestMatrixRegion {
    uint32_t first, last, guard, join;
} JsonRestMatrixRegion;

static XrXirStatus json_rest_matrix_region_edge(void *opaque, const XirInstructionFlowEdge *edge) {
    const JsonRestMatrixRegion *region = opaque;
    bool source = edge->source_block >= region->first && edge->source_block <= region->last;
    bool target = edge->target_block >= region->first && edge->target_block <= region->last;
    if (target && !source && (edge->source_block != region->guard || edge->target_block != region->first))
        return XR_XIR_BAD_TYPE;
    if (source && !target && (edge->source_block != region->last || edge->target_block != region->join))
        return XR_XIR_BAD_TYPE;
    return XR_XIR_OK;
}

static XrXirStatus json_rest_matrix_region(JsonRestMatrixProof *proof, uint32_t first, uint32_t last,
    uint32_t guard, uint32_t join) {
    JsonRestMatrixRegion region = {first,last,guard,join};
    if (!first || first > last || join <= last || join >= proof->body->block_count) return XR_XIR_BAD_TYPE;
    return json_rest_matrix_flow(proof, json_rest_matrix_region_edge, &region);
}

static bool json_rest_matrix_null_test(const JsonRestMatrixProof *proof, const XrXirInstruction *test, uint32_t token) {
    const XrXirFunction *body = proof->body;
    if (test->type != XR_XIR_BOOL ||
        !json_rest_reader_call(proof->module, body, test, proof->owner, "jsonParseRestNull", 3)) return false;
    const uint32_t *inputs = body->operands + test->args[0];
    return inputs[0] == proof->document[0] && inputs[1] == proof->document[1] && inputs[2] == token;
}

static bool json_rest_matrix_missing_test(const XrXirFunction *body, const XrXirInstruction *test, uint32_t token) {
    if (test->op != XR_XIR_LT_INT || test->type != XR_XIR_BOOL || test->args[0] != token) return false;
    const XrXirInstruction *zero = json_class_reader_value(body, test->args[1], (uint32_t)(test - body->instructions));
    return zero && zero->type == XR_XIR_I64 && zero->op == XR_XIR_CONST_INT && !zero->immediate;
}

static bool json_rest_matrix_jump(const XrXirInstruction *op, uint32_t join) {
    return op && op->op == XR_XIR_JUMP && op->targets[0] == join;
}

/* A containing record can lift a prepared child across its own absent edge.
 * Accept that edge only when its guard reads the containing record's token. */
static XrXirStatus json_rest_matrix_ancestor_lift(JsonRestMatrixProof *proof, const JsonRestMatrixField *parent,
    const XrXirInstruction *scanner, uint32_t token, JsonRestMatrixResultPath *path) {
    if (!path || !parent || (!parent->nullable && !parent->fallback)) return XR_XIR_OK;
    const XrXirFunction *body = proof->body;
    uint32_t start = json_class_reader_block(body, (uint32_t)(scanner - body->instructions));
    if (!start || start >= body->block_count || body->blocks[start - 1].count < 2) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *guard = json_class_reader_end(body, start - 1);
    if (!guard || guard->op != XR_XIR_BRANCH || guard->targets[1] != start ||
        guard->args[0] != json_array_reader_id(body, guard - 1)) return XR_XIR_BAD_TYPE;
    if (!(parent->nullable ? json_rest_matrix_null_test(proof, guard - 1, token) :
            json_rest_matrix_missing_test(body, guard - 1, token))) return XR_XIR_BAD_TYPE;
    uint32_t absent = guard->targets[0];
    if (absent <= start || absent >= body->block_count - 1) return XR_XIR_BAD_TYPE;
    uint32_t join = absent + 1, present = absent - 1;
    if (!json_rest_matrix_jump(json_class_reader_end(body, present), join) ||
        !json_rest_matrix_jump(json_class_reader_end(body, absent), join)) return XR_XIR_BAD_TYPE;
    if (path->ancestor_count == sizeof(path->ancestors) / sizeof(*path->ancestors)) return XR_XIR_BUDGET;
    XrXirStatus status = json_rest_matrix_region(proof, start, present, start - 1, join);
    if (status != XR_XIR_OK) return status;
    status = json_rest_matrix_region(proof, absent, absent, start - 1, join);
    if (status != XR_XIR_OK) return status;
    uint32_t frame = path->ancestor_count++;
    path->ancestors[frame] = (JsonRestMatrixAncestor){parent,token,guard->args[0],present,absent,join};
    for (uint32_t n = 0; n + 1 < path->count; ++n) {
        const XrXirInstruction *phi = path->steps[n], *child = path->steps[n + 1];
        uint32_t before = (uint32_t)(phi - body->instructions);
        if (phi->op != XR_XIR_PHI || child->type != phi->type ||
            json_class_reader_block(body, before) != join || !json_array_reader_arguments(body, phi, 4)) continue;
        const XrXirInstruction *none = json_class_reader_value(body, body->operands[phi->args[0] + 3], before);
        if (none && none->op == XR_XIR_NULLABLE_NONE && none->type == phi->type &&
            json_class_reader_block(body, (uint32_t)(none - body->instructions)) == absent &&
            json_materialized_array_phi(body, phi, phi->type, present, child, absent, none)) {
            path->ancestor_lifts |= UINT32_C(1) << n;
            if (child->op == XR_XIR_NULLABLE_SOME && json_class_reader_block(body,
                    (uint32_t)(child - body->instructions)) == present && n + 2 < path->count &&
                child->args[0] == json_array_reader_id(body, path->steps[n + 2])) {
                if (path->wrap) return XR_XIR_BAD_TYPE;
                path->wrap = child;
                path->wrap_ancestor = frame;
            }
        }
    }
    return XR_XIR_OK;
}

static XrXirStatus json_rest_matrix_field_token(JsonRestMatrixProof *proof, const JsonRestMatrixField *field,
    uint32_t token, uint32_t before, JsonRestMatrixResultPath *path) {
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
        status = json_rest_matrix_ancestor_lift(proof, field->parent, scanner, inputs[2], path);
        if (status != XR_XIR_OK) return status;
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

typedef struct JsonRestArrayFlow {
    JsonRecordArrayLoop loop;
    uint32_t seed;
} JsonRestArrayFlow;

static XrXirStatus json_rest_array_stage_edge(void *opaque, const XirInstructionFlowEdge *edge) {
    const JsonRestArrayFlow *flow = opaque;
    uint32_t row = flow->loop.row, step = flow->loop.step, done = flow->loop.done;
    uint32_t source = edge->source_block, target = edge->target_block, head = row - 1;
    bool source_row = source >= row && source < step;
    if ((target == head && source != flow->seed && source != step) ||
        (target == step && source != step - 1) || (target == done && source != head) ||
        (target >= row && target < step && !source_row && (source != head || target != row)) ||
        (source_row && (target < row || target >= step) && (source != step - 1 || target != step)))
        return XR_XIR_BAD_TYPE;
    return XR_XIR_OK;
}

static void json_rest_count_use(JsonRestMatrixProof *proof, uint32_t value) {
    const XrXirFunction *body = proof->body;
    if (value >= body->parameter_count && value - body->parameter_count < body->instruction_count) {
        uint8_t *uses = &proof->uses[value - body->parameter_count];
        if (*uses < UINT8_MAX) ++*uses;
    }
}

/* A generated loop keeps the backing and cursor private. Build the use
 * counts once so every nested phase can check its own exact handle uses. */
static XrXirStatus json_rest_matrix_uses(JsonRestMatrixProof *proof) {
    if (proof->uses) return XR_XIR_OK;
    const XrXirFunction *body = proof->body;
    XrXirStatus status = XR_XIR_OK;
    proof->uses = xir_compile_calloc(proof->context, body->instruction_count, sizeof(*proof->uses), &status);
    if (!proof->uses) return status;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        status = json_rest_matrix_step(proof);
        if (status != XR_XIR_OK) return status;
        const XrXirInstruction *op = &body->instructions[i];
        if (!op->op || (uint32_t)op->op >= XR_XIR_OP_COUNT) return XR_XIR_BAD_STRUCTURE;
        uint32_t count = xir_instruction_operand_count(body, op, proof->module);
        const uint32_t *operands = op->args;
        if (xr_xir_op_uses_operand_table(op->op) && count) {
            if (!body->operands || op->args[0] > body->operand_count || count > body->operand_count - op->args[0])
                return XR_XIR_BAD_STRUCTURE;
            operands = body->operands + op->args[0];
            if (count > proof->remaining) return XR_XIR_BUDGET;
            proof->remaining -= count;
        } else if (count > sizeof(op->args) / sizeof(*op->args)) return XR_XIR_BAD_STRUCTURE;
        for (uint32_t a = op->op == XR_XIR_PHI; a < count; a += op->op == XR_XIR_PHI ? 2 : 1) {
            status = xir_receive_step(proof->control, &proof->progress);
            if (status != XR_XIR_OK) return status;
            json_rest_count_use(proof, operands[a]);
        }
        if ((op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) &&
            op->immediate >= 0 && (uint64_t)op->immediate <= UINT32_MAX)
            json_rest_count_use(proof, (uint32_t)op->immediate);
    }
    return XR_XIR_OK;
}

/* A row can advance the cursor only through its verified write at the tail. */
static XrXirStatus json_rest_array_stage_flow(JsonRestMatrixProof *proof, const XrXirInstruction *seed,
    JsonRecordArrayLoop loop) {
    XrXirStatus status = json_rest_matrix_uses(proof);
    if (status != XR_XIR_OK) return status;
    const XrXirFunction *body = proof->body;
    uint32_t start = (uint32_t)(seed - body->instructions);
    const XrXirInstruction *head = &body->instructions[body->blocks[loop.row - 1].first];
    uint32_t cursor = head->args[0] - body->parameter_count;
    if (proof->uses[start] != 1 || proof->uses[start + 1] != 2 || proof->uses[start + 2] != 1 ||
        cursor >= body->instruction_count || proof->uses[cursor] != 2) return XR_XIR_BAD_TYPE;
    JsonRestArrayFlow flow = {loop,json_class_reader_block(body, start)};
    return json_rest_matrix_flow(proof, json_rest_array_stage_edge, &flow);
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
    const char *nullable_leaf = xir_json_rest_nullable_leaf_reader(xr_xir_nullable_element(types, matrix));
    if (!depth || (!element && !nullable_leaf)) return XR_XIR_BAD_TYPE;
    const char *reader = nullable_leaf ? nullable_leaf : "jsonParseRestArrayEntries";
    switch (element) {
    case XR_XIR_I64: reader = "jsonParseRestIntArray"; break;
    case XR_XIR_STRING: reader = "jsonParseRestStringArray"; break;
    case XR_XIR_BOOL: reader = "jsonParseRestBoolArray"; break;
    case XR_XIR_F64: reader = "jsonParseRestFloatArray"; break;
    default: break;
    }
    bool leaf = nullable_leaf || xr_xir_json_implicit_scalar(element);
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
    status = json_rest_array_stage_flow(proof, seed, loop);
    if (status != XR_XIR_OK) return status;
    const XrXirBlock *done = &body->blocks[loop.done];
    if (!done->count || done->first >= body->instruction_count) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *value = &body->instructions[done->first];
    if (value->op != XR_XIR_PLACE_READ || value->type != matrix || value->args[0] != json_array_reader_id(body, seed + 1))
        return XR_XIR_BAD_TYPE;
    *output = value;
    return XR_XIR_OK;
}

static XrXirStatus json_rest_matrix_stage_optional(JsonRestMatrixProof *proof,
    uint32_t start, const XrXirInstruction *value, uint32_t token, bool null_test, const XrXirInstruction **output) {
    const XrXirFunction *body = proof->body;
    if (start < 2 || start >= body->block_count || body->blocks[start - 2].count < 2) return XR_XIR_BAD_TYPE;
    uint32_t absent = start - 1;
    const XrXirInstruction *guard = json_class_reader_end(body, start - 2);
    const XrXirInstruction *none = json_array_reader_block(body, absent, 2);
    const XrXirInstruction *some = value + 1;
    uint32_t publish = json_class_reader_block(body, (uint32_t)(value - body->instructions));
    const XrXirInstruction *end = json_class_reader_end(body, publish);
    if (!guard || !none || !end || end - value < 2 || guard->op != XR_XIR_BRANCH ||
        guard->targets[0] != absent || guard->targets[1] != start ||
        guard->args[0] != json_array_reader_id(body, guard - 1) ||
        !(null_test ? json_rest_matrix_null_test(proof, guard - 1, token) :
            json_rest_matrix_missing_test(body, guard - 1, token)) ||
        none->op != XR_XIR_NULLABLE_NONE || some->op != XR_XIR_NULLABLE_SOME ||
        none->type != some->type || xr_xir_nullable_element(proof->module->types, some->type) != value->type ||
        some->args[0] != json_array_reader_id(body, value)) return XR_XIR_BAD_TYPE;
    if (end != some + 1 || publish < start) return XR_XIR_BAD_TYPE;
    uint32_t join = publish + 1;
    if (!json_rest_matrix_jump(end, join) || !json_rest_matrix_jump(none + 1, join) ||
        !json_class_reader_end(body, join)) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *phi = &body->instructions[body->blocks[join].first];
    if (!json_materialized_array_phi(body, phi, some->type, absent, none, publish, some)) return XR_XIR_BAD_TYPE;
    XrXirStatus status = json_rest_matrix_region(proof, absent, absent, start - 2, join);
    if (status != XR_XIR_OK) return status;
    status = json_rest_matrix_region(proof, start, publish, start - 2, join);
    if (status == XR_XIR_OK) *output = phi;
    return status;
}

static bool json_rest_matrix_lifted_value(const JsonRestMatrixResultPath *path, uint32_t first,
    const XrXirInstruction *prepared) {
    for (uint32_t n = first; n < path->count; ++n) {
        const XrXirInstruction *step = path->steps[n];
        if (step == prepared) return true;
        if (step == path->replay || step == path->wrap || step == path->unwrap) continue;
        if (!(path->ancestor_lifts & (UINT32_C(1) << n))) return false;
    }
    return false;
}

static XrXirStatus json_rest_matrix_publish_default(JsonRestMatrixProof *proof, const JsonRestMatrixResultPath *path,
    const XrXirInstruction *prepared, uint32_t helper) {
    const XrXirFunction *body = proof->body;
    if (path->count < 3) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *phi = path->steps[0];
    uint32_t join = json_class_reader_block(body, (uint32_t)(phi - body->instructions));
    if (join < 3 || join >= body->block_count || body->blocks[join - 3].count < 2) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *branch = json_class_reader_end(body, join - 3);
    const XrXirInstruction *fallback = json_array_reader_block(body, join - 2, 2);
    const XrXirInstruction *provided = json_array_reader_block(body, join - 1, 2);
    if (!branch || !fallback || !provided || provided != path->steps[1] ||
        branch->op != XR_XIR_BRANCH || branch->targets[0] != join - 1 || branch->targets[1] != join - 2 ||
        branch->args[0] != json_array_reader_id(body, branch - 1) || branch[-1].op != XR_XIR_NULLABLE_IS_SOME ||
        provided->op != XR_XIR_NULLABLE_UNWRAP || provided->args[0] != branch[-1].args[0] ||
        provided->args[0] != json_array_reader_id(body, path->steps[2]) ||
        fallback->op != XR_XIR_CALL || fallback->immediate != helper - 1 ||
        !json_array_reader_arguments(body, fallback, 0) || fallback->type != provided->type ||
        !json_rest_matrix_jump(fallback + 1, join) || !json_rest_matrix_jump(provided + 1, join) ||
        !json_materialized_array_phi(body, phi, provided->type, join - 2, fallback, join - 1, provided) ||
        !json_rest_matrix_lifted_value(path, 2, prepared)) return XR_XIR_BAD_TYPE;
    XrXirStatus status = json_rest_matrix_region(proof, join - 2, join - 2, join - 3, join);
    if (status != XR_XIR_OK) return status;
    return json_rest_matrix_region(proof, join - 1, join - 1, join - 3, join);
}

/* Reconstruct the containing record's published presence decision. Each
 * enclosing omitted arm may lift that decision to true, and only that arm. */
static const XrXirInstruction *json_rest_matrix_original_condition(const XrXirFunction *body,
    const JsonRestMatrixResultPath *path, uint32_t index, uint32_t condition, uint32_t before) {
    for (uint32_t n = path->ancestor_count; n > index + 1; --n) {
        const JsonRestMatrixAncestor *frame = &path->ancestors[n - 1];
        const XrXirInstruction *value = json_class_reader_value(body, condition, before);
        if (!value || value->type != XR_XIR_BOOL || value->op != XR_XIR_PHI ||
            json_class_reader_block(body, (uint32_t)(value - body->instructions)) != frame->join ||
            !json_array_reader_arguments(body, value, 4)) return NULL;
        const uint32_t *arms = body->operands + value->args[0];
        uint32_t point = (uint32_t)(value - body->instructions);
        const XrXirInstruction *inactive = json_class_reader_value(body, arms[3], point);
        if (arms[0] != frame->supplied || arms[2] != frame->omitted ||
            !inactive || inactive->type != XR_XIR_BOOL || inactive->op != XR_XIR_CONST_BOOL ||
            inactive->immediate != 1 || json_class_reader_block(body,
                (uint32_t)(inactive - body->instructions)) != frame->omitted) return NULL;
        before = point;
        condition = arms[1];
    }
    return json_class_reader_value(body, condition, before);
}

static bool json_rest_matrix_fallback_call(const XrXirFunction *body, const XrXirInstruction *value,
    XrXirType type, uint32_t fallback) {
    return value && value->op == XR_XIR_CALL && value->type == type && value->immediate == fallback - 1 &&
        json_array_reader_arguments(body, value, 0);
}

static XrXirStatus json_rest_matrix_ancestor_publication(JsonRestMatrixProof *proof, const JsonRestMatrixResultPath *path,
    uint32_t index, uint32_t *present_first, uint32_t *present_last) {
    const XrXirFunction *body = proof->body;
    const JsonRestMatrixAncestor *frame = &path->ancestors[index];
    const JsonRestMatrixField *parent = frame->field;
    const XrXirInstruction *phi = parent->published;
    if (parent->nullable && parent->fallback) {
        uint32_t point = (uint32_t)(phi - body->instructions);
        if (phi->op != XR_XIR_PHI || !json_array_reader_arguments(body, phi, 4)) return XR_XIR_BAD_TYPE;
        const uint32_t *arms = body->operands + phi->args[0];
        uint32_t join = json_class_reader_block(body, point);
        if (join < 2 || arms[0] != join - 2 || arms[2] != join - 1) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *guard = json_class_reader_end(body, arms[0]);
        const XrXirInstruction *absent = json_array_reader_block(body, arms[2], 2);
        if (!guard || !absent || guard->op != XR_XIR_BRANCH ||
            guard->targets[0] != arms[2] || guard->targets[1] != join ||
            !json_rest_matrix_fallback_call(body, absent, phi->type, parent->fallback) ||
            arms[3] != json_array_reader_id(body, absent) || !json_rest_matrix_jump(absent + 1, join))
            return XR_XIR_BAD_TYPE;
        const XrXirInstruction *test = json_rest_matrix_original_condition(body, path, index,
            guard->args[0], (uint32_t)(guard - body->instructions));
        if (!test || !json_rest_matrix_missing_test(body, test, frame->token)) return XR_XIR_BAD_TYPE;
        XrXirStatus status = json_rest_matrix_region(proof, arms[2], arms[2], arms[0], join);
        if (status != XR_XIR_OK) return status;
        phi = json_class_reader_value(body, arms[1], (uint32_t)(guard - body->instructions));
    }
    if (!phi || phi->op != XR_XIR_PHI || !json_array_reader_arguments(body, phi, 4)) return XR_XIR_BAD_TYPE;
    uint32_t point = (uint32_t)(phi - body->instructions);
    uint32_t join = json_class_reader_block(body, point);
    const uint32_t *arms = body->operands + phi->args[0];
    if (arms[0] >= arms[2] || arms[2] >= body->block_count || arms[2] + 1 != join) return XR_XIR_BAD_TYPE;

    uint32_t screening = parent->nullable ? arms[0] : arms[0] ? arms[0] - 1 : UINT32_MAX;
    uint32_t start = arms[0] + 1;
    const XrXirInstruction *guard = json_class_reader_end(body, screening);
    const XrXirInstruction *end = json_class_reader_end(body, arms[2]);
    const XrXirInstruction *omitted = json_class_reader_value(body, arms[1], point);
    const XrXirInstruction *provided = json_class_reader_value(body, arms[3], point);
    if (!guard || !provided || !parent->constructed || guard->op != XR_XIR_BRANCH || guard->targets[1] != start ||
        !json_rest_matrix_jump(end, join)) return XR_XIR_BAD_TYPE;
    uint32_t constructed = json_class_reader_block(body, (uint32_t)(parent->constructed - body->instructions));
    if (constructed < start || constructed > arms[2]) return XR_XIR_BAD_TYPE;
    if (parent->nullable) {
        if (guard->targets[0] != join || !omitted || omitted->type != phi->type ||
            omitted->op != XR_XIR_NULLABLE_NONE || omitted >= guard || (uint32_t)(omitted - body->instructions) <
                body->blocks[screening].first || provided != end - 1 ||
            provided->op != XR_XIR_NULLABLE_SOME || provided->type != phi->type ||
            provided->args[0] != json_array_reader_id(body, parent->constructed)) return XR_XIR_BAD_TYPE;
    } else if (guard->targets[0] != arms[0] || provided != parent->constructed ||
        omitted != json_array_reader_block(body, arms[0], 2) ||
        !json_rest_matrix_fallback_call(body, omitted, phi->type, parent->fallback) ||
        !json_rest_matrix_jump(omitted + 1, join)) return XR_XIR_BAD_TYPE;

    const XrXirInstruction *decision = json_rest_matrix_original_condition(body, path, index,
        guard->args[0], (uint32_t)(guard - body->instructions));
    if (!decision || json_array_reader_id(body, decision) != frame->condition) return XR_XIR_BAD_TYPE;
    if (!parent->nullable) {
        XrXirStatus status = json_rest_matrix_region(proof, arms[0], arms[0], screening, join);
        if (status != XR_XIR_OK) return status;
    }
    *present_first = start;
    *present_last = arms[2];
    return json_rest_matrix_region(proof, start, arms[2], screening, join);
}

static XrXirStatus json_rest_matrix_verify_ancestors(JsonRestMatrixProof *proof, JsonRestMatrixResultPath *path) {
    const XrXirFunction *body = proof->body;
    if (path->wrap && path->count < 2) return XR_XIR_BAD_TYPE;
    for (uint32_t index = 0; index < path->ancestor_count; ++index) {
        uint32_t first, last;
        XrXirStatus status = json_rest_matrix_ancestor_publication(proof, path, index, &first, &last);
        if (status != XR_XIR_OK) return status;
        if (!path->wrap || index != path->wrap_ancestor) continue;
        const XrXirInstruction *unwrap = path->steps[0];
        uint32_t block = json_class_reader_block(body, (uint32_t)(unwrap - body->instructions));
        if (unwrap->op != XR_XIR_NULLABLE_UNWRAP ||
            unwrap->args[0] != json_array_reader_id(body, path->steps[1]) ||
            block < first || block > last) return XR_XIR_BAD_TYPE;
        path->unwrap = unwrap;
    }
    return XR_XIR_OK;
}

static XrXirStatus json_rest_matrix_prepared_field(JsonRestMatrixProof *proof, const JsonRestMatrixResultPath *path,
    const JsonRestMatrixField *field, const XrXirInstruction *scan, const XrXirInstruction *value,
    uint32_t token, uint32_t fallback) {
    const XrXirFunction *body = proof->body;
    uint32_t started = json_class_reader_block(body, (uint32_t)(scan - body->instructions));
    if (started >= body->block_count) return XR_XIR_BAD_TYPE;
    if (field->nullable) {
        XrXirStatus status = json_rest_matrix_stage_optional(proof, started, value, token, true, &value);
        if (status != XR_XIR_OK) return status;
        started -= 2;
    }
    if (!fallback) return json_rest_matrix_lifted_value(path, 0, value) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    const XrXirInstruction *prepared;
    XrXirStatus status = json_rest_matrix_stage_optional(proof, started, value, token, false, &prepared);
    if (status != XR_XIR_OK) return status;
    return json_rest_matrix_publish_default(proof, path, prepared, fallback);
}

/* Defaults and nullable fields stage the same decoded payload beneath their
 * synthesized joins. Only the declaration's own fallback can replace it. */
static const XrXirInstruction *json_rest_matrix_supplied(const XrXirFunction *body, const XrXirInstruction *value,
    uint32_t fallback, JsonRestMatrixResultPath *path) {
    uint32_t limit = path ? (uint32_t)(sizeof(path->steps) / sizeof(*path->steps)) - path->count : 8;
    for (uint32_t step = 0; value && step < limit; ++step) {
        if (path) path->steps[path->count++] = value;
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
        bool matrix = leaf != XR_XIR_UNIT;
        XrXirType map = xir_json_record_map_element(types, type);
        if (map) {
            bool needs_stage = false;
            status = json_rest_staged_has_matrix(proof, map, depth - 1, &needs_stage);
            if (status != XR_XIR_OK) return status;
            if (!needs_stage) continue;
        }
        if (!matrix && !map && !xr_xir_type_is_struct(types, type)) continue;
        uint32_t fallback = row->field_initializers[ordinal];
        JsonRestMatrixField field = {parent,record->type,value,NULL,ordinal,fallback,type != value->type};
        JsonRestMatrixResultPath trace = {0};
        JsonRestMatrixResultPath *path = xr_xir_type_is_nullable(types, leaf) ? &trace : NULL;
        value = json_rest_matrix_supplied(body, value, fallback, path);
        if (!value || (!matrix && value->type != type)) return XR_XIR_BAD_TYPE;
        field.constructed = value;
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
            value = json_rest_staged_matrix_capture(proof, value, path);
            if (!value) return XR_XIR_BAD_TYPE;
        }
        if (value->op != XR_XIR_PLACE_READ || value->type != type) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *store = json_class_reader_value(body, value->args[0], (uint32_t)(value - body->instructions));
        if (!store || store - body->instructions < 2) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *scan = store - 2, *output;
        if (!json_rest_reader_call(proof->module, body, scan, proof->owner, "jsonParseRestArrayEntries", 3))
            return XR_XIR_BAD_TYPE;
        uint32_t token = body->operands[scan->args[0] + 2];
        status = json_rest_matrix_rows(proof, scan, token, type, depth - 1, &output);
        if (status != XR_XIR_OK) return status;
        if (output != value) return XR_XIR_BAD_TYPE;
        status = json_rest_matrix_field_token(proof, &field, token, (uint32_t)(scan - body->instructions), path);
        if (status != XR_XIR_OK) return status;
        if (path) {
            status = json_rest_matrix_verify_ancestors(proof, path);
            if (status != XR_XIR_OK) return status;
            status = json_rest_matrix_prepared_field(proof, path, &field, scan, value, token, fallback);
            if (status != XR_XIR_OK) return status;
        }
    }
    return XR_XIR_OK;
}
