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

/* Calling an explicit reference preserves the target's contract. A wide
 * signature alone does not say that the chosen function has to wait. */
static void indirect_checks_declared_suspension(void) {
    enum { SYNC, PARAMETER, CONDITIONAL, RESUMABLE, DECLARED, SLEEPING, WEAKENED, CASES };
    unsigned mismatches = 0;
    for (unsigned invoke = 0; invoke < 2; ++invoke) for (unsigned variant = SYNC; variant < CASES; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        const bool conditional = variant == CONDITIONAL;
        const XrLirType error = invoke ? try_error_type(m, "Failure") : XR_LIR_TYPE_INVALID;
        XrLirType wide = 0, narrow = 0, callable = 0, argument = 0;
        if (conditional) {
            OK(xr_lir_callable_type(m, &(XrLirCallableType){.result=XR_LIR_UNIT}, &wide));
            OK(xr_lir_callable_type(m, &(XrLirCallableType){.result=XR_LIR_UNIT,
                .flags=XR_LIR_CALLABLE_NO_SUSPEND}, &narrow));
            argument = narrow;
        }
        const XrLirCallableParameter formal = {.type=wide, .mode=XR_PARAM_READ};
        XrLirCallableType signature = {.result=XR_LIR_UNIT, .throws=invoke != 0, .error_type=error,
            .parameters=conditional ? &formal : NULL, .parameter_count=conditional};
        OK(xr_lir_callable_type(m, &signature, &callable));
        XrLirType original = callable;
        if (variant == WEAKENED) {
            signature.flags = XR_LIR_CALLABLE_SENDABLE;
            OK(xr_lir_callable_type(m, &signature, &original));
        }
        XrLirFunction target = {0}, caller = {0};
        if (variant == PARAMETER) argument = callable;
        else {
            OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="target", .name_length=6,
                .result=XR_LIR_UNIT, .error=error, .may_suspend=variant != SYNC, .suspend_conditional=conditional,
                .parameters=conditional ? &wide : NULL, .parameter_count=conditional}, &target));
            OK(xr_lir_define_function(m, target));
            OK(xr_lir_set_closure_target(m, target, (XrLirClosureTarget){.callable=original}));
            XrLirBlock body = test_block(m, target, NULL, 0);
            OK(xr_lir_set_entry(m, target, body));
            if (conditional) {
                XrLirValue callback = {0};
                OK(xr_lir_function_parameter(m, target, 0, &callback));
                OK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_CALL_INDIRECT,
                    .type=XR_LIR_UNIT, .operands=&callback, .operand_count=1}));
            } else if (variant != SYNC && variant != DECLARED)
                OK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_SLEEP, .bits=1, .type=XR_LIR_UNIT}));
            test_return(m, body, (XrLirValue){0});
        }
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="caller", .name_length=6,
            .result=XR_LIR_UNIT, .error=error, .may_suspend=variant == RESUMABLE,
            .parameters=argument ? &argument : NULL, .parameter_count=argument != 0}, &caller));
        OK(xr_lir_define_function(m, caller));
        XrLirBlock entry = test_block(m, caller, NULL, 0);
        OK(xr_lir_set_entry(m, caller, entry));
        XrLirValue args[2] = {{0}};
        if (argument) OK(xr_lir_function_parameter(m, caller, 0, &args[conditional]));
        if (target.id) OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_FUNCTION_REF,
            .type=original, .callee=target}, &args[0]));
        if (variant == WEAKENED) {
            XrLirValue reference = args[0];
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_FUNCTION_WEAKEN,
                .type=callable, .operands=&reference, .operand_count=1}, &args[0]));
        }
        XrLirInstruction call = {.op=invoke ? XR_LIR_INVOKE_INDIRECT : XR_LIR_CALL_INDIRECT,
            .type=XR_LIR_UNIT, .operands=args, .operand_count=1u + conditional,
            .source={"call.xr", 7, 8, 3, 8, 9}};
        XrLirBlock success = entry;
        if (invoke) {
            success = test_block(m, caller, NULL, 0);
            XrLirBlock failure = test_block(m, caller, &error, 1);
            call.edges[0].target = success;
            call.edges[1].target = failure;
            call.edge_count = 2;
            OK(xr_lir_set_terminator(m, entry, &call));
            XrLirValue received = {0};
            OK(xr_lir_block_parameter(m, failure, 0, &received));
            OK(xr_lir_set_terminator(m, failure, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR,
                .type=XR_LIR_UNIT, .operands=&received, .operand_count=1}));
        } else OK(xr_lir_emit_effect(m, entry, &call));
        test_return(m, success, (XrLirValue){0});
        XrLirDiagnostic d = {0};
        const XrLirStatus status = xr_lir_module_finish(m, &d);
        const XrLirStatus expected = variant >= DECLARED ? XR_LIR_VERIFY_ERROR : XR_LIR_OK;
        if (status != expected) {
            fprintf(stderr, "indirect %s case %u: expected %d, got %d (%s)\n",
                invoke ? "invoke" : "call", variant, (int)expected, (int)status, d.message);
            ++mismatches;
        } else if (status == XR_LIR_VERIFY_ERROR) {
            CHECK(d.function == caller.id && d.block == entry.id && d.instruction == (variant == WEAKENED ? 3u : 2u));
            CHECK(d.source.line == 8 && d.source.column == 3);
            CHECK(!strcmp(d.message, "synchronous function calls a suspending target"));
        }
        xr_lir_module_destroy(m);
    }
    CHECK(!mismatches);
}
#endif // LIR_INVOKE_SUSPENSION_CASES_H
