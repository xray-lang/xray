/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_json_nullable.inc.c - Closed JSON encoding selected by value shape
 */

static bool lower_emit_json_branch_encoder(LowerFunction *f, uint32_t block, XrXirType type,
    XrLirValue input, XrLirValue *output) {
    Lower *c = f->owner;
    if (!c->json_branch_encoders) return lower_unsupported(c, "JSON branch encoder without an admitted receiver");
    XrLirFunction encoder = c->json_branch_encoders[type - XR_XIR_CONSTRUCTED_TYPE_BASE].function;
    const XrLirInstruction call = {.op=XR_LIR_CALL, .type=c->json_scalar, .callee=encoder,
        .operands=&input, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &call, output)) &&
        lower_json_point(f, block, output);
}

static bool lower_declare_json_branch_encoder(Lower *c, XrXirType type, XrLirFunction *function) {
    char name[48];
    XrXirType member = xir_json_composite_array_element(c->source->types, type);
    const char *shape = member != XR_XIR_UNIT ? "composite_array" :
        xir_json_record_map_element(c->source->types, type) != XR_XIR_UNIT ? "record_map" :
        xr_xir_type_is_nullable(c->source->types, type) ? "nullable" : "union";
    int length = snprintf(name, sizeof(name), "xrt_json_encode_%s_%u", shape, (unsigned)type);
    if (length <= 0 || (size_t)length >= sizeof(name))
        return lower_unsupported(c, "JSON branch encoder identity");
    if (member != XR_XIR_UNIT)
        return lower_declare_json_array_encoder(c, name, (size_t)length, lower_array_element(c, type), function);
    const XrLirType parameter = lower_type(c, type);
    const XrLirFunctionSpec spec = {.name=name, .name_length=(size_t)length, .parameters=&parameter,
        .parameter_count=1, .result=c->json_scalar};
    return lower_build(c, xr_lir_declare_function(c->module, &spec, function));
}

/* The nullable formal is borrowed. Only the present branch projects an owned
 * payload, which moves into its JSON arm or retires after composite encoding. */
static bool lower_json_nullable_body(Lower *c, XrLirFunction function, XrXirType payload) {
    XrLirBlock entry = {0}, present = {0}, absent = {0};
    XrLirValue input = {0}, test = {0}, unwrapped = {0};
    if (!lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_function_parameter(c->module, function, 0, &input)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &entry)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &present)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &absent)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, entry))) return false;
    const XrLirInstruction is_some = {.op=XR_LIR_NULLABLE_IS_SOME, .type=XR_LIR_I1,
        .operands=&input, .operand_count=1};
    const XrLirInstruction choose = {.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT,
        .operands=&test, .operand_count=1, .edge_count=2, .edges={{.target=present}, {.target=absent}}};
    const XrLirInstruction unwrap = {.op=XR_LIR_NULLABLE_UNWRAP, .type=lower_type(c, payload), .bits=XR_LIR_UNWRAP_PRESENT,
        .operands=&input, .operand_count=1};
    const XrLirInstruction null = {.op=XR_LIR_SUM_NEW, .type=c->json_scalar, .bits=XR_XIR_JSON_NULL_ARM};
    XrLirValue some_value = {0}, null_value = {0};
    const XrLirInstruction some_return = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&some_value, .operand_count=1};
    const XrLirInstruction null_return = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&null_value, .operand_count=1};
    LowerFunction body = {.owner=c, .function=function, .blocks=&present};
    return lower_build(c, xr_lir_emit_value(c->module, entry, &is_some, &test)) &&
        lower_build(c, xr_lir_set_terminator(c->module, entry, &choose)) &&
        lower_build(c, xr_lir_emit_value(c->module, present, &unwrap, &unwrapped)) &&
        lower_emit_json_owned(&body, 0, payload, unwrapped, XIR_JSON_ENCODING_DEPTH, &some_value) &&
        lower_build(c, xr_lir_set_terminator(c->module, present, &some_return)) &&
        lower_build(c, xr_lir_emit_value(c->module, absent, &null, &null_value)) &&
        lower_build(c, xr_lir_set_terminator(c->module, absent, &null_return));
}

/* Use the same discriminant and retaining projection as an ordinary Source
 * union conversion. Each branch owns only the payload it actually selected. */
static bool lower_json_union_body(Lower *c, XrLirFunction function, XrXirType type, const XrXirTypeNode *members) {
    XrLirBlock dispatch = {0};
    XrLirValue input = {0};
    if (!lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_function_parameter(c->module, function, 0, &input)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &dispatch)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, dispatch))) return false;
    for (uint32_t i = 0; i < members->parameter_count; ++i) {
        XrXirType member = members->parameters[i].type;
        XrLirBlock selected = dispatch, next = {0};
        LowerFunction body = {.owner=c, .function=function, .blocks=&dispatch};
        if (i + 1 < members->parameter_count) {
            XrLirValue test = {0};
            if (!lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &selected)) ||
                !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &next)) ||
                !lower_data_union_test(&body, 0, type, member, input, &test)) return false;
            const XrLirInstruction choose = {.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT,
                .operands=&test, .operand_count=1, .edge_count=2, .edges={{.target=selected}, {.target=next}}};
            if (!lower_build(c, xr_lir_set_terminator(c->module, dispatch, &choose))) return false;
        }
        XrLirValue payload = {0}, result = {0};
        const XrLirInstruction returned = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&result, .operand_count=1};
        body.blocks = &selected;
        if (!lower_data_union_project(&body, 0, type, member, input, &payload)) return false;
        /* A managed projection can be a plain retain. Only copies with a
         * status result can branch to a failure landing. */
        const XrLirFunctionData *fn = &c->module->functions[function.id - 1];
        const XrLirInstructionView *copy = xr_lir_internal_value_definition(fn, payload.id);
        if (!copy || (lower_managed_type(c, lower_type(c, member)) &&
                xr_lir_internal_status_instruction(c->module, fn, copy) && !lower_json_point(&body, 0, &payload)) ||
            !lower_emit_json_owned(&body, 0, member, payload, XIR_JSON_ENCODING_DEPTH, &result) ||
            !lower_build(c, xr_lir_set_terminator(c->module, selected, &returned))) return false;
        dispatch = next;
    }
    return true;
}

static bool lower_define_json_branch_encoders(Lower *c) {
    const XrXirTypes *types = c->source->types;
    uint32_t previous_function = c->function;
    c->function = UINT32_MAX;
    bool good = true;
    for (uint32_t t = 0; t < types->count && good; ++t)
        if (c->json_branch_encoders[t].required)
            good = lower_declare_json_branch_encoder(c, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + t),
                &c->json_branch_encoders[t].function);
    for (uint32_t t = 0; t < types->count && good; ++t)
        if (c->json_branch_encoders[t].required) {
            XrXirType type = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + t);
            XrLirFunction function = c->json_branch_encoders[t].function;
            const XrXirTypeNode *members = xir_json_encoding_union(types, type);
            XrXirType array_element = xir_json_composite_array_element(types, type);
            XrXirType map_element = xir_json_record_map_element(types, type);
            if (members) good = lower_json_union_body(c, function, type, members);
            else if (array_element != XR_XIR_UNIT)
                good = lower_json_array_body(c, function, array_element, lower_array_element(c, type));
            else if (map_element != XR_XIR_UNIT)
                good = lower_json_map_body(c, function, lower_type(c, type), map_element);
            else good = lower_json_nullable_body(c, function, xr_xir_nullable_element(types, type));
            if (good) c->module->functions[function.id - 1].recovered = c->recovery;
        }
    c->function = previous_function;
    return good;
}
