/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_json_nullable.inc.c - Closed JSON encoding of nullable values
 */

static bool lower_emit_json_nullable(LowerFunction *f, uint32_t block, XrXirType type,
    XrLirValue input, XrLirValue *output) {
    Lower *c = f->owner;
    if (!c->json_nullable) return lower_unsupported(c, "JSON nullable encoder without an admitted receiver");
    XrLirFunction encoder = c->json_nullable[type - XR_XIR_CONSTRUCTED_TYPE_BASE].function;
    const XrLirInstruction call = {.op=XR_LIR_CALL, .type=c->json_scalar, .callee=encoder,
        .operands=&input, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &call, output));
}

static bool lower_declare_json_nullable(Lower *c, XrXirType type, XrLirFunction *function) {
    char name[48];
    int length = snprintf(name, sizeof(name), "xrt_json_encode_nullable_%u", (unsigned)type);
    if (length <= 0 || (size_t)length >= sizeof(name))
        return lower_unsupported(c, "JSON nullable encoder identity");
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
    const XrLirInstruction unwrap = {.op=XR_LIR_NULLABLE_UNWRAP, .type=lower_type(c, payload),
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

static bool lower_define_json_nullable_encoders(Lower *c) {
    const XrXirTypes *types = c->source->types;
    uint32_t previous_function = c->function;
    c->function = UINT32_MAX;
    bool good = true;
    for (uint32_t t = 0; t < types->count && good; ++t)
        if (c->json_nullable[t].required)
            good = lower_declare_json_nullable(c, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + t), &c->json_nullable[t].function);
    for (uint32_t t = 0; t < types->count && good; ++t)
        if (c->json_nullable[t].required) {
            XrXirType payload = xr_xir_nullable_element(types, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + t));
            good = lower_json_nullable_body(c, c->json_nullable[t].function, payload);
        }
    c->function = previous_function;
    return good;
}
