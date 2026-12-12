/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_json_scalar_map.inc.c - Closed encoding of String-keyed Maps
 */

static bool lower_json_map_lookup(LowerFunction *f, XrLirType map_type,
    const XrLirValue *receiver, XrLirValue *value) {
    Lower *c = f->owner;
    bool strings = map_type == XR_LIR_MAP_STRING_STRING;
    XrLirType found_type = xr_lir_map_value_type(c->module, map_type);
    uint32_t intrinsic = 0;
    if (strings && !lower_build(c, xr_lir_nullable_type(c->module, XR_LIR_STRING, &found_type))) return false;
    if (!lower_build(c, xr_lir_map_operation(c->module, strings ? XR_LIR_MAP_OP_GET : XR_LIR_MAP_OP_INDEX,
        map_type, &intrinsic))) return false;
    const XrLirInstruction lookup = {.op=XR_LIR_CALL_INTRINSIC, .type=found_type, .intrinsic=intrinsic,
        .operands=receiver, .operand_count=2};
    if (!strings) return lower_build(c, xr_lir_emit_value(c->module, f->blocks[0], &lookup, value)) &&
        lower_json_point(f, 0, value);

    XrLirValue found = {0};
    const XrLirInstruction unwrap = {.op=XR_LIR_NULLABLE_UNWRAP, .type=XR_LIR_STRING, .bits=XR_LIR_UNWRAP_PRESENT,
        .operands=&found, .operand_count=1};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[0], &lookup, &found)) && lower_json_point(f, 0, &found) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[0], &unwrap, value)) &&
        lower_json_drop(c, f->blocks[0], (XrLirSource){0}, found_type, found);
}

/* The ordered key snapshot and every lookup read one borrowed Map. The
 * accumulator owns its entries after each ordinary checked Map update. */
static bool lower_json_map_body(Lower *c, XrLirFunction function, XrLirType map_type, XrXirType element) {
    const XrLirType scan_types[] = {XR_LIR_ARRAY, XR_LIR_I64};
    const XrLirArrayShape keys_shape = {XR_LIR_STRING};
    XrLirBlock entry = {0}, check = {0}, append = {0}, finish = {0};
    XrLirValue input = {0}, scanned = {0}, index = {0}, remaining = {0}, done = {0};
    uint32_t length_id = 0, keys_id = 0, get_id = 0;
    if (!lower_build(c, xr_lir_map_operation(c->module, XR_LIR_MAP_OP_KEYS, map_type, &keys_id)) ||
        !lower_build(c, xr_lir_array_operation(c->module, XR_LIR_STRING, XR_LIR_ARRAY_OP_LEN, &length_id)) ||
        !lower_build(c, xr_lir_array_operation(c->module, XR_LIR_STRING, XR_LIR_ARRAY_OP_GET, &get_id)) ||
        !lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_function_parameter(c->module, function, 0, &input)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &entry)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, scan_types, 2, &check)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, scan_types, 1, &append)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, scan_types, 1, &finish)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, entry)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, check, 0, &scanned)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, check, 1, &index)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, append, 0, &remaining)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, finish, 0, &done)) ||
        !lower_build(c, xr_lir_set_array_shape(c->module, scanned, &keys_shape)) ||
        !lower_build(c, xr_lir_set_array_shape(c->module, remaining, &keys_shape)) ||
        !lower_build(c, xr_lir_set_array_shape(c->module, done, &keys_shape))) return false;

    XrLirValue start_values[2] = {{0}}, one = {0}, bound = {0};
    LowerJsonMapBuilder builder = {0};
    const XrLirInstruction keys = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_ARRAY, .intrinsic=keys_id,
        .operands=&input, .operand_count=1};
    const XrLirInstruction length = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_I64, .intrinsic=length_id,
        .operands=&start_values[0], .operand_count=1};
    const XrLirInstruction zero = {.op=XR_LIR_CONST, .type=XR_LIR_I64};
    const XrLirInstruction step = {.op=XR_LIR_CONST, .type=XR_LIR_I64, .bits=1};
    const XrLirInstruction start = {.op=XR_LIR_BR, .type=XR_LIR_UNIT, .edge_count=1,
        .edges={{.target=check, .arguments=start_values, .argument_count=2}}};
    LowerJsonScope scope = {.values=start_values, .count=1, .drop=XR_LIR_MAP_CELL_DROP};
    LowerFunction body = {.owner=c, .function=function, .blocks=&entry, .json_scope=&scope};
    if (!lower_build(c, xr_lir_emit_value(c->module, entry, &keys, &start_values[0])) ||
        !lower_json_point(&body, 0, &start_values[0]) ||
        !lower_build(c, xr_lir_emit_value(c->module, entry, &length, &bound)) ||
        !lower_json_map_open(&body, 0, (XrLirSource){0}, &builder) ||
        !lower_build(c, xr_lir_emit_value(c->module, entry, &zero, &start_values[1])) ||
        !lower_build(c, xr_lir_emit_value(c->module, entry, &step, &one)) ||
        !lower_build(c, xr_lir_set_terminator(c->module, entry, &start))) return false;

    XrLirValue active = {0}, lookup[] = {input, {0}}, item = {0}, json = {0};
    XrLirValue next[] = {remaining, {0}};
    const XrLirValue compare[] = {index, bound}, access[] = {remaining, index}, increment[] = {index, one};
    const XrLirInstruction test = {.op=XR_LIR_ICMP, .type=XR_LIR_I1, .predicate=XR_LIR_LT,
        .operands=compare, .operand_count=2};
    const XrLirInstruction branch = {.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT, .operands=&active, .operand_count=1,
        .edge_count=2, .edges={{.target=append, .arguments=&scanned, .argument_count=1},
            {.target=finish, .arguments=&scanned, .argument_count=1}}};
    const XrLirInstruction get = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_STRING, .intrinsic=get_id,
        .operands=access, .operand_count=2};
    LowerJsonScope key = {.parent=&scope, .values=&lookup[1], .count=1};
    scope.values = next;
    scope.cell = builder.cell;
    body.json_scope = &key;
    body.blocks = &append;
    const XrLirInstruction add = {.op=XR_LIR_ADD, .type=XR_LIR_I64, .operands=increment, .operand_count=2};
    const XrLirInstruction repeat = {.op=XR_LIR_BR, .type=XR_LIR_UNIT, .edge_count=1,
        .edges={{.target=check, .arguments=next, .argument_count=2}}};
    if (!lower_build(c, xr_lir_emit_value(c->module, check, &test, &active)) ||
        !lower_build(c, xr_lir_set_terminator(c->module, check, &branch)) ||
        !lower_build(c, xr_lir_emit_value(c->module, append, &get, &lookup[1])) ||
        !lower_json_point(&body, 0, &lookup[1]) ||
        !lower_json_map_lookup(&body, map_type, lookup, &item) ||
        !lower_emit_json_owned(&body, 0, element, item, XIR_JSON_ENCODING_DEPTH, &json) ||
        !lower_json_map_append(&body, 0, (XrLirSource){0}, builder, lookup[1], json) ||
        !lower_build(c, xr_lir_emit_value(c->module, append, &add, &next[1])) ||
        !lower_build(c, xr_lir_set_terminator(c->module, append, &repeat))) return false;

    XrLirValue output = {0};
    const XrLirInstruction returned = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&output, .operand_count=1};
    body.blocks = &finish;
    body.json_scope = &scope;
    scope.count = 0;
    if (!lower_json_drop(c, finish, (XrLirSource){0}, XR_LIR_ARRAY, done) ||
        !lower_json_map_close(&body, 0, (XrLirSource){0}, builder.cell, false, &output) ||
        !lower_build(c, xr_lir_set_terminator(c->module, finish, &returned))) return false;
    return true;
}

static bool lower_define_json_scalar_map(Lower *c, XrLirType map_type, XrXirJsonArm arm) {
    const char *name;
    XrXirType element;
    switch (arm) {
    case XR_XIR_JSON_STRING_ARM:
        name = "xrt_json_encode_map_string";
        element = XR_XIR_STRING;
        break;
    case XR_XIR_JSON_BOOL_ARM:
        name = "xrt_json_encode_map_bool";
        element = XR_XIR_BOOL;
        break;
    case XR_XIR_JSON_I64_ARM:
        name = "xrt_json_encode_map_i64";
        element = XR_XIR_I64;
        break;
    case XR_XIR_JSON_F64_ARM:
        name = "xrt_json_encode_map_f64";
        element = XR_XIR_F64;
        break;
    default:
        return lower_unsupported(c, "JSON scalar Map element encoder");
    }
    const XrLirFunctionSpec spec = {.name=name, .name_length=strlen(name), .parameters=&map_type,
        .parameter_count=1, .result=c->json_scalar};
    XrLirFunction function = {0};
    if (!lower_build(c, xr_lir_declare_function(c->module, &spec, &function)) ||
        !lower_json_map_body(c, function, map_type, element)) return false;
    c->json_scalar_map[arm] = function;
    return true;
}

static bool lower_emit_json_scalar_map(LowerFunction *f, uint32_t block, XrXirJsonArm arm,
    XrLirValue input, XrLirValue *output) {
    Lower *c = f->owner;
    const XrLirInstruction call = {.op=XR_LIR_CALL, .type=c->json_scalar, .callee=c->json_scalar_map[arm],
        .operands=&input, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &call, output)) &&
        lower_json_point(f, block, output);
}
