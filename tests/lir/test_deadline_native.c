/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_deadline_native.c - Client that runs a test with a deadline, in the image of test_lir_test_deadline.py
 */
#include "test_deadline_output.h"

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

