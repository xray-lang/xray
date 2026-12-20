/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcmd_test_journal.inc.c - Progress that one test file's process leaves behind
 *
 * KEY CONCEPT:
 *   A panic, a crash or an explicit exit can end the process between any two
 *   records, so a record reaches the file before the code it announces runs.
 *   The writer and the reader are the same executable and share these layouts.
 */

typedef enum TestEventKind {
    TEST_EVENT_CASE = 1, /* a selected or skipped test in report order, then its name */
    TEST_EVENT_BEGIN,    /* the test at index is next */
    TEST_EVENT_ACTION,   /* index is the role, followed by the declaration name */
    TEST_EVENT_PANIC,    /* the child fills a fixed slot during its selected test */
    TEST_EVENT_DIAGNOSTIC, /* fatal reporter bytes, then the actual code */
    TEST_EVENT_INITIALIZATION, /* that code, when module initialization panicked */
    TEST_EVENT_END,      /* the test at index has its status, then the cause */
    TEST_EVENT_DONE      /* a TestFileOutcome, then the file's own error */
} TestEventKind;

typedef struct TestEvent {
    uint32_t kind, index, status, reserved;
    uint64_t length;
} TestEvent;

typedef struct TestFileOutcome {
    TestResults counts;
    uint32_t errors, source_status, source_stage, reserved;
} TestFileOutcome;

typedef struct TestJournal {
    FILE *stream;
    bool failed;
} TestJournal;

/* The supervisor owns the journal before it launches the file. The OS
 * reclaims it after the last process exits, including fatal output errors. */
static FILE *test_journal_create(const char *path) {
#if XR_OS_WINDOWS
    /* Exclusive creation, temporary storage and deletion on last close. */
    return xr_file_open(path, "w+bxTD");
#else
    int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return NULL;
    if (unlink(path) != 0) {
        close(fd);
        return NULL;
    }
    if (fd <= STDERR_FILENO) {
        int moved = fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        close(fd);
        if (moved < 0) return NULL;
        fd = moved;
    }
    FILE *stream = fdopen(fd, "r+b");
    if (!stream) close(fd);
    return stream;
#endif
}

static intptr_t test_journal_handle(FILE *stream) {
#if XR_OS_WINDOWS
    return _get_osfhandle(_fileno(stream));
#else
    return fileno(stream);
#endif
}

/* Each reader or writer takes its turn after the previous process has
 * flushed or exited. No descendant needs the original path. */
static FILE *test_journal_inherit(const char *number) {
    char *end = NULL;
    intmax_t value = strtoimax(number, &end, 10);
    if (end == number || *end || value <= 0 || value > INTPTR_MAX) return NULL;
#if XR_OS_WINDOWS
    int fd = _open_osfhandle((intptr_t)value, _O_BINARY | _O_RDWR);
    if (fd < 0) return NULL;
    FILE *stream = _fdopen(fd, "r+b");
    if (!stream) _close(fd);
#else
    if (value <= STDERR_FILENO || value > INT_MAX) return NULL;
    int fd = (int)value;
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) return NULL;
    FILE *stream = fdopen(fd, "r+b");
    if (!stream) close(fd);
#endif
    return stream;
}

/* Where a journal stopped. Text borrows the journal's bytes. */
typedef struct TestProgress {
    const char *name;
    size_t name_length;
    XrXirTestRole role;
    uint32_t panic_code;
    uint32_t index;
    bool running, initializing, done;
} TestProgress;

static void test_journal_write(TestJournal *journal, TestEvent event, const void *head, size_t head_length,
    const void *tail, size_t tail_length) {
    if (!journal->stream || journal->failed) return;
    event.length = (uint64_t)head_length + tail_length;
    if (fwrite(&event, sizeof(event), 1, journal->stream) != 1 ||
        (head_length && fwrite(head, 1, head_length, journal->stream) != head_length) ||
        (tail_length && fwrite(tail, 1, tail_length, journal->stream) != tail_length) ||
        fflush(journal->stream) != 0) journal->failed = true;
}

static void test_journal_cases(TestJournal *journal, const TestReportFile *file) {
    for (uint32_t i = 0; i < file->tests; ++i)
        test_journal_write(journal, (TestEvent){.kind=TEST_EVENT_CASE, .index=i, .status=file->cases[i].status},
            file->cases[i].name, file->cases[i].name_length, NULL, 0);
}

static void test_journal_begin(TestJournal *journal, uint32_t index) {
    test_journal_write(journal, (TestEvent){.kind=TEST_EVENT_BEGIN, .index=index}, NULL, 0, NULL, 0);
}

/* While the file process waits, only its expected-panic child may write
 * this slot. A missing or interrupted write cannot confirm a diagnostic. */
typedef struct TestPanicReceipt {
    uint32_t code, complement;
} TestPanicReceipt;

static long test_journal_reserve_panic(TestJournal *journal) {
    const TestPanicReceipt empty = {0};
    test_journal_write(journal, (TestEvent){.kind=TEST_EVENT_PANIC}, &empty, sizeof(empty), NULL, 0);
    long end = journal->failed ? -1 : ftell(journal->stream);
    if (end < (long)sizeof(empty)) journal->failed = true;
    return end;
}

static FILE *test_journal_open_panic(const char *number) {
    FILE *stream = test_journal_inherit(number);
    if (!stream) return NULL;
    TestEvent event;
    TestPanicReceipt slot;
    if (setvbuf(stream, NULL, _IONBF, 0) == 0 &&
        fseek(stream, -(long)(sizeof(event) + sizeof(slot)), SEEK_END) == 0 &&
        fread(&event, sizeof(event), 1, stream) == 1 &&
        event.kind == TEST_EVENT_PANIC && event.length == sizeof(slot) &&
        fread(&slot, sizeof(slot), 1, stream) == 1 && !slot.code && !slot.complement &&
        fseek(stream, -(long)sizeof(slot), SEEK_END) == 0) return stream;
    fclose(stream);
    return NULL;
}

static void test_journal_record_panic(void *context, uint32_t code) {
    const TestPanicReceipt slot = {code, ~code};
    (void)fwrite(&slot, sizeof(slot), 1, (FILE *)context);
}

/* Guest stderr and the runtime reporter share a stream. Preserve exactly
 * the reporter's bytes, and commit them only after a complete diagnostic. */
static void test_journal_diagnostic(void *context, const void *bytes, size_t length) {
    test_journal_write(context, (TestEvent){.kind=TEST_EVENT_DIAGNOSTIC}, bytes, length, NULL, 0);
}

static void test_journal_finish_diagnostic(void *context, uint32_t code) {
    test_journal_write(context, (TestEvent){.kind=TEST_EVENT_DIAGNOSTIC, .index=code}, NULL, 0, NULL, 0);
}

static void test_journal_finish_initialization(void *context, uint32_t code) {
    test_journal_write(context, (TestEvent){.kind=TEST_EVENT_INITIALIZATION, .index=code}, NULL, 0, NULL, 0);
}

static bool test_journal_confirm_panic(TestJournal *journal, long end, uint32_t expected) {
    TestPanicReceipt slot;
    FILE *stream = journal->stream;
    if (fseek(stream, 0, SEEK_END) != 0 || ftell(stream) != end ||
        fseek(stream, end - (long)sizeof(slot), SEEK_SET) != 0 ||
        fread(&slot, sizeof(slot), 1, stream) != 1 || fseek(stream, end, SEEK_SET) != 0) {
        journal->failed = true;
        return false;
    }
    return slot.code == expected && slot.complement == ~expected;
}

static void test_journal_action(TestJournal *journal, const XrLirTestPlanRole *action) {
    test_journal_write(journal, (TestEvent){.kind=TEST_EVENT_ACTION, .index=(uint32_t)action->role},
        action->name, action->name_length, NULL, 0);
}

static void test_journal_end(TestJournal *journal, uint32_t index, const TestReportCase *row) {
    test_journal_write(journal, (TestEvent){.kind=TEST_EVENT_END, .index=index, .status=row->status},
        row->cause.data, row->cause.length, NULL, 0);
}

static void test_journal_done(TestJournal *journal, const TestReportFile *file, TestResults counts) {
    const TestFileOutcome outcome = {.counts=counts, .errors=file->errors,
        .source_status=(uint32_t)file->source_status, .source_stage=(uint32_t)file->source_stage};
    test_journal_write(journal, (TestEvent){.kind=TEST_EVENT_DONE}, &outcome, sizeof(outcome),
        file->error.data, file->error.length);
}

/* Returns the next whole record; an interrupted last write is no record. */
static bool test_journal_next(const uint8_t *bytes, size_t size, size_t *offset, TestEvent *event,
    const char **payload) {
    if (size - *offset < sizeof(*event)) return false;
    memcpy(event, bytes + *offset, sizeof(*event));
    if (event->length > size - *offset - sizeof(*event)) return false;
    *payload = (const char *)bytes + *offset + sizeof(*event);
    *offset += sizeof(*event) + (size_t)event->length;
    return true;
}

/* Rebuild the file's rows from its journal. Case names keep borrowing bytes. */
static bool test_journal_read(const uint8_t *bytes, size_t size, TestReportFile *file, TestResults *counts,
    TestProgress *progress) {
    XrCompileResources *resources = file->owner->json.resources;
    TestEvent event;
    const char *payload;
    uint32_t cases = 0;
    for (size_t at = 0; test_journal_next(bytes, size, &at, &event, &payload);)
        cases += event.kind == TEST_EVENT_CASE;
    if (cases && xr_compile_resources_calloc(resources, cases, sizeof(*file->cases),
            (void **)&file->cases) != XR_COMPILE_RESOURCE_OK) return false;
    for (size_t at = 0; test_journal_next(bytes, size, &at, &event, &payload);) {
        const size_t length = (size_t)event.length;
        if (event.status > TEST_REPORT_SKIPPED || progress->done || progress->panic_code ||
            (file->diagnostic.length && event.kind != TEST_EVENT_DIAGNOSTIC &&
             event.kind != TEST_EVENT_INITIALIZATION)) return false;
        switch ((TestEventKind)event.kind) {
        case TEST_EVENT_CASE:
            if (event.index != file->tests) return false;
            file->cases[file->tests++] = (TestReportCase){payload, length,
                (TestReportStatus)event.status, {.resources = resources}};
            break;
        case TEST_EVENT_BEGIN:
            if (event.index >= file->tests) return false;
            *progress = (TestProgress){.index=event.index, .running=true};
            break;
        case TEST_EVENT_ACTION:
            if (!length || !event.index || event.index > XR_XIR_TEST_ROLE_AFTER_EACH ||
                event.index == XR_XIR_TEST_ROLE_SKIP) return false;
            if (event.index == XR_XIR_TEST_ROLE_TEST) {
                if (!progress->running) return false;
                const TestReportCase *row = &file->cases[progress->index];
                if (row->name_length != length || memcmp(row->name, payload, length)) return false;
            }
            progress->role = (XrXirTestRole)event.index;
            progress->name = payload;
            progress->name_length = length;
            break;
        case TEST_EVENT_PANIC:
            if (!progress->running || length != sizeof(TestPanicReceipt)) return false;
            break;
        case TEST_EVENT_DIAGNOSTIC:
            if (!progress->name) return false;
            if (event.index) {
                if (length || !file->diagnostic.length) return false;
                progress->panic_code = event.index;
            } else {
                file->diagnostic.resources = resources;
                if (!length || !test_report_write(&file->diagnostic, payload, length)) return false;
            }
            break;
        case TEST_EVENT_INITIALIZATION:
            if (!progress->name || !event.index || length || !file->diagnostic.length) return false;
            progress->panic_code = event.index;
            progress->initializing = true;
            break;
        case TEST_EVENT_END:
            if (event.index >= file->tests) return false;
            file->cases[event.index].status = (TestReportStatus)event.status;
            if (!test_report_write(&file->cases[event.index].cause, payload, length)) return false;
            *progress = (TestProgress){0};
            break;
        case TEST_EVENT_DONE: {
            TestFileOutcome outcome;
            if (length < sizeof(outcome)) return false;
            memcpy(&outcome, payload, sizeof(outcome));
            *counts = outcome.counts;
            file->errors = outcome.errors;
            file->source_status = (XrSourceCompileStatus)outcome.source_status;
            file->source_stage = (XrSourceCompileStage)outcome.source_stage;
            if (!test_report_write(&file->error, payload + sizeof(outcome), length - sizeof(outcome))) return false;
            progress->done = true;
            break;
        }
        default: return false;
        }
    }
    return true;
}
