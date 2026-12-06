/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_test_deadline.c - Guarded test action deadline in both execution backends
 */
#include "runtime/native/xnative_execution.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

static void count_output(void *context, bool acquire) {
    if (acquire) ++*(unsigned *)context;
}

static void record_timeout(const XrtSourceLocation *at) {
    CHECK(at && at->line == 11 && at->column == 9);
    fputs("timeout ", stderr);
    CHECK(fwrite(at->path, 1, at->path_length, stderr) == at->path_length);
    fprintf(stderr, ":%" PRIu32 ":%" PRIu32 "-%" PRIu32 ":%" PRIu32 "\n",
        at->line, at->column, at->end_line, at->end_column);
}

#ifdef XR_TEST_DEADLINE_NATIVE

extern XrtManagedStatus xrl_create_timed_test_session(XrtTestSession **);

int main(void) {
    XrtTestSession *session = NULL;
    CHECK(xrl_create_timed_test_session(&session) == XRT_MANAGED_OK);
    unsigned output_calls = 0;
    xrt_stdout_set_guard(count_output, &output_calls);
    XrtExecutionFailure failure = {0};
    CHECK(xrt_test_session_run_native(session, 0, &failure) == XRT_EXECUTION_FAILURE);
    CHECK(failure.kind == XRT_FAILURE_TEST_TIMEOUT && output_calls == 1);
    record_timeout(xrt_locations_get(xrt_test_session_locations(session), failure.detail.test_timeout_source));
    xrt_execution_failure_drop(&failure);
    CHECK(xrt_test_session_run_native(session, 1, &failure) == XRT_EXECUTION_COMPLETED && output_calls == 2);
    xrt_stdout_set_guard(NULL, NULL);
    CHECK(xrt_test_session_free(&session) == XR_OS_IO_OK && !session);
    return 0;
}

#else

#include "lir/xlir_c.h"
#include "vm/register/xrbc_lir.h"

int main(int argc, char **argv) {
    CHECK(argc == 4);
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

    XrLirFunction initializer = xr_lir_test_plan_initializer(plan);
    XrLirCRequest emit = {initializer.module, initializer, resources, argv[1], NULL};
    XrLirCOutput code = {0};
    XrLirCDiagnostic c_diagnostic;
    CHECK(xr_lir_emit_c_test_session_with_deadline(&emit, plan, 2, &suspending.function, 1, 50, &code,
        &c_diagnostic) == XR_LIR_C_BAD_ARGUMENT && !code.bytes);
    CHECK(xr_lir_emit_c_test_session_with_deadline(&emit, plan, 0, actions + 1, 1, 50, &code,
        &c_diagnostic) == XR_LIR_C_BAD_ARGUMENT && !code.bytes);
    CHECK(xr_lir_emit_c_test_session_with_deadline(&emit, plan, 1, actions, 2, 50, &code,
        &c_diagnostic) == XR_LIR_C_UNSUPPORTED && !code.bytes);
    XrLirFunction scheduled[] = {timed.function, suspending.function};
    CHECK(xr_lir_emit_c_test_session_with_deadline(&emit, plan, 0, scheduled, 2, 50, &code,
        &c_diagnostic) == XR_LIR_C_UNSUPPORTED && !code.bytes);
    XrLirCStatus emitted = xr_lir_emit_c_test_session_with_deadline(&emit, plan, 0, actions, 2, 50, &code, &c_diagnostic);
    if (emitted != XR_LIR_C_OK) fprintf(stderr, "%s\n", c_diagnostic.message);
    CHECK(emitted == XR_LIR_C_OK && code.length);
    FILE *file = fopen(argv[3], "wbx");
    CHECK(file && fwrite(code.bytes, 1, code.length, file) == code.length && fclose(file) == 0);
    xr_lir_c_output_free(&code);
    xr_lir_test_plan_free(plan);
    xr_lir_source_failure_free(&failure);
    xr_compile_resources_release(resources);

    unsigned output_calls = 0;
    xrt_stdout_set_guard(count_output, &output_calls);
    XrRbcOutcome *outcome = NULL;
    XrRbcTestActionStage stage;
    CHECK(xr_rbc_test_session_run_detailed(session, 0, &outcome, &stage) == XR_RBC_TEST_TIMEOUT);
    CHECK(stage == XR_RBC_TEST_ACTION_INVOKE && output_calls == 1);
    record_timeout(xr_rbc_outcome_test_timeout_location(outcome));
    CHECK(xr_rbc_outcome_free(&outcome));
    CHECK(xr_rbc_test_session_run(session, 1, &outcome) == XR_RBC_OK && output_calls == 2);
    CHECK(xr_rbc_outcome_free(&outcome));
    xrt_stdout_set_guard(NULL, NULL);
    CHECK(xr_rbc_test_session_free(&session) == XR_OS_IO_OK && !session);
    return 0;
}
#endif
