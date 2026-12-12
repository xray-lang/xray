/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_json_scalar_array.inc.c - Closed scalar and composite Array encoding
 */

static XrXirJsonArm lower_json_scalar_array_arm(const Lower *c, XrXirType input) {
    const XrXirTypes *types = c->source->types;
    return xr_xir_json_inject_arm(types, xr_xir_json_scalar_array_element(types, input));
}

static bool lower_declare_json_array_encoder(Lower *c, const char *name, size_t length,
    XrLirType element, XrLirFunction *function) {
    const XrLirType array_type = XR_LIR_ARRAY;
    const XrLirFunctionSpec spec = {.name=name, .name_length=length, .parameters=&array_type,
        .parameter_count=1, .result=c->json_scalar};
    const XrLirArrayShape shape = {element};
    XrLirValue parameter = {0};
    return lower_build(c, xr_lir_declare_function(c->module, &spec, function)) &&
        lower_build(c, xr_lir_function_parameter(c->module, *function, 0, &parameter)) &&
        lower_build(c, xr_lir_set_array_shape(c->module, parameter, &shape));
}

/* A source injection uses the surrounding handler and defer chain. A
 * synthesized loop or tagged arm reports to its caller and drops its own
 * partially built collection. Only the normal edge carries the new row. */
static bool lower_json_point(LowerFunction *f, uint32_t b, XrLirValue *result) {
    Lower *c = f->owner;
    if (!c->recovery || (f->source && !lower_task_recovered(f))) return true;
    if (f->source && !lower_fail_admitted_padded(f, b, true))
        return lower_unsupported(c, "JSON encoder failure landing");
    if (!f->source) c->module->functions[f->function.id - 1].recovered = true;
    LowerGuardOwners owners = {0};
    uint32_t undefined = result ? result->id : 0;
    bool admitted = false;
    bool good = lower_fail_owners(f, f->blocks[b], undefined, &owners, &admitted);
    if (good && !admitted) good = lower_unsupported(c, "JSON encoder live owners");
    if (good) good = lower_fail_split_from(f, b, undefined, &owners,
        f->source ? f->source->blocks[b].frontier : 0, LOWER_FAIL_NO_OUTER);
    if (good) {
        if (result) lower_guard_forward(&owners, result, 1);
        for (LowerJsonScope *s = f->json_scope; s; s = s->parent)
            lower_guard_forward(&owners, s->values, s->count);
    }
    xr_free(owners.values);
    xr_free(owners.types);
    xr_free(owners.forward);
    return good;
}

/* Borrow this exact Array and retire each indexed row after conversion.
 * The local accumulator publishes only a complete canonical Array. */
static bool lower_json_array_body(Lower *c, XrLirFunction function, XrXirType member, XrLirType element) {
    const XrLirType index_type = XR_LIR_I64;
    XrLirBlock entry = {0}, check = {0}, append = {0}, finish = {0};
    XrLirValue input = {0}, index = {0};
    uint32_t construct_id = 0, length_id = 0, get_id = 0, push_id = 0;
    if (!lower_build(c, xr_lir_array_operation(c->module, c->json_scalar, XR_LIR_ARRAY_OP_NEW, &construct_id)) ||
        !lower_build(c, xr_lir_array_operation(c->module, element, XR_LIR_ARRAY_OP_LEN, &length_id)) ||
        !lower_build(c, xr_lir_array_operation(c->module, element, XR_LIR_ARRAY_OP_GET, &get_id)) ||
        !lower_build(c, xr_lir_array_mutator(c->module, c->json_scalar, XR_LIR_ARRAY_CELL, XR_LIR_ARRAY_OP_PUSH, &push_id)) ||
        !lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_function_parameter(c->module, function, 0, &input)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &entry)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, &index_type, 1, &check)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &append)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &finish)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, entry)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, check, 0, &index))) return false;

    XrLirValue seed = {0}, cell = {0}, zero = {0}, one = {0}, bound = {0};
    const XrLirInstruction construct = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_ARRAY, .intrinsic=construct_id};
    const XrLirInstruction bind = {.op=XR_LIR_CELL_NEW, .type=XR_LIR_ARRAY_CELL, .operands=&seed, .operand_count=1};
    const XrLirInstruction drop_seed = {.op=XR_LIR_ARRAY_DROP, .type=XR_LIR_UNIT, .operands=&seed, .operand_count=1};
    const XrLirInstruction from = {.op=XR_LIR_CONST, .type=XR_LIR_I64};
    const XrLirInstruction step = {.op=XR_LIR_CONST, .type=XR_LIR_I64, .bits=1};
    const XrLirInstruction length = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_I64,
        .intrinsic=length_id, .operands=&input, .operand_count=1};
    const XrLirInstruction start = {.op=XR_LIR_BR, .type=XR_LIR_UNIT, .edge_count=1,
        .edges={{.target=check,.arguments=&zero,.argument_count=1}}};
    LowerJsonScope scope = {.values=&seed, .count=1, .drop=XR_LIR_ARRAY_CELL_DROP};
    LowerFunction body = {.owner=c, .function=function, .blocks=&entry, .json_scope=&scope};
    if (!lower_build(c, xr_lir_emit_value(c->module, entry, &construct, &seed)) ||
        !lower_json_point(&body, 0, &seed) ||
        !lower_build(c, xr_lir_emit_value(c->module, entry, &bind, &cell)) || !lower_json_point(&body, 0, &cell) ||
        !lower_build(c, xr_lir_emit_effect(c->module, entry, &drop_seed)) ||
        !lower_build(c, xr_lir_emit_value(c->module, entry, &from, &zero)) ||
        !lower_build(c, xr_lir_emit_value(c->module, entry, &step, &one)) ||
        !lower_build(c, xr_lir_emit_value(c->module, entry, &length, &bound)) ||
        !lower_build(c, xr_lir_set_terminator(c->module, entry, &start))) return false;

    XrLirValue active = {0}, item = {0}, json = {0}, next = {0};
    const XrLirValue compare[] = {index, bound}, receiver[] = {input, index}, increment[] = {index, one};
    const XrLirInstruction test = {.op=XR_LIR_ICMP, .type=XR_LIR_I1, .predicate=XR_LIR_LT,
        .operands=compare, .operand_count=2};
    const XrLirInstruction branch = {.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT, .operands=&active, .operand_count=1,
        .edge_count=2, .edges={{.target=append},{.target=finish}}};
    const XrLirInstruction get = {.op=XR_LIR_CALL_INTRINSIC, .type=lower_type(c, member), .intrinsic=get_id,
        .operands=receiver, .operand_count=2};
    const XrLirInstruction drop_item = {.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT, .operands=&json, .operand_count=1};
    const XrLirInstruction add = {.op=XR_LIR_ADD, .type=XR_LIR_I64, .operands=increment, .operand_count=2};
    const XrLirInstruction repeat = {.op=XR_LIR_BR, .type=XR_LIR_UNIT, .edge_count=1,
        .edges={{.target=check,.arguments=&next,.argument_count=1}}};
    scope.values = &json;
    scope.cell = cell;
    body.blocks = &append;
    if (!lower_build(c, xr_lir_emit_value(c->module, check, &test, &active)) ||
        !lower_build(c, xr_lir_set_terminator(c->module, check, &branch)) ||
        !lower_build(c, xr_lir_emit_value(c->module, append, &get, &item)) || !lower_json_point(&body, 0, &item) ||
        !lower_emit_json_owned(&body, 0, member, item, XIR_JSON_ENCODING_DEPTH, &json)) return false;
    const XrLirValue push_values[] = {cell, json};
    const XrLirInstruction push = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_UNIT, .intrinsic=push_id,
        .operands=push_values, .operand_count=2};
    if (!lower_build(c, xr_lir_emit_effect(c->module, append, &push)) || !lower_json_point(&body, 0, NULL) ||
        !lower_build(c, xr_lir_emit_effect(c->module, append, &drop_item)) ||
        !lower_build(c, xr_lir_emit_value(c->module, append, &add, &next)) ||
        !lower_build(c, xr_lir_set_terminator(c->module, append, &repeat))) return false;

    XrLirValue array = {0}, output = {0};
    const XrLirInstruction read = {.op=XR_LIR_CELL_READ, .type=XR_LIR_ARRAY, .operands=&cell, .operand_count=1};
    const XrLirInstruction drop_cell = {.op=XR_LIR_ARRAY_CELL_DROP, .type=XR_LIR_UNIT, .operands=&cell, .operand_count=1};
    const XrLirInstruction tagged = {.op=XR_LIR_SUM_NEW, .type=c->json_scalar, .bits=XR_XIR_JSON_ARRAY_ARM,
        .operands=&array, .operand_count=1};
    const XrLirInstruction returned = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&output, .operand_count=1};
    body.blocks = &finish;
    scope.count = 0;
    if (!lower_build(c, xr_lir_emit_value(c->module, finish, &read, &array)) ||
        !lower_json_point(&body, 0, &array) ||
        !lower_build(c, xr_lir_emit_effect(c->module, finish, &drop_cell)) ||
        !lower_build(c, xr_lir_emit_value(c->module, finish, &tagged, &output)) ||
        !lower_build(c, xr_lir_set_terminator(c->module, finish, &returned))) return false;
    return true;
}

static bool lower_define_json_scalar_array(Lower *c, XrXirType member, XrXirJsonArm arm) {
    char name[48];
    XrLirType element = lower_type(c, member);
    int length = snprintf(name, sizeof(name), "xrt_json_encode_array_%s", xr_lir_type_name(element));
    if (length <= 0 || (size_t)length >= sizeof(name))
        return lower_unsupported(c, "JSON scalar Array encoder identity");
    uint32_t previous = c->function;
    c->function = UINT32_MAX;
    XrLirFunction function = {0};
    bool good = lower_declare_json_array_encoder(c, name, (size_t)length, element, &function) &&
        lower_json_array_body(c, function, member, element);
    c->function = previous;
    if (good) c->json_scalar_array[arm] = function;
    return good;
}

static bool lower_emit_json_scalar_array(LowerFunction *f, uint32_t block, XrXirJsonArm arm,
    XrLirValue input, XrLirValue *output) {
    Lower *c = f->owner;
    const XrLirInstruction call = {.op=XR_LIR_CALL, .type=c->json_scalar, .callee=c->json_scalar_array[arm],
        .operands=&input, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &call, output)) &&
        lower_json_point(f, block, output);
}
