/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_text_call_fixture.h - Strings that reach a caller through a call
 */
#ifndef LIR_TEXT_CALL_FIXTURE_H
#define LIR_TEXT_CALL_FIXTURE_H
#include "lir_test_programs.h"

/* A function returning Some of a new String with the decimal text of value. */
static XrLirFunction test_text_function(XrLirModule *m, const char *name, uint64_t value) {
    XrLirType type = XR_LIR_STRING;
    OK(xr_lir_nullable_type(m, XR_LIR_STRING, &type));
    XrLirFunction f = test_function(m, name, NULL, 0, type);
    XrLirBlock body = test_block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, body));
    XrLirValue number = test_constant(m, body, XR_LIR_I64, value), text = {0}, some = {0};
    XrLirInstruction create = {.op = XR_LIR_STRING_I64, .type = XR_LIR_STRING,
                               .operands = &number, .operand_count = 1};
    OK(xr_lir_emit_value(m, body, &create, &text));
    XrLirInstruction wrap = {.op = XR_LIR_NULLABLE_SOME, .type = type, .operands = &text, .operand_count = 1};
    OK(xr_lir_emit_value(m, body, &wrap, &some));
    XrLirInstruction drop = {.op = XR_LIR_STRING_DROP, .type = XR_LIR_UNIT, .operands = &text, .operand_count = 1};
    OK(xr_lir_emit_effect(m, body, &drop));
    test_return(m, body, some);
    return f;
}
/* A plain String call result starts a stationary owner chain in its own
 * home, so passing it across an edge usually moves nothing. The String
 * unwrapped from a nullable call result starts no such chain, so a caller
 * that passes it across an edge exercises a real owner transfer. */
static XrLirValue test_text_call(XrLirModule *m, XrLirBlock block, XrLirFunction callee) {
    XrLirType type = XR_LIR_STRING;
    OK(xr_lir_nullable_type(m, XR_LIR_STRING, &type));
    XrLirValue result = {0}, text = {0};
    XrLirInstruction call = {.op = XR_LIR_CALL, .type = type, .callee = callee};
    OK(xr_lir_emit_value(m, block, &call, &result));
    XrLirInstruction unwrap = {.op = XR_LIR_NULLABLE_UNWRAP, .type = XR_LIR_STRING,
                               .operands = &result, .operand_count = 1};
    OK(xr_lir_emit_value(m, block, &unwrap, &text));
    XrLirInstruction drop = {.op = XR_LIR_VALUE_DROP, .type = XR_LIR_UNIT, .operands = &result, .operand_count = 1};
    OK(xr_lir_emit_effect(m, block, &drop));
    return text;
}
#endif  // LIR_TEXT_CALL_FIXTURE_H
