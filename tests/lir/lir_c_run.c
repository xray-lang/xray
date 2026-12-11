/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_c_run.c - Source-backed C emission for independent host compiler tests
 *
 * KEY CONCEPT:
 *   Destroy frontend inputs before C emission and LIR before writing the
 *   owned output. The host test runner compiles and executes that output.
 */
#include "lir/xlir_c.h"
#include "lir/xlir_source.h"
#include "lir/xlir_test_plan.h"
#include "test_role_session_selection.h"
#include <stdio.h>
#include <string.h>

/* Fixtures name a unique function in their already closed program. Module
 * selection for a build producer must instead use Checked authority. */
static XrLirFunction fixture_export(const XrLirModule *module, const char *name) {
    XrLirFunction selected = {0};
    size_t length = strlen(name);
    for (uint32_t i = 0; i < xr_lir_function_count(module); ++i) {
        XrLirFunction function = {0};
        XrLirFunctionView view = {0};
        if (xr_lir_function_at(module, i, &function) != XR_LIR_OK ||
            xr_lir_function_view(module, function, &view) != XR_LIR_OK)
            return (XrLirFunction){0};
        const char *separator = memchr(view.name, '_', view.name_length);
        if (!separator || view.name_length - (size_t)(separator + 1 - view.name) != length ||
            memcmp(separator + 1, name, length))
            continue;
        if (selected.id) return (XrLirFunction){0};
        selected = function;
    }
    return selected;
}

int main(int argc, char **argv) {
    bool optimize = false, test_plan = false, hosted = false, valid = argc >= 3 && argc <= 8;
    const char *stdlib = NULL, *test_name = NULL, *session_name = NULL, *export_name = NULL, *hosted_root = NULL;
    for (int i = 3; i < argc; ++i) {
        if (!strcmp(argv[i], "--optimize") && !optimize) optimize = true;
        else if (!strcmp(argv[i], "--stdlib") && !stdlib && i + 1 < argc) stdlib = argv[++i];
        else if (!strcmp(argv[i], "--test") && !test_name && i + 1 < argc) test_name = argv[++i];
        else if (!strcmp(argv[i], "--test-plan") && !test_plan) test_plan = true;
        else if (!strcmp(argv[i], "--hosted") && !hosted) hosted = true;
        else if (!strcmp(argv[i], "--hosted-root") && !hosted && i + 1 < argc) {
            hosted = true;
            hosted_root = argv[++i];
        }
        else if (!strcmp(argv[i], "--test-session") && !session_name && i + 1 < argc)
            session_name = argv[++i];
        else if (!strcmp(argv[i], "--scalar-export") && !export_name && i + 1 < argc)
            export_name = argv[++i];
        else valid = false;
    }
    if (!valid || (test_plan && test_name) || (session_name && (test_plan || test_name)) ||
        (export_name && (session_name || test_plan || test_name)) ||
        (hosted && (export_name || session_name || test_plan || test_name))) {
        fputs("usage: lir_c_run <absolute-source.xr> <output.c> [--optimize] "
              "[--stdlib <directory>] [--test NAME | --test-plan | --test-session NAME | "
              "--scalar-export <fixture-function> | --hosted | --hosted-root <fixture-function>]\n", stderr);
        return 2;
    }
    int result = 1;
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    XrLirLowered lowered = {0};
    XrLirTestPlan *plan = NULL;
    XrLirFunction *actions = NULL;
    uint32_t action_count = 0;
    XrLirSourceFailure failure = {0};
    XrLirCOutput output = {0};
    if (xr_compile_resources_new(&limits, &resources) != XR_COMPILE_RESOURCE_OK) {
        fputs("cannot prepare source compilation\n", stderr);
        return 1;
    }
    /* A standalone program owns the process; a hosted one leaves its host
     * running, and a test runs inside the runner's boundary. */
    XrLirSourceRequest input = {resources, argv[1], stdlib, optimize, NULL, NULL, XR_XIR_HOST_TARGET, false,
        !hosted && !test_name && !test_plan && !session_name && !export_name};
    XrLirSourceStatus status;
    if (test_plan || session_name)
        status = xr_lir_compile_test_plan(&input, &plan, &failure);
    else if (test_name)
        status = xr_lir_compile_test_source(&input, test_name, &lowered, &failure);
    else
        status = xr_lir_compile_source(&input, &lowered, &failure);
    if (status == XR_LIR_SOURCE_OK && session_name &&
        !select_session_actions(plan, session_name, &actions, &action_count))
        status = XR_LIR_SOURCE_TEST_SELECTION_FAILED;
    if (status == XR_LIR_SOURCE_CHECK_FAILED) {
        fprintf(stderr, "source %d:%d: %s\n", failure.source.line,
            failure.source.column, failure.source.message);
    } else if (status == XR_LIR_SOURCE_TEST_SELECTION_FAILED) {
        fputs("no matching root-module @test declaration\n", stderr);
    } else if (status == XR_LIR_SOURCE_SPECIALIZATION_FAILED) {
        fputs("source specialization failed\n", stderr);
    } else if (status == XR_LIR_SOURCE_LOWER_FAILED) {
        fprintf(stderr, "lowering: %s\n", failure.lower.diagnostic.message);
    } else if (status != XR_LIR_SOURCE_OK) {
        fputs("cannot prepare source compilation\n", stderr);
    } else {
        XrLirFunction entry = plan ? xr_lir_test_plan_initializer(plan) : lowered.entry;
        XrLirCRequest request = {entry.module, entry, resources, argv[1], NULL};
        XrLirCDiagnostic diagnostic = {0};
        XrLirCStatus emission;
        if (export_name) {
            request.entry = fixture_export(lowered.module, export_name);
            emission = xr_lir_emit_c_scalar_export(&request, "xray_stdlib_test_export", &output, &diagnostic);
        } else if (session_name)
            emission = xr_lir_emit_c_test_session(&request, actions, action_count, &output, &diagnostic);
        else if (test_name || test_plan)
            emission = xr_lir_emit_c_standalone(&request, &output, &diagnostic);
        else if (hosted) {
            if (hosted_root) request.entry = fixture_export(lowered.module, hosted_root);
            emission = xr_lir_emit_c_hosted(&request, &output, &diagnostic);
        } else
            emission = xr_lir_emit_c(&request, &output, &diagnostic);
        if (emission != XR_LIR_C_OK) {
            fprintf(stderr, "C emission: %s\n", diagnostic.message);
        } else {
            xr_lir_lowered_free(&lowered);
            xr_lir_test_plan_free(plan);
            plan = NULL;
            FILE *file = fopen(argv[2], "wb");
            if (!file) {
                fputs("cannot open C output\n", stderr);
            } else {
                bool written = fwrite(output.bytes, 1, output.length, file) == output.length;
                bool closed = fclose(file) == 0;
                if (written && closed) result = 0;
                else fputs("cannot write C output\n", stderr);
            }
        }
    }
    xr_lir_c_output_free(&output);
    free(actions);
    xr_lir_lowered_free(&lowered);
    xr_lir_test_plan_free(plan);
    xr_lir_source_failure_free(&failure);
    xr_compile_resources_release(resources);
    return result;
}
