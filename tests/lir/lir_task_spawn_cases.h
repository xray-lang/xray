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

/* Both forms of SLEEP can park the current task without a FAIL_STATUS.
 * The leaf declaration must agree with its body even when a Thread spawn
 * correctly repeats the declaration or no site calls the leaf at all. */
static void sleep_checks_body_suspension(void) {
    enum { NO_POINT = -1, YIELD_NOW = 0, CHECKPOINT = 1 };
    enum { LEAF_ONLY = 0, THREAD_ENTRY = XR_LIR_GO_PINNED | XR_LIR_GO_THREAD,
        PINNED_WORKER = XR_LIR_GO_PINNED | XR_LIR_GO_MAY_SUSPEND };
    const struct { uint32_t spawn; bool may_suspend; int point; XrLirStatus expected; } cases[] = {
        {LEAF_ONLY, false, NO_POINT, XR_LIR_OK},
        {LEAF_ONLY, true, NO_POINT, XR_LIR_OK},
        {LEAF_ONLY, true, YIELD_NOW, XR_LIR_OK},
        {LEAF_ONLY, true, CHECKPOINT, XR_LIR_OK},
        {THREAD_ENTRY, false, NO_POINT, XR_LIR_OK},
        {PINNED_WORKER, true, YIELD_NOW, XR_LIR_OK},
        {PINNED_WORKER, true, CHECKPOINT, XR_LIR_OK},
        {LEAF_ONLY, false, YIELD_NOW, XR_LIR_VERIFY_ERROR},
        {LEAF_ONLY, false, CHECKPOINT, XR_LIR_VERIFY_ERROR},
        {THREAD_ENTRY, false, YIELD_NOW, XR_LIR_VERIFY_ERROR},
        {THREAD_ENTRY, false, CHECKPOINT, XR_LIR_VERIFY_ERROR},
    };
    unsigned mismatches = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction leaf = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="leaf", .name_length=4,
            .result=XR_LIR_UNIT, .may_suspend=cases[i].may_suspend}, &leaf));
        OK(xr_lir_define_function(m, leaf));
        XrLirBlock body = test_block(m, leaf, NULL, 0);
        OK(xr_lir_set_entry(m, leaf, body));
        if (cases[i].point != NO_POINT)
            OK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_SLEEP, .type=XR_LIR_UNIT,
                .bits=(uint64_t)cases[i].point, .source={"pause.xr", 8, 6, 9, 6, 24}}));
        test_return(m, body, (XrLirValue){0});
        if (cases[i].spawn != LEAF_ONLY) {
            XrLirFunction root = test_function(m, "root", NULL, 0, XR_LIR_UNIT);
            XrLirBlock entry = test_block(m, root, NULL, 0);
            OK(xr_lir_set_entry(m, root, entry));
            XrLirValue task = {0};
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_GO, .callee=leaf,
                .type=test_task_type(m, XR_LIR_UNIT, 0), .bits=cases[i].spawn}, &task));
            task_release(m, entry, task);
            test_return(m, entry, (XrLirValue){0});
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (status != cases[i].expected) {
            fprintf(stderr, "sleep case %zu: flags %u, point %d, expected %d, got %d (%s)\n",
                i, cases[i].spawn, cases[i].point, (int)cases[i].expected, (int)status, diagnostic.message);
            ++mismatches;
        } else if (status == XR_LIR_VERIFY_ERROR) {
            CHECK(diagnostic.function == leaf.id && diagnostic.block == body.id && diagnostic.instruction == 1);
            CHECK(diagnostic.source.line == 6 && diagnostic.source.column == 9);
            CHECK(!strcmp(diagnostic.message, "synchronous function contains a suspending task instruction"));
        }
        xr_lir_module_destroy(m);
    }
    CHECK(!mismatches);
}
#endif // LIR_TASK_SPAWN_CASES_H
