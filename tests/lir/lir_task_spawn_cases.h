/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_task_spawn_cases.h - Check the entry selected for a task worker
 */
#ifndef LIR_TASK_SPAWN_CASES_H
#define LIR_TASK_SPAWN_CASES_H

static void task_release(XrLirModule *m, XrLirBlock block, XrLirValue task) {
    OK(xr_lir_emit_effect(m, block, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT,
        .operands=&task, .operand_count=1}));
}

/* The same constant body can have either declaration. Only a synchronous
 * entry can run as a Thread, even though an ordinary pinned task may wait. */
static void task_worker_suspension(void) {
    const struct { bool may_suspend; uint32_t bits; XrLirStatus expected; } cases[] = {
        {false, XR_LIR_GO_PINNED | XR_LIR_GO_THREAD, XR_LIR_OK},
        {true, XR_LIR_GO_PINNED | XR_LIR_GO_THREAD, XR_LIR_VERIFY_ERROR},
        {true, XR_LIR_GO_PINNED | XR_LIR_GO_THREAD | XR_LIR_GO_MAY_SUSPEND, XR_LIR_VERIFY_ERROR},
        {true, XR_LIR_GO_PINNED | XR_LIR_GO_MAY_SUSPEND, XR_LIR_OK},
        {true, XR_LIR_GO_SYNC, XR_LIR_VERIFY_ERROR},
        {false, XR_LIR_GO_MAY_SUSPEND, XR_LIR_VERIFY_ERROR},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction worker = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="worker", .name_length=6,
            .result=XR_LIR_I64, .may_suspend=cases[i].may_suspend}, &worker));
        OK(xr_lir_define_function(m, worker));
        XrLirBlock body = test_block(m, worker, NULL, 0);
        OK(xr_lir_set_entry(m, worker, body));
        test_return(m, body, test_constant(m, body, XR_LIR_I64, 1));
        XrLirFunction root = test_function(m, "root", NULL, 0, XR_LIR_UNIT);
        XrLirBlock entry = test_block(m, root, NULL, 0);
        OK(xr_lir_set_entry(m, root, entry));
        XrLirInstruction spawn = {.op=XR_LIR_GO, .type=test_task_type(m, XR_LIR_I64, 0),
            .callee=worker, .bits=cases[i].bits};
        XrLirValue task = {0};
        XrLirStatus status = xr_lir_emit_value(m, entry, &spawn, &task);
        if (status != cases[i].expected)
            fprintf(stderr, "spawn flags %u, may_suspend %d: status %d\n", cases[i].bits,
                (int)cases[i].may_suspend, (int)status);
        CHECK(status == cases[i].expected);
        if (status == XR_LIR_OK) {
            task_release(m, entry, task);
            test_return(m, entry, (XrLirValue){0});
            OK(xr_lir_module_finish(m, NULL));
        }
        xr_lir_module_destroy(m);
    }
}
#endif // LIR_TASK_SPAWN_CASES_H
