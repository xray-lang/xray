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
    TEST_EVENT_ACTION,   /* an action is next, then its "@role name" */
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

/* Where a journal stopped. Text borrows the journal's bytes. */
typedef struct TestProgress {
    const char *action;
    size_t action_length;
    uint32_t index;
    bool running, done;
} TestProgress;

static void test_journal_write(TestJournal *journal, TestEvent event, const void *head, size_t head_length,
    const void *tail, size_t tail_length) {
    if (!journal->stream) return;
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

static void test_journal_action(TestJournal *journal, const char *role, const char *name, size_t length) {
    char head[24];
    int written = snprintf(head, sizeof(head), "@%s ", role);
    if (written > 0 && (size_t)written < sizeof(head))
        test_journal_write(journal, (TestEvent){.kind=TEST_EVENT_ACTION}, head, (size_t)written, name, length);
    else journal->failed = true;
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
        if (event.status > TEST_REPORT_SKIPPED || progress->done) return false;
        switch ((TestEventKind)event.kind) {
        case TEST_EVENT_CASE:
            if (event.index != file->tests) return false;
            file->cases[file->tests++] = (TestReportCase){payload, length,
                (TestReportStatus)event.status, {.resources = resources}};
            break;
        case TEST_EVENT_BEGIN:
            if (event.index >= file->tests) return false;
            progress->index = event.index;
            progress->running = true;
            break;
        case TEST_EVENT_ACTION:
            progress->action = payload;
            progress->action_length = length;
            break;
        case TEST_EVENT_END:
            if (event.index >= file->tests) return false;
            file->cases[event.index].status = (TestReportStatus)event.status;
            if (!test_report_write(&file->cases[event.index].cause, payload, length)) return false;
            progress->running = false;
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
