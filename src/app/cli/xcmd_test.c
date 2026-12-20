/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcmd_test.c - Run each entry module's selected tests in its own process
 *
 * KEY CONCEPT:
 *   A panic ends its process, so every test file runs in a child of this
 *   executable and a test annotated with an expected panic runs in a child of
 *   that one. A file's child owns compilation, hooks and diagnostics; its
 *   supervisor owns file order, the summary and the report.
 */
#include "xcli.h"
#include "xcli_fs.h"
#include "xcli_lir.h"
#include "app/toolchain/xtc_process.h"
#include "base/xfileio.h"
#include "base/xio_policy.h"
#include "base/xmalloc.h"
#include "os/os_fs.h"
#include "os/os_native_output.h"
#include "os/os_pipe.h"
#include "os/os_proc.h"
#include "os/os_process_exit.h"
#include "os/os_random.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "shared/xr_error_core.h"
#include "shared/xr_utf8_core.h"
#include "shared/xr_value_format_core.h"
#include "vm/register/xrbc_lir.h"
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#if XR_OS_WINDOWS
#include <io.h>
#else
#include <unistd.h>
#endif

#include "xcmd_test_report.inc.c"

typedef struct TestOptions {
    const char *filter;
    const char *child;
    FILE *panic_receipt;
    bool quiet, verbose, fail_fast;
} TestOptions;

typedef struct TestResults {
    uint64_t passed, failed, skipped, executed, not_run;
} TestResults;

#include "xcmd_test_journal.inc.c"

#define TEST_OUTPUT_FAILED 74

/* A child writing to inherited stdout already handled its own diagnostic. */
static XR_NORET void test_output_failed(const XrtIoResult *failure) {
    if (failure && !failure->broken_pipe) xr_cli_error("test", "cannot write standard output");
    xr_proc_self_abort(TEST_OUTPUT_FAILED);
}

/* Forwarding a child's bytes completes its output. Flush preceding CRT output
 * before writing the captured bytes unchanged, as for an ordinary print. */
static void test_forward_stdout(const void *bytes, size_t length) {
    XrtIoResult result = xrt_io_flush_stdout();
    if (!result.failed) result = xrt_io_write(1, bytes, length);
    if (result.failed) test_output_failed(&result);
}

typedef struct TestRoleRange {
    uint32_t start, count;
} TestRoleRange;

typedef struct TestAction {
    XrLirTestPlanRole view;
    uint32_t session_index;
} TestAction;

typedef struct TestFile {
    const char *path;
    XrLirTestPlan *plan;
    XrRbcTestSession *session;
    TestAction *actions;
    TestRoleRange roles[XR_XIR_TEST_ROLE_AFTER_EACH + 1];
    TestReportFile report;
    TestJournal journal;
    bool initialization_failed;
} TestFile;

static const char *test_role_name(XrXirTestRole role) {
    switch (role) {
    case XR_XIR_TEST_ROLE_TEST: return "test";
    case XR_XIR_TEST_ROLE_SKIP: return "skip";
    case XR_XIR_TEST_ROLE_BEFORE_ALL: return "before_all";
    case XR_XIR_TEST_ROLE_AFTER_ALL: return "after_all";
    case XR_XIR_TEST_ROLE_BEFORE_EACH: return "before_each";
    case XR_XIR_TEST_ROLE_AFTER_EACH: return "after_each";
    default: return "none";
    }
}

static bool test_collect_roles(TestFile *file, const TestOptions *options, TestResults *results) {
    uint32_t count = xr_lir_test_plan_role_count(file->plan);
    uint32_t selected = 0, skipped = 0, hooks = 0;
    for (uint32_t i = 0; i < count; ++i) {
        XrLirTestPlanRole view;
        if (xr_lir_test_plan_role_at(file->plan, i, &view) != XR_LIR_OK ||
            view.role <= XR_XIR_TEST_ROLE_NONE || view.role > XR_XIR_TEST_ROLE_AFTER_EACH)
            return false;
        if (view.function.id) ++file->roles[view.role].count;
        bool is_test = view.role == XR_XIR_TEST_ROLE_TEST || view.role == XR_XIR_TEST_ROLE_SKIP;
        if (!is_test) ++hooks;
        else if (view.function.id) ++selected;
        else ++skipped;
        if (options->verbose && (view.role != XR_XIR_TEST_ROLE_TEST || view.function.id)) {
            fprintf(stderr, "  %-11s ", test_role_name(view.role));
            (void)fwrite(view.name, 1, view.name_length, stderr);
            fputc('\n', stderr);
        }
    }
    if (options->verbose)
        fprintf(stderr, "xray test: %s: %u test(s), %u skipped, %u hook(s)\n",
            file->path, selected, skipped, hooks);
    results->skipped += skipped;
    return true;
}

static bool test_prepare_session(TestFile *file, const TestOptions *options) {
    /* Group roots by role while preserving Checked order within each group. */
    uint32_t next[XR_XIR_TEST_ROLE_AFTER_EACH + 1] = {0};
    uint32_t actions = 0;
    for (size_t i = 0; i < sizeof(next) / sizeof(*next); ++i) {
        file->roles[i].start = next[i] = actions;
        actions += file->roles[i].count;
    }
    file->actions = xr_calloc(actions, sizeof(*file->actions));
    XrLirFunction *roots = xr_calloc(actions, sizeof(*roots));
    bool ready = false;
    if (!file->actions || !roots) {
        if (!options->quiet) fprintf(stderr, "xray test: %s: cannot allocate test roles\n", file->path);
        test_report_suite_error(&file->report, "cannot allocate test roles");
        goto done;
    }
    uint32_t count = xr_lir_test_plan_role_count(file->plan);
    for (uint32_t i = 0; i < count; ++i) {
        XrLirTestPlanRole view;
        if (xr_lir_test_plan_role_at(file->plan, i, &view) != XR_LIR_OK) goto invalid;
        if (!view.function.id) continue;
        if (xr_lir_test_plan_check_role(file->plan, i, view.function) != XR_LIR_OK) goto invalid;
        uint32_t action = next[view.role]++;
        file->actions[action] = (TestAction){view, UINT32_MAX};
    }
    /* Report order includes expected panics. Only their own children need
     * bytecode for those roots. Keep the VM indexes dense across the gaps. */
    size_t child_length = options->child ? strlen(options->child) : 0;
    uint32_t local = 0;
    bool has_test = false;
    for (uint32_t i = 0; i < actions; ++i) {
        TestAction *action = &file->actions[i];
        const XrLirTestPlanRole *view = &action->view;
        if (view->role == XR_XIR_TEST_ROLE_TEST) {
            if (options->child) {
                if (!view->panic_code || view->name_length != child_length ||
                    memcmp(view->name, options->child, child_length)) continue;
            } else if (view->panic_code) continue;
            has_test = true;
        }
        action->session_index = local;
        roots[local++] = view->function;
    }
    XrRbcCompileDiagnostic diagnostic = {0};
    ready = !has_test ||
        xr_rbc_test_session_compile_plan(file->plan, roots, local, &file->session, &diagnostic) == XR_RBC_COMPILE_OK;
    if (!ready) {
        const char *path = diagnostic.path[0] ? diagnostic.path : file->path;
        if (!options->quiet)
            fprintf(stderr, "%s:%u:%u: %s\n", path, diagnostic.line, diagnostic.column, diagnostic.message);
        if (file->report.owner) {
            ++file->report.errors;
            if (!test_report_format(&file->report.error, "%s:%u:%u: %s", path, diagnostic.line,
                    diagnostic.column, diagnostic.message)) file->report.owner->failed = true;
        }
    }
    goto done;
invalid:
    if (!options->quiet) fprintf(stderr, "xray test: %s: invalid test plan\n", file->path);
    test_report_suite_error(&file->report, "invalid test plan");
done:
    xr_free(roots);
    return ready;
}

static int test_diagnostic_sink(void *context, const void *bytes, size_t length) {
    (void)context;
    return !xrt_io_write(2, bytes, length).failed;
}

static void test_report_outcome(XrRbcStatus status, XrRbcOutcome *outcome) {
    const XrtLocationOwner *locations = NULL;
    const XrtErrorSnapshot *error = xr_rbc_outcome_uncaught_error(outcome);
    uint32_t source;
    XrXirValueStatus value;
    XrValueFormatSink sink = {NULL, test_diagnostic_sink};
    const XrtDeadlockReport *deadlock = xr_rbc_outcome_deadlock(outcome);
    if (status == XR_RBC_TEST_TIMEOUT) {
        (void)xrt_test_timeout_format(xr_rbc_outcome_test_timeout_location(outcome), &sink);
        return;
    }
    if (status == XR_RBC_CLEANUP_DOUBLE_FAILURE) {
        const XrtExecutionFailure *failure = xr_rbc_outcome_cleanup_failure(outcome, &locations);
        (void)xrt_execution_cleanup_failure_format(locations, failure, &sink);
        return;
    }
    if (error) {
        if (xrt_uncaught_error_format(error, &sink)) return;
    } else if (deadlock) {
        if (xrt_deadlock_format(deadlock, &sink)) return;
    } else if (xr_rbc_outcome_value_failure(outcome, &value, &source, &locations)) {
        const XrtSourceLocation *site = xrt_locations_get(locations, source);
        const XrtSourceLocation *close = xrt_locations_get(locations, xr_rbc_outcome_directory_close_source(outcome));
        xrt_value_failure_report_with_directory_close(value, site, close);
        return;
    }
    fprintf(stderr, "register VM execution failed (%u)\n", (unsigned)status);
}

static bool test_report_location(TestReportBytes *out, const XrtSourceLocation *site) {
    return test_report_write(out, site->path, site->path_length) &&
        test_report_format(out, ":%u:%u", site->line, site->column);
}

static bool test_report_action_message(TestReportBytes *out, XrRbcStatus status,
    XrRbcOutcome *outcome) {
    uint32_t source;
    const XrtLocationOwner *locations = NULL;
    XrXirValueStatus value;
    XrValueFormatSink sink = {out, test_report_write};
    const XrtErrorSnapshot *error = xr_rbc_outcome_uncaught_error(outcome);
    const XrtDeadlockReport *deadlock = xr_rbc_outcome_deadlock(outcome);
    if (status == XR_RBC_TEST_TIMEOUT)
        return xrt_test_timeout_format(xr_rbc_outcome_test_timeout_location(outcome), &sink);
    if (status == XR_RBC_CLEANUP_DOUBLE_FAILURE) {
        const XrtExecutionFailure *failure = xr_rbc_outcome_cleanup_failure(outcome, &locations);
        return xrt_execution_cleanup_failure_format(locations, failure, &sink);
    }
    if (error) return xrt_uncaught_error_format(error, &sink);
    if (deadlock) return xrt_deadlock_format(deadlock, &sink);
    if (xr_rbc_outcome_value_failure(outcome, &value, &source, &locations)) {
        const XrtSourceLocation *site = xrt_locations_get(locations, source);
        const XrtSourceLocation *close = xrt_locations_get(locations, xr_rbc_outcome_directory_close_source(outcome));
        if (value == XR_XIR_VALUE_UNSUPPORTED ? !test_report_text(out, "XR_RUN_6021: this execution has no receiving binding") :
            !test_report_format(out, "XR_RUN_6002: value operation rejected (status %u%s)", (unsigned)value,
                value == XR_XIR_VALUE_NOT_SENDABLE ? ", task failure contains a non-Sendable error" : ""))
            return false;
        if (site && (!test_report_text(out, " at ") || !test_report_location(out, site))) return false;
        return !close || (test_report_text(out, "\nnote: directory cleanup rejected its token at ") &&
            test_report_location(out, close));
    }
    return test_report_format(out, "register VM execution failed (%u)", (unsigned)status);
}

static void test_report_action_failure(TestFile *file, const XrLirTestPlanRole *role, XrRbcStatus status,
    XrRbcOutcome *outcome, TestReportBytes *cause) {
    TestReport *report = file->report.owner;
    if (!report || report->failed) return;
    if (file->initialization_failed) {
        ++file->report.errors;
        cause = &file->report.error;
    }
    if (!cause) return;
    bool written = !cause->length || test_report_text(cause, "\n");
    if (written && file->initialization_failed)
        written = test_report_text(cause, "module initialization failed: ");
    else if (written && role->role != XR_XIR_TEST_ROLE_TEST)
        written = test_report_format(cause, "hook @%s '%s': ", test_role_name(role->role), role->name);
    if (!written || !test_report_action_message(cause, status, outcome)) {
        report->failed = true;
    } else if (cause->length && cause->data[cause->length - 1] == '\n') {
        --cause->length;
    }
}

static bool test_run_action(TestFile *file, uint32_t action, const TestOptions *options,
    TestResults *results, TestReportBytes *cause, TestReportStatus *case_status) {
    const TestAction *selected = &file->actions[action];
    const XrLirTestPlanRole *role = &selected->view;
    XrRbcOutcome *outcome = NULL;
    XrRbcTestActionStage stage;
    test_journal_action(&file->journal, role);
    XrtTestActionReport report = {.name=role->name, .name_length=role->name_length};
    if (options->panic_receipt && role->role == XR_XIR_TEST_ROLE_TEST) {
        report.panic = test_journal_record_panic;
        report.context = options->panic_receipt;
    } else if (file->journal.stream) {
        report.diagnostic = test_journal_diagnostic;
        report.panic = test_journal_finish_diagnostic;
        report.initialization = test_journal_finish_initialization;
        report.context = &file->journal;
    }
    XrRbcStatus status = xr_rbc_test_session_run_detailed(file->session, selected->session_index, &report, &outcome, &stage);
    if (stage == XR_RBC_TEST_ACTION_INVOKE && role->role == XR_XIR_TEST_ROLE_TEST)
        ++results->executed;
    if (status != XR_RBC_OK) {
        file->initialization_failed = stage == XR_RBC_TEST_ACTION_INITIALIZATION;
        if (case_status && stage == XR_RBC_TEST_ACTION_INVOKE) {
            if (status == XR_RBC_TEST_TIMEOUT)
                *case_status = TEST_REPORT_TIMEOUT;
            else if (status == XR_RBC_UNCAUGHT_ERROR || status == XR_RBC_DEADLOCK ||
                status == XR_RBC_CLEANUP_DOUBLE_FAILURE)
                *case_status = TEST_REPORT_FAILED;
        }
        test_report_action_failure(file, role, status, outcome, cause);
        if (!options->quiet) {
            fprintf(stderr, "xray test: %s: ", file->path);
            if (file->initialization_failed) fprintf(stderr, "module initialization failed\n");
            else {
                fprintf(stderr, "@%s ", test_role_name(role->role));
                (void)fwrite(role->name, 1, role->name_length, stderr);
                fputs(" failed\n", stderr);
            }
            test_report_outcome(status, outcome);
        }
    }
    xr_rbc_outcome_free(&outcome);
    return status == XR_RBC_OK;
}

static bool test_run_hooks(TestFile *file, XrXirTestRole role, const TestOptions *options,
    TestResults *results, TestReportBytes *cause) {
    if (file->initialization_failed) return false;
    TestRoleRange range = file->roles[role];
    bool passed = true;
    for (uint32_t i = 0; i < range.count; ++i) {
        if (test_run_action(file, range.start + i, options, results, cause, NULL)) continue;
        passed = false;
        if (file->initialization_failed || role == XR_XIR_TEST_ROLE_BEFORE_ALL ||
            role == XR_XIR_TEST_ROLE_BEFORE_EACH) break;
    }
    return passed;
}

/* Only the selected body can confirm a panic through the journal. Other
 * tasks may write stderr between the test name, label and diagnostic code. */
static bool test_expected_diagnostic(const XrProcessResult *child, const XrLirTestPlanRole *role) {
    const XrProcessByteBuffer *error = &child->stderr_bytes;
    char code[40];
    int length = snprintf(code, sizeof(code), " E%04u:", role->panic_code);
    if (child->exit_code != 1 || error->truncated || child->stdout_bytes.truncated ||
        length <= 0 || (size_t)length >= sizeof(code) || error->length < (size_t)length) return false;
    for (size_t i = 0; i <= error->length - (size_t)length; ++i)
        if (!memcmp(error->data + i, code, (size_t)length)) return true;
    return false;
}

static TestReportStatus test_isolated(TestFile *file, const XrLirTestPlanRole *role, const TestOptions *options,
    TestResults *results, TestReportBytes *cause) {
    XrCompileResources *resources = NULL;
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    XrToolchainProcess *process = NULL;
    XrProcessResult child = {0};
    XrProcessStatus status = XTC_PROCESS_OUT_OF_MEMORY;
    long receipt_end = -1;
    char *executable = NULL, *name = NULL;
    char parent[24], journal[24];
    (void)snprintf(parent, sizeof(parent), "%" PRId64, xr_proc_self_pid());
    if (xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK) {
        XrOsIoPolicy policy = xr_compile_io_policy(resources);
        if (xr_os_io_self_exe_path(&policy, &executable) != XR_OS_IO_OK) status = XTC_PROCESS_UNRESOLVED;
        else if (role->name_length < SIZE_MAX && xr_compile_resources_alloc(resources, role->name_length + 1,
                (void **)&name) == XR_COMPILE_RESOURCE_OK) {
            memcpy(name, role->name, role->name_length);
            name[role->name_length] = 0;
            XrProcessSpec spec;
            xtc_process_spec_init(&spec, executable, UINT32_MAX);
            spec.environment_source = XTC_PROCESS_ENV_SNAPSHOT;
            spec.argv[1] = "--xray-test-child";
            spec.argv[2] = file->path;
            spec.argv[3] = name;
            spec.shared_file = test_journal_handle(file->journal.stream);
            (void)snprintf(journal, sizeof(journal), "%" PRIdPTR, spec.shared_file);
            spec.argv[4] = journal;
            spec.argv[5] = parent;
            status = xtc_process_prepare(resources, &spec, &process);
            if (status == XTC_PROCESS_OK) {
                receipt_end = test_journal_reserve_panic(&file->journal);
                if (file->journal.failed) status = XTC_PROCESS_IO;
                else status = xtc_process_run(process, NULL, NULL, &child, NULL);
            }
        }
    }
    if (status == XTC_PROCESS_OK) ++results->executed;
    bool passed = status == XTC_PROCESS_OK &&
        test_journal_confirm_panic(&file->journal, receipt_end, role->panic_code) &&
        test_expected_diagnostic(&child, role);
    if (file->journal.failed) status = XTC_PROCESS_IO;
    if (child.stdout_bytes.length) test_forward_stdout(child.stdout_bytes.data, child.stdout_bytes.length);
    if (!passed) {
        const char *reason = status != XTC_PROCESS_OK ? xtc_process_status_name(status) :
            child.exit_code < 0 ? "abnormal termination" :
            child.stderr_bytes.truncated || child.stdout_bytes.truncated ? "child output truncated" : "unexpected child result";
        if (cause) {
            bool written = test_report_format(cause, "expected panic E%04u, %s (exit %d)",
                role->panic_code, reason, child.exit_code);
            size_t length = child.stderr_bytes.length;
            while (length && child.stderr_bytes.data[length - 1] == '\n') --length;
            if (written && length)
                written = test_report_text(cause, "\n") && test_report_write(cause, child.stderr_bytes.data, length);
            if (!written) file->report.owner->failed = true;
        }
        if (!options->quiet) {
            fprintf(stderr, "xray test: %s: @test ", file->path);
            (void)fwrite(role->name, 1, role->name_length, stderr);
            fprintf(stderr, " expected panic E%04u, %s (exit %d)\n", role->panic_code, reason, child.exit_code);
            if (child.stderr_bytes.length)
                (void)fwrite(child.stderr_bytes.data, 1, child.stderr_bytes.length, stderr);
        }
    }
    bool error = status != XTC_PROCESS_OK || child.exit_code < 0;
    xtc_process_result_free(&child);
    xtc_process_free(process);
    xr_compile_resources_free(executable);
    xr_compile_resources_free(name);
    if (resources) xr_compile_resources_release(resources);
    if (status == XTC_PROCESS_TIMEOUT) return TEST_REPORT_TIMEOUT;
    if (error) return TEST_REPORT_ERROR;
    return passed ? TEST_REPORT_PASSED : TEST_REPORT_FAILED;
}

static void test_run_selected(TestFile *file, const TestOptions *options, TestResults *results) {
    TestReportFile *report = &file->report;
    TestRoleRange tests = file->roles[XR_XIR_TEST_ROLE_TEST];
    bool shared = file->session != NULL;
    if (!shared || test_run_hooks(file, XR_XIR_TEST_ROLE_BEFORE_ALL, options, results, &report->error)) {
        for (uint32_t i = 0; i < tests.count; ++i) {
            TestReportCase *row = test_report_next(report);
            if (!row) return;
            const uint32_t index = (uint32_t)(row - report->cases);
            const XrLirTestPlanRole *role = &file->actions[tests.start + i].view;
            TestReportStatus status = TEST_REPORT_ERROR;
            test_journal_begin(&file->journal, index);
            if (file->journal.failed) return;
            bool passed;
            if (role->panic_code) {
                status = test_isolated(file, role, options, results, &row->cause);
                passed = status == TEST_REPORT_PASSED;
            } else {
                passed = test_run_hooks(file, XR_XIR_TEST_ROLE_BEFORE_EACH, options, results, &row->cause) &&
                    test_run_action(file, tests.start + i, options, results, &row->cause, &status);
                passed &= test_run_hooks(file, XR_XIR_TEST_ROLE_AFTER_EACH, options, results, &row->cause);
            }
            if (file->journal.failed) return;
            if (!file->initialization_failed) {
                row->status = passed ? TEST_REPORT_PASSED : status;
                test_journal_end(&file->journal, index, row);
            }
            if (passed) ++results->passed;
            else ++results->failed;
            if (file->initialization_failed || (options->fail_fast && !passed)) break;
        }
    } else {
        ++results->failed;
        if (!file->initialization_failed)
            for (uint32_t i = 0; i < report->tests; ++i) {
                if (report->cases[i].status != TEST_REPORT_PENDING) continue;
                report->cases[i].status = TEST_REPORT_ERROR;
                test_journal_end(&file->journal, i, &report->cases[i]);
            }
    }
    if (shared && !file->initialization_failed &&
        !test_run_hooks(file, XR_XIR_TEST_ROLE_AFTER_ALL, options, results, &report->error)) {
        ++results->failed;
        ++report->errors;
    }
}

static void test_run_child_action(TestFile *file, const TestOptions *options, TestResults *results) {
    TestRoleRange tests = file->roles[XR_XIR_TEST_ROLE_TEST];
    for (uint32_t i = 0; i < tests.count; ++i) {
        uint32_t action = tests.start + i;
        const TestAction *selected = &file->actions[action];
        if (!selected->view.panic_code || selected->session_index == UINT32_MAX) continue;
        if (test_run_hooks(file, XR_XIR_TEST_ROLE_BEFORE_ALL, options, results, NULL) &&
            test_run_hooks(file, XR_XIR_TEST_ROLE_BEFORE_EACH, options, results, NULL))
            (void)test_run_action(file, action, options, results, NULL, NULL);
        return;
    }
}

/* Compile and run one file in this process. Returns false when the report or
 * the journal could not hold the result. */
static bool test_run_file(const char *path, const TestOptions *options, TestResults *results,
    TestReport *report, FILE *journal) {
    XrCompileResources *resources = report->json.resources;
    TestFile file = {.path = path, .journal = {.stream = journal},
        .report = {.owner = report, .error = {.resources = resources}}};
    XrCliTestCompileFailure cause = {.resources = resources};
    int compiled = xr_cli_lir_compile_test_plan(path, (XrLirTestSelection){
        .substring=options->filter, .panic_name=options->child},
        options->quiet, &file.plan, &cause);
    if (compiled != XR_CLI_EXIT_OK) {
        ++results->failed;
        if (cause.text) test_report_suite_error(&file.report, cause.text);
        else report->failed = true;
        file.report.source_status = cause.status;
        file.report.source_stage = cause.stage;
    } else if (!test_collect_roles(&file, options, results)) {
        if (!options->quiet) fprintf(stderr, "xray test: %s: invalid test plan\n", path);
        test_report_suite_error(&file.report, "invalid test plan");
        ++results->failed;
    } else {
        test_report_collect(&file.report, file.plan);
        test_journal_cases(&file.journal, &file.report);
        if (file.roles[XR_XIR_TEST_ROLE_TEST].count) {
            if (!test_prepare_session(&file, options)) ++results->failed;
            else if (options->child) test_run_child_action(&file, options, results);
            else test_run_selected(&file, options, results);
        }
    }
    XrOsIoStatus retired = xr_rbc_test_session_free(&file.session);
    if (retired != XR_OS_IO_OK) {
        if (!options->quiet) xr_cli_error("test", "%s: register VM retirement failed (%u)",
            path, (unsigned)retired);
        fflush(stderr);
        /* The session still owns the exact handle until process exit. */
        _Exit(XR_CLI_EXIT_FAIL);
    }
    if (!report->failed) test_journal_done(&file.journal, &file.report, *results);
    bool recorded = !report->failed && !file.journal.failed;
    test_report_file_close(&file.report);
    xr_compile_resources_free(cause.text);
    xr_free(file.actions);
    xr_lir_test_plan_free(file.plan);
    return recorded;
}

/* Children end with their supervisor, whose pid is the last thing it gives
 * them, and keep their output bytes exactly as the guest wrote them. */
static bool test_child_begin(const char *supervisor) {
#if XR_OS_WINDOWS
    if (_setmode(_fileno(stdout), _O_BINARY) == -1 ||
        _setmode(_fileno(stderr), _O_BINARY) == -1) return false;
#endif
    char *end = NULL;
    long long parent = strtoll(supervisor, &end, 10);
    return end != supervisor && !*end && xr_proc_follow_parent((XrProcId)parent, XR_CLI_EXIT_INTERNAL);
}

XR_FUNC int xr_cli_test_child(const char *path, const char *name, const char *journal, const char *supervisor) {
    TestReport report = {0};
    TestResults counts = {0};
    TestOptions options = {.child=name};
    if (!test_child_begin(supervisor) || !test_report_allocate(&report)) return XR_CLI_EXIT_INTERNAL;
    options.panic_receipt = test_journal_open_panic(journal);
    if (!options.panic_receipt) {
        test_report_close(&report);
        return XR_CLI_EXIT_INTERNAL;
    }
    (void)test_run_file(path, &options, &counts, &report, NULL);
    fclose(options.panic_receipt);
    test_report_close(&report);
    /* Only a fatal action may produce the expected exit status and header. */
    return counts.executed ? XR_CLI_EXIT_OK : XR_CLI_EXIT_INTERNAL;
}

#include "xcmd_test_files.inc.c"

XR_FUNC int cmd_test(const XrCliInvocation *inv) {
#if XR_OS_WINDOWS
    if (_setmode(_fileno(stdout), _O_BINARY) == -1 ||
        _setmode(_fileno(stderr), _O_BINARY) == -1) return XR_CLI_EXIT_INTERNAL;
#endif
    if (!inv || inv->positional_count < 1) {
        xr_cli_error("test", "requires at least one file or directory");
        return XR_CLI_EXIT_USAGE;
    }
    int jobs = xr_cli_opt_int(&inv->options, "jobs", 1);
    if (jobs < 1) {
        xr_cli_error("test", "parallel jobs must be at least one");
        return XR_CLI_EXIT_USAGE;
    }
    if (xr_cli_opt_present(&inv->options, "sandbox")) {
        xr_cli_error("test", "sandbox execution is temporarily unavailable");
        return XR_CLI_EXIT_FAIL;
    }
    const char *report_path = xr_cli_opt_string(&inv->options, "report", NULL);
    bool quiet = xr_cli_opt_present(&inv->options, "quiet");
    TestOptions options = {
        .filter = xr_cli_opt_string(&inv->options, "filter", NULL),
        .quiet = quiet || report_path,
        .verbose = xr_cli_opt_present(&inv->options, "verbose") && !quiet,
        .fail_fast = xr_cli_opt_present(&inv->options, "fail-fast"),
    };
    XrCliFileList files;
    XrCliWalkOpts walk = xr_cli_walk_defaults();
    xr_cli_filelist_init(&files);
    for (int p = 0; p < inv->positional_count; ++p) {
        if (xr_cli_collect_files(inv->positionals[p], &walk, &files) != 0) {
            xr_cli_error("test", "cannot read %s", inv->positionals[p]);
            xr_cli_filelist_free(&files);
            return XR_CLI_EXIT_FAIL;
        }
    }
    if (files.count == 0) {
        xr_cli_error("test", "no .xr files were found");
        xr_cli_filelist_free(&files);
        return XR_CLI_EXIT_FAIL;
    }
    xr_cli_filelist_sort(&files);
    TestReport report = {0};
    if (report_path && !test_report_open(&report)) {
        xr_cli_error("test", "cannot initialize report '%s'", report_path);
        test_report_close(&report);
        xr_cli_filelist_free(&files);
        return XR_CLI_EXIT_FAIL;
    }
    TestResults results = {0};
    bool completed = test_run_files(&files, &options, jobs, &results, report_path ? &report : NULL);
    if (results.failed && options.fail_fast && !options.quiet)
        fputs("xray test: stopping after the first failure\n", stderr);
    bool zero = completed && !results.executed && !results.failed;
    bool published = true;
    if (report_path) {
        if (!quiet && zero) fprintf(stderr, "Error: 0 tests executed across %d file(s)\n", files.count);
        published = completed && test_report_publish(&report, report_path);
        test_report_close(&report);
    }
    xr_cli_filelist_free(&files);
    if (!options.quiet) {
        if (zero) fputs("xray test: 0 tests executed\n", stderr);
        fprintf(stderr, "xray test: %" PRIu64 " passed, %" PRIu64 " failed, %" PRIu64 " skipped",
            results.passed, results.failed, results.skipped);
        if (results.not_run) fprintf(stderr, ", %" PRIu64 " not run", results.not_run);
        fputc('\n', stderr);
    }
    return !completed || results.failed || !results.executed || !published ? XR_CLI_EXIT_FAIL : XR_CLI_EXIT_OK;
}
