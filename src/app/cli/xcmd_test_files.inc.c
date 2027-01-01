/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcmd_test_files.inc.c - One supervised process for each test file
 *
 * KEY CONCEPT:
 *   Whatever ends a file's process ends only that file. Its journal tells the
 *   supervisor which tests finished, which one was running and which never
 *   started; the next file runs either way.
 */

/* Every host can own this many live children at once. */
#define TEST_MAX_JOBS 64
#define TEST_WORKER_STACK_BYTES (1024u * 1024u)
/* An unfinished line longer than this is forwarded in pieces. */
#define TEST_LINE_LIMIT (1024u * 1024u)
/* Output a finished child can have left in its pipes. */
#define TEST_PIPE_REMAINDER (1024u * 1024u)
#define TEST_JOURNAL_LIMIT ((size_t)256u * 1024u * 1024u)

/* One file as its supervisor sees it. Output is the unfinished last line. */
typedef struct TestFileRun {
    TestResults counts;
    TestReport row;
    TestReportBytes output, diagnostics;
    bool failed;
} TestFileRun;

typedef struct TestJobs {
    const XrCliFileList *files;
    const TestOptions *options;
    TestFileRun *runs;
    char *executable, *temporary;
    xr_mutex_t lock, stdout_lock;
    int next;
    bool stop, report, piped;
} TestJobs;

XR_FUNC int xr_cli_test_file(const char *path, const char *journal, const char *supervisor,
    const char *flags, const char *filter) {
    TestOptions options = {.filter = filter, .quiet = strchr(flags, 'q') != NULL,
        .verbose = strchr(flags, 'v') != NULL, .fail_fast = strchr(flags, 'f') != NULL,
        .overflow = strchr(flags, 'o') ? "off" : strchr(flags, 'r') ? "report" : strchr(flags, 'p') ? "panic" : NULL};
    TestReport report = {0};
    TestResults counts = {0};
    FILE *stream = test_child_begin(supervisor) ? test_journal_inherit(journal) : NULL;
    if (!stream || !test_report_allocate(&report)) {
        if (stream) fclose(stream);
        return XR_CLI_EXIT_INTERNAL;
    }
    bool recorded = test_run_file(path, &options, &counts, &report, stream);
    test_report_close(&report);
    recorded &= fclose(stream) == 0;
    return recorded ? XR_CLI_EXIT_OK : XR_CLI_EXIT_INTERNAL;
}

static void test_stop_jobs(TestJobs *jobs) {
    xr_mutex_lock(&jobs->lock);
    jobs->stop = true;
    xr_mutex_unlock(&jobs->lock);
}

static int test_claim_file(TestJobs *jobs) {
    xr_mutex_lock(&jobs->lock);
    int claimed = jobs->stop || jobs->next == jobs->files->count ? -1 : jobs->next++;
    xr_mutex_unlock(&jobs->lock);
    return claimed;
}

/* Files running side by side share standard output by whole lines. Nothing
 * further can be reported once it fails, so the run ends as any program that
 * cannot write its output does; the children follow. */
static void test_forward_lines(TestJobs *jobs, TestReportBytes *line, bool last) {
    size_t length = line->length;
    if (!last && length < TEST_LINE_LIMIT)
        while (length && line->data[length - 1] != '\n') --length;
    if (!length) return;
    xr_mutex_lock(&jobs->stdout_lock);
    test_forward_stdout(line->data, length);
    xr_mutex_unlock(&jobs->stdout_lock);
    memmove(line->data, line->data + length, line->length - length);
    line->length -= length;
}

static size_t test_pump(XrPipeHandle pipe, TestFileRun *run, TestReportBytes *out) {
    char bytes[16384];
    int64_t count = 0;
    if (xr_pipe_try_read(pipe, bytes, sizeof(bytes), &count) != XR_PIPE_IO_OK || count <= 0) return 0;
    if (!test_report_write(out, bytes, (size_t)count)) run->failed = true;
    return (size_t)count;
}

/* Forward a child's output until it has ended and its pipes are empty. A
 * process it left behind may hold them open and is not waited for. */
static bool test_follow(TestJobs *jobs, TestFileRun *run, const XrPipe pipes[2], XrProcId child, int *code) {
    size_t remainder = TEST_PIPE_REMAINDER;
    uint64_t idle_ms = 1;
    for (bool ended = false;;) {
        size_t count = test_pump(pipes[0].read, run, &run->output);
        if (count) test_forward_lines(jobs, &run->output, false);
        count += test_pump(pipes[1].read, run, &run->diagnostics);
        if (count && (!ended || remainder > count)) {
            if (ended) remainder -= count;
            idle_ms = 1;
            continue;
        }
        if (ended) break;
        XrProcWaitResult wait = xr_proc_try_wait(child, code);
        if (wait == XR_PROC_WAIT_ERROR) return false;
        ended = wait == XR_PROC_WAIT_EXITED;
        if (ended) continue;
        xr_time_sleep_ms(idle_ms);
        if (idle_ms < 8) idle_ms *= 2;
    }
    test_forward_lines(jobs, &run->output, true);
    return true;
}

/* A child alone on the console keeps the supervisor's own streams. */
static bool test_run_process(TestJobs *jobs, TestFileRun *run, const char *path, FILE *stream, int *code) {
    char supervisor[24], flags[8], journal[24];
    intptr_t handle = test_journal_handle(stream);
    (void)snprintf(journal, sizeof(journal), "%" PRIdPTR, handle);
    (void)snprintf(supervisor, sizeof(supervisor), "%" PRId64, xr_proc_self_pid());
    /* An overflow mode travels as its first letter. */
    (void)snprintf(flags, sizeof(flags), "-%s%s%s%.1s", jobs->options->quiet ? "q" : "",
        jobs->options->verbose ? "v" : "", jobs->options->fail_fast ? "f" : "",
        jobs->options->overflow ? jobs->options->overflow : "");
    const char *const argv[] = {jobs->executable, "--xray-test-file", path, journal, supervisor, flags,
        jobs->options->filter, NULL};
    XrPipe pipes[2] = {{XR_PIPE_INVALID, XR_PIPE_INVALID}, {XR_PIPE_INVALID, XR_PIPE_INVALID}};
    XrProcId child = XR_PROC_INVALID;
    bool okay = !jobs->piped || (xr_pipe_create(&pipes[0], NULL) == 0 && xr_pipe_create(&pipes[1], NULL) == 0);
    if (okay) {
        const XrProcSpawnOptions options = {.memory = xr_proc_system_memory(), .shared_file = handle,
            .has_stdout = jobs->piped, .stdout_write = pipes[0].write,
            .has_stderr = jobs->piped, .stderr_write = pipes[1].write};
        okay = xr_proc_spawn(jobs->executable, argv, &options, &child) == XR_PROC_OK;
    }
    for (unsigned i = 0; i < 2; ++i) (void)xr_pipe_close(pipes[i].write);
    if (okay) okay = jobs->piped ? test_follow(jobs, run, pipes, child, code) : xr_proc_wait(child, code) == 0;
    for (unsigned i = 0; i < 2; ++i) (void)xr_pipe_close(pipes[i].read);
    return okay;
}

static bool test_interruption(TestReportBytes *out, const TestProgress *progress,
    const TestReportCase *current, const char *status) {
    if (!test_report_text(out, "the test process ended")) return false;
    if (progress->name && (!test_report_format(out, " during @%s ", test_role_name(progress->role)) ||
        !test_report_write(out, progress->name, progress->name_length))) return false;
    if (current && progress->role != XR_XIR_TEST_ROLE_TEST &&
        (!test_report_text(out, progress->name ? " for @test " : " during @test ") ||
         !test_report_write(out, current->name, current->name_length))) return false;
    return test_report_format(out, " (%s)", status);
}

/* The process ended before its file did. The running test fails with the
 * panic it reported. Any other end is an error, whose message carries the
 * panic of a hook or of the module's initialization; tests that never started
 * are listed as such. */
static bool test_report_ended(TestJobs *jobs, TestFileRun *run, TestReportFile *report, const char *path,
    const TestProgress *progress, int code) {
    run->counts = (TestResults){.failed = 1, .executed = progress->running};
    for (uint32_t i = 0; i < report->tests; ++i) {
        TestReportCase *row = &report->cases[i];
        if (row->status == TEST_REPORT_PASSED) ++run->counts.passed;
        else if (row->status == TEST_REPORT_SKIPPED) ++run->counts.skipped;
        else if (row->status != TEST_REPORT_PENDING) ++run->counts.failed;
        else if (!progress->running || i != progress->index) {
            row->status = TEST_REPORT_NOT_RUN;
            ++run->counts.not_run;
        }
    }
    run->counts.executed += run->counts.passed + run->counts.failed - 1;
    char status[48];
    (void)snprintf(status, sizeof(status), code < 0 ? "abnormal termination" : "exit %d", code);
    TestReportCase *current = progress->running ? &report->cases[progress->index] : NULL;
    const char *panic = progress->panic_code && (code == 1 || code == XR_ERROR_CORE_CLEANUP_PANIC_EXIT)
        ? report->diagnostic.data : NULL;
    size_t length = report->diagnostic.length;
    while (panic && length && panic[length - 1] == '\n') --length;
    if (current) current->status = panic && !progress->initializing ? TEST_REPORT_FAILED : TEST_REPORT_ERROR;
    else ++report->errors;
    TestReportBytes *cause = current ? &current->cause : &report->error;
    if (!panic || !current || progress->role != XR_XIR_TEST_ROLE_TEST || progress->initializing) {
        if (!test_interruption(cause, progress, current, status)) return false;
        if (panic && !test_report_text(cause, "\n")) return false;
    }
    if (panic && !test_report_write(cause, panic, length)) return false;
    if (jobs->options->quiet) return true;
    TestReportBytes *line = &run->diagnostics;
    return test_report_format(line, "xray test: %s: ", path) &&
        test_interruption(line, progress, current, status) &&
        test_report_format(line, ", %" PRIu64 " test(s) not run\n", run->counts.not_run);
}

static bool test_settle(TestJobs *jobs, TestFileRun *run, const char *path, FILE *journal, int code) {
    TestReportFile report = {.owner = &run->row, .error = {.resources = run->row.json.resources}};
    TestProgress progress = {0};
    uint8_t *bytes = NULL;
    if (fseek(journal, 0, SEEK_END) != 0) return false;
    long size = ftell(journal);
    if (size < 0 || (size_t)size > TEST_JOURNAL_LIMIT || fseek(journal, 0, SEEK_SET) != 0) return false;
    if (size && xr_compile_resources_alloc(run->row.json.resources, (size_t)size, (void **)&bytes)
            != XR_COMPILE_RESOURCE_OK) return false;
    bool okay = (!size || fread(bytes, 1, (size_t)size, journal) == (size_t)size) &&
        test_journal_read(bytes, (size_t)size, &report, &run->counts, &progress);
    if (okay && !progress.done) {
        /* The child has already said why its own standard output failed. */
        if (!jobs->piped && code == TEST_OUTPUT_FAILED) test_output_failed(NULL);
        okay = test_report_ended(jobs, run, &report, path, &progress, code);
    } else if (okay && code != 0) {
        /* A finished file can still fail while its process shuts down. */
        ++run->counts.failed;
        char message[80];
        (void)snprintf(message, sizeof(message), "the test process failed after its last test (exit %d)", code);
        test_report_suite_error(&report, message);
        if (!jobs->options->quiet) okay = test_report_format(&run->diagnostics, "xray test: %s: %s\n", path, message);
    }
    if (okay && jobs->report) okay = test_report_file_rows(&report, path);
    test_report_file_close(&report);
    xr_compile_resources_free(bytes);
    return okay && !run->row.failed;
}

static void test_run_claimed(TestJobs *jobs, int index) {
    TestFileRun *run = &jobs->runs[index];
    const char *path = jobs->files->paths[index];
    run->failed = !test_report_allocate(&run->row);
    if (!run->failed) {
        XrOsIoPolicy policy = xr_compile_io_policy(run->row.json.resources);
        run->output.resources = run->diagnostics.resources = run->row.json.resources;
        unsigned char random[16];
        char name[64] = "xray-test-", *location = NULL;
        size_t length = strlen(name);
        xr_random_bytes(random, sizeof(random));
        for (size_t i = 0; i < sizeof(random); ++i, length += 2)
            (void)snprintf(name + length, sizeof(name) - length, "%02x", random[i]);
        int code = -1;
        FILE *journal = xr_path_join_owned(&policy, jobs->temporary, name, &location) == XR_OS_IO_OK
            ? test_journal_create(location) : NULL;
        xr_compile_resources_free(location);
        run->failed = !journal || !test_run_process(jobs, run, path, journal, &code) || run->failed ||
            !test_settle(jobs, run, path, journal, code);
        if (journal && fclose(journal) != 0) run->failed = true;
    }
    if (run->failed || (jobs->options->fail_fast && run->counts.failed)) test_stop_jobs(jobs);
}

/* Append one file's outcome to the run. Callers take files in sorted order. */
static bool test_collect(TestJobs *jobs, int index, TestResults *results, TestReport *report) {
    TestFileRun *run = &jobs->runs[index];
    results->passed += run->counts.passed;
    results->failed += run->counts.failed;
    results->skipped += run->counts.skipped;
    results->executed += run->counts.executed;
    results->not_run += run->counts.not_run;
    if (run->diagnostics.length) (void)fwrite(run->diagnostics.data, 1, run->diagnostics.length, stderr);
    if (run->failed) xr_cli_error("test", "%s: cannot run or record the test process", jobs->files->paths[index]);
    else if (report && !report->failed && !test_report_append(report, &run->row)) report->failed = true;
    xr_compile_resources_free(run->output.data);
    xr_compile_resources_free(run->diagnostics.data);
    test_report_close(&run->row);
    return !run->failed;
}

static void *test_worker(void *context) {
    TestJobs *jobs = context;
    for (int i = test_claim_file(jobs); i >= 0; i = test_claim_file(jobs)) test_run_claimed(jobs, i);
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

static bool test_run_parallel(TestJobs *jobs, int count) {
    xr_thread_t *threads = xr_calloc((size_t)count, sizeof(*threads));
    if (!threads) {
        xr_cli_error("test", "cannot allocate test workers");
        return false;
    }
    /* Delay the first claim until the full pool can start. A partial start
     * closes the queue and joins its workers without executing any file. */
    xr_mutex_lock(&jobs->lock);
    int started = 0;
    while (started < count && xr_thread_create_ex(&threads[started], test_worker, jobs, TEST_WORKER_STACK_BYTES))
        ++started;
    bool completed = started == count;
    jobs->stop = !completed;
    xr_mutex_unlock(&jobs->lock);
    for (int i = 0; i < started; ++i) test_join_worker(threads[i]);
    if (!completed) xr_cli_error("test", "cannot start %d test workers", count);
    xr_free(threads);
    return completed;
}

/* The directory for temporary journals, as UTF-8. */
static bool test_temporary(const XrOsIoPolicy *policy, char **output) {
#if XR_OS_WINDOWS
    static const char *const names[] = {"TEMP", "TMP"};
    static const char fallback[] = ".";
#else
    static const char *const names[] = {"TMPDIR"};
    static const char fallback[] = "/tmp";
#endif
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        XrOsIoStatus status = xr_os_io_environment_get(policy, names[i], output);
        if (status == XR_OS_IO_OK && **output) return true;
        policy->free(policy->context, *output);
        *output = NULL;
        if (status != XR_OS_IO_OK && status != XR_OS_IO_NOT_FOUND) return false;
    }
    if (policy->alloc(policy->context, sizeof(fallback), (void **)output) != XR_OS_IO_OK) return false;
    memcpy(*output, fallback, sizeof(fallback));
    return true;
}

static bool test_run_files(const XrCliFileList *files, const TestOptions *options, int count,
    TestResults *results, TestReport *report) {
    if (count > files->count) count = files->count;
    if (count > TEST_MAX_JOBS) count = TEST_MAX_JOBS;
    const XrOsIoPolicy policy = xr_os_io_system_policy();
    TestJobs jobs = {.files = files, .options = options, .report = report != NULL,
        .piped = report || count > 1, .runs = xr_calloc((size_t)files->count, sizeof(*jobs.runs))};
    bool completed = jobs.runs && xr_os_io_self_exe_path(&policy, &jobs.executable) == XR_OS_IO_OK &&
        test_temporary(&policy, &jobs.temporary);
    if (!completed) xr_cli_error("test", "cannot prepare the test processes");
    xr_mutex_init(&jobs.lock);
    xr_mutex_init(&jobs.stdout_lock);
    if (completed && count > 1) {
        completed = test_run_parallel(&jobs, count);
        for (int i = 0; i < jobs.next; ++i) completed &= test_collect(&jobs, i, results, report);
    } else if (completed) {
        for (int i = test_claim_file(&jobs); i >= 0; i = test_claim_file(&jobs)) {
            test_run_claimed(&jobs, i);
            completed &= test_collect(&jobs, i, results, report);
        }
    }
    xr_mutex_destroy(&jobs.stdout_lock);
    xr_mutex_destroy(&jobs.lock);
    xr_free(jobs.temporary);
    xr_free(jobs.executable);
    xr_free(jobs.runs);
    return completed;
}
