/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_vm_run.c - Source-backed register-bytecode test driver
 *
 * KEY CONCEPT:
 *   Execute only the entry returned by lowering, after all borrowed compiler
 *   inputs have been retired. Unsupported closures never select an executor.
 */
#include "lir/xlir_source.h"
#include "lir/xlir_test_plan.h"
#include "../lir/test_role_session_selection.h"
#include "../lir/lir_host_loop_fixture.h"
#include "vm/register/xrbc_lir.h"
#include "lir_vm_result_report.h"
#ifdef _WIN32
#include "../unit/test_win_compat.h"
#endif
#include <stdio.h>
#include <string.h>

static void compile_file(const char *path, bool optimize, const char *stdlib,
    const char *session_name,
    XrRbcProgram **program, XrRbcTestSession **session, uint32_t *action_count) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    XrLirLowered lowered = {0};
    XrLirTestPlan *plan = NULL;
    XrLirSourceFailure failure = {0};
    XrLirFunction *actions = NULL;
    if (xr_compile_resources_new(&limits, &resources) != XR_COMPILE_RESOURCE_OK) {
        fprintf(stderr, "lir_vm_run: cannot prepare source input: %s\n", path);
        return;
    }
    XrLirSourceRequest request = {resources, path, stdlib, optimize, NULL, NULL, XR_XIR_HOST_TARGET, false, XR_OVERFLOW_CHECKS_OFF};
    XrLirSourceStatus status;
    if (session_name)
        status = xr_lir_compile_test_plan_selected(&request, (XrLirTestSelection){.substring=session_name},
            &plan, &failure);
    else
        status = xr_lir_compile_project_source(&request, NULL, NULL, NULL, &lowered, &failure);
    if (status == XR_LIR_SOURCE_OK && session_name &&
        !select_session_actions(plan, session_name, &actions, action_count))
        status = XR_LIR_SOURCE_TEST_SELECTION_FAILED;
    if (status == XR_LIR_SOURCE_CHECK_FAILED) {
        fprintf(stderr, "lir_vm_run: source %s:%d:%d: %s\n",
            failure.source_failure.path ? failure.source_failure.path : path,
            failure.source.line, failure.source.column, failure.source.message);
    } else if (status == XR_LIR_SOURCE_TEST_SELECTION_FAILED) {
        fputs("no matching root-module @test declaration\n", stderr);
    } else if (status == XR_LIR_SOURCE_SPECIALIZATION_FAILED) {
        fprintf(stderr, "lir_vm_run: specialization failed (%u)\n",
            (unsigned)failure.specialization_status);
    } else if (status == XR_LIR_SOURCE_LOWER_FAILED) {
        fprintf(stderr, "lir_vm_run: lower %s:%u:%u: %s [function=%u block=%u instruction=%u]\n",
            failure.lower.owned_path ? failure.lower.owned_path : path,
            failure.lower.diagnostic.source.line, failure.lower.diagnostic.source.column,
            failure.lower.diagnostic.message, failure.lower.diagnostic.function,
            failure.lower.diagnostic.block, failure.lower.diagnostic.instruction);
    } else if (status != XR_LIR_SOURCE_OK) {
        fprintf(stderr, "lir_vm_run: cannot prepare source input: %s\n", path);
    } else {
        XrRbcCompileDiagnostic diagnostic = {0};
        XrLirFunction entry = plan ? xr_lir_test_plan_initializer(plan) : lowered.entry;
        XrRbcCompileStatus compiled;
        if (session_name)
            compiled = xr_rbc_test_session_compile_plan(plan, actions, *action_count, session, &diagnostic);
        else
            compiled = xr_rbc_compile(entry.module, entry, program, &diagnostic);
        if (compiled != XR_RBC_COMPILE_OK) {
            fprintf(stderr, "lir_vm_run: bytecode %s:%u:%u: %s\n",
                diagnostic.path[0] ? diagnostic.path : path,
                diagnostic.line, diagnostic.column, diagnostic.message);
        }
    }
    xr_lir_source_failure_free(&failure);
    xr_lir_lowered_free(&lowered);
    xr_lir_test_plan_free(plan);
    free(actions);
    xr_compile_resources_release(resources);
}

static bool report_test_failure(const XrRbcOutcome *outcome) {
    const XrtErrorSnapshot *error = xr_rbc_outcome_uncaught_error(outcome);
    if (error) {
        if (!xrt_uncaught_error_report(error))
            fputs("cannot render uncaught typed error\n", stderr);
        return true;
    }
    return false;
}

static XrRbcStatus run_action(XrRbcTestSession *session, uint32_t index, XrRbcOutcome **outcome) {
    XrRbcTestActionStage stage;
    return xr_rbc_test_session_run(session, index, NULL, outcome, &stage);
}

static int run_test_session(XrRbcTestSession *session, uint32_t action_count, bool retry_first) {
    XrRbcOutcome *first = NULL;
    XrRbcStatus first_status = run_action(session, action_count, &first);
    bool valid = first_status == XR_RBC_INVALID && !first;
    bool failed = false;
    for (uint32_t i = 0; valid && i < action_count; ++i) {
        XrRbcOutcome *outcome = NULL;
        XrRbcStatus status = run_action(session, i, &outcome);
        if (status == XR_RBC_INVALID) valid = failed && !outcome;
        else if (status != XR_RBC_OK && !failed) {
            first = outcome;
            outcome = NULL;
            first_status = status;
            failed = true;
        }
        xr_rbc_outcome_free(&outcome);
    }
    if (valid && retry_first) {
        XrRbcOutcome *discarded = NULL;
        valid = failed && run_action(session, 0, &discarded) == XR_RBC_INVALID && !discarded;
        xr_rbc_outcome_free(&discarded);
    }
    if (xr_rbc_test_session_free(&session) != XR_OS_IO_OK) valid = false;
    int result = valid ? 0 : 2;
    if (valid && failed)
        result = report_test_failure(first) ? 1 : lir_vm_result_report(first, first_status);
    xr_rbc_outcome_free(&first);
    return result;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    xr_test_suppress_dialogs();
#endif
    bool twice = false, optimize = false, retry_first = false;
    bool hosted = false;
    bool valid = argc >= 2 && argc <= 8;
    const char *stdlib = NULL, *session_name = NULL, *roams = NULL;
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "--twice") && !twice) twice = true;
        else if (!strcmp(argv[i], "--root-roams") && !roams && i + 1 < argc &&
            (!strcmp(argv[i + 1], "0") || !strcmp(argv[i + 1], "1"))) roams = argv[++i];
        else if (!strcmp(argv[i], "--optimize") && !optimize) optimize = true;
        else if (!strcmp(argv[i], "--stdlib") && !stdlib && i + 1 < argc) stdlib = argv[++i];
        else if (!strcmp(argv[i], "--hosted") && !hosted) hosted = true;
        else if (!strcmp(argv[i], "--test-session") && !session_name && i + 1 < argc)
            session_name = argv[++i];
        else if (!strcmp(argv[i], "--retry-first") && !retry_first) retry_first = true;
        else valid = false;
    }
    if (!valid ||
        (roams && (twice || hosted || session_name)) || (session_name && twice) ||
        (hosted && (session_name || twice)) ||
        (retry_first && !session_name)) {
        fputs("usage: lir_vm_run <source.xr> [--twice] [--optimize] [--stdlib <directory>] "
            "[--root-roams 0|1 | --hosted | --test-session NAME [--retry-first]]\n", stderr);
        return 2;
    }
    XrRbcProgram *program = NULL;
    XrRbcTestSession *session = NULL;
    uint32_t action_count = 0;
    compile_file(argv[1], optimize, stdlib, session_name, &program, &session, &action_count);
    if (session) return run_test_session(session, action_count, retry_first);
    if (!program) return 1;
    if (roams) {
        /* Compile only: whether the program's root may leave the entry thread. */
        const bool actual = !xr_rbc_program_view(program)->functions[0].main_only;
        xr_rbc_program_destroy(program);
        if (actual == (roams[0] == '1')) return 0;
        fprintf(stderr, "root roams: %d, expected %s\n", actual, roams);
        return 1;
    }
    int result = 0;
    for (unsigned i = 0; i < (twice ? 2u : 1u) && !result; ++i) {
        XrRbcExecution *execution = NULL;
        XrRbcStatus status = xr_rbc_program_prepare(program, NULL, 0, &execution);
        XrRbcOutcome *outcome = NULL;
        LirHostLoopFixture host = {0};
        if (status == XR_RBC_OK && hosted) {
            const XrtHostLoop loop = host_loop_fixture(&host);
            outcome = xr_rbc_execution_run_hosted(execution, &loop, host_loop_run, &host);
            host_loop_destroy(&host);
        } else if (status == XR_RBC_OK) {
            outcome = xr_rbc_execution_run(execution);
        }
        if (status == XR_RBC_OK) status = xr_rbc_outcome_status(outcome);
        XrOsIoStatus retired = xr_rbc_execution_free(&execution);
        if (i + 1 == (twice ? 2u : 1u)) {
            xr_rbc_program_destroy(program);
            program = NULL;
        }
        result = hosted && report_test_failure(outcome) ? 1 :
            lir_vm_result_report(outcome, status);
        xr_rbc_outcome_free(&outcome);
        if (hosted && retired != XR_OS_IO_OK) {
            fputs("hosted execution did not retire\n", stderr);
            result = 2;
        }
    }
    xr_rbc_program_destroy(program);
    return result;
}
