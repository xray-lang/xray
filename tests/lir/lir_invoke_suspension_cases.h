/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_invoke_suspension_cases.h - Check suspension at a typed error boundary
 */
#ifndef LIR_INVOKE_SUSPENSION_CASES_H
#define LIR_INVOKE_SUSPENSION_CASES_H

/* An error edge handles a business error. It cannot make a suspending
 * callee synchronous, even if the current body happens to return at once. */
static void invoke_checks_declared_suspension(void) {
    const struct { bool caller_waits, callee_waits, sleep; XrLirStatus expected; } cases[] = {
        {false, false, false, XR_LIR_OK},
        {true, false, false, XR_LIR_OK},
        {true, true, false, XR_LIR_OK},
        {true, true, true, XR_LIR_OK},
        {false, true, false, XR_LIR_VERIFY_ERROR},
        {false, true, true, XR_LIR_VERIFY_ERROR},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType error = try_error_type(m, "Failure");
        XrLirFunction caller = {0}, leaf = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="leaf", .name_length=4,
            .result=XR_LIR_UNIT, .error=error, .may_suspend=cases[i].callee_waits}, &leaf));
        OK(xr_lir_define_function(m, leaf));
        XrLirBlock body = test_block(m, leaf, NULL, 0);
        OK(xr_lir_set_entry(m, leaf, body));
        if (cases[i].sleep)
            OK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_SLEEP, .bits=1, .type=XR_LIR_UNIT}));
        test_return(m, body, (XrLirValue){0});

        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="caller", .name_length=6,
            .result=XR_LIR_UNIT, .error=error, .may_suspend=cases[i].caller_waits}, &caller));
        OK(xr_lir_define_function(m, caller));
        XrLirBlock call = test_block(m, caller, NULL, 0);
        XrLirBlock success = test_block(m, caller, NULL, 0), failure = test_block(m, caller, &error, 1);
        OK(xr_lir_set_entry(m, caller, call));
        OK(xr_lir_set_terminator(m, call, &(XrLirInstruction){.op=XR_LIR_INVOKE, .type=XR_LIR_UNIT,
            .callee=leaf, .edges={{.target=success}, {.target=failure}}, .edge_count=2,
            .source={"invoke.xr", 9, 7, 3, 7, 9}}));
        test_return(m, success, (XrLirValue){0});
        XrLirValue received = {0};
        OK(xr_lir_block_parameter(m, failure, 0, &received));
        OK(xr_lir_set_terminator(m, failure, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR,
            .type=XR_LIR_UNIT, .operands=&received, .operand_count=1}));

        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (status != cases[i].expected)
            fprintf(stderr, "invoke suspension case %zu: expected %d, got %d (%s)\n",
                i, (int)cases[i].expected, (int)status, diagnostic.message);
        CHECK(status == cases[i].expected);
        if (status == XR_LIR_VERIFY_ERROR) {
            CHECK(diagnostic.function == caller.id && diagnostic.block == call.id && diagnostic.instruction == 1);
            CHECK(diagnostic.source.line == 7 && diagnostic.source.column == 3);
            CHECK(!strcmp(diagnostic.message, "synchronous function calls a suspending target"));
        }
        xr_lir_module_destroy(m);
    }
}
#endif // LIR_INVOKE_SUSPENSION_CASES_H
