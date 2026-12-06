/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_test_deadline.c - Guarded test action deadline through real register code
 */
#include "vm/register/xrbc_lir.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

static void count_output(void *context, bool acquire) {
    if (acquire) ++*(unsigned *)context;
}

int main(int argc, char **argv) {
    CHECK(argc == 3);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    XrLirSourceRequest request = {.resources=resources, .entry_path=argv[1], .stdlib_path=argv[2],
        .target=XR_XIR_HOST_TARGET, .optimize=true};
    XrLirSourceFailure failure = {0};
    XrLirTestPlan *plan = NULL;
    XrLirSourceStatus compiled = xr_lir_compile_test_plan(&request, &plan, &failure);
    if (compiled != XR_LIR_SOURCE_OK)
        fprintf(stderr, "%s %s\n", failure.source.message, failure.lower.diagnostic.message);
    CHECK(compiled == XR_LIR_SOURCE_OK && xr_lir_test_plan_role_count(plan) == 3);
    XrLirTestPlanRole timed, ordinary, suspending;
    CHECK(xr_lir_test_plan_role_at(plan, 0, &timed) == XR_LIR_OK && timed.synchronous);
    CHECK(xr_lir_test_plan_role_at(plan, 1, &ordinary) == XR_LIR_OK && ordinary.synchronous);
    CHECK(xr_lir_test_plan_role_at(plan, 2, &suspending) == XR_LIR_OK && !suspending.synchronous);
    XrLirFunction actions[] = {timed.function, ordinary.function};
    XrRbcTestSession *session = NULL;
    XrRbcCompileDiagnostic diagnostic;
    CHECK(xr_rbc_test_session_compile_with_deadline(plan, 2, &suspending.function, 1, 50, &session, &diagnostic) ==
        XR_RBC_COMPILE_INVALID && !session);
    CHECK(xr_rbc_test_session_compile_with_deadline(plan, 0, actions + 1, 1, 50, &session, &diagnostic) ==
        XR_RBC_COMPILE_INVALID && !session);
    CHECK(xr_rbc_test_session_compile_with_deadline(plan, 1, actions, 2, 50, &session, &diagnostic) ==
        XR_RBC_COMPILE_UNSUPPORTED && !session);
    XrRbcCompileStatus admitted = xr_rbc_test_session_compile_with_deadline(plan, 0, actions, 2, 50, &session, &diagnostic);
    if (admitted != XR_RBC_COMPILE_OK) fprintf(stderr, "%s\n", diagnostic.message);
    CHECK(admitted == XR_RBC_COMPILE_OK);
    xr_lir_test_plan_free(plan);
    xr_lir_source_failure_free(&failure);
    xr_compile_resources_release(resources);

    unsigned output_calls = 0;
    xrt_stdout_set_guard(count_output, &output_calls);
    XrRbcOutcome *outcome = NULL;
    XrRbcTestActionStage stage;
    CHECK(xr_rbc_test_session_run_detailed(session, 0, &outcome, &stage) == XR_RBC_TEST_TIMEOUT);
    CHECK(stage == XR_RBC_TEST_ACTION_INVOKE && output_calls == 1);
    const XrtSourceLocation *at = xr_rbc_outcome_test_timeout_location(outcome);
    CHECK(at && at->line == 11 && at->column == 9);
    CHECK(xr_rbc_outcome_free(&outcome));
    CHECK(xr_rbc_test_session_run(session, 1, &outcome) == XR_RBC_OK && output_calls == 2);
    CHECK(xr_rbc_outcome_free(&outcome));
    xrt_stdout_set_guard(NULL, NULL);
    CHECK(xr_rbc_test_session_free(&session) == XR_OS_IO_OK && !session);
    return 0;
}
