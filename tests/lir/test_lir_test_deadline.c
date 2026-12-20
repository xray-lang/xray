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
#include "os/os_time.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef struct OutputProbe {
    unsigned calls;
    bool delay_first;
} OutputProbe;

static void count_output(void *context, bool acquire) {
    OutputProbe *probe = context;
    if (!acquire || ++probe->calls != 1 || !probe->delay_first) return;
    /* Let the budget expire on a real host monotonic clock before the
     * acyclic body reaches its return and unwinds its registered cleanup. */
    uint64_t start = xr_time_monotonic_ns(), now = start;
    CHECK(start != 0);
    while (now - start < UINT64_C(100000000)) {
        xr_time_sleep_ms(100);
        now = xr_time_monotonic_ns();
        CHECK(now >= start);
    }
}

static void record_timeout(const XrtSourceLocation *at) {
    CHECK(at && at->line && at->column);
    fputs("timeout ", stderr);
    CHECK(fwrite(at->path, 1, at->path_length, stderr) == at->path_length);
    fprintf(stderr, ":%" PRIu32 ":%" PRIu32 "-%" PRIu32 ":%" PRIu32 "\n",
        at->line, at->column, at->end_line, at->end_column);
}

#ifdef XR_TEST_DEADLINE_NATIVE

extern const XrtNativeTestFile xrl_test_file;

int main(int argc, char **argv) {
    bool acyclic = argc == 2 && !strcmp(argv[1], "acyclic");
    unsigned before_next = acyclic ? 2u : 1u;
    XrtTestSession *session = NULL;
    CHECK(xrt_test_session_create_native(&xrl_test_file, &session) == XRT_MANAGED_OK);
    OutputProbe output = {.delay_first=acyclic};
    xrt_stdout_set_guard(count_output, &output);
    XrtExecutionFailure failure = {0};
    XrtExecutionStatus actual = xrt_test_session_run_native(session, 0, &failure);
    if (argc == 2 && !strcmp(argv[1], "frozen")) {
        CHECK(actual == XRT_EXECUTION_COMPLETED && output.calls == 0);
    } else if (argc == 2 && !strcmp(argv[1], "expectation")) {
        CHECK(actual == XRT_EXECUTION_FAILURE && failure.kind == XRT_FAILURE_UNCAUGHT_ERROR && !output.calls);
        CHECK(xrt_uncaught_error_report(failure.detail.error));
        xrt_execution_failure_drop(&failure);
        CHECK(xrt_test_session_run_native(session, 1, &failure) == XRT_EXECUTION_COMPLETED && output.calls == 1);
    } else {
        CHECK(actual == XRT_EXECUTION_FAILURE && failure.kind == XRT_FAILURE_TEST_TIMEOUT && output.calls == before_next);
        record_timeout(xrt_locations_get(xrt_test_session_locations(session), failure.detail.test_timeout_source));
        xrt_execution_failure_drop(&failure);
        CHECK(xrt_test_session_run_native(session, 1, &failure) == XRT_EXECUTION_COMPLETED && output.calls == before_next + 1);
    }
    xrt_stdout_set_guard(NULL, NULL);
    CHECK(xrt_test_session_free(&session) == XR_OS_IO_OK && !session);
    return 0;
}

#else

#include "lir/xlir_c.h"
#include "vm/register/xrbc_lir.h"
#ifdef _WIN32
#include "../unit/test_win_compat.h"
#endif

int main(int argc, char **argv) {
#ifdef _WIN32
    xr_test_suppress_dialogs();
#endif
    CHECK(argc == 4 || argc == 5);
    const char *mode = argc == 5 ? argv[4] : "explicit";
    bool frozen = !strcmp(mode, "frozen"), acyclic = !strcmp(mode, "acyclic");
    unsigned before_next = acyclic ? 2u : 1u;
    bool cross_frame = !strcmp(mode, "cross-frame"), suspending_root = !strcmp(mode, "suspending");
    bool expectation = !strcmp(mode, "expectation"), declared = !strcmp(mode, "declared");
    bool timer = !strcmp(mode, "timer");
    bool automatic = frozen || acyclic || cross_frame || suspending_root || expectation || declared || timer ||
        !strcmp(mode, "automatic");
    uint32_t role = frozen ? 6 : 0;
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    XrLirSourceRequest request = {.resources=resources, .entry_path=argv[1], .stdlib_path=argv[2],
        .target=XR_XIR_HOST_TARGET, .optimize=true};
    XrLirSourceFailure failure = {0};
    XrLirTestPlan *plan = NULL;
    XrLirSourceStatus compiled = automatic ? xr_lir_compile_test_plan_selected(&request,
        (XrLirTestSelection){.substring=frozen ? "test_with_timeout" : NULL}, &plan, &failure) :
        xr_lir_compile_test_plan(&request, &plan, &failure);
    if (suspending_root || declared) {
        CHECK(compiled == XR_LIR_SOURCE_LOWER_FAILED && !plan &&
            strstr(failure.lower.diagnostic.message, "test deadline requires a synchronous action throwing only TestFailure"));
        xr_lir_source_failure_free(&failure);
        xr_compile_resources_release(resources);
        return 0;
    }
    if (compiled != XR_LIR_SOURCE_OK)
        fprintf(stderr, "%s %s\n", failure.source.message, failure.lower.diagnostic.message);
    CHECK(compiled == XR_LIR_SOURCE_OK);
    XrLirTestPlanRole timed, ordinary, suspending;
    CHECK(xr_lir_test_plan_role_at(plan, role, &timed) == XR_LIR_OK && timed.synchronous == !timer);
    if (!frozen) CHECK(xr_lir_test_plan_role_at(plan, 1, &ordinary) == XR_LIR_OK && ordinary.synchronous);
    XrLirFunction actions[] = {timed.function, frozen ? (XrLirFunction){0} : ordinary.function};
    uint32_t count = frozen ? 1 : 2;
    uint32_t milliseconds = automatic ? timed.timeout_milliseconds : 50;
    XrRbcTestSession *session = NULL;
    XrRbcCompileDiagnostic diagnostic;
    if (!automatic) {
        CHECK(xr_lir_test_plan_role_at(plan, 2, &suspending) == XR_LIR_OK && !suspending.synchronous);
        CHECK(xr_rbc_test_session_compile_with_deadline(plan, 2, &suspending.function, 1, 50, &session, &diagnostic) ==
            XR_RBC_COMPILE_INVALID && !session);
        CHECK(xr_rbc_test_session_compile_with_deadline(plan, 0, actions + 1, 1, 50, &session, &diagnostic) ==
            XR_RBC_COMPILE_INVALID && !session);
        CHECK(xr_rbc_test_session_compile_with_deadline(plan, 1, actions, 2, 50, &session, &diagnostic) ==
            XR_RBC_COMPILE_UNSUPPORTED && !session);
    }
    XrLirFunction initializer = xr_lir_test_plan_initializer(plan);
    if (automatic) {
        CHECK(xr_rbc_test_session_compile(initializer.module, initializer, actions, count, &session, &diagnostic) ==
            XR_RBC_COMPILE_UNSUPPORTED && !session);
        CHECK(diagnostic.status == XR_RBC_COMPILE_UNSUPPORTED && strstr(diagnostic.message, "selected deadline"));
        CHECK(xr_rbc_test_session_compile_with_deadline(plan, role, actions, count, milliseconds - 1, &session,
            &diagnostic) == XR_RBC_COMPILE_INVALID && !session);
    }
    XrRbcCompileStatus admitted = xr_rbc_test_session_compile_with_deadline(plan, role, actions, count, milliseconds,
        &session, &diagnostic);
    XrLirCRequest emit = {initializer.module, initializer, resources, argv[1], NULL};
    XrLirCOutput code = {0};
    XrLirCDiagnostic c_diagnostic;
    if (cross_frame) {
        CHECK(admitted == XR_RBC_COMPILE_UNSUPPORTED && !session &&
            strstr(diagnostic.message, "deadline requires a guarded test-only root"));
        CHECK(xr_lir_emit_c_test_session_with_deadline(&emit, plan, role, actions, count, milliseconds, &code,
            &c_diagnostic) == XR_LIR_C_UNSUPPORTED && !code.bytes &&
            strstr(c_diagnostic.message, "deadline requires a guarded test-only root"));
        xr_lir_test_plan_free(plan);
        xr_lir_source_failure_free(&failure);
        xr_compile_resources_release(resources);
        return 0;
    }
    if (admitted != XR_RBC_COMPILE_OK) fprintf(stderr, "%s\n", diagnostic.message);
    CHECK(admitted == XR_RBC_COMPILE_OK);
    if (!automatic) {
        CHECK(xr_lir_emit_c_test_session_with_deadline(&emit, plan, 2, &suspending.function, 1, 50, &code,
            &c_diagnostic) == XR_LIR_C_BAD_ARGUMENT && !code.bytes);
        CHECK(xr_lir_emit_c_test_session_with_deadline(&emit, plan, 0, actions + 1, 1, 50, &code,
            &c_diagnostic) == XR_LIR_C_BAD_ARGUMENT && !code.bytes);
        CHECK(xr_lir_emit_c_test_session_with_deadline(&emit, plan, 1, actions, 2, 50, &code,
            &c_diagnostic) == XR_LIR_C_UNSUPPORTED && !code.bytes);
        XrLirFunction scheduled[] = {timed.function, suspending.function};
        CHECK(xr_lir_emit_c_test_session_with_deadline(&emit, plan, 0, scheduled, 2, 50, &code,
            &c_diagnostic) == XR_LIR_C_UNSUPPORTED && !code.bytes);
    } else {
        CHECK(xr_lir_emit_c_test_session(&emit, actions, count, &code, &c_diagnostic) == XR_LIR_C_UNSUPPORTED && !code.bytes);
        CHECK(xr_lir_emit_c_test_session_with_deadline(&emit, plan, role, actions, count, milliseconds - 1, &code,
            &c_diagnostic) == XR_LIR_C_BAD_ARGUMENT && !code.bytes);
    }
    XrLirCStatus emitted = xr_lir_emit_c_test_session_with_deadline(&emit, plan, role, actions, count, milliseconds,
        &code, &c_diagnostic);
    if (emitted != XR_LIR_C_OK) fprintf(stderr, "%s\n", c_diagnostic.message);
    CHECK(emitted == XR_LIR_C_OK && code.length);
    FILE *file = fopen(argv[3], "wbx");
    CHECK(file && fwrite(code.bytes, 1, code.length, file) == code.length && fclose(file) == 0);
    xr_lir_c_output_free(&code);
    xr_lir_test_plan_free(plan);
    xr_lir_source_failure_free(&failure);
    xr_compile_resources_release(resources);

    OutputProbe output = {.delay_first=acyclic};
    xrt_stdout_set_guard(count_output, &output);
    XrRbcOutcome *outcome = NULL;
    XrRbcTestActionStage stage;
    XrRbcStatus actual = xr_rbc_test_session_run_detailed(session, 0, NULL, &outcome, &stage);
    CHECK(stage == XR_RBC_TEST_ACTION_INVOKE);
    if (frozen) {
        CHECK(actual == XR_RBC_OK && output.calls == 0);
    } else if (expectation) {
        CHECK(actual == XR_RBC_UNCAUGHT_ERROR && !output.calls && !xr_rbc_outcome_test_timeout_location(outcome));
        CHECK(xrt_uncaught_error_report(xr_rbc_outcome_uncaught_error(outcome)));
        CHECK(xr_rbc_outcome_free(&outcome));
        CHECK(xr_rbc_test_session_run(session, 1, &outcome) == XR_RBC_OK && output.calls == 1);
    } else {
        CHECK(actual == XR_RBC_TEST_TIMEOUT && output.calls == before_next);
        record_timeout(xr_rbc_outcome_test_timeout_location(outcome));
        CHECK(xr_rbc_outcome_free(&outcome));
        CHECK(xr_rbc_test_session_run(session, 1, &outcome) == XR_RBC_OK && output.calls == before_next + 1);
    }
    CHECK(xr_rbc_outcome_free(&outcome));
    xrt_stdout_set_guard(NULL, NULL);
    CHECK(xr_rbc_test_session_free(&session) == XR_OS_IO_OK && !session);
    return 0;
}
#endif
