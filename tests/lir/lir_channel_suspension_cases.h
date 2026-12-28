/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_channel_suspension_cases.h - Check channel operations without cleanup edges
 */
#ifndef LIR_CHANNEL_SUSPENSION_CASES_H
#define LIR_CHANNEL_SUSPENSION_CASES_H

static XrLirType channel_suspension_result(XrLirModule *m, XrLirOp op) {
    XrLirType result = XR_LIR_TYPE_INVALID;
    if (op == XR_LIR_CHANNEL_RECV || op == XR_LIR_CHANNEL_TRY_RECV || op == XR_LIR_CHANNEL_RECV_TIMEOUT) {
        const XrLirRecordField message = {.type=XR_LIR_I64};
        const XrLirSumVariant variants[] = {
            {.field_count=1}, {.field_begin=1}, {.field_begin=1}, {.field_begin=1}
        };
        OK(xr_lir_sum_type(m, &message, 1, variants, 4, &result));
    } else if (op == XR_LIR_CHANNEL_SELECT) {
        XrLirType optional = XR_LIR_TYPE_INVALID;
        OK(xr_lir_nullable_type(m, XR_LIR_I64, &optional));
        const XrLirRecordField selection[] = {{.type=XR_LIR_I64}, {.type=optional}};
        OK(xr_lir_tuple_type(m, selection, 2, &result));
    } else if (op == XR_LIR_CHANNEL_NEW) {
        const XrLirRecordField pair[] = {{.type=XR_LIR_SENDER_I64}, {.type=XR_LIR_RECEIVER_I64}};
        OK(xr_lir_tuple_type(m, pair, 2, &result));
    } else if (op == XR_LIR_CHANNEL_RECV_OR || op == XR_LIR_CHANNEL_CAPACITY) result = XR_LIR_I64;
    else if (op == XR_LIR_CHANNEL_IS_CLOSED) result = XR_LIR_I1;
    else result = XR_LIR_UNIT;
    return result;
}

/* No FAIL_STATUS follows the channel operation. The body itself must agree
 * with its declaration, including when an operation can complete at once. */
static void channel_checks_body_suspension(void) {
    const struct { XrLirOp op; XrLirType first; uint32_t count, bits; bool waits; } cases[] = {
        {XR_LIR_CHANNEL_SEND, XR_LIR_SENDER_I64, 2, 0, true},
        {XR_LIR_CHANNEL_RECV, XR_LIR_RECEIVER_I64, 1, 0, true},
        {XR_LIR_CHANNEL_RECV_OR, XR_LIR_RECEIVER_I64, 2, 0, true},
        {XR_LIR_CHANNEL_SEND_TIMEOUT, XR_LIR_SENDER_I64, 3, 0, true},
        {XR_LIR_CHANNEL_RECV_TIMEOUT, XR_LIR_RECEIVER_I64, 2, 0, true},
        {XR_LIR_CHANNEL_SELECT, XR_LIR_RECEIVER_I64, 1, XR_LIR_SELECT_WAIT, true},
        {XR_LIR_CHANNEL_SELECT, XR_LIR_RECEIVER_I64, 2, XR_LIR_SELECT_AFTER, true},
        {XR_LIR_CHANNEL_SELECT, XR_LIR_RECEIVER_I64, 1, XR_LIR_SELECT_DEFAULT, true},
        {XR_LIR_CHANNEL_TRY_SEND, XR_LIR_SENDER_I64, 2, 0, false},
        {XR_LIR_CHANNEL_TRY_RECV, XR_LIR_RECEIVER_I64, 1, 0, false},
        {XR_LIR_CHANNEL_CLOSE, XR_LIR_SENDER_I64, 1, 0, false},
        {XR_LIR_CHANNEL_IS_CLOSED, XR_LIR_RECEIVER_I64, 1, 0, false},
        {XR_LIR_CHANNEL_CAPACITY, XR_LIR_RECEIVER_I64, 1, 0, false},
        {XR_LIR_CHANNEL_NEW, XR_LIR_I64, 1, 0, false}
    };
    unsigned mismatches = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        for (unsigned waits = 0; waits < 2; ++waits) {
            XrLirModule *m = NULL;
            OK(xr_lir_module_create(NULL, &m));
            XrLirType result = channel_suspension_result(m, cases[i].op);
            XrLirType parameters[] = {cases[i].first, XR_LIR_I64, XR_LIR_I64};
            XrLirFunction f = {0};
            OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="channel", .name_length=7,
                .parameters=parameters, .parameter_count=cases[i].count, .result=result, .may_suspend=waits != 0}, &f));
            OK(xr_lir_define_function(m, f));
            XrLirBlock body = test_block(m, f, NULL, 0);
            OK(xr_lir_set_entry(m, f, body));
            XrLirValue args[3], value = {0};
            for (uint32_t p = 0; p < cases[i].count; ++p) OK(xr_lir_function_parameter(m, f, p, &args[p]));
            XrLirInstruction op = {.op=cases[i].op, .type=result, .bits=cases[i].bits, .operands=args,
                .operand_count=cases[i].count, .source={"channel.xr", 10, 7, 9, 7, 23}};
            if (result == XR_LIR_UNIT) OK(xr_lir_emit_effect(m, body, &op));
            else OK(xr_lir_emit_value(m, body, &op, &value));
            test_return(m, body, value);
            XrLirDiagnostic diagnostic = {0};
            XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
            XrLirStatus expected = cases[i].waits && !waits ? XR_LIR_VERIFY_ERROR : XR_LIR_OK;
            if (status != expected) {
                fprintf(stderr, "channel case %zu: may_suspend %u, expected %d, got %d (%s)\n",
                    i, waits, (int)expected, (int)status, diagnostic.message);
                ++mismatches;
            } else if (status == XR_LIR_VERIFY_ERROR) {
                CHECK(diagnostic.function == f.id && diagnostic.block == body.id && diagnostic.instruction == 1);
                CHECK(diagnostic.source.line == 7 && diagnostic.source.column == 9);
                CHECK(!strcmp(diagnostic.message, "synchronous function contains a suspending task instruction"));
            }
            xr_lir_module_destroy(m);
        }
    }
    CHECK(!mismatches);
}
#endif // LIR_CHANNEL_SUSPENSION_CASES_H
