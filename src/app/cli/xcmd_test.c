/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcmd_test.c - Run each entry module's selected tests in one instance
 */
#include "xcli.h"
#include "xcli_fs.h"
#include "xcli_lir.h"
#include "app/toolchain/xtc_process.h"
#include "base/xio_policy.h"
#include "base/xmalloc.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "shared/xr_utf8_core.h"
#include "shared/xr_value_format_core.h"
#include "vm/register/xrbc_lir.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if XR_OS_WINDOWS
#include <fcntl.h>
#include <io.h>
#endif

#include "xcmd_test_report.inc.c"

#define TEST_WORKER_STACK_BYTES (8u * 1024u * 1024u)

typedef struct TestJobs TestJobs;

typedef struct TestOptions {
    const char *filter;
    const char *child;
    bool quiet, verbose, fail_fast;
    TestJobs *jobs;
} TestOptions;

typedef struct TestResults {
    uint64_t passed, failed, skipped, executed;
} TestResults;

typedef struct TestRoleRange {
    uint32_t start, count;
} TestRoleRange;

typedef struct TestDiagnostics {
    TestReportBytes bytes;
    bool failed;
} TestDiagnostics;

typedef struct TestFile {
    const char *path;
    XrLirTestPlan *plan;
    XrRbcTestSession *session;
    XrLirTestPlanRole *actions;
    TestRoleRange roles[XR_XIR_TEST_ROLE_AFTER_EACH + 1];
    TestReportFile report;
    TestDiagnostics *diagnostics;
    bool initialization_failed;
} TestFile;

typedef struct TestFileResult {
    TestResults counts;
    TestReport row;
    TestDiagnostics diagnostics;
} TestFileResult;

struct TestJobs {
    const XrCliFileList *files;
    TestOptions options;
    TestFileResult *results;
    xr_mutex_t lock;
    xr_mutex_t stdout_lock;
    int next;
    bool stop, report;
};

static void test_stop_jobs(TestJobs *jobs) {
    xr_mutex_lock(&jobs->lock);
    jobs->stop = true;
    xr_mutex_unlock(&jobs->lock);
}

static void test_note_failure(const TestOptions *options) {
    if (options->fail_fast && options->jobs) test_stop_jobs(options->jobs);
}

static void test_diagnostic_format(TestFile *file, const char *format, ...) XR_PRINTF_FMT(2, 3);

static void test_diagnostic_format(TestFile *file, const char *format, ...) {
    va_list args;
    va_start(args, format);
    if (!file->diagnostics) {
        vfprintf(stderr, format, args);
    } else if (!test_report_format_args(&file->diagnostics->bytes, format, args)) {
        file->diagnostics->failed = true;
    }
    va_end(args);
}

static void test_diagnostic_write(TestFile *file, const char *bytes, size_t length) {
    if (!file->diagnostics) {
        (void)fwrite(bytes, 1, length, stderr);
    } else if (!test_report_write(&file->diagnostics->bytes, bytes, length)) {
        file->diagnostics->failed = true;
    }
}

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
            test_diagnostic_format(file, "  %-11s ", test_role_name(view.role));
            test_diagnostic_write(file, view.name, view.name_length);
            test_diagnostic_write(file, "\n", 1);
        }
    }
    if (options->verbose)
        test_diagnostic_format(file, "xray test: %s: %u test(s), %u skipped, %u hook(s)\n",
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
        if (!options->quiet) test_diagnostic_format(file, "xray test: %s: cannot allocate test roles\n", file->path);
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
        file->actions[action] = view;
        roots[action] = view.function;
    }
    XrRbcCompileDiagnostic diagnostic = {0};
    ready = xr_rbc_test_session_compile_plan(file->plan, roots, actions, &file->session, &diagnostic) == XR_RBC_COMPILE_OK;
    if (!ready) {
        const char *path = diagnostic.path[0] ? diagnostic.path : file->path;
        if (!options->quiet)
            test_diagnostic_format(file, "%s:%u:%u: %s\n", path, diagnostic.line, diagnostic.column, diagnostic.message);
        if (file->report.owner) {
            ++file->report.errors;
            if (!test_report_format(&file->report.error, "%s:%u:%u: %s", path, diagnostic.line,
                    diagnostic.column, diagnostic.message)) file->report.owner->failed = true;
        }
    }
    goto done;
invalid:
    if (!options->quiet) test_diagnostic_format(file, "xray test: %s: invalid test plan\n", file->path);
    test_report_suite_error(&file->report, "invalid test plan");
done:
    xr_free(roots);
    return ready;
}

static int test_diagnostic_sink(void *context, const void *bytes, size_t length) {
    TestDiagnostics *diagnostics = context;
    if (diagnostics) {
        if (test_report_write(&diagnostics->bytes, bytes, length)) return 1;
        diagnostics->failed = true;
        return 0;
    }
    return !xrt_io_write(2, bytes, length).failed;
}

static void test_report_outcome(TestFile *file, XrRbcStatus status, XrRbcOutcome *outcome) {
    const XrtLocationOwner *locations = NULL;
    const XrtErrorSnapshot *error = xr_rbc_outcome_uncaught_error(outcome);
    uint32_t source;
    XrXirValueStatus value;
    XrValueFormatSink sink = {file->diagnostics, test_diagnostic_sink};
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
        if (file->diagnostics) (void)xrt_value_failure_format(value, site, close, &sink);
        else xrt_value_failure_report_with_directory_close(value, site, close);
        return;
    }
    test_diagnostic_format(file, "register VM execution failed (%u)\n", (unsigned)status);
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
    const XrLirTestPlanRole *role = &file->actions[action];
    XrRbcOutcome *outcome = NULL;
    XrRbcTestActionStage stage;
    XrRbcStatus status = xr_rbc_test_session_run_detailed(file->session, action, role, &outcome, &stage);
    if (stage == XR_RBC_TEST_ACTION_INVOKE && role->role == XR_XIR_TEST_ROLE_TEST)
        ++results->executed;
    if (status != XR_RBC_OK) {
        test_note_failure(options);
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
            test_diagnostic_format(file, "xray test: %s: ", file->path);
            if (file->initialization_failed) test_diagnostic_format(file, "module initialization failed\n");
            else {
                test_diagnostic_format(file, "@%s ", test_role_name(role->role));
                test_diagnostic_write(file, role->name, role->name_length);
                test_diagnostic_write(file, " failed\n", sizeof(" failed\n") - 1);
            }
            test_report_outcome(file, status, outcome);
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

/* Require the fatal reporter's exact test identity and diagnostic header.
 * An initialization panic, a hook, a guest print or an exit code alone
 * cannot satisfy the expectation. */
static bool test_expected_diagnostic(const XrProcessResult *child, const XrLirTestPlanRole *role) {
    const XrProcessByteBuffer *error = &child->stderr_bytes;
    static const char prefix[] = "[Test] ";
    char code[40];
    int length = snprintf(code, sizeof(code), "\n[Uncaught Panic] E%04u:", role->panic_code);
    if (child->exit_code != 1 || error->truncated || child->stdout_bytes.truncated ||
        length < 0 || (size_t)length >= sizeof(code) || error->length < sizeof(prefix) - 1 ||
        memcmp(error->data, prefix, sizeof(prefix) - 1)) return false;
    size_t available = error->length - (sizeof(prefix) - 1);
    const uint8_t *name = error->data + sizeof(prefix) - 1;
    return role->name_length <= available && available - role->name_length >= (size_t)length &&
        !memcmp(name, role->name, role->name_length) && !memcmp(name + role->name_length, code, (size_t)length);
}

static bool test_isolated(TestFile *file, const XrLirTestPlanRole *role, const TestOptions *options,
    TestResults *results, TestReportBytes *cause) {
    XrCompileResources *resources = NULL;
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    XrToolchainProcess *process = NULL;
    XrProcessResult child = {0};
    XrProcessStatus status = XTC_PROCESS_OUT_OF_MEMORY;
    char *executable = NULL, *name = NULL;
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
            status = xtc_process_prepare(resources, &spec, &process);
            if (status == XTC_PROCESS_OK) status = xtc_process_run(process, NULL, NULL, &child, NULL);
        }
    }
    if (status == XTC_PROCESS_OK) ++results->executed;
    bool passed = status == XTC_PROCESS_OK && test_expected_diagnostic(&child, role);
    if (child.stdout_bytes.length &&
        fwrite(child.stdout_bytes.data, 1, child.stdout_bytes.length, stdout) != child.stdout_bytes.length)
        passed = false;
    if (!passed) {
        test_note_failure(options);
        const char *reason = status != XTC_PROCESS_OK ? xtc_process_status_name(status) :
            child.stderr_bytes.truncated || child.stdout_bytes.truncated ? "child output truncated" : "unexpected child result";
        if (cause && !test_report_format(cause, "expected panic E%04u, %s (exit %d)",
                role->panic_code, reason, child.exit_code)) file->report.owner->failed = true;
        if (!options->quiet) {
            test_diagnostic_format(file, "xray test: %s: @test ", file->path);
            test_diagnostic_write(file, role->name, role->name_length);
            test_diagnostic_format(file, " expected panic E%04u, %s (exit %d)\n", role->panic_code, reason, child.exit_code);
            if (child.stderr_bytes.length)
                test_diagnostic_write(file, (const char *)child.stderr_bytes.data, child.stderr_bytes.length);
        }
    }
    xtc_process_result_free(&child);
    xtc_process_free(process);
    xr_compile_resources_free(executable);
    xr_compile_resources_free(name);
    if (resources) xr_compile_resources_release(resources);
    return passed;
}

static void test_run_selected(TestFile *file, const TestOptions *options, TestResults *results) {
    TestRoleRange tests = file->roles[XR_XIR_TEST_ROLE_TEST];
    bool shared = false;
    for (uint32_t i = 0; i < tests.count; ++i)
        shared |= !file->actions[tests.start + i].panic_code;
    if (!shared || test_run_hooks(file, XR_XIR_TEST_ROLE_BEFORE_ALL, options, results, &file->report.error)) {
        for (uint32_t i = 0; i < tests.count; ++i) {
            TestReportCase *row = test_report_next(&file->report);
            TestReportBytes *cause = row ? &row->cause : NULL;
            const XrLirTestPlanRole *role = &file->actions[tests.start + i];
            if (role->panic_code) {
                bool matched = test_isolated(file, role, options, results, cause);
                if (row) row->status = matched ? TEST_REPORT_PASSED : TEST_REPORT_FAILED;
                if (matched) ++results->passed;
                else ++results->failed;
                if (!matched && options->fail_fast) break;
                continue;
            }
            TestReportStatus status = TEST_REPORT_ERROR;
            bool passed = test_run_hooks(file, XR_XIR_TEST_ROLE_BEFORE_EACH, options, results, cause)
                && test_run_action(file, tests.start + i, options, results, cause, row ? &status : NULL);
            bool cleaned = test_run_hooks(file, XR_XIR_TEST_ROLE_AFTER_EACH, options, results, cause);
            if (row && !file->initialization_failed)
                row->status = passed && cleaned ? TEST_REPORT_PASSED : status;
            if (passed && cleaned) ++results->passed;
            else ++results->failed;
            if (file->initialization_failed || (options->fail_fast && (!passed || !cleaned))) break;
        }
    } else {
        ++results->failed;
        if (file->report.owner && !file->initialization_failed)
            for (uint32_t i = 0; i < file->report.tests; ++i)
                if (file->report.cases[i].status == TEST_REPORT_PENDING)
                    file->report.cases[i].status = TEST_REPORT_ERROR;
    }
    if (shared && !file->initialization_failed &&
        !test_run_hooks(file, XR_XIR_TEST_ROLE_AFTER_ALL, options, results, &file->report.error)) {
        ++results->failed;
        ++file->report.errors;
    }
}

static void test_run_child_action(TestFile *file, const TestOptions *options, TestResults *results) {
    TestRoleRange tests = file->roles[XR_XIR_TEST_ROLE_TEST];
    size_t length = strlen(options->child);
    for (uint32_t i = 0; i < tests.count; ++i) {
        uint32_t action = tests.start + i;
        const XrLirTestPlanRole *role = &file->actions[action];
        if (!role->panic_code || role->name_length != length || memcmp(role->name, options->child, length)) continue;
        if (test_run_hooks(file, XR_XIR_TEST_ROLE_BEFORE_ALL, options, results, NULL) &&
            test_run_hooks(file, XR_XIR_TEST_ROLE_BEFORE_EACH, options, results, NULL))
            (void)test_run_action(file, action, options, results, NULL, NULL);
        return;
    }
}

static void test_run_file(const char *path, const TestOptions *options, TestResults *results,
    TestReport *report, TestDiagnostics *diagnostics) {
    XrCompileResources *resources = report ? report->json.resources : NULL;
    TestFile file = {.path = path, .report = {.owner = report, .error = {.resources = resources}},
        .diagnostics = diagnostics};
    bool buffer_compile_diagnostic = diagnostics && !options->quiet;
    XrCliTestCompileFailure cause = {.resources = report ? resources : buffer_compile_diagnostic ?
        diagnostics->bytes.resources : NULL};
    int compiled = xr_cli_lir_compile_test_plan(path, options->filter,
        options->quiet || buffer_compile_diagnostic, &file.plan, cause.resources ? &cause : NULL);
    if (compiled != XR_CLI_EXIT_OK) {
        test_note_failure(options);
        ++results->failed;
        if (buffer_compile_diagnostic) {
            if (cause.text) test_diagnostic_write(&file, cause.text, strlen(cause.text));
            else diagnostics->failed = true;
        }
        if (report) {
            if (cause.text) test_report_suite_error(&file.report, cause.text);
            else report->failed = true;
            file.report.source_status = cause.status;
            file.report.source_stage = cause.stage;
        }
    } else if (!test_collect_roles(&file, options, results)) {
        test_note_failure(options);
        if (!options->quiet) test_diagnostic_format(&file, "xray test: %s: invalid test plan\n", path);
        test_report_suite_error(&file.report, "invalid test plan");
        ++results->failed;
    } else {
        if (report) test_report_collect(&file.report, file.plan);
        if (file.roles[XR_XIR_TEST_ROLE_TEST].count) {
            if (test_prepare_session(&file, options)) {
                if (options->child) test_run_child_action(&file, options, results);
                else test_run_selected(&file, options, results);
            }
            else {
                test_note_failure(options);
                ++results->failed;
            }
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
    test_report_file_close(&file.report, path);
    xr_compile_resources_free(cause.text);
    xr_free(file.actions);
    xr_lir_test_plan_free(file.plan);
}

XR_FUNC int xr_cli_test_child(const char *path, const char *name) {
#if XR_OS_WINDOWS
    if (_setmode(_fileno(stdout), _O_BINARY) == -1 ||
        _setmode(_fileno(stderr), _O_BINARY) == -1) return XR_CLI_EXIT_INTERNAL;
#endif
    TestResults counts = {0};
    TestOptions options = {.child=name, .filter=name};
    test_run_file(path, &options, &counts, NULL, NULL);
    /* Only a fatal action may produce the expected exit status and header. */
    return counts.executed ? XR_CLI_EXIT_OK : XR_CLI_EXIT_INTERNAL;
}

static int test_claim_file(TestJobs *jobs) {
    xr_mutex_lock(&jobs->lock);
    int claimed = jobs->stop || jobs->next == jobs->files->count ? -1 : jobs->next++;
    xr_mutex_unlock(&jobs->lock);
    return claimed;
}

static void test_stdout_guard(void *context, bool acquire) {
    xr_mutex_t *lock = context;
    if (acquire) xr_mutex_lock(lock);
    else xr_mutex_unlock(lock);
}

static void *test_worker(void *context) {
    TestJobs *jobs = context;
    const TestOptions *options = &jobs->options;
    bool capture = options->verbose || !options->quiet;
    xrt_stdout_set_guard(test_stdout_guard, &jobs->stdout_lock);
    for (int i = test_claim_file(jobs); i >= 0; i = test_claim_file(jobs)) {
        TestFileResult *file = &jobs->results[i];
        if ((capture || jobs->report) && !test_report_allocate(&file->row)) {
            file->row.failed = true;
            file->diagnostics.failed = true;
            test_stop_jobs(jobs);
            break;
        }
        file->diagnostics.bytes.resources = file->row.json.resources;
        test_run_file(jobs->files->paths[i], options, &file->counts,
            jobs->report ? &file->row : NULL, capture ? &file->diagnostics : NULL);
        if (file->row.failed || file->diagnostics.failed) test_stop_jobs(jobs);
    }
    xrt_stdout_set_guard(NULL, NULL);
    return NULL;
}

static void test_join_worker(xr_thread_t thread) {
    for (unsigned attempt = 0; attempt < 3; ++attempt)
        if (xr_thread_join(thread, NULL) == 0) return;
    xr_cli_error("test", "cannot join a test worker");
    fflush(stderr);
    /* A live worker can still borrow the entire batch. */
    _Exit(XR_CLI_EXIT_INTERNAL);
}

static void test_merge_counts(TestResults *results, TestResults file) {
    results->passed += file.passed;
    results->failed += file.failed;
    results->skipped += file.skipped;
    results->executed += file.executed;
}

static bool test_run_parallel(const XrCliFileList *files, const TestOptions *options, int count,
    TestResults *results, TestReport *report) {
    xr_thread_t *threads = xr_calloc((size_t)count, sizeof(*threads));
    TestFileResult *parts = xr_calloc((size_t)files->count, sizeof(*parts));
    if (!threads || !parts) {
        xr_free(threads);
        xr_free(parts);
        xr_cli_error("test", "cannot allocate test workers");
        return false;
    }
    TestJobs jobs = {.files = files, .options = *options, .results = parts, .report = report != NULL};
    jobs.options.jobs = &jobs;
    xr_mutex_init(&jobs.lock);
    xr_mutex_init(&jobs.stdout_lock);
    /* Delay the first claim until the full pool can start. A partial start
     * closes the queue and joins its workers without executing any file. */
    xr_mutex_lock(&jobs.lock);
    int started = 0;
    while (started < count && xr_thread_create_ex(&threads[started], test_worker, &jobs, TEST_WORKER_STACK_BYTES))
        ++started;
    bool completed = started == count;
    jobs.stop = !completed;
    xr_mutex_unlock(&jobs.lock);
    for (int i = 0; i < started; ++i) test_join_worker(threads[i]);
    xr_mutex_destroy(&jobs.stdout_lock);
    xr_mutex_destroy(&jobs.lock);
    if (!completed) xr_cli_error("test", "cannot start %d test workers", count);
    for (int i = 0; i < jobs.next; ++i) {
        TestFileResult *file = &parts[i];
        test_merge_counts(results, file->counts);
        if (file->diagnostics.failed) {
            xr_cli_error("test", "%s: cannot preserve test diagnostics", files->paths[i]);
            completed = false;
        } else if (file->diagnostics.bytes.length) {
            (void)fwrite(file->diagnostics.bytes.data, 1, file->diagnostics.bytes.length, stderr);
        }
        if (report && !report->failed && !test_report_append(report, &file->row)) report->failed = true;
        xr_compile_resources_free(file->diagnostics.bytes.data);
        test_report_close(&file->row);
    }
    xr_free(threads);
    xr_free(parts);
    return completed;
}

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
    TestReport *output = report_path ? &report : NULL;
    bool completed = true;
    if (jobs > 1 && files.count > 1) {
        completed = test_run_parallel(&files, &options, jobs < files.count ? jobs : files.count, &results, output);
    } else {
        for (int f = 0; f < files.count; ++f) {
            test_run_file(files.paths[f], &options, &results, output, NULL);
            if (results.failed && options.fail_fast) break;
        }
    }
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
        fprintf(stderr, "xray test: %" PRIu64 " passed, %" PRIu64 " failed, %" PRIu64 " skipped\n",
            results.passed, results.failed, results.skipped);
    }
    return !completed || results.failed || !results.executed || !published ? XR_CLI_EXIT_FAIL : XR_CLI_EXIT_OK;
}
