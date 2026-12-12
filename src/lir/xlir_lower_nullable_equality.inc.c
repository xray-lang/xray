/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_nullable_equality.inc.c - Comparisons of admitted nullable values
 *
 * KEY CONCEPT:
 *   Test both presence bits before reading either payload. Use the ordinary
 *   comparison of the payload type, with ownership only for managed String.
 */

static XrXirType lower_nullable_equality_type(const LowerFunction *f, const XrXirInstruction *op) {
    if (op->op != XR_XIR_EQUAL) return XR_XIR_UNIT;
    const XrXirTypes *types = f->owner->source->types;
    XrXirType left = xr_xir_operand_type(f->source, op->args[0]);
    if (left != xr_xir_operand_type(f->source, op->args[1]) || !xr_xir_type_is_nullable(types, left))
        return XR_XIR_UNIT;
    XrXirType element = xr_xir_nullable_element(types, left);
    /* f32 storage is admitted, but the register VM does not yet execute f32 comparison. */
    if (element != XR_XIR_STRING && element != XR_XIR_BOOL && element != XR_XIR_F64 &&
        !xr_xir_type_is_integer(element) && !lower_enum_equality_type(f->owner, element)) return XR_XIR_UNIT;
    return left;
}

static bool lower_define_nullable_equality(Lower *c, XrXirType type) {
    if (!c->nullable_equal) {
        c->nullable_equal = lower_alloc(c, c->source->types->count, sizeof(*c->nullable_equal));
        if (!c->nullable_equal) return false;
    }
    const uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (c->nullable_equal[index].id) return true;
    const XrXirType element = xr_xir_nullable_element(c->source->types, type);
    const XrLirType optional = lower_type(c, type), payload = lower_type(c, element);
    const bool tagged = xr_xir_type_is_enum(c->source->types, element);
    const bool owned = payload == XR_LIR_STRING;
    char name[48];
    int length = tagged ? snprintf(name, sizeof(name), "xrt_nullable_enum_%u_equal", index) :
        snprintf(name, sizeof(name), "xrt_nullable_%s_equal", xr_lir_type_name(payload));
    if (length <= 0 || (size_t)length >= sizeof(name))
        return lower_error(c, XR_LIR_VERIFY_ERROR, "Nullable comparison lost its builtin payload name"), false;
    const XrLirType parameters[2] = {optional, optional};
    const XrLirType forwarded[3] = {optional, optional, XR_LIR_I1};
    const XrLirFunctionSpec spec = {.name=name, .name_length=(size_t)length, .parameters=parameters,
        .parameter_count=2, .result=XR_LIR_I1};
    XrLirFunction function = {0};
    XrLirBlock entry = {0}, left = {0}, both = {0}, finish = {0};
    XrLirValue formals[2] = {{0}}, inputs[3] = {{0}}, left_values[3] = {{0}}, both_values[3] = {{0}}, finish_values[3] = {{0}};
    if (!lower_build(c, xr_lir_declare_function(c->module, &spec, &function)) ||
        !lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &entry)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, forwarded, 3, &left)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, forwarded, 3, &both)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, forwarded, 3, &finish)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, entry))) return false;
    for (uint32_t i=0; i<3; ++i) {
        if ((i<2 && !lower_build(c, xr_lir_function_parameter(c->module, function, i, &formals[i]))) ||
            !lower_build(c, xr_lir_block_parameter(c->module, left, i, &left_values[i])) ||
            !lower_build(c, xr_lir_block_parameter(c->module, both, i, &both_values[i])) ||
            !lower_build(c, xr_lir_block_parameter(c->module, finish, i, &finish_values[i]))) return false;
    }
    XrLirValue tags[2] = {{0}}, payloads[2] = {{0}}, right = {0};
    XrLirInstruction test = {.op=XR_LIR_NULLABLE_IS_SOME, .type=XR_LIR_I1, .operand_count=1};
    for (uint32_t i=0; i<2; ++i) {
        inputs[i] = formals[i];
        if (owned) {
            XrLirInstruction retain = {.op=XR_LIR_VALUE_RETAIN, .type=optional,
                .operands=&formals[i], .operand_count=1};
            if (!lower_build(c, xr_lir_emit_value(c->module, entry, &retain, &inputs[i]))) return false;
        }
        test.operands=&inputs[i];
        if (!lower_build(c, xr_lir_emit_value(c->module, entry, &test, &tags[i]))) return false;
    }
    XrLirInstruction equal = {.op=XR_LIR_ICMP, .type=XR_LIR_I1, .predicate=XR_LIR_EQ,
        .operand_count=2, .operands=tags};
    XrLirInstruction left_branch = {.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT, .operand_count=1, .operands=&tags[0],
        .edge_count=2, .edges={{.target=left,.arguments=inputs,.argument_count=3},
            {.target=finish,.arguments=inputs,.argument_count=3}}};
    XrLirInstruction right_branch = {.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT, .operand_count=1, .operands=&right,
        .edge_count=2, .edges={{.target=both,.arguments=left_values,.argument_count=3},
            {.target=finish,.arguments=left_values,.argument_count=3}}};
    test.operands=&left_values[1];
    if (!lower_build(c, xr_lir_emit_value(c->module, entry, &equal, &inputs[2])) ||
        !lower_build(c, xr_lir_set_terminator(c->module, entry, &left_branch)) ||
        !lower_build(c, xr_lir_emit_value(c->module, left, &test, &right)) ||
        !lower_build(c, xr_lir_set_terminator(c->module, left, &right_branch))) return false;
    for (uint32_t i=0; i<2; ++i) {
        /* Both predecessor tag tests have selected presence. */
        XrLirInstruction unwrap = {.op=XR_LIR_NULLABLE_UNWRAP, .type=payload, .bits=XR_LIR_UNWRAP_PRESENT,
            .operand_count=1, .operands=&both_values[i]};
        if (!lower_build(c, xr_lir_emit_value(c->module, both, &unwrap, &payloads[i]))) return false;
        if (tagged) {
            XrLirValue ordinal = {0};
            XrLirInstruction tag = {.op=XR_LIR_SUM_TAG, .type=XR_LIR_I64,
                .operand_count=1, .operands=&payloads[i]};
            if (!lower_build(c, xr_lir_emit_value(c->module, both, &tag, &ordinal))) return false;
            payloads[i] = ordinal;
        }
    }
    equal.op = owned ? XR_LIR_STRING_EQUAL : payload == XR_LIR_F64 ? XR_LIR_FCMP : XR_LIR_ICMP;
    equal.operands = payloads;
    if (!lower_build(c, xr_lir_emit_value(c->module, both, &equal, &both_values[2]))) return false;
    for (uint32_t i = 0; owned && i < 2; ++i) {
        XrLirInstruction drop_string = {.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
            .operand_count=1, .operands=&payloads[i]};
        XrLirInstruction drop_optional = {.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT,
            .operand_count=1, .operands=&finish_values[i]};
        if (!lower_build(c, xr_lir_emit_effect(c->module, both, &drop_string)) ||
            !lower_build(c, xr_lir_emit_effect(c->module, finish, &drop_optional))) return false;
    }
    XrLirInstruction done = {.op=XR_LIR_BR, .type=XR_LIR_UNIT, .edge_count=1,
        .edges={{.target=finish,.arguments=both_values,.argument_count=3}}};
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT,
        .operand_count=1, .operands=&finish_values[2]};
    if (!lower_build(c, xr_lir_set_terminator(c->module, both, &done)) ||
        !lower_build(c, xr_lir_set_terminator(c->module, finish, &ret))) return false;
    /* One pure comparison body is shared by all callers, including
     * assertEqual inside an active recovery boundary. */
    c->module->functions[function.id - 1].recovered = c->recovery;
    c->nullable_equal[index] = function;
    return true;
}

static bool lower_emit_nullable_equality(LowerFunction *f, uint32_t b, XrXirType type,
    XrLirValue *inputs, uint32_t input_count, XrLirPredicate predicate, XrLirValue *result) {
    Lower *c = f->owner;
    if (!lower_define_nullable_equality(c, type)) return false;
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_I1,
        .callee=c->nullable_equal[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE],
        .operand_count=2, .operands=inputs, .source=lower_source(c)};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call, result))) return false;
    /* The String comparison retains both optional operands. Its failure
     * must leave before the result is observed, including by negation. */
    if (lower_task_recovered(f) && lower_fail_point_blocks(f) &&
        xr_xir_nullable_element(c->source->types, type) == XR_XIR_STRING &&
        /* assertEqual also needs its message in the continuation. */
        !lower_fail_edge_forward(f, b, 0, inputs, input_count)) return false;
    if (predicate == XR_LIR_EQ) return true;
    XrLirInstruction zero = {.op=XR_LIR_CONST, .type=XR_LIR_I1};
    XrLirValue operands[2] = {*result, {0}};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &zero, &operands[1]))) return false;
    XrLirInstruction invert = {.op=XR_LIR_ICMP, .type=XR_LIR_I1, .predicate=XR_LIR_EQ,
        .operand_count=2, .operands=operands, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &invert, result));
}
