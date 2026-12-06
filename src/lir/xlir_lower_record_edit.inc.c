/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_record_edit.inc.c - Direct checked JSON Map fields in value records
 */
static XrLirType lower_json_record_place_type(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *place) {
    if (!place || place->op != XR_XIR_CELL_PLACE || !xr_xir_type_is_struct(c->source->types, place->type))
        return XR_LIR_TYPE_INVALID;
    const XrXirInstruction *binding = lower_place_definition(f, place->args[0]);
    if (!binding || (binding->op != XR_XIR_CELL_NEW && binding->op != XR_XIR_SLOT_LOAD) ||
        xr_xir_cell_element(c->source->types, binding->type) != place->type)
        return XR_LIR_TYPE_INVALID;
    return lower_type(c, place->type);
}

static bool lower_json_record_member(const Lower *c, const XrLirRecordField *field) {
    return xr_lir_json_map_element(c->module, field->type) && (field->flags & XR_LIR_RECORD_MUTABLE);
}

static bool lower_json_record_place(const Lower *c, const XrXirFunction *f, const XrXirInstruction *place) {
    XrLirType type = lower_json_record_place_type(c, f, place);
    const XrLirRecordField *fields;
    uint32_t count;
    if (!type || xr_lir_aggregate_fields(c->module, type, &fields, &count) != XR_LIR_OK) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (lower_json_record_member(c, &fields[i])) return true;
    return false;
}

static const XrXirInstruction *lower_json_record_field(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *field) {
    if (!field || field->op != XR_XIR_FIELD_PLACE || !lower_json_map_type(c, field->type)) return NULL;
    const XrXirInstruction *place = lower_place_definition(f, field->args[0]);
    XrLirType type = lower_json_record_place_type(c, f, place);
    const XrLirRecordField *fields;
    uint32_t count;
    uint64_t index = (uint64_t)field->immediate;
    return type && xr_lir_aggregate_fields(c->module, type, &fields, &count) == XR_LIR_OK &&
        index < count && fields[index].type == lower_type(c, field->type) &&
        lower_json_record_member(c, &fields[index]) ? place : NULL;
}

static bool lower_record_edit_read(LowerFunction *f, uint32_t block, const XrXirInstruction *root,
    XrLirValue *reference, XrLirValue *record) {
    Lower *c = f->owner;
    uint32_t cell = f->cell_for[root->args[0]];
    if (cell != UINT32_MAX) {
        *record = f->current[cell];
        return record->id || lower_unsupported(c, "uninitialized JSON record binding");
    }
    if (lower_module_cell(c, c->function, root->args[0]) == UINT32_MAX)
        return lower_unsupported(c, "JSON record field requires a local or module binding");
    if (!lower_value(f, root->args[0], reference)) return false;
    XrLirInstruction read = {.op=XR_LIR_STATE_READ,.type=lower_type(c,root->type),
        .operands=reference,.operand_count=1,.source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &read, record));
}

static bool lower_record_edit_write(LowerFunction *f, uint32_t block, const XrXirInstruction *root,
    XrLirInstruction field, XrLirValue reference, uint32_t incoming) {
    Lower *c = f->owner;
    XrLirType type = lower_type(c, root->type);
    const XrLirRecordField *fields;
    uint32_t count;
    if (xr_lir_aggregate_fields(c->module, type, &fields, &count) != XR_LIR_OK)
        return lower_unsupported(c, "JSON record edit lost its physical fields");
    XR_DCHECK(field.bits < count, "record edit keeps its checked member ordinal");
    XrLirValue *parts = lower_alloc(c, count, sizeof(*parts));
    if (!parts) return false;
    bool good = lower_value(f, incoming, &parts[field.bits]);
    for (uint32_t n = 0; good && n < count; ++n) {
        if (n == field.bits) continue;
        XrLirInstruction sibling = field;
        sibling.bits = n;
        sibling.type = fields[n].type;
        good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &sibling, &parts[n]));
    }
    /* Take untouched fields from the latest whole record, then publish that
     * same nominal value once through its existing binding. */
    XrLirValue value = {0};
    XrLirInstruction build = {.op=XR_LIR_RECORD_NEW,.type=type,.operands=parts,
        .operand_count=count,.source=field.source};
    if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &build, &value));
    xr_free(parts);
    if (!good) return false;
    if (!reference.id) {
        f->current[f->cell_for[root->args[0]]] = value;
        return true;
    }
    XrLirValue args[] = {reference,value};
    XrLirInstruction write = {.op=XR_LIR_STATE_WRITE,.type=XR_LIR_UNIT,.operands=args,
        .operand_count=2,.source=field.source};
    return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &write));
}

static bool lower_record_edit_instruction(LowerFunction *f, uint32_t block, uint32_t i, bool *handled) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    const XrXirInstruction *op = &source->instructions[i];
    if (op->op == XR_XIR_CELL_PLACE || op->op == XR_XIR_FIELD_PLACE) {
        *handled = op->op == XR_XIR_CELL_PLACE ? lower_json_record_place(c, source, op) :
            lower_json_record_field(c, source, op) != NULL;
        return true;
    }
    *handled = false;
    if (op->op != XR_XIR_PLACE_READ && op->op != XR_XIR_PLACE_WRITE) return true;
    const XrXirInstruction *place = lower_place_definition(source, op->args[0]);
    const XrXirInstruction *root = lower_json_record_field(c, source, place);
    if (!root) return true;
    *handled = true;
    XrLirValue reference = {0}, record = {0};
    if (!lower_record_edit_read(f, block, root, &reference, &record)) return false;
    XrLirInstruction field = {.op=XR_LIR_RECORD_FIELD,.type=lower_type(c,place->type),
        .bits=(uint64_t)place->immediate,.operands=&record,.operand_count=1,.source=lower_source(c)};
    if (op->op == XR_XIR_PLACE_WRITE)
        return lower_record_edit_write(f, block, root, field, reference, op->args[1]);
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &field,
        &f->values[source->parameter_count + i]));
}
