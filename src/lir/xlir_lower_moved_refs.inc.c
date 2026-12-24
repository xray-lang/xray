/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_moved_refs.inc.c - ref parameters that travel by value
 *
 * KEY CONCEPT:
 *   A ref argument is exclusive until its call returns, so no other code can
 *   observe its binding meanwhile. A payload without a reference carrier
 *   enters as an ordinary parameter, is edited as a local state of the callee
 *   and returns with the result. The caller then stores it in the original
 *   binding. This holds only when every call returns normally: a callee that
 *   throws or may be cancelled would lose the edits made before that exit.
 *   An Array owner itself moves in and out, so an edit of an unshared backing
 *   stays in place. A record with managed fields is copied field by field.
 */
static bool lower_cell_index(LowerFunction *, uint32_t, uint32_t *);
static uint32_t lower_operand_at(const XrXirFunction *, const XrXirInstruction *, uint32_t);
static bool lower_state_replace(LowerFunction *, uint32_t, uint32_t, XrXirType, XrLirValue);

/* The payload that travels for a reference to CONTENTS. */
static XrLirType lower_moved_contents(const Lower *c, XrXirType contents) {
    if (contents == XR_XIR_NEVER || lower_cell_type(c, contents) != XR_LIR_TYPE_INVALID) return XR_LIR_TYPE_INVALID;
    XrLirType payload = lower_type(c, contents);
    XrLirTypeView shape;
    if (payload == XR_LIR_ARRAY)
        return xr_lir_inline_array_ordinal(c->module, lower_array_element(c, contents)) ? payload : XR_LIR_TYPE_INVALID;
    if (lir_inline_scalar(payload) || xr_lir_internal_fixed_array_type(c->module, payload) ||
        xr_lir_inline_aggregate_type(c->module, payload)) return payload;
    return xr_lir_type_view(c->module, payload, &shape) == XR_LIR_OK && (shape.kind == XR_LIR_TYPE_SUM ||
        (shape.kind == XR_LIR_TYPE_NULLABLE && !lower_managed_type(c, payload))) ? payload : XR_LIR_TYPE_INVALID;
}

static XrLirType lower_moved_ref(const Lower *c, XrXirType type) {
    return xr_xir_type_is_cell(c->source->types, type) ?
        lower_moved_contents(c, xr_xir_cell_element(c->source->types, type)) : XR_LIR_TYPE_INVALID;
}

static XrLirType lower_moved_ref_array(const Lower *c, XrXirType type) {
    return lower_array_element(c, xr_xir_cell_element(c->source->types, type));
}

static bool lower_moved_ref_formal(const Lower *c, const XrXirFunction *f, uint32_t value) {
    return value < f->parameter_count && lower_moved_ref(c, f->parameters[value]) != XR_LIR_TYPE_INVALID;
}

static bool lower_moved_ref_argument(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op,
    uint32_t value) {
    return op->op == XR_XIR_CALL && lower_moved_contents(c, lower_binding_contents(c, f, value)) != XR_LIR_TYPE_INVALID;
}

static uint32_t lower_moved_ref_count(const Lower *c, const XrXirFunction *f) {
    uint32_t count = 0;
    for (uint32_t p = 0; p < f->parameter_count; ++p) count += lower_moved_ref_formal(c, f, p);
    return count;
}

/* NULL when parameter P of FUNCTION may travel by value. */
static const char *lower_moved_ref_refusal(const Lower *c, uint32_t function, uint32_t p) {
    const XrXirFunction *f = &c->source->functions[function];
    const XrXirFunctionIdentity *identity = &c->source->declarations->functions[function];
    if (p < identity->capture_count) return "captured binding without a reference carrier";
    if (!f->block_count || c->initializer_owner[function] != UINT32_MAX || lower_generator_body(c, function))
        return "function parameter type";
    if (lower_function_error(c, function)) return "by-value ref parameter of a throwing function";
    if (lower_may_cancel(c, function)) return "by-value ref parameter of a function that may be cancelled";
    if (f->result == XR_XIR_UNIT && lower_moved_ref_count(c, f) == 1) return NULL;
    return xr_lir_tuple_field_type(c->module, lower_moved_ref(c, f->parameters[p]),
            lower_moved_ref_array(c, f->parameters[p])) &&
        (f->result == XR_XIR_UNIT || xr_lir_tuple_field_type(c->module, lower_type(c, f->result),
            lower_array_element(c, f->result))) ? NULL : "by-value ref parameter beside a result without a tuple slot";
}

/* The payloads in parameter order, then the declared result. One payload
 * without a declared result needs no tuple around it. */
static bool lower_moved_ref_result(Lower *c, uint32_t function, XrLirType *result, XrLirType *array) {
    const XrXirFunction *f = &c->source->functions[function];
    uint32_t moved = lower_moved_ref_count(c, f), count = moved + (f->result != XR_XIR_UNIT), at = 0;
    if (!moved) return true;
    XrLirRecordField *fields = lower_alloc(c, count, sizeof(*fields));
    if (!fields) return false;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (lower_moved_ref_formal(c, f, p)) fields[at++] = (XrLirRecordField){
            .type=lower_moved_ref(c, f->parameters[p]), .array_element=lower_moved_ref_array(c, f->parameters[p])};
    if (at < count) fields[at] = (XrLirRecordField){.type=lower_type(c, f->result),
        .array_element=lower_array_element(c, f->result)};
    *result = fields[0].type;
    *array = count == 1 ? fields[0].array_element : XR_LIR_TYPE_INVALID;
    bool good = count == 1 || lower_build(c, xr_lir_tuple_type(c->module, fields, count, result));
    xr_free(fields);
    return good;
}

static bool lower_moved_ref_adopted(const Lower *c, const XrXirFunction *f, uint32_t p) {
    return lower_moved_ref(c, f->parameters[p]) == XR_LIR_ARRAY;
}

static void lower_moved_ref_cells(LowerFunction *f) {
    for (uint32_t p = 0; p < f->source->parameter_count; ++p) {
        if (!lower_moved_ref_formal(f->owner, f->source, p)) continue;
        XR_DCHECK(f->cell_count < f->value_count, "each moved parameter has one defining value");
        f->cell_for[p] = f->cell_count;
        f->cell_elements[f->cell_count] = lower_moved_ref_array(f->owner, f->source->parameters[p]);
        f->cell_types[f->cell_count++] = lower_moved_ref(f->owner, f->source->parameters[p]);
    }
}

/* An Array binding that some call moves, or that some operation takes apart,
 * is an SSA owner, not a physical Cell whose own reference would force a copy
 * of the backing each time. */
static void lower_moved_ref_promotions(LowerFunction *f) {
    const XrXirFunction *source = f->source;
    for (uint32_t p = 0; p < source->parameter_count; ++p)
        f->promoted_arrays[p] = lower_moved_ref_adopted(f->owner, source, p);
    for (uint32_t i = 0; i < source->instruction_count; ++i) {
        const XrXirInstruction *op = &source->instructions[i];
        bool apart = op->op == XR_XIR_INDEX_PLACE;
        if ((op->op != XR_XIR_CALL && !apart) || f->value_blocks[source->parameter_count + i] == UINT32_MAX) continue;
        for (uint32_t a = 0; a < (apart ? 1 : op->args[1]); ++a) {
            uint32_t value = lower_operand_at(source, op, a);
            const XrXirInstruction *binding = lower_place_definition(source, value);
            if (binding && binding->op == XR_XIR_LOCAL_NEW &&
                lower_moved_contents(f->owner, lower_binding_contents(f->owner, source, value)) == XR_LIR_ARRAY)
                f->promoted_arrays[value] = 1;
        }
    }
}

/* A call replaces each local binding it moves, and a return reads the final
 * value of every moved parameter. */
static void lower_moved_ref_liveness(LowerFunction *f, uint32_t block, const XrXirInstruction *op) {
    const XrXirFunction *source = f->source;
    uint8_t *use = f->use + (size_t)block * f->cell_count, *define = f->define + (size_t)block * f->cell_count;
    if (op->op == XR_XIR_RETURN) {
        for (uint32_t p = 0; p < source->parameter_count; ++p)
            if (lower_moved_ref_formal(f->owner, source, p) && !define[f->cell_for[p]]) use[f->cell_for[p]] = 1;
        return;
    }
    for (uint32_t a = 0; op->op == XR_XIR_CALL && a < op->args[1]; ++a) {
        uint32_t value = lower_operand_at(source, op, a);
        if (!lower_moved_ref_argument(f->owner, source, op, value) || f->cell_for[value] == UINT32_MAX) continue;
        if (!define[f->cell_for[value]]) use[f->cell_for[value]] = 1;
        define[f->cell_for[value]] = 1;
    }
}

static bool lower_moved_ref_enter(LowerFunction *f) {
    for (uint32_t p = 0; p < f->source->parameter_count; ++p) {
        if (!lower_moved_ref_formal(f->owner, f->source, p)) continue;
        XrLirValue *state = &f->current[f->cell_for[p]];
        *state = f->values[p];
        if (lower_managed_type(f->owner, f->cell_types[f->cell_for[p]]) &&
            !lower_moved_ref_adopted(f->owner, f->source, p) &&
            !lower_managed_copy(f, 0, f->values[p], state)) return false;
    }
    return true;
}

static bool lower_moved_ref_pack(LowerFunction *f, uint32_t block, XrLirType type, XrLirValue *value) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    uint32_t count = lower_moved_ref_count(c, source) + (source->result != XR_XIR_UNIT), at = 0;
    XrLirValue *parts = lower_alloc(c, count, sizeof(*parts));
    if (!parts) return false;
    bool good = true;
    for (uint32_t p = 0; p < source->parameter_count; ++p)
        if (lower_moved_ref_formal(c, source, p)) {
            parts[at] = f->current[f->cell_for[p]];
            good &= parts[at++].id != 0;
        }
    if (!good) lower_error(c, XR_LIR_VERIFY_ERROR, "moved ref parameter has no final state");
    if (at < count) parts[at] = *value;
    /* A single payload leaves as it is. A tuple keeps its own copy of each. */
    if (count == 1) *value = parts[0];
    XrLirInstruction pack = {.op=XR_LIR_RECORD_NEW,.type=type,.operands=parts,.operand_count=count,
        .source=lower_source(c)};
    if (good && count > 1) {
        good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &pack, value));
        for (uint32_t n = 0; good && n < count; ++n)
            if (lower_managed_type(c, lower_value_type(f, parts[n]))) good = lower_owner_drop(f, block, &parts[n]);
    }
    xr_free(parts);
    return good;
}

/* A binding is a local state of this body, a module slot or a physical Cell. */
static bool lower_moved_ref_binding(LowerFunction *f, uint32_t operand, XrLirValue *reference, bool *module) {
    if (f->values[operand].id) {
        if (!lower_value(f, operand, reference)) return false;
        XrLirType type = f->owner->module->functions[f->function.id - 1].values[reference->id - 1].type;
        *module = type == XR_LIR_STATE_REF;
        if (*module || type == XR_LIR_ARRAY_CELL) return true;
    }
    return lower_cell_index(f, operand, &(uint32_t){0});
}

static bool lower_moved_ref_load(LowerFunction *f, uint32_t block, uint32_t operand, XrLirValue *output) {
    Lower *c = f->owner;
    if (f->cell_for[operand] != UINT32_MAX) {
        *output = f->current[f->cell_for[operand]];
        if (!output->id) lower_error(c, XR_LIR_VERIFY_ERROR, "moved ref argument has no SSA state");
        return output->id != 0;
    }
    XrLirValue reference = {0};
    bool module = false;
    if (!lower_moved_ref_binding(f, operand, &reference, &module)) return false;
    XrLirInstruction read = {.op=module ? XR_LIR_STATE_READ : XR_LIR_CELL_READ,
        .type=lower_moved_contents(c, lower_binding_contents(c, f->source, operand)),
        .operands=&reference,.operand_count=1,.source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &read, output));
}

/* Store every returned payload in its argument's binding and publish the
 * declared result, if any. */
static bool lower_moved_ref_store(LowerFunction *f, uint32_t block, uint32_t index, uint32_t moved,
    XrLirValue returned) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[index];
    bool packed = moved + (op->type != XR_XIR_UNIT) > 1;
    XrLirInstruction part = {.op=XR_LIR_RECORD_FIELD,.operands=&returned,.operand_count=1,.source=lower_source(c)};
    for (uint32_t a = 0; a < op->args[1]; ++a) {
        uint32_t operand = lower_operand_at(f->source, op, a);
        XrXirType contents = lower_binding_contents(c, f->source, operand);
        part.type = lower_moved_contents(c, contents);
        if (!part.type) continue;
        XrLirValue write[2] = {{0}, returned};
        if (packed && !lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &part, &write[1]))) return false;
        ++part.bits;
        if (f->cell_for[operand] != UINT32_MAX) {
            /* The call took an Array with it and only read any other payload. */
            if (part.type == XR_LIR_ARRAY) f->current[f->cell_for[operand]] = (XrLirValue){0};
            if (!lower_state_replace(f, block, f->cell_for[operand], contents, write[1])) return false;
            continue;
        }
        bool module = false;
        if (!lower_moved_ref_binding(f, operand, &write[0], &module)) return false;
        XrLirInstruction store = {.op=module ? XR_LIR_STATE_WRITE : XR_LIR_CELL_WRITE,.type=XR_LIR_UNIT,
            .operands=write,.operand_count=2,.source=part.source};
        if (!lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &store))) return false;
    }
    if (op->type == XR_XIR_UNIT) return true;
    part.type = lower_type(c, op->type);
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &part,
        &f->values[f->source->parameter_count + index]));
}
