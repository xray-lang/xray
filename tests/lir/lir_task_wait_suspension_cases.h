/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_task_wait_suspension_cases.h - Local waits without a failure edge
 */
#ifndef LIR_TASK_WAIT_SUSPENSION_CASES_H
#define LIR_TASK_WAIT_SUSPENSION_CASES_H

static XrLirFunction task_test_function(XrLirModule *m, const char *name, XrLirType parameter,
    XrLirType result, bool may_suspend) {
    XrLirFunction f = {0};
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name=name, .name_length=strlen(name),
        .parameters=parameter ? &parameter : NULL, .parameter_count=parameter != 0,
        .result=result, .may_suspend=may_suspend}, &f));
    OK(xr_lir_define_function(m, f));
    return f;
}

typedef struct TaskWaitCase {
    XrLirOp op;
    uint32_t argument;
    bool waits;
} TaskWaitCase;

/* WAIT leaves the group live. Its later JOIN must not mask a missed
 * diagnostic at the wait itself. */
static void task_wait_body(XrLirModule *m, XrLirFunction f, XrLirBlock entry, TaskWaitCase test) {
    XrLirValue args[2] = {0}, result = {0};
    XrLirInstruction op = {.op=test.op, .type=XR_LIR_UNIT, .operands=args, .operand_count=1,
        .source={"observe.xr", 10, 11, 7, 11, 23}};
    if (test.op == XR_LIR_SCOPE_WAIT || test.op == XR_LIR_SCOPE_JOIN) {
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SCOPE_BEGIN,
            .type=XR_LIR_TASK_GROUP}, &args[0]));
        if (test.op == XR_LIR_SCOPE_WAIT) {
            OK(xr_lir_emit_effect(m, entry, &op));
            op.op = XR_LIR_SCOPE_JOIN;
            op.source.line = op.source.end_line = 12;
        }
    } else if (test.op != XR_LIR_TASK_QUERY) OK(xr_lir_function_parameter(m, f, 0, &args[0]));
    XrLirBlock last = entry;
    if (op.op == XR_LIR_TASK_WAIT_RESULT || op.op == XR_LIR_TASK_AWAIT || op.op == XR_LIR_SCOPE_JOIN) {
        const XrLirType payload = XR_LIR_I64;
        if (op.op == XR_LIR_TASK_AWAIT) op.type = payload;
        last = test_block(m, f, &payload, op.op == XR_LIR_TASK_AWAIT);
        op.edges[0].target = last;
        op.edge_count = 1;
        OK(xr_lir_set_terminator(m, entry, &op));
    } else if (op.op == XR_LIR_TASK_CANCEL) {
        OK(xr_lir_emit_effect(m, entry, &op));
    } else if (op.op == XR_LIR_CALL_NATIVE) {
        op.bits = test.argument;
        if (test.waits) OK(xr_lir_emit_effect(m, entry, &op));
        else {
            op.type = XR_LIR_I64;
            OK(xr_lir_emit_value(m, entry, &op, &result));
        }
    } else if (op.op == XR_LIR_TASK_POLL) {
        const XrLirRecordField fields[] = {{.type=XR_LIR_I64}, {.type=XR_LIR_ERASED_ERROR}};
        const XrLirSumVariant arms[] = {{.field_count=1}, {.field_begin=1,.field_count=1}, {.field_begin=2}};
        XrLirType outcome = XR_LIR_TYPE_INVALID;
        OK(xr_lir_internal_task_result_type(m, XR_LIR_UNIT, fields, 2, arms, &outcome));
        op.type = XR_LIR_TYPE_INVALID;
        OK(xr_lir_nullable_type(m, outcome, &op.type));
        OK(xr_lir_emit_value(m, entry, &op, &result));
        task_release(m, entry, result);
    } else {
        op.type = XR_LIR_I1;
        if (op.op == XR_LIR_TASK_TIMEOUT) {
            args[1] = test_constant(m, entry, XR_LIR_I64, test.argument);
            op.operand_count = 2;
        } else if (op.op == XR_LIR_ITERATOR_ADVANCE) {
            op.bits = test.argument;
            if ((test.argument & ~(uint32_t)XR_LIR_PULL_WAITS) == XR_LIR_PULL_NTH) {
                args[1] = test_constant(m, entry, XR_LIR_I64, 2);
                op.operand_count = 2;
            }
        } else {
            CHECK(op.op == XR_LIR_TASK_QUERY);
            op.operands = NULL;
            op.operand_count = 0;
            op.bits = test.argument;
        }
        OK(xr_lir_emit_value(m, entry, &op, &result));
    }
    test_return(m, last, (XrLirValue){0});
}

/* A ready task or a zero deadline does not change the declaration. A poll
 * only reads the current outcome and never waits for one. */
static void task_observation_checks_suspension(void) {
    const TaskWaitCase cases[] = {
        {XR_LIR_TASK_TIMEOUT, 0, true},
        {XR_LIR_TASK_TIMEOUT, 1, true},
        {XR_LIR_TASK_WAIT_RESULT, 0, true},
        {XR_LIR_TASK_AWAIT, 0, true},
        {XR_LIR_SCOPE_WAIT, 0, true},
        {XR_LIR_SCOPE_JOIN, 0, true},
        {XR_LIR_CALL_NATIVE, native_entry_find("xrt_time_sleep"), true},
        {XR_LIR_CALL_NATIVE, native_entry_find("xrt_unicode_property_id"), false},
        {XR_LIR_ITERATOR_ADVANCE, XR_LIR_PULL_HAS_NEXT, false},
        {XR_LIR_ITERATOR_ADVANCE, XR_LIR_PULL_NEXT, false},
        {XR_LIR_ITERATOR_ADVANCE, XR_LIR_PULL_NTH, false},
        {XR_LIR_ITERATOR_ADVANCE, XR_LIR_PULL_HAS_NEXT | XR_LIR_PULL_WAITS, true},
        {XR_LIR_ITERATOR_ADVANCE, XR_LIR_PULL_NEXT | XR_LIR_PULL_WAITS, true},
        {XR_LIR_ITERATOR_ADVANCE, XR_LIR_PULL_NTH | XR_LIR_PULL_WAITS, true},
        {XR_LIR_TASK_POLL, 0, false},
        {XR_LIR_TASK_CANCEL, 0, false},
        {XR_LIR_TASK_QUERY, 0, false},
        {XR_LIR_TASK_QUERY, 1, false}
    };
    unsigned mismatches = 0;
    for (size_t k = 0; k < sizeof(cases) / sizeof(*cases); ++k) {
        for (unsigned declared = 0; declared < 2; ++declared) {
            XrLirModule *m = NULL;
            OK(xr_lir_module_create(NULL, &m));
            const XrLirOp op = cases[k].op;
            const bool scope = op == XR_LIR_SCOPE_WAIT || op == XR_LIR_SCOPE_JOIN;
            XrLirType parameter = XR_LIR_TYPE_INVALID;
            if (op == XR_LIR_ITERATOR_ADVANCE)
                OK(xr_lir_iterator_type(m, XR_LIR_RUNE, XR_LIR_TYPE_INVALID, XR_LIR_TYPE_INVALID, &parameter));
            else if (op == XR_LIR_CALL_NATIVE) parameter = cases[k].waits ? XR_LIR_I64 : XR_LIR_STRING;
            else if (!scope && op != XR_LIR_TASK_QUERY) parameter = test_task_type(m, XR_LIR_I64, 0);
            XrLirFunction f = task_test_function(m, "observe", parameter, XR_LIR_UNIT, declared != 0);
            XrLirBlock entry = test_block(m, f, NULL, 0);
            OK(xr_lir_set_entry(m, f, entry));
            task_wait_body(m, f, entry, cases[k]);
            XrLirDiagnostic diagnostic = {0};
            XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
            const XrLirStatus expected = cases[k].waits && !declared ? XR_LIR_VERIFY_ERROR : XR_LIR_OK;
            if (status != expected) {
                fprintf(stderr, "task observation %zu, may_suspend %u: expected %d, got %d (%s)\n",
                    k, declared, (int)expected, (int)status, diagnostic.message);
                ++mismatches;
            } else if (status == XR_LIR_VERIFY_ERROR) {
                CHECK(diagnostic.function == f.id && diagnostic.block == entry.id);
                const bool nth = op == XR_LIR_ITERATOR_ADVANCE &&
                    cases[k].argument == (XR_LIR_PULL_NTH | XR_LIR_PULL_WAITS);
                CHECK(diagnostic.instruction == (op == XR_LIR_TASK_TIMEOUT || scope || nth ? 2u : 1u));
                CHECK(diagnostic.source.line == 11 && diagnostic.source.column == 7);
                CHECK(!strcmp(diagnostic.message, "synchronous function contains a suspending task instruction"));
            }
            xr_lir_module_destroy(m);
        }
    }
    CHECK(!mismatches);
}
#endif // LIR_TASK_WAIT_SUSPENSION_CASES_H
