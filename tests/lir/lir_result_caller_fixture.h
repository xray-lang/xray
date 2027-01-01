/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_result_caller_fixture.h - An entry that calls the function which another function returns
 */
#ifndef LIR_RESULT_CALLER_FIXTURE_H
#define LIR_RESULT_CALLER_FIXTURE_H
#include "lir/xlir_callable.h"
#include "lir_module_fixture.h"

/* The entry calls `make`, which has a result of `type`, and then what it
 * returned as long as that is a function. It drops each function after its
 * call and answers with the last result. A function that takes an integer
 * receives 2. */
static XrLirFunction lir_result_caller(XrLirModule *module, XrLirFunction make, XrLirType type) {
    const XrLirFunctionSpec spec = {.name="caller", .name_length=6, .result=XR_LIR_I64};
    XrLirFunction entry = {0};
    XrLirBlock block = {0};
    OK(xr_lir_declare_function(module, &spec, &entry));
    OK(xr_lir_define_function(module, entry));
    OK(xr_lir_add_block(module, entry, NULL, 0, &block));
    OK(xr_lir_set_entry(module, entry, block));
    const XrLirSource source = {"caller.xr", 9, 1, 1, 1, 9};
    XrLirValue value = {0};
    OK(xr_lir_emit_value(module, block, &(XrLirInstruction){.op=XR_LIR_CALL, .type=type, .callee=make,
        .source=source}, &value));
    XrLirCallableType signature;
    while (xr_lir_callable_type_view(module, type, &signature) == XR_LIR_OK) {
        CHECK(signature.parameter_count <= 1);
        const uint32_t count = signature.parameter_count;
        XrLirValue call[2] = {value}, result = {0};
        if (count) OK(xr_lir_emit_value(module, block, &(XrLirInstruction){.op=XR_LIR_CONST, .type=XR_LIR_I64, .bits=2},
            &call[1]));
        type = signature.result;
        OK(xr_lir_emit_value(module, block, &(XrLirInstruction){.op=XR_LIR_CALL_INDIRECT, .type=type,
            .operands=call, .operand_count=1 + count, .source=source}, &result));
        OK(xr_lir_emit_effect(module, block, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT,
            .operands=&value, .operand_count=1}));
        value = result;
    }
    OK(xr_lir_set_terminator(module, block, &(XrLirInstruction){.op=XR_LIR_RET, .type=XR_LIR_UNIT,
        .operands=&value, .operand_count=1}));
    return entry;
}
#endif // LIR_RESULT_CALLER_FIXTURE_H
