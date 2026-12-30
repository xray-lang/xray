/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_paths.inc.c - Parts of a binding that are edited or lent
 *
 * KEY CONCEPT:
 *   A path starts at a binding, or at a field of an object, and goes through
 *   fields, elements and optionals to a part of it. An operation that edits the part, or
 *   a call that borrows it, finds it in a state of its own, like the contents
 *   of a whole binding. The part moves there in front of the operation and
 *   back behind it. Every owner on the way moves as well, so an unshared part
 *   stays unshared. While a call has the part, an empty owner takes its place.
 *   A record that was lent keeps its fields where they are, as an object does.
 */
enum { LOWER_PATH_LIMIT = 128 };

/* The steps from the part out to the binding in ROOT, or to the FIELD of an
 * object or of a lent record. An object keeps its identity, so no path goes
 * through one. A captured variable in ROOT is a field as well: its contents are
 * in SLOT of an object. */
typedef struct LowerPath {
    uint32_t root, depth;
    bool object;
    uint64_t slot;
    XrXirType held; /* by SLOT */
    const XrXirInstruction *field;
    const XrXirInstruction *steps[LOWER_PATH_LIMIT];
} LowerPath;

/* What one step took apart: the fields of a record, or an Array or a Map in a Cell.
 * A container that a reference LENT stays there, and CELL is that reference. The
 * step owns a KEYED index. A part that MOVES leaves an empty owner in a Map. */
typedef struct LowerPathNode {
    XrLirType type;
    XrLirValue *fields;
    uint32_t count;
    XrLirValue cell, index;
    bool lent, keyed, moves;
} LowerPathNode;

/* A binding that is apart now, down to the part at the end of its path. */
typedef struct LowerWay {
    LowerPath path;
    LowerPathRoot place;
    LowerPathNode *nodes;
} LowerWay;

static bool lower_path_field(const Lower *c, const XrXirFunction *f, const XrXirInstruction *step) {
    XrXirType owner = xr_xir_place_type(c->source->types, f, step->args[0]);
    XrLirType type = xr_xir_type_is_struct(c->source->types, owner) ? lower_type(c, owner) : XR_LIR_TYPE_INVALID;
    const XrLirRecordField *fields;
    uint32_t count;
    uint64_t index = (uint64_t)step->immediate;
    return type && xr_lir_aggregate_fields(c->module, type, &fields, &count) == XR_LIR_OK && index < count &&
        fields[index].type == lower_type(c, step->type) && (fields[index].flags & XR_LIR_RECORD_MUTABLE);
}

/* The class of the object whose field STEP names, or NEVER. */
static XrXirType lower_path_class(const Lower *c, const XrXirFunction *f, const XrXirInstruction *step) {
    if (step->op != XR_XIR_FIELD_PLACE) return XR_XIR_NEVER;
    XrXirType type = xr_xir_place_type(c->source->types, f, step->args[0]);
    return xr_xir_type_is_class(c->source->types, type) ? type : XR_XIR_NEVER;
}

/* STEP names a field of the record that a parameter refers to. */
static bool lower_path_lent(const Lower *c, const XrXirFunction *f, const XrXirInstruction *step) {
    if (step->op != XR_XIR_FIELD_PLACE || step->args[0] >= f->parameter_count || lower_boxed(c, f, step->args[0])) return false;
    XrLirType lent = lower_type(c, xr_xir_operand_type(f, step->args[0]));
    return xr_lir_inline_ref_payload(c->module, lent) && xr_lir_field_host(c->module, lent) && lower_path_field(c, f, step);
}

/* What the Map CONTAINER holds for a key, if this back end can replace it. */
static XrLirType lower_path_map_value(const Lower *c, XrXirType container) {
    XrLirType map = lower_type(c, container), value = xr_lir_map_value_type(c->module, map);
    return value && value == lower_type(c, xr_xir_map_element(c->source->types, container)) ? value : XR_LIR_TYPE_INVALID;
}

/* Whether this back end takes the container of STEP apart there. */
static bool lower_path_step(const Lower *c, const XrXirFunction *f, const XrXirInstruction *step) {
    if (step->op == XR_XIR_FIELD_PLACE) return lower_path_field(c, f, step);
    XrXirType container = xr_xir_place_type(c->source->types, f, step->args[0]);
    if (step->op == XR_XIR_INDEX_PLACE)
        return (xr_xir_type_is_map(c->source->types, container) ? lower_path_map_value(c, container) :
            lower_array_element(c, container)) != XR_LIR_TYPE_INVALID;
    XrLirTypeView shape;
    return step->op == XR_XIR_UNWRAP_PLACE && xr_lir_type_view(c->module, lower_type(c, container), &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == lower_type(c, step->type);
}

/* The binding or object that PLACE, or a reference to PLACE, names a part of. */
static bool lower_path(const Lower *c, const XrXirFunction *f, uint32_t place, LowerPath *path) {
    const XrXirTypes *types = c->source->types;
    const XrXirInstruction *step = lower_place_definition(f, place);
    if (step && step->op == XR_XIR_PLACE_BORROW) place = step->args[0];
    path->field = NULL;
    path->object = false;
    for (path->depth = 0; !xr_xir_is_root(types, f, place); place = step->args[0]) {
        step = lower_place_definition(f, place);
        if (!step || path->depth == LOWER_PATH_LIMIT) return false;
        if (lower_path_class(c, f, step) != XR_XIR_NEVER || lower_path_lent(c, f, step)) {
            path->field = step;
            path->root = UINT32_MAX;
            path->object = true;
            path->slot = (uint64_t)step->immediate;
            path->held = step->type;
            return true;
        }
        if (!lower_path_step(c, f, step)) return false;
        path->steps[path->depth++] = step;
    }
    path->root = place;
    if (lower_boxed(c, f, place)) {
        path->object = true;
        path->slot = 0;
        path->held = xr_xir_place_type(types, f, place);
        return true;
    }
    return path->depth;
}

/* The state of the binding that PATH starts at, or UINT32_MAX. */
static uint32_t lower_path_cell(const LowerFunction *f, const LowerPath *path) {
    return path->object ? UINT32_MAX : f->cell_for[path->root];
}
/* What the part at the end of PATH holds. */
static XrXirType lower_path_contents(const LowerPath *path) {
    return path->depth ? path->steps[0]->type : path->held;
}
/* The object that PATH starts in. */
static XrLirType lower_path_owner(const Lower *c, const XrXirFunction *f, const LowerPath *path) {
    return path->field ? lower_type(c, lower_path_class(c, f, path->field)) : lower_box_type(c, path->held);
}
static XrLirType lower_path_host(const Lower *c, const XrXirFunction *f, const LowerPath *path) {
    return path->field ? lower_cell_type(c, lower_path_class(c, f, path->field)) : lower_box_cell(c, path->held);
}

/* The part of a binding that operand A of OP needs in a state, or UINT32_MAX. */
static uint32_t lower_part(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op, uint32_t a) {
    bool call = op->op == XR_XIR_CALL || op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE ||
        op->op == XR_XIR_INVOKE_INDIRECT;
    if (!call && (a || xr_xir_operand_role(op->op, 0) == XR_XIR_OPERAND_VALUE || op->op == XR_XIR_PLACE_READ ||
        op->op == XR_XIR_PLACE_WRITE || op->op == XR_XIR_PLACE_BORROW || op->op == XR_XIR_RANGE_BORROW ||
        xr_xir_op_is_projection(op->op))) return UINT32_MAX;
    uint32_t value = lower_operand_at(f, op, a);
    if (lower_boxed(c, f, value)) return op->op == XR_XIR_PLACE_TAKE ? UINT32_MAX : value;
    const XrXirInstruction *made = lower_place_definition(f, value);
    LowerPath path;
    return made && (call ? made->op == XR_XIR_PLACE_BORROW : xr_xir_op_is_projection(made->op)) &&
        lower_path(c, f, value, &path) ? value : UINT32_MAX;
}
static XrXirType lower_part_type(const Lower *c, const XrXirFunction *f, uint32_t part) {
    return xr_xir_contents(c->source->types, xr_xir_operand_type(f, part));
}
/* Maps and Sets are edited through a Cell, where Arrays and Strings are not. */
static bool lower_edits_in_cell(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op != XR_XIR_MAP_SET && op->op != XR_XIR_SET_ADD && op->op != XR_XIR_HASH_DELETE &&
        op->op != XR_XIR_HASH_CLEAR) return false;
    return lower_part(c, f, op, 0) != UINT32_MAX || lower_unfinished_field(f, lower_operand_at(f, op, 0));
}
static bool lower_edits_part(const XrXirInstruction *op) {
    return op->op == XR_XIR_CALL || op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE ||
        op->op == XR_XIR_INVOKE_INDIRECT || xr_xir_operand_role(op->op, 0) == XR_XIR_OPERAND_WRITE;
}

/* An object of the class OWNER has its field INDEX as a value of TYPE. */
static bool lower_receive_class_field(Lower *c, XrXirType owner, uint64_t index, XrXirType type) {
    XrLirType payload;
    const XrLirRecordField *fields;
    uint32_t count;
    return xr_lir_class_payload(c->module, lower_type(c, owner), &payload) &&
        xr_lir_aggregate_fields(c->module, payload, &fields, &count) == XR_LIR_OK && index < count &&
        fields[index].type == lower_type(c, type);
}

/* OP names a part of a binding, and this back end can move that part. */
static bool lower_receive_part(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    LowerPath path;
    if (!op || !lower_path(c, f, f->parameter_count + (uint32_t)(op - f->instructions), &path)) return false;
    XrXirType contents = lower_path_contents(&path);
    XrXirType owner = path.field ? lower_path_class(c, f, path.field) : XR_XIR_NEVER;
    if (owner != XR_XIR_NEVER && (!lower_receive_class_field(c, owner, (uint64_t)path.field->immediate, path.field->type) ||
        /* A call with several ways out keeps the object in a Cell. */
        (op->op == XR_XIR_PLACE_BORROW && !lower_receive_cell(c, owner)))) return false;
    for (uint32_t n = 0; n < path.depth; ++n) {
        if (path.steps[n]->op != XR_XIR_INDEX_PLACE) continue;
        XrXirType container = xr_xir_place_type(c->source->types, f, path.steps[n]->args[0]);
        if (xr_xir_type_is_map(c->source->types, container)) {
            if (!lower_receive_cell(c, container) || !lower_cell_type(c, container)) return false;
            c->maps = true;
            continue;
        }
        XrLirType element = lower_array_element(c, container);
        bool row = xr_lir_inline_array_ordinal(c->module, element);
        if (row && !xr_lir_inline_array_mutation_element(c->module, element, XR_LIR_ARRAY_OP_SET)) return false;
        if (row) c->module->types[element - XR_LIR_TYPE_COUNT].needs_inline_vacate |=
            xr_lir_array_vacated_element(c->module, element);
        else c->module->needs_string_vacate |= element == XR_LIR_STRING;
    }
    if (lower_hash_type(c, contents) && !lower_receive_cell(c, contents)) return false;
    return op->op != XR_XIR_PLACE_BORROW || (lower_receive_cell(c, contents) && lower_cell_type(c, contents));
}

/* Each part has a state from its operation alone. */
static void lower_part_cells(LowerFunction *f, const XrXirInstruction *op) {
    Lower *c = f->owner;
    uint32_t count = lower_operand_count(f->owner, f->source, op);
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t part = lower_part(c, f->source, op, a);
        if (part == UINT32_MAX || f->cell_for[part] != UINT32_MAX) continue;
        XR_DCHECK(f->cell_count < f->value_count, "each part has one defining value");
        XrXirType type = lower_part_type(c, f->source, part);
        f->cell_for[part] = f->cell_count;
        f->cell_elements[f->cell_count] = lower_array_element(c, type);
        f->cell_types[f->cell_count++] = lower_type(c, type);
        if (f->promoted_arrays) f->promoted_arrays[part] = 1;
    }
}

/* An operation on a part reads the binding around it, even when the binding
 * dies right behind the operation. */
static void lower_path_liveness(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    uint8_t *use = f->use + (size_t)b * f->cell_count, *define = f->define + (size_t)b * f->cell_count;
    bool view = op->op == XR_XIR_RANGE_BORROW;
    bool whole = view || op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_WRITE;
    uint32_t count = whole ? 1 : lower_operand_count(f->owner, source, op);
    for (uint32_t a = 0; a < count; ++a) {
        LowerPath path;
        uint32_t part = whole ? lower_operand_at(source, op, 0) : lower_part(c, source, op, a);
        if (part == UINT32_MAX || !lower_path(c, source, part, &path)) continue;
        if (!whole) define[f->cell_for[part]] = 1;
        bool edits = view ? lower_exclusive_view(c, op->type) : whole ? op->op == XR_XIR_PLACE_WRITE : lower_edits_part(op);
        uint32_t root = lower_path_cell(f, &path);
        if (root == UINT32_MAX) continue;
        if (!define[root]) use[root] = 1;
        if (edits) define[root] = 1;
    }
}

static bool lower_path_value(Lower *c, XrLirBlock block, XrLirInstruction op, XrLirValue *output) {
    op.source = lower_source(c);
    return lower_build(c, xr_lir_emit_value(c->module, block, &op, output));
}
static bool lower_path_effect(Lower *c, XrLirBlock block, XrLirInstruction op) {
    op.source = lower_source(c);
    op.type = XR_LIR_UNIT;
    return lower_build(c, xr_lir_emit_effect(c->module, block, &op));
}
static bool lower_path_drop(LowerFunction *f, XrLirBlock block, XrLirValue *owner) {
    return !lower_managed_type(f->owner, lower_value_type(f, *owner)) || lower_block_drop(f, block, owner);
}

/* The Array operation OPERATION of an Array with elements of ELEMENT. */
static bool lower_path_array(Lower *c, XrLirBlock block, XrLirType element, XrLirArrayOperation operation,
    XrLirType receiver, XrLirValue *arguments, XrLirValue *output) {
    uint32_t intrinsic = 0;
    XrLirStatus status = receiver == XR_LIR_ARRAY ? xr_lir_array_operation(c->module, element, operation, &intrinsic) :
        xr_lir_array_mutator(c->module, element, receiver, operation, &intrinsic);
    XrLirInstruction call = {.op=XR_LIR_CALL_INTRINSIC, .intrinsic=intrinsic, .operands=arguments,
        .operand_count=operation == XR_LIR_ARRAY_OP_SET ? 3u : 2u};
    if (output) call.type = xr_lir_array_item_type(c->module, element);
    return lower_build(c, status) && (output ? lower_path_value(c, block, call, output) : lower_path_effect(c, block, call));
}

/* Reads what the Map RECEIVER holds for KEY, puts PART there, or leaves an
 * empty owner there. A key that is missing ends the program, as an index does. */
static bool lower_path_map(LowerFunction *f, XrLirBlock block, const XrXirInstruction *step, XrLirMapOperation operation,
    XrLirValue receiver, XrLirValue key, XrLirValue *part) {
    Lower *c = f->owner;
    const bool set = operation == XR_LIR_MAP_OP_SET;
    XrLirValue arguments[3] = {receiver, key, set ? *part : (XrLirValue){0}};
    XrLirInstruction call = {.op=XR_LIR_CALL_INTRINSIC, .type=lower_type(c, step->type), .operands=arguments,
        .operand_count=set ? 3u : 2u};
    return lower_build(c, xr_lir_map_operation(c->module, operation, lower_value_type(f, receiver),
        &call.intrinsic)) && (xr_lir_map_changes(operation) ? lower_path_effect(c, block, call) :
            lower_path_value(c, block, call, part));
}
/* The Cell that keeps the key of STEP through a call with several ways out. */
static XrLirValue lower_key_cell(const LowerFunction *f, const XrXirInstruction *step) {
    for (uint32_t n = 0; n < f->key_count; ++n) if (f->keys[n].step == step) return f->keys[n].cell;
    return (XrLirValue){0};
}
/* The key of STEP in BLOCK. It is OWNED there if the literal or the Cell made it. */
static bool lower_path_key(LowerFunction *f, XrLirBlock block, const XrXirInstruction *step, XrLirValue *key, bool *owned) {
    XrLirValue cell = lower_key_cell(f, step);
    *owned = true;
    if (cell.id) return lower_path_value(f->owner, block, (XrLirInstruction){.op=XR_LIR_CELL_TAKE, .type=XR_LIR_STRING,
        .operands=&cell, .operand_count=1}, key);
    if (lower_literal(f, step->args[1])) return lower_literal_value(f, block, step->args[1], key);
    *owned = false;
    return lower_value(f, step->args[1], key);
}

static bool lower_path_empty(LowerFunction *f, XrLirBlock block, const XrXirInstruction *step, XrLirValue *output) {
    Lower *c = f->owner;
    return lower_empty_value(c, block, lower_type(c, step->type), lower_array_element(c, step->type), output);
}

/* What the optional OWNER holds. A null one ends the program, as `!` does. */
static bool lower_path_unwrap(LowerFunction *f, XrLirBlock block, const XrXirInstruction *step, XrLirValue owner,
    XrLirValue *part) {
    return lower_path_value(f->owner, block, (XrLirInstruction){.op=XR_LIR_NULLABLE_UNWRAP,
        .type=lower_type(f->owner, step->type), .operands=&owner, .operand_count=1}, part);
}

/* Takes OWNER apart at STEP. PART receives what the step leads to, unless it
 * is NULL. The rest waits in NODE. OWNER is only a snapshot, or nothing, when
 * the node has a lent container. */
static bool lower_path_enter(LowerFunction *f, XrLirBlock block, const XrXirInstruction *step, XrLirValue owner,
    LowerPathNode *node, XrLirValue *part) {
    Lower *c = f->owner;
    XrXirType container = xr_xir_place_type(c->source->types, f->source, step->args[0]);
    node->type = lower_type(c, container);
    if (step->op == XR_XIR_UNWRAP_PLACE)
        return (!part || lower_path_unwrap(f, block, step, owner, part)) && lower_path_drop(f, block, &owner);
    if (step->op == XR_XIR_INDEX_PLACE && xr_xir_type_is_map(c->source->types, container))
        return lower_path_key(f, block, step, &node->index, &node->keyed) &&
            (!part || lower_path_map(f, block, step, XR_LIR_MAP_OP_INDEX, owner, node->index, part)) &&
            (node->lent || lower_path_value(c, block, (XrLirInstruction){.op=XR_LIR_CELL_NEW,
                .type=lower_cell_type(c, container), .operands=&owner, .operand_count=1}, &node->cell)) &&
            (!owner.id || lower_block_drop(f, block, &owner)) &&
            (!node->moves || !lower_managed_type(c, lower_value_type(f, *part)) ||
                lower_path_map(f, block, step, XR_LIR_MAP_OP_VACATE, node->cell, node->index, NULL));
    if (step->op == XR_XIR_INDEX_PLACE) {
        XrLirType element = lower_array_element(c, container);
        if (!lower_value(f, step->args[1], &node->index)) return false;
        XrLirValue arguments[3] = {owner, node->index};
        if (part && !lower_path_array(c, block, element, XR_LIR_ARRAY_OP_GET, XR_LIR_ARRAY, arguments, part)) return false;
        XrLirInstruction bind = {.op=XR_LIR_CELL_NEW, .type=XR_LIR_ARRAY_CELL, .operands=&owner, .operand_count=1};
        if (!node->lent && !lower_path_value(c, block, bind, &node->cell)) return false;
        if (owner.id && !lower_block_drop(f, block, &owner)) return false;
        if (!part || !lower_managed_type(c, lower_value_type(f, *part))) return true;
        arguments[0] = node->cell;
        return lower_path_array(c, block, element, XR_LIR_ARRAY_OP_VACATE, lower_value_type(f, node->cell), arguments, NULL);
    }
    const XrLirRecordField *fields;
    XR_CHECK(xr_lir_aggregate_fields(c->module, node->type, &fields, &node->count) == XR_LIR_OK,
        "an admitted path goes through a record with fields");
    node->fields = lower_alloc(c, node->count, sizeof(*node->fields));
    if (!node->fields) return false;
    for (uint32_t n = 0; n < node->count; ++n) {
        bool leads = n == (uint64_t)step->immediate;
        if (leads && !part) continue;
        XrLirInstruction field = {.op=XR_LIR_RECORD_FIELD, .type=fields[n].type, .bits=n, .operands=&owner, .operand_count=1};
        if (!lower_path_value(c, block, field, leads ? part : &node->fields[n])) return false;
    }
    return lower_path_drop(f, block, &owner);
}

/* Puts PART back where STEP leads and OWNER together again. Without a part an
 * element stays empty and an optional is null. A lent container never left its place and has no OWNER. */
static bool lower_path_leave(LowerFunction *f, XrLirBlock block, const XrXirInstruction *step, LowerPathNode *node,
    XrLirValue part, XrLirValue *owner) {
    Lower *c = f->owner;
    *owner = (XrLirValue){0};
    if (step->op == XR_XIR_INDEX_PLACE && xr_lir_map_value_type(c->module, node->type))
        return (!part.id || lower_path_map(f, block, step, XR_LIR_MAP_OP_SET, node->cell, node->index, &part)) &&
            (!node->keyed || lower_block_drop(f, block, &node->index)) &&
            (node->lent || lower_path_value(c, block, (XrLirInstruction){.op=XR_LIR_CELL_TAKE, .type=node->type,
                .operands=&node->cell, .operand_count=1}, owner));
    if (step->op == XR_XIR_INDEX_PLACE) {
        XrLirType element = lower_array_element(c, xr_xir_place_type(c->source->types, f->source, step->args[0]));
        XrLirValue arguments[3] = {node->cell, node->index, part};
        XrLirInstruction take = {.op=XR_LIR_CELL_TAKE, .type=XR_LIR_ARRAY, .operands=&node->cell, .operand_count=1};
        return (!part.id || lower_path_array(c, block, element, XR_LIR_ARRAY_OP_SET, lower_value_type(f, node->cell),
            arguments, NULL)) && (node->lent || lower_path_value(c, block, take, owner));
    }
    if (step->op == XR_XIR_UNWRAP_PLACE)
        return lower_path_value(c, block, (XrLirInstruction){.op=part.id ? XR_LIR_NULLABLE_SOME : XR_LIR_NULLABLE_NONE,
            .type=node->type, .operands=part.id ? &part : NULL, .operand_count=part.id ? 1u : 0u}, owner);
    node->fields[step->immediate] = part;
    XrLirInstruction build = {.op=XR_LIR_RECORD_NEW, .type=node->type, .operands=node->fields, .operand_count=node->count};
    bool good = lower_path_value(c, block, build, owner);
    for (uint32_t n = 0; good && n < node->count; ++n)
        if (n != (uint64_t)step->immediate) good = lower_path_drop(f, block, &node->fields[n]);
    return good;
}

static bool lower_path_reference_write(LowerFunction *f, XrLirBlock block, XrLirValue reference, XrLirValue value) {
    XrLirType type = lower_value_type(f, reference);
    XrLirValue operands[2] = {reference, value};
    return lower_path_effect(f->owner, block, (XrLirInstruction){.op=type == XR_LIR_STATE_REF ? XR_LIR_STATE_WRITE :
        type == XR_LIR_MAP_STRING_I64_REF ? XR_LIR_MAP_REF_WRITE : XR_LIR_CELL_WRITE, .operands=operands, .operand_count=2});
}
static bool lower_path_object(LowerFunction *f, XrLirBlock block, const LowerPath *path, XrLirOp op,
    const LowerPathRoot *place, XrLirValue *value) {
    XrLirValue operands[2] = {place->object};
    XrLirInstruction access = {.op=op, .bits=path->slot, .operands=operands, .operand_count=1};
    if (op != XR_LIR_CLASS_WRITE) {
        access.type = lower_type(f->owner, path->held);
        return lower_path_value(f->owner, block, access, value);
    }
    operands[1] = *value;
    access.operand_count = 2;
    return lower_path_effect(f->owner, block, access);
}
/* Ends a path that starts at an object which a Cell gave back. */
static bool lower_path_root_end(LowerFunction *f, XrLirBlock block, LowerPathRoot *place) {
    return !place->lent || lower_block_drop(f, block, &place->object);
}
static bool lower_path_root_read(LowerFunction *f, XrLirBlock block, const LowerPath *path, LowerPathRoot *place,
    XrLirValue *owner) {
    Lower *c = f->owner;
    if (path->object) return lower_path_object(f, block, path, XR_LIR_CLASS_FIELD, place, owner);
    if (place->state) {
        *owner = *place->state;
        XR_CHECK(owner->id, "Checked XIR initializes a binding before anything names a part of it");
        return true;
    }
    if (!lower_value(f, path->root, &place->reference)) return false;
    XrLirType type = lower_value_type(f, place->reference);
    XrXirType contents = xr_xir_place_type(c->source->types, f->source, path->root);
    return lower_path_value(c, block, (XrLirInstruction){.op=type == XR_LIR_STATE_REF ? XR_LIR_STATE_READ :
        type == XR_LIR_ARRAY_REF ? XR_LIR_ARRAY_REF_READ : type == XR_LIR_MAP_STRING_I64_REF ? XR_LIR_MAP_REF_READ :
        XR_LIR_CELL_READ, .type=lower_type(c, contents),
        .operands=&place->reference, .operand_count=1}, owner);
}
static bool lower_path_root_take(LowerFunction *f, XrLirBlock block, const LowerPath *path, LowerPathRoot *place,
    XrLirValue *owner) {
    Lower *c = f->owner;
    XrLirValue empty = {0};
    if (path->object) return lower_path_object(f, block, path, lower_managed_type(c, lower_type(c, path->held)) ?
        XR_LIR_CLASS_TAKE : XR_LIR_CLASS_FIELD, place, owner);
    if (!lower_path_root_read(f, block, path, place, owner)) return false;
    if (place->state) *place->state = (XrLirValue){0};
    if (place->state || !lower_managed_type(c, lower_value_type(f, *owner))) return true;
    XrXirType contents = xr_xir_place_type(c->source->types, f->source, path->root);
    return lower_empty_value(c, block, lower_type(c, contents), lower_array_element(c, contents), &empty) &&
        lower_path_reference_write(f, block, place->reference, empty) && lower_block_drop(f, block, &empty);
}
/* The container behind a reference is edited where it is. SNAPSHOT receives it
 * for a step that reads an element, unless it is NULL. */
static bool lower_path_root_lend(LowerFunction *f, XrLirBlock block, LowerWay *way, LowerPathNode *node,
    XrLirValue *snapshot) {
    if (snapshot && !lower_path_root_read(f, block, &way->path, &way->place, snapshot)) return false;
    node->lent = true;
    if (!lower_value(f, way->path.root, &node->cell)) return false;
    XrLirValue state = node->cell;
    if (lower_value_type(f, state) != XR_LIR_STATE_REF) return true;
    XrXirType container = xr_xir_place_type(f->owner->source->types, f->source, way->path.root);
    XrLirType map = lower_type(f->owner, container);
    XrLirInstruction borrow = {.op=XR_LIR_ARRAY_BORROW, .type=XR_LIR_ARRAY_REF, .operands=&state, .operand_count=1};
    if (map == XR_LIR_MAP_STRING_I64) borrow.op = XR_LIR_MAP_BORROW, borrow.type = XR_LIR_MAP_STRING_I64_REF;
    else if (xr_lir_hash_table_type(f->owner->module, map))
        borrow.op = XR_LIR_VALUE_REF_STATE, borrow.type = lower_cell_type(f->owner, container);
    return lower_path_value(f->owner, block, borrow, &node->cell);
}
static bool lower_path_root_put(LowerFunction *f, XrLirBlock block, const LowerPath *path, LowerPathRoot *place,
    XrLirValue owner) {
    if (place->state) { *place->state = owner; return true; }
    return (path->object ? lower_path_object(f, block, path, XR_LIR_CLASS_WRITE, place, &owner) :
        lower_path_reference_write(f, block, place->reference, owner)) && lower_path_drop(f, block, &owner);
}

/* Takes the binding of WAY apart down to its part, which moves to PART unless
 * that is NULL. */
static bool lower_way_open(LowerFunction *f, XrLirBlock block, LowerWay *way, XrLirValue *part) {
    const LowerPath *path = &way->path;
    XrLirValue owner = {0}, inner = {0};
    if (!path->depth) return !part || lower_path_root_take(f, block, path, &way->place, part);
    way->nodes = lower_alloc(f->owner, path->depth, sizeof(*way->nodes));
    if (!way->nodes) return false;
    const bool lent = !path->object && !way->place.state && path->steps[path->depth - 1]->op == XR_XIR_INDEX_PLACE;
    if (lent ? !lower_path_root_lend(f, block, way, &way->nodes[path->depth - 1], path->depth > 1 || part ? &owner : NULL) :
        !lower_path_root_take(f, block, path, &way->place, &owner)) return false;
    /* An edit in place needs the only owner of what it edits: the part itself,
     * or the innermost container, whose element is replaced. */
    const bool edits = part && lower_managed_type(f->owner, lower_type(f->owner, path->steps[0]->type));
    uint32_t innermost = 0;
    while (innermost < path->depth && path->steps[innermost]->op != XR_XIR_INDEX_PLACE) ++innermost;
    for (uint32_t n = path->depth; n;) {
        --n;
        way->nodes[n].moves = edits || n > innermost;
        if (!lower_path_enter(f, block, path->steps[n], owner, &way->nodes[n], n || part ? &inner : NULL)) return false;
        owner = inner;
    }
    if (part) *part = inner;
    return true;
}
static void lower_way_free(LowerWay *way) {
    for (uint32_t n = 0; way->nodes && n < way->path.depth; ++n) xr_free(way->nodes[n].fields);
    xr_free(way->nodes);
    way->nodes = NULL;
}
/* Puts the binding of WAY together again around PART, which stays with the
 * caller. Without a part an empty owner stands where the way leads. */
static bool lower_way_close(LowerFunction *f, XrLirBlock block, LowerWay *way, const XrLirValue *part) {
    const LowerPath *path = &way->path;
    XrLirValue inner = part ? *part : (XrLirValue){0}, owner = {0};
    if (!path->depth) return !part || (path->object ? lower_path_object(f, block, path, XR_LIR_CLASS_WRITE, &way->place, &inner) :
        lower_path_reference_write(f, block, way->place.reference, inner));
    bool good = part || path->steps[0]->op != XR_XIR_FIELD_PLACE || lower_path_empty(f, block, path->steps[0], &inner);
    for (uint32_t n = 0; good && n < path->depth; ++n) {
        good = lower_path_leave(f, block, path->steps[n], &way->nodes[n], inner, &owner) &&
            (!inner.id || (!n && part) || lower_path_drop(f, block, &inner));
        inner = owner;
    }
    lower_way_free(way);
    return good && (!owner.id || lower_path_root_put(f, block, path, &way->place, owner));
}

/* Moves the part at the end of PATH out to OUTPUT and puts INPUT there. With
 * neither the part has no owner to move and is only read. */
static bool lower_path_exchange(LowerFunction *f, XrLirBlock block, const LowerPath *path, LowerPathRoot place,
    XrLirValue *output, const XrLirValue *input) {
    LowerWay way = {.path=*path, .place=place};
    if (lower_way_open(f, block, &way, output) && lower_way_close(f, block, &way, input)) return true;
    lower_way_free(&way);
    return false;
}

/* Finds the start of PATH. A field belongs to an object that was read, or to
 * the record that a parameter refers to. */
static bool lower_path_start(LowerFunction *f, const LowerPath *path, LowerPathRoot *place) {
    uint32_t cell = lower_path_cell(f, path);
    *place = (LowerPathRoot){.state=cell == UINT32_MAX ? NULL : &f->current[cell]};
    if (!path->object) return true;
    if (!path->field) return lower_value(f, path->root, &place->object);
    const XrXirInstruction *made = lower_place_definition(f->source, path->field->args[0]);
    return lower_value(f, made ? made->args[0] : path->field->args[0], &place->object);
}

/* Reads the part at the end of PATH from PLACE and leaves the binding alone. */
static bool lower_path_peek(LowerFunction *f, uint32_t b, const LowerPath *path, LowerPathRoot *place, XrLirValue *output) {
    Lower *c = f->owner;
    XrLirValue owner = {0};
    if (!lower_path_root_read(f, f->blocks[b], path, place, &owner)) return false;
    if (!path->depth && place->state) return lower_managed_copy(f, b, owner, output);
    for (uint32_t n = path->depth; n;) {
        const XrXirInstruction *step = path->steps[--n];
        XrLirValue part = {0}, arguments[2] = {owner};
        XrXirType container = xr_xir_place_type(c->source->types, f->source, step->args[0]);
        if (step->op == XR_XIR_INDEX_PLACE && xr_xir_type_is_map(c->source->types, container)) {
            bool owned;
            if (!lower_path_key(f, f->blocks[b], step, &arguments[1], &owned) ||
                !lower_path_map(f, f->blocks[b], step, XR_LIR_MAP_OP_INDEX, owner, arguments[1], &part) ||
                (owned && !lower_block_drop(f, f->blocks[b], &arguments[1]))) return false;
        } else if (step->op == XR_XIR_INDEX_PLACE) {
            XrLirType element = lower_array_element(c, container);
            if (!lower_value(f, step->args[1], &arguments[1]) || !lower_path_array(c, f->blocks[b], element,
                XR_LIR_ARRAY_OP_GET, XR_LIR_ARRAY, arguments, &part)) return false;
        } else if (step->op == XR_XIR_UNWRAP_PLACE) {
            if (!lower_path_unwrap(f, f->blocks[b], step, owner, &part)) return false;
        } else if (!lower_path_value(c, f->blocks[b], (XrLirInstruction){.op=XR_LIR_RECORD_FIELD,
            .type=lower_type(c, step->type), .bits=(uint64_t)step->immediate, .operands=&owner, .operand_count=1}, &part))
            return false;
        /* The binding keeps its own owner. Every other one was read here. */
        if ((n + 1 < path->depth || !place->state) && !lower_path_drop(f, f->blocks[b], &owner)) return false;
        owner = part;
    }
    *output = owner;
    return true;
}
static bool lower_path_read(LowerFunction *f, uint32_t b, const LowerPath *path, XrLirValue *output) {
    LowerPathRoot place;
    return lower_path_start(f, path, &place) && lower_path_peek(f, b, path, &place, output);
}

/* Names a part, reads it whole or replaces it whole. */
static bool lower_path_instruction(LowerFunction *f, uint32_t b, uint32_t i, bool *handled) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    const XrXirInstruction *op = &source->instructions[i];
    bool names = xr_xir_op_is_projection(op->op) || op->op == XR_XIR_PLACE_BORROW;
    /* A closure still names the variable that a take reads. */
    bool take = op->op == XR_XIR_PLACE_TAKE && lower_boxed(c, source, op->args[0]);
    bool whole = op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_WRITE || take;
    *handled = false;
    if (!names && !whole) return true;
    LowerPath path;
    if (!lower_path(c, source, names ? source->parameter_count + i : op->args[0], &path)) return true;
    *handled = true;
    if (names) return true;
    if (op->op != XR_XIR_PLACE_WRITE) return lower_path_read(f, b, &path, &f->values[source->parameter_count + i]);
    XrLirValue value = {0};
    LowerPathRoot place;
    /* The part that the new value replaces ends while its container is apart. */
    const bool marked = lower_path_cell(f, &path) == UINT32_MAX && lower_edit_closes(c, lower_path_contents(&path));
    if (!lower_value(f, op->args[1], &value) || !lower_path_start(f, &path, &place) ||
        !lower_edit_mark(f, f->blocks[b], marked, true)) return false;
    /* Taking the value of a guarded field out opens the change that putting
     * the next one back ends. */
    XrLirValue replaced = {0};
    const bool guarded = path.object && !path.depth &&
        xr_lir_guarded_field(c->module, lower_value_type(f, place.object), path.slot);
    return lower_path_exchange(f, f->blocks[b], &path, place, guarded ? &replaced : NULL, &value) &&
        (!guarded || lower_block_drop(f, f->blocks[b], &replaced)) &&
        lower_edit_mark(f, f->blocks[b], marked, false);
}

/* The binding stays apart while an operation of its own edits one part. */
static bool lower_edits_apart(const LowerFunction *f, const XrXirInstruction *op) {
    return xr_xir_operand_role(op->op, 0) == XR_XIR_OPERAND_WRITE && !lower_unwinds(f->owner, f->source, op);
}
/* A call can release anything while it has the part. An operation releases only
 * what the part holds. */
static bool lower_part_marked(const LowerFunction *f, const XrXirInstruction *op, const LowerPath *path) {
    return lower_path_cell(f, path) == UINT32_MAX && (lower_edits_apart(f, op) ?
        lower_edit_closes(f->owner, lower_path_contents(path)) : lower_edits_visible(f->owner));
}
static void lower_way_end(LowerFunction *f) {
    if (f->way) lower_way_free(f->way);
    xr_free(f->way);
    f->way = NULL;
}
static void lower_parts_forward(LowerFunction *f, const LowerGuardOwners *owners) {
    for (uint32_t n = 0; f->way && f->way->nodes && n < f->way->path.depth; ++n) {
        LowerPathNode *node = &f->way->nodes[n];
        if (node->fields) lower_guard_forward(owners, node->fields, node->count);
        lower_guard_forward(owners, &node->cell, 1);
        lower_guard_forward(owners, &node->index, 1);
    }
    if (f->way) lower_guard_forward(owners, &f->way->place.object, 1);
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) lower_guard_forward(owners, &f->hosts[cell].object, 1);
    if (f->boxes) lower_guard_forward(owners, f->boxes, f->value_count);
}
/* Whether the open parts and loans of this operation hold owner ID. */
static bool lower_parts_hold(const LowerFunction *f, uint32_t id) {
    for (uint32_t n = 0; f->way && f->way->nodes && n < f->way->path.depth; ++n) {
        const LowerPathNode *node = &f->way->nodes[n];
        if (node->cell.id == id) return true;
        for (uint32_t field = 0; node->fields && field < node->count; ++field)
            if (node->fields[field].id == id) return true;
    }
    if (f->way && f->way->place.object.id == id) return true;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) if (f->hosts[cell].object.id == id) return true;
    for (uint32_t v = 0; f->boxes && v < f->value_count; ++v) if (f->boxes[v].id == id) return true;
    return false;
}

/* The keys on PATH stay in Cells of the frame, one for each. */
static bool lower_keys_lend(LowerFunction *f, uint32_t b, const LowerPath *path) {
    Lower *c = f->owner;
    for (uint32_t n = 0; n < path->depth; ++n) {
        const XrXirInstruction *step = path->steps[n];
        XrLirValue key = {0};
        if (step->op != XR_XIR_INDEX_PLACE || lower_literal(f, step->args[1]) ||
            !lower_managed_type(c, lower_type(c, xr_xir_operand_type(f->source, step->args[1])))) continue;
        if (!lower_value(f, step->args[1], &key)) return false;
        if (lower_unowned_value(f, key)) continue;
        if (f->key_count == f->key_capacity) {
            uint32_t capacity = f->key_capacity ? f->key_capacity * 2 : 4;
            LowerKey *keys = lower_alloc(c, capacity, sizeof(*keys));
            if (!keys) return false;
            if (f->key_count) memcpy(keys, f->keys, f->key_count * sizeof(*keys));
            xr_free(f->keys);
            f->keys = keys;
            f->key_capacity = capacity;
        }
        LowerKey *kept = &f->keys[f->key_count++];
        kept->step = step;
        if (!lower_path_value(c, f->blocks[b], (XrLirInstruction){.op=XR_LIR_CELL_NEW, .type=XR_LIR_STRING_CELL,
            .operands=&key, .operand_count=1}, &kept->cell)) return false;
    }
    return true;
}
/* A call with several ways out writes the part back on each of them, so the
 * object that has the part and every key on the way stay in Cells of the frame. */
static bool lower_host_lend(LowerFunction *f, uint32_t b, const XrXirInstruction *op, const LowerPath *path,
    LowerPathRoot *place) {
    Lower *c = f->owner;
    if (op->op != XR_XIR_INVOKE && op->op != XR_XIR_INVOKE_INDIRECT && !lower_unwinds(c, f->source, op)) return true;
    if (!lower_keys_lend(f, b, path)) return false;
    if (!place->object.id || lower_unowned_value(f, place->object)) return true;
    XrLirValue cell = {0};
    XrLirInstruction make = {.op=XR_LIR_CELL_NEW, .type=lower_path_host(c, f->source, path),
        .operands=&place->object, .operand_count=1};
    if (!lower_path_value(c, f->blocks[b], make, &cell)) return false;
    *place = (LowerPathRoot){.object=cell, .lent=true};
    return true;
}
/* The object that has the part with state CELL, in BLOCK. */
static bool lower_host_return(LowerFunction *f, XrLirBlock block, const LowerPath *path, uint32_t cell,
    LowerPathRoot *place) {
    *place = f->hosts[cell];
    if (!place->lent) return true;
    XrLirInstruction take = {.op=XR_LIR_CELL_TAKE, .type=lower_path_owner(f->owner, f->source, path),
        .operands=&f->hosts[cell].object, .operand_count=1};
    return lower_path_value(f->owner, block, take, &place->object);
}

/* Moves every part that OP works on into its state. */
static bool lower_parts_open(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    Lower *c = f->owner;
    uint32_t count = lower_operand_count(f->owner, f->source, op);
    for (uint32_t a = 0; a < count; ++a) {
        LowerPath path;
        uint32_t part = lower_part(c, f->source, op, a);
        if (part == UINT32_MAX || !lower_path(c, f->source, part, &path)) continue;
        uint32_t cell = f->cell_for[part];
        XrLirValue *state = &f->current[cell];
        if (!lower_edits_part(op)) {
            if (!lower_path_read(f, b, &path, state)) return false;
            continue;
        }
        LowerPathRoot place;
        bool good = lower_path_start(f, &path, &place) &&
            lower_edit_mark(f, f->blocks[b], lower_part_marked(f, op, &path), true);
        if (good && lower_edits_apart(f, op)) {
            XR_CHECK(!f->way, "an operation edits one part");
            f->way = lower_alloc(c, 1, sizeof(*f->way));
            if (f->way) *f->way = (LowerWay){.path=path, .place=place};
            good = f->way && lower_way_open(f, f->blocks[b], f->way, state);
        } else if (good) {
            good = lower_managed_type(c, lower_type(c, lower_path_contents(&path))) ?
                lower_path_exchange(f, f->blocks[b], &path, place, state, NULL) : lower_path_peek(f, b, &path, &place, state);
            good = good && lower_host_lend(f, b, op, &path, &place);
            f->hosts[cell] = place;
        }
        if (!good) return false;
    }
    return true;
}

/* Moves the parts that OP worked on back into their bindings. */
static bool lower_parts_close(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    Lower *c = f->owner;
    uint32_t count = lower_operand_count(f->owner, f->source, op);
    for (uint32_t a = 0; a < count; ++a) {
        LowerPath path;
        uint32_t part = lower_part(c, f->source, op, a);
        if (part == UINT32_MAX || !lower_path(c, f->source, part, &path)) continue;
        uint32_t cell = f->cell_for[part];
        XrLirValue *state = &f->current[cell];
        LowerPathRoot place = {0};
        bool good = true;
        if (f->way) {
            good = lower_way_close(f, f->blocks[b], f->way, state);
            place = f->way->place;
        } else if (lower_edits_part(op)) {
            good = lower_host_return(f, f->blocks[b], &path, cell, &place) &&
                lower_path_exchange(f, f->blocks[b], &path, place, NULL, state);
            f->hosts[cell] = (LowerPathRoot){0};
        }
        lower_way_end(f);
        if (!good || !lower_path_root_end(f, f->blocks[b], &place) || !lower_path_drop(f, f->blocks[b], state) ||
            !lower_edit_mark(f, f->blocks[b], lower_edits_part(op) && lower_part_marked(f, op, &path), false))
            return false;
        *state = (XrLirValue){0};
    }
    f->key_count = 0;
    return true;
}
/* Ends the keys of PATH in BLOCK, where its part does not return. */
static bool lower_keys_drop(LowerFunction *f, XrLirBlock block, const LowerPath *path) {
    for (uint32_t n = 0; n < path->depth; ++n) {
        XrLirValue key = {0};
        bool owned;
        if (lower_key_cell(f, path->steps[n]).id &&
            !(lower_path_key(f, block, path->steps[n], &key, &owned) && lower_block_drop(f, block, &key))) return false;
    }
    return true;
}

/* Whether CALL may change what state CELL holds, whole or in a part. What such
 * a call leaves there is not what the block in front of it had. */
static bool lower_call_edits(const LowerFunction *f, const XrXirInstruction *call, uint32_t cell) {
    uint32_t count = lower_operand_count(f->owner, f->source, call), value;
    for (uint32_t a = 0; a < count; ++a) {
        LowerPath path;
        if (lower_lent_state(f, call, a, &value) == cell) return true;
        uint32_t part = lower_part(f->owner, f->source, call, a);
        if (part != UINT32_MAX && lower_path(f->owner, f->source, part, &path) && lower_path_cell(f, &path) == cell)
            return true;
    }
    return false;
}

/* Whether state CELL holds a part of a binding while OP works on it. */
static bool lower_part_state(const LowerFunction *f, const XrXirInstruction *op, uint32_t cell) {
    uint32_t count = lower_operand_count(f->owner, f->source, op);
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t part = lower_part(f->owner, f->source, op, a);
        if (part != UINT32_MAX && f->cell_for[part] == cell) return true;
    }
    return false;
}

/* A call with several ways out leaves into BLOCK. The part at the end of PATH
 * returns there to the binding in STATE, or to the one a reference names. */
static bool lower_part_return(LowerFunction *f, XrLirBlock block, uint32_t part, const LowerPath *path,
    XrLirValue *state) {
    XrLirValue owner = {0};
    LowerPathRoot place = {.state=state};
    uint32_t cell = f->cell_for[part];
    XR_CHECK(f->loans[cell].id, "a call with several ways out borrows each part in a Cell");
    return lower_loan_take(f, block, cell, &owner) &&
        (!path->object || lower_host_return(f, block, path, cell, &place)) &&
        lower_path_exchange(f, block, path, place, NULL, &owner) &&
        lower_path_root_end(f, block, &place) && lower_path_drop(f, block, &owner) &&
        lower_edit_mark(f, block, !state && lower_edits_visible(f->owner), false);
}
/* The parts of the bindings with state CELL return in BLOCK. With UINT32_MAX
 * those return whose bindings a reference names. */
static bool lower_parts_return(LowerFunction *f, XrLirBlock block, const XrXirInstruction *op, uint32_t cell,
    XrLirValue *state) {
    uint32_t count = lower_operand_count(f->owner, f->source, op);
    for (uint32_t a = 0; a < count; ++a) {
        LowerPath path;
        uint32_t part = lower_part(f->owner, f->source, op, a);
        if (part != UINT32_MAX && lower_path(f->owner, f->source, part, &path) && lower_path_cell(f, &path) == cell &&
            !lower_part_return(f, block, part, &path, state)) return false;
    }
    return true;
}

/* A place whose contents one operation edits: an Array, a Map or a Set. */
static bool lower_receive_container(Lower *c, XrXirType type) {
    return lower_array_element(c, type) || xr_lir_hash_type(c->module, lower_type(c, type)) ||
        lower_unsupported(c, "non-container place");
}

/* The contents of a binding that an operation works on take the same families
 * as a value of their type. */
static bool lower_receive_contents(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (xr_xir_operand_role(op->op, 0) == XR_XIR_OPERAND_VALUE || op->op == XR_XIR_RANGE_BORROW ||
        lower_named_binding(f, op) != UINT32_MAX) return true;
    uint32_t receiver = lower_operand_at(f, op, 0);
    XrXirType type = lower_binding_contents(c, f, receiver);
    if (type == XR_XIR_NEVER) return true;
    if (!lower_receive_type(c, type)) return false;
    c->arrays |= lower_array_element(c, type) != XR_LIR_TYPE_INVALID;
    c->maps |= lower_map_type(c, type);
    return xr_xir_type_is_struct(c->source->types, type) || xr_xir_type_is_nullable(c->source->types, type) ||
        lower_receive_container(c, type);
}
