/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_record_edit.inc.c - Field updates in checked value records
 */
static XrLirType lower_record_place_type(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *place) {
    if (!place || place->op != XR_XIR_CELL_PLACE || !xr_xir_type_is_struct(c->source->types, place->type))
        return XR_LIR_TYPE_INVALID;
    const XrXirInstruction *binding = lower_place_definition(f, place->args[0]);
    if (!binding || (binding->op != XR_XIR_CELL_NEW && binding->op != XR_XIR_SLOT_LOAD) ||
        xr_xir_cell_element(c->source->types, binding->type) != place->type)
        return XR_LIR_TYPE_INVALID;
    return lower_type(c, place->type);
}

static bool lower_record_place(const Lower *c, const XrXirFunction *f, const XrXirInstruction *place) {
    XrLirType type = lower_record_place_type(c, f, place);
    const XrLirRecordField *fields;
    uint32_t count;
    if (!type || xr_lir_aggregate_fields(c->module, type, &fields, &count) != XR_LIR_OK) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (fields[i].flags & XR_LIR_RECORD_MUTABLE) return true;
    return false;
}

enum { LOWER_RECORD_PATH_LIMIT = 128 };

static const XrXirInstruction *lower_record_path(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *field, const XrXirInstruction **path, uint32_t *depth) {
    for (uint32_t n = 0; field && field->op == XR_XIR_FIELD_PLACE && n < LOWER_RECORD_PATH_LIMIT; ++n) {
        const XrXirInstruction *parent = lower_place_definition(f, field->args[0]);
        if (!parent || !xr_xir_type_is_struct(c->source->types, parent->type)) return NULL;
        XrLirType type = lower_type(c, parent->type);
        const XrLirRecordField *fields;
        uint32_t count;
        uint64_t index = (uint64_t)field->immediate;
        if (!type || xr_lir_aggregate_fields(c->module, type, &fields, &count) != XR_LIR_OK ||
            index >= count || fields[index].type != lower_type(c, field->type) ||
            !(fields[index].flags & XR_LIR_RECORD_MUTABLE)) return NULL;
        if (path) path[n] = field;
        if (parent->op == XR_XIR_CELL_PLACE) {
            if (depth) *depth = n + 1;
            return lower_record_place_type(c, f, parent) ? parent : NULL;
        }
        field = parent;
    }
    return NULL;
}

static const XrXirInstruction *lower_record_field_place(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *field) {
    return lower_record_path(c, f, field, NULL, NULL);
}

static bool lower_record_edit_read(LowerFunction *f, uint32_t block, const XrXirInstruction *root,
    XrLirValue *reference, XrLirValue *record) {
    Lower *c = f->owner;
    uint32_t cell = f->cell_for[root->args[0]];
    if (cell != UINT32_MAX) {
        *record = f->current[cell];
        return record->id || lower_unsupported(c, "uninitialized record binding");
    }
    if (lower_module_cell(c, c->function, root->args[0]) == UINT32_MAX)
        return lower_unsupported(c, "record field requires a local or module binding");
    if (!lower_value(f, root->args[0], reference)) return false;
    XrLirInstruction read = {.op=XR_LIR_STATE_READ,.type=lower_type(c,root->type),
        .operands=reference,.operand_count=1,.source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &read, record)) &&
        lower_fail_runtime_forward(f, block, record, 1);
}

/* When a local record dies at its update, the projected Array can be
 * unique before the push. As in hold_record_field, only plain sibling
 * loads and integer induction are movable. On a split edit a handler
 * must never see an already retired record. */
static bool lower_record_last_projection(LowerFunction *f, uint32_t block, uint32_t index,
    XrLirValue record, const XrLirRecordField *fields, uint32_t count, uint32_t member) {
    Lower *c = f->owner;
    const XrLirFunctionData *fn = &c->module->functions[f->function.id - 1];
    const XrLirBlockData *bb = &fn->blocks[f->blocks[block].id - 1];
    if (!block || bb->instruction_count != 1 || fn->error || fn->scope_count ||
        fn->closure.callable || fn->generator || fn->initializer_module || fn->callable_parameter_count ||
        lower_recovery_handler(c, f->source, block)) return false;
    uint32_t p = 0;
    while (p < bb->parameter_count && bb->parameters[p] != record.id) ++p;
    if (p == bb->parameter_count) return false;
    for (uint32_t i = 0; i < count; ++i) {
        XrLirType t = fields[i].type;
        if (i != member && t != XR_LIR_I64 && t != XR_LIR_I1 && t != XR_LIR_F64) return false;
    }
    const XrXirBlock *source = &f->source->blocks[block];
    for (uint32_t i = index + 1; i < source->first + source->count; ++i) {
        const XrXirInstruction *op = &f->source->instructions[i];
        if (op->op == XR_XIR_JUMP) return true;
        if (lower_state_read(op->op) || lower_state_write(op->op)) {
            if (f->cell_for[op->args[0]] == UINT32_MAX ||
                f->cell_types[f->cell_for[op->args[0]]] != XR_LIR_I64) return false;
        } else if (op->op != XR_XIR_CONST_INT && op->op != XR_XIR_ADD_INT && op->op != XR_XIR_SUB_INT)
            return false;
    }
    return false;
}

static bool lower_record_replace_field(LowerFunction *f, uint32_t block, XrLirType type,
    XrLirInstruction field, XrLirValue incoming, XrLirValue *value, XrLirValue *push) {
    Lower *c = f->owner;
    const XrLirRecordField *fields;
    uint32_t count;
    if (xr_lir_aggregate_fields(c->module, type, &fields, &count) != XR_LIR_OK)
        return lower_unsupported(c, "record edit lost its physical fields");
    XR_DCHECK(field.bits < count, "record edit keeps its checked member ordinal");
    XrLirValue *parts = lower_alloc(c, count, sizeof(*parts));
    if (!parts) return false;
    parts[field.bits] = incoming;
    bool good = true;
    for (uint32_t n = 0; good && n < count; ++n) {
        if (n == field.bits) continue;
        XrLirInstruction sibling = field;
        sibling.bits = n;
        sibling.type = fields[n].type;
        good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &sibling, &parts[n]));
    }
    if (good && push) {
        XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
            .operands=field.operands,.operand_count=1,.source=field.source};
        good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &drop)) &&
            lower_array_held_write(f, block, push, 0, 2, true, &parts[field.bits]);
    }
    XrLirInstruction build = {.op=XR_LIR_RECORD_NEW,.type=type,.operands=parts,
        .operand_count=count,.source=field.source};
    if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &build, value));
    xr_free(parts);
    return good;
}

static bool lower_record_publish(LowerFunction *f, uint32_t block, const XrXirInstruction *root,
    XrLirValue reference, XrLirValue value) {
    Lower *c = f->owner;
    if (!reference.id) {
        f->current[f->cell_for[root->args[0]]] = value;
        return true;
    }
    XrLirValue args[] = {reference,value};
    XrLirInstruction write = {.op=XR_LIR_STATE_WRITE,.type=XR_LIR_UNIT,.operands=args,
        .operand_count=2,.source=lower_source(c)};
    return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &write));
}

static bool lower_record_array_push(LowerFunction *f, uint32_t block, XrLirType element,
    XrLirValue *saved, uint32_t depth, XrLirValue *updated) {
    Lower *c = f->owner;
    /* Each normal continuation carries the enclosing records, the
     * snapshot and the item until the last use of that owner. */
    XrLirValue *array = &saved[depth], *item = &saved[depth + 1];
    /* A split push must carry its held projection and every enclosing record
     * across the success edge. The failure edge releases the held owner. */
    if (lower_task_recovered(f) && !f->has_frontier && xr_lir_array_holdable(element))
        return lower_array_held_write(f, block, saved, depth, 2, true, updated);
    uint32_t intrinsic = 0;
    if (!lower_build(c, xr_lir_array_mutator(c->module, element, XR_LIR_ARRAY_CELL,
        XR_LIR_ARRAY_OP_PUSH, &intrinsic))) return false;
    XrLirInstruction cell = {.op=XR_LIR_CELL_NEW,.type=XR_LIR_ARRAY_CELL,
        .operand_count=1,.operands=array,.source=lower_source(c)};
    XrLirValue args[2] = {{0}};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &cell, &args[0])) ||
        !lower_fail_runtime_forward(f, block, saved, depth + 2)) return false;
    args[1] = *item;
    XrLirInstruction release = {.op=XR_LIR_ARRAY_DROP,.type=XR_LIR_UNIT,
        .operand_count=1,.operands=array,.source=cell.source};
    XrLirInstruction append = {.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_UNIT,
        .intrinsic=intrinsic,.operand_count=2,.operands=args,.source=cell.source};
    if (!lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &release)) ||
        !lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &append)) ||
        !lower_fail_runtime_forward(f, block, saved, depth) ||
        !lower_array_read(f, block, args[0], array) ||
        !lower_fail_runtime_forward(f, block, saved, depth + 1)) return false;
    *updated = *array;
    release.op = XR_LIR_ARRAY_CELL_DROP;
    release.operands = args;
    return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &release));
}

static bool lower_record_edit_instruction(LowerFunction *f, uint32_t block, uint32_t i, bool *handled) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    const XrXirInstruction *op = &source->instructions[i];
    if (op->op == XR_XIR_CELL_PLACE || op->op == XR_XIR_FIELD_PLACE) {
        *handled = op->op == XR_XIR_CELL_PLACE ? lower_record_place(c, source, op) :
            lower_record_field_place(c, source, op) != NULL;
        return true;
    }
    *handled = false;
    bool pushing = op->op == XR_XIR_ARRAY_PUSH;
    if (!pushing && op->op != XR_XIR_PLACE_READ && op->op != XR_XIR_PLACE_WRITE) return true;
    const XrXirInstruction *path[LOWER_RECORD_PATH_LIMIT];
    uint32_t depth = 0;
    const XrXirInstruction *place = lower_place_definition(source, op->args[0]);
    const XrXirInstruction *root = lower_record_path(c, source, place, path, &depth);
    if (!root) return true;
    XrLirType element = pushing ? lower_array_element(c, place->type) : XR_LIR_TYPE_INVALID;
    if (pushing) {
        bool direct = xr_lir_internal_array_family(element) != UINT32_MAX &&
            xr_lir_record_array_field_supported(c->module, element, true);
        if (!direct && !xr_lir_array_collection_backing(c->module, element)) return true;
    }
    *handled = true;
    XrLirValue reference = {0}, records[LOWER_RECORD_PATH_LIMIT + 2];
    if (!lower_record_edit_read(f, block, root, &reference, &records[depth - 1])) return false;
    bool writing = op->op == XR_XIR_PLACE_WRITE;
    XrLirValue *leaf = pushing ? &records[depth] : &f->values[source->parameter_count + i];
    uint32_t last = writing ? 1 : 0;
    for (uint32_t n = depth; n > last;) {
        --n;
        XrLirInstruction field = {.op=XR_LIR_RECORD_FIELD,.type=lower_type(c,path[n]->type),
            .bits=(uint64_t)path[n]->immediate,.operands=&records[n],.operand_count=1,.source=lower_source(c)};
        XrLirValue *output = n ? &records[n - 1] : leaf;
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &field, output))) return false;
    }
    if (!writing && !pushing) return true;

    /* Rebuild each owning value with siblings read from the current root.
     * Publish through the original binding only after the whole edit succeeds. */
    XrLirValue value;
    if (!lower_value(f, op->args[1], &value)) return false;
    if (pushing) {
        records[depth + 1] = value;
        if (depth == 1 && !reference.id && element == XR_LIR_I64 && lower_task_recovered(f) && !f->has_frontier) {
            XrLirType parent = lower_type(c, root->type);
            const XrLirRecordField *fields;
            uint32_t count;
            if (xr_lir_aggregate_fields(c->module, parent, &fields, &count) == XR_LIR_OK &&
                lower_record_last_projection(f, block, i, records[0], fields, count, (uint32_t)place->immediate)) {
                XrLirInstruction field = {.op=XR_LIR_RECORD_FIELD,.type=XR_LIR_ARRAY,
                    .bits=(uint64_t)place->immediate,.operands=records,.operand_count=1,.source=lower_source(c)};
                return lower_record_replace_field(f, block, parent, field, *leaf, &value, leaf) &&
                    lower_record_publish(f, block, root, reference, value);
            }
        }
        if (!lower_record_array_push(f, block, element, records, depth, &value)) return false;
    }
    for (uint32_t n = 0; n < depth; ++n) {
        XrLirType parent = lower_type(c, n + 1 == depth ? root->type : path[n + 1]->type);
        XrLirInstruction field = {.op=XR_LIR_RECORD_FIELD,.type=lower_type(c,path[n]->type),
            .bits=(uint64_t)path[n]->immediate,.operands=&records[n],.operand_count=1,.source=lower_source(c)};
        if (!lower_record_replace_field(f, block, parent, field, value, &value, NULL)) return false;
    }
    return lower_record_publish(f, block, root, reference, value);
}
