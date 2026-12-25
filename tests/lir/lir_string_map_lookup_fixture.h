/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * A String lookup and an unrelated nullable Array both own one header.
 * Their matching storage sizes must not make their results interchangeable.
 */
#ifndef LIR_STRING_MAP_LOOKUP_FIXTURE_H
#define LIR_STRING_MAP_LOOKUP_FIXTURE_H
#include "lir/xlir_internal.h"
#include "lir/xlir_map.h"
#include "lir/xlir_types.h"

typedef struct StringMapLookup {
    XrLirModule *module;
    XrLirFunction root;
    XrLirValue result, array;
} StringMapLookup;

static StringMapLookup string_map_lookup(void) {
    StringMapLookup test = {0};
    OK(xr_lir_module_create(NULL, &test.module));
    XrLirModule *m = test.module;
    XrLirType text_type = 0, array_type = 0, map_type = 0;
    OK(xr_lir_map_type(m, XR_LIR_STRING, XR_LIR_STRING, XR_LIR_TYPE_INVALID, &map_type));
    OK(xr_lir_nullable_type(m, XR_LIR_STRING, &text_type));
    OK(xr_lir_map_catalog_install(m, false, false, false, false, false));
    OK(xr_lir_nullable_array_type(m, XR_LIR_I64, &array_type));
    XrLirFunctionSpec spec = {.name="lookup", .name_length=6, .result=XR_LIR_I64};
    OK(xr_lir_declare_function(m, &spec, &test.root));
    OK(xr_lir_define_function(m, test.root));
    XrLirBlock b = {0};
    OK(xr_lir_add_block(m, test.root, NULL, 0, &b));
    OK(xr_lir_set_entry(m, test.root, b));
    XrLirMapLiteralOrigin origin = {0, 1, 1};
    XrLirMapLiteral literal = {"lookup.xr", 9, &origin, 1};
    uint32_t ordinal = 0, get = 0;
    OK(xr_lir_map_literal_add(m, &literal, &ordinal));
    OK(xr_lir_map_operation(m, XR_LIR_MAP_OP_GET, map_type, &get));
    XrLirLiteral bytes = {0};
    OK(xr_lir_add_literal(m, (const uint8_t *)"k", 1, &bytes));
    XrLirValue key = {0}, map = {0}, answer = {0};
    OK(xr_lir_emit_value(m, b, &(XrLirInstruction){.op=XR_LIR_STRING_LITERAL,
        .type=XR_LIR_STRING, .bits=bytes.id}, &key));
    XrLirValue pair[] = {key, key};
    OK(xr_lir_emit_value(m, b, &(XrLirInstruction){.op=XR_LIR_MAP_LITERAL_NEW,
        .type=map_type, .bits=ordinal, .operands=pair, .operand_count=2}, &map));
    XrLirValue args[] = {map, key};
    OK(xr_lir_emit_value(m, b, &(XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,
        .type=text_type, .intrinsic=get, .operands=args, .operand_count=2}, &test.result));
    OK(xr_lir_emit_value(m, b, &(XrLirInstruction){.op=XR_LIR_NULLABLE_NONE,
        .type=array_type}, &test.array));
    OK(xr_lir_emit_effect(m, b, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,
        .type=XR_LIR_UNIT, .operands=&test.array, .operand_count=1}));
    OK(xr_lir_emit_effect(m, b, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,
        .type=XR_LIR_UNIT, .operands=&test.result, .operand_count=1}));
    OK(xr_lir_emit_effect(m, b, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,
        .type=XR_LIR_UNIT, .operands=&map, .operand_count=1}));
    OK(xr_lir_emit_effect(m, b, &(XrLirInstruction){.op=XR_LIR_STRING_DROP,
        .type=XR_LIR_UNIT, .operands=&key, .operand_count=1}));
    OK(xr_lir_emit_value(m, b, &(XrLirInstruction){.op=XR_LIR_CONST, .type=XR_LIR_I64, .bits=42}, &answer));
    OK(xr_lir_set_terminator(m, b, &(XrLirInstruction){.op=XR_LIR_RET,
        .type=XR_LIR_UNIT, .operands=&answer, .operand_count=1}));
    OK(xr_lir_module_finish(m, NULL));
    return test;
}
#endif
