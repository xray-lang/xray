/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_json_record.inc.c - Closed JSON encoding of records and ordered tuples
 */

static bool lower_json_record_description(Lower *c, XrXirType type, XrXirTypeDescription *record, uint32_t *flags) {
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
    return xir_json_encoding_record(context, c->source->types, type, record, flags) == XR_XIR_OK ||
        lower_unsupported(c, "JSON encoding without a closed record description");
}

static XrXirJsonArm lower_json_scalar_map_arm(const Lower *c, XrXirType input) {
    const XrXirTypes *types = c->source->types;
    return xr_xir_json_inject_arm(types, xr_xir_json_scalar_map_element(types, input));
}

static bool lower_admit_json_encoder(Lower *c, XrXirType type, unsigned depth) {
    const XrXirTypes *types = c->source->types;
    if (!lower_receive_type(c, type)) return false;
    XrXirType element = xr_xir_json_scalar_array_element(types, type);
    if (element != XR_XIR_UNIT) {
        c->arrays = true;
        c->json_scalar_array_element[xr_xir_json_inject_arm(types, element)] = element;
        return lower_receive_type(c, XR_XIR_JSON_VALUE) &&
            lower_build(c, xr_lir_require_inline_array_element(c->module, c->json_scalar));
    }
    XrXirJsonArm map = lower_json_scalar_map_arm(c, type);
    if (map != XR_XIR_JSON_ARM_COUNT) {
        c->arrays = true;
        c->json_scalar_map_type[map] = lower_type(c, type);
        return lower_receive_json_map(c);
    }
    XrXirType payload = xr_xir_nullable_element(types, type);
    XrXirType array_element = xir_json_composite_array_element(types, type);
    XrXirType map_element = xir_json_record_map_element(types, type);
    const XrXirTypeNode *members = xir_json_encoding_union(types, type);
    if (payload != XR_XIR_UNIT || members || array_element != XR_XIR_UNIT || map_element != XR_XIR_UNIT) {
        if (!depth) return lower_unsupported(c, "JSON branch schema depth");
        if (!c->json_branch_encoders)
            c->json_branch_encoders = lower_alloc(c, types->count, sizeof(*c->json_branch_encoders));
        if (!c->json_branch_encoders) return false;
        LowerJsonEncoder *encoder = &c->json_branch_encoders[type - XR_XIR_CONSTRUCTED_TYPE_BASE];
        if (encoder->required) return true;
        encoder->required = true;
        if (!lower_receive_type(c, XR_XIR_JSON_VALUE)) return false;
        if (array_element != XR_XIR_UNIT) {
            XrLirType physical = lower_array_element(c, type);
            if (!xr_lir_inline_array_row_append(c->module, physical))
                return lower_unsupported(c, "JSON array encoder requires a registered inline row");
            c->arrays = true;
            return lower_build(c, xr_lir_require_inline_array_element(c->module, c->json_scalar)) &&
                lower_admit_json_encoder(c, array_element, depth - 1);
        }
        if (map_element != XR_XIR_UNIT) {
            c->arrays = true;
            return lower_receive_json_map(c) && lower_admit_json_encoder(c, map_element, depth - 1);
        }
        if (!members) return lower_admit_json_encoder(c, payload, depth - 1);
        for (uint32_t i = 0; i < members->parameter_count; ++i)
            if (!lower_admit_json_encoder(c, members->parameters[i].type, depth - 1)) return false;
        return true;
    }
    const XrXirTypeNode *tuple = xr_xir_tuple_signature(types, type);
    if (tuple) {
        if (!depth) return lower_unsupported(c, "JSON tuple schema depth");
        c->arrays = true;
        if (!lower_receive_type(c, XR_XIR_JSON_VALUE) ||
            !lower_build(c, xr_lir_require_inline_array_element(c->module, c->json_scalar))) return false;
        for (uint32_t i = 0; i < tuple->parameter_count; ++i)
            if (!lower_admit_json_encoder(c, tuple->parameters[i].type, depth - 1)) return false;
        return true;
    }
    if (!xir_json_nominal_record(types, type)) {
        c->arrays |= xr_xir_json_array_type(types, type);
        return true;
    }
    XrXirTypeDescription record;
    uint32_t flags;
    if (!depth) return lower_unsupported(c, "JSON record schema depth");
    if (!lower_json_record_description(c, type, &record, &flags) || !lower_receive_json_map(c)) return false;
    for (uint32_t i = 0; i < record.field_count; ++i) {
        XrXirFieldDescription field;
        if (!lower_record_member(c, &record, i, &field)) return false;
        XirJsonFieldAccess access = xir_json_encoding_field(flags, field.flags);
        if (access == XIR_JSON_FIELD_DENY) return lower_unsupported(c, "JSON record field lacks public access");
        if (access == XIR_JSON_FIELD_INCLUDE && !lower_admit_json_encoder(c, field.type, depth - 1)) return false;
    }
    return true;
}

static bool lower_emit_json_record(LowerFunction *, uint32_t, XrXirType, XrLirValue, unsigned, bool, XrLirValue *);
static bool lower_emit_json_tuple(LowerFunction *, uint32_t, const XrXirTypeNode *, XrLirValue, unsigned, XrLirValue *);
static bool lower_emit_json_branch_encoder(LowerFunction *, uint32_t, XrXirType, XrLirValue, XrLirValue *);

static bool lower_emit_json_scalar_map(LowerFunction *, uint32_t, XrXirJsonArm, XrLirValue, XrLirValue *);

static bool lower_json_drop(Lower *c, XrLirBlock block, XrLirSource source, XrLirType type, XrLirValue value) {
    XrLirInstruction drop = {.op=lower_drop_operation(type), .type=XR_LIR_UNIT, .operands=&value,
        .operand_count=1, .source=source};
    return lower_build(c, xr_lir_emit_effect(c->module, block, &drop));
}

/* A projection supplies an owner. A canonical arm takes it. Composite
 * encoders borrow it until the new row exists. */
static bool lower_emit_json_owned(LowerFunction *f, uint32_t block, XrXirType type,
    XrLirValue value, unsigned depth, XrLirValue *output) {
    Lower *c = f->owner;
    if (type == XR_XIR_JSON_VALUE) {
        *output = value;
        return true;
    }
    if (type == XR_XIR_RUNE) {
        XrLirValue string = {0};
        const XrLirInstruction text = {.op=XR_LIR_STRING_RUNE, .type=XR_LIR_STRING, .operands=&value,
            .operand_count=1, .source=lower_source(c)};
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &text, &string)) ||
            !lower_json_point(f, block, &string)) return false;
        value = string;
        type = XR_XIR_STRING;
    }
    XrXirJsonArm arm = xr_xir_json_inject_arm(c->source->types, type);
    if (arm != XR_XIR_JSON_ARM_COUNT) {
        XrLirInstruction wrap = {.op=XR_LIR_SUM_NEW, .type=c->json_scalar, .bits=arm, .operands=&value,
            .operand_count=1, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &wrap, output));
    }
    XrXirJsonArm array = lower_json_scalar_array_arm(c, type);
    XrXirJsonArm map = lower_json_scalar_map_arm(c, type);
    const XrXirTypeNode *tuple = xr_xir_tuple_signature(c->source->types, type);
    LowerJsonScope projected = {.parent=f->json_scope, .values=&value, .count=1};
    f->json_scope = &projected;
    bool good;
    if (array != XR_XIR_JSON_ARM_COUNT) good = lower_emit_json_scalar_array(f, block, array, value, output);
    else if (map != XR_XIR_JSON_ARM_COUNT) good = lower_emit_json_scalar_map(f, block, map, value, output);
    else if (xr_xir_type_is_nullable(c->source->types, type) || xir_json_encoding_union(c->source->types, type) ||
        xir_json_composite_array_element(c->source->types, type) != XR_XIR_UNIT ||
        xir_json_record_map_element(c->source->types, type) != XR_XIR_UNIT)
        good = lower_emit_json_branch_encoder(f, block, type, value, output);
    else if (tuple) good = lower_emit_json_tuple(f, block, tuple, value, depth, output);
    else good = lower_emit_json_record(f, block, type, value, depth, false, output);
    f->json_scope = projected.parent;
    XrLirType physical = lower_type(c, type);
    return good && (!lower_managed_type(c, physical) || lower_json_drop(c, f->blocks[block], lower_source(c), physical, value));
}

static bool lower_emit_json_tuple(LowerFunction *f, uint32_t block, const XrXirTypeNode *tuple,
    XrLirValue input, unsigned depth, XrLirValue *output) {
    Lower *c = f->owner;
    if (!depth) return lower_unsupported(c, "JSON tuple schema depth");
    XrLirSource source = lower_source(c);
    uint32_t count = tuple->parameter_count;
    XrLirValue *items = lower_alloc(c, count, sizeof(*items));
    if (!items) return false;
    XrLirValue array = {0};
    XrLirInstruction construct = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_ARRAY,
        .operands=items, .operand_count=count, .source=source};
    XrLirInstruction wrap = {.op=XR_LIR_SUM_NEW, .type=c->json_scalar, .bits=XR_XIR_JSON_ARRAY_ARM,
        .operands=&array, .operand_count=1, .source=source};
    bool good = lower_build(c, xr_lir_array_operation(c->module, c->json_scalar, XR_LIR_ARRAY_OP_NEW,
        &construct.intrinsic));

    LowerJsonScope original = {.parent=f->json_scope, .values=&input, .count=1};
    LowerJsonScope rows = {.parent=&original, .values=items};
    f->json_scope = &rows;
    /* Each positional read owns its row. The array copies the complete rows
     * in declaration order before the temporary owners are released. */
    for (uint32_t i = 0; good && i < count; ++i) {
        rows.count = i;
        XrXirType type = tuple->parameters[i].type;
        XrLirValue member = {0};
        const XrLirInstruction read = {.op=XR_LIR_RECORD_FIELD, .type=lower_type(c, type),
            .bits=i, .operands=&input, .operand_count=1, .source=source};
        good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &read, &member)) &&
            lower_emit_json_owned(f, block, type, member, depth - 1, &items[i]);
    }
    rows.count = count;
    if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &construct, &array)) &&
        lower_json_point(f, block, &array);
    f->json_scope = original.parent;
    for (uint32_t i = 0; good && i < count; ++i)
        good = lower_json_drop(c, f->blocks[block], source, c->json_scalar, items[i]);
    xr_free(items);
    return good && lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &wrap, output));
}

static bool lower_json_record_key(LowerFunction *f, uint32_t block, XrXirLiteral name, XrLirValue *value) {
    Lower *c = f->owner;
    XrLirLiteral literal = {0};
    if (!lower_build(c, xr_lir_add_literal(c->module, name.bytes, name.length, &literal))) return false;
    XrLirInstruction owned = {.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING, .bits=literal.id,
        .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &owned, value));
}

typedef struct LowerJsonMapBuilder {
    XrLirValue cell;
    uint32_t setter;
} LowerJsonMapBuilder;

static bool lower_json_map_open(LowerFunction *f, uint32_t b, XrLirSource source, LowerJsonMapBuilder *builder) {
    Lower *c = f->owner;
    XrLirValue seed = {0};
    XrLirInstruction empty = {.op=XR_LIR_CALL_INTRINSIC, .type=c->json_map, .source=source};
    const XrLirInstruction bind = {.op=XR_LIR_CELL_NEW, .type=XR_LIR_MAP_JSON_CELL,
        .operands=&seed, .operand_count=1, .source=source};
    LowerJsonScope temporary = {.parent=f->json_scope, .values=&seed, .count=1};
    f->json_scope = &temporary;
    bool good = lower_build(c, xr_lir_map_operation(c->module, XR_LIR_MAP_OP_NEW, c->json_map, &empty.intrinsic)) &&
        lower_build(c, xr_lir_map_operation(c->module, XR_LIR_MAP_OP_SET, XR_LIR_MAP_JSON_CELL, &builder->setter)) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &empty, &seed)) && lower_json_point(f, b, &seed) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &bind, &builder->cell)) && lower_json_point(f, b, &builder->cell) &&
        lower_json_drop(c, f->blocks[b], source, c->json_map, seed);
    f->json_scope = temporary.parent;
    return good;
}

static bool lower_json_map_append(LowerFunction *f, uint32_t b, XrLirSource source,
    LowerJsonMapBuilder builder, XrLirValue key, XrLirValue value) {
    Lower *c = f->owner;
    XrLirValue arguments[] = {builder.cell, key, value};
    LowerJsonScope row = {.parent=f->json_scope, .values=&arguments[1], .count=2};
    f->json_scope = &row;
    const XrLirInstruction set = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_UNIT, .intrinsic=builder.setter,
        .operands=arguments, .operand_count=3, .source=source};
    bool good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &set)) && lower_json_point(f, b, NULL) &&
        lower_json_drop(c, f->blocks[b], source, XR_LIR_STRING, arguments[1]) &&
        lower_json_drop(c, f->blocks[b], source, c->json_scalar, arguments[2]);
    f->json_scope = row.parent;
    return good;
}

static bool lower_json_map_close(LowerFunction *f, uint32_t b, XrLirSource source, XrLirValue cell,
    bool object_only, XrLirValue *output) {
    Lower *c = f->owner;
    XrLirValue map = {0};
    const XrLirInstruction read = {.op=XR_LIR_CELL_READ, .type=c->json_map,
        .operands=&cell, .operand_count=1, .source=source};
    const XrLirInstruction drop_cell = {.op=XR_LIR_MAP_CELL_DROP, .type=XR_LIR_UNIT,
        .operands=&cell, .operand_count=1, .source=source};
    const XrLirInstruction wrapped = {.op=XR_LIR_SUM_NEW, .type=c->json_scalar, .bits=XR_XIR_JSON_OBJECT_ARM,
        .operands=&map, .operand_count=1, .source=source};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &read, &map)) || !lower_json_point(f, b, &map) ||
        !lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &drop_cell))) return false;
    if (!object_only) return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &wrapped, output));
    *output = map;
    return true;
}

static bool lower_emit_json_record(LowerFunction *f, uint32_t block, XrXirType type, XrLirValue input,
    unsigned depth, bool object_only, XrLirValue *output) {
    Lower *c = f->owner;
    XrXirTypeDescription record;
    uint32_t flags;
    if (!depth) return lower_unsupported(c, "JSON record schema depth");
    if (!lower_json_record_description(c, type, &record, &flags)) return false;
    XrLirSource source = lower_source(c);
    LowerJsonMapBuilder builder = {0};
    const XrLirOp member = record.nominal_kind == XR_XIR_NOMINAL_CLASS ? XR_LIR_CLASS_FIELD : XR_LIR_RECORD_FIELD;
    XrLirValue locals[2] = {input, {0}};
    LowerJsonScope scope = {.parent=f->json_scope, .values=locals, .count=2, .drop=XR_LIR_MAP_CELL_DROP};
    f->json_scope = &scope;
    bool good = lower_json_map_open(f, block, source, &builder);
    scope.cell = builder.cell;

    /* The closed declaration supplies distinct names in field order. A local
     * Map accumulates them before publishing the complete Object. */
    for (uint32_t i = 0; good && i < record.field_count; ++i) {
        XrXirFieldDescription field;
        good = lower_record_member(c, &record, i, &field);
        if (!good) break;
        XirJsonFieldAccess access = xir_json_encoding_field(flags, field.flags);
        if (access == XIR_JSON_FIELD_OMIT) continue;
        if (access == XIR_JSON_FIELD_DENY) {
            good = lower_unsupported(c, "JSON record field lacks public access");
            break;
        }
        XrLirValue field_value = {0}, json = {0};
        XrLirInstruction project = {.op=member, .type=lower_type(c, field.type),
            .bits=i, .operands=&locals[0], .operand_count=1, .source=source};
        good = lower_json_record_key(f, block, field.name, &locals[1]) &&
            lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &project, &field_value)) &&
            lower_emit_json_owned(f, block, field.type, field_value, depth - 1, &json) &&
            lower_json_map_append(f, block, source, builder, locals[1], json);
        locals[1] = (XrLirValue){0};
    }
    good = good && lower_json_map_close(f, block, source, builder.cell, object_only, output);
    f->json_scope = scope.parent;
    return good;
}
