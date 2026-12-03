/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */

enum { SCHEDULER_TRACE_CAPACITY = 131072 };

typedef struct XrtSchedulerTraceRow {
    uint64_t submitted, started, thread;
    uint32_t source;
    bool scalar, pool;
} XrtSchedulerTraceRow;

static bool scheduler_trace_requested(void) {
#if XR_OS_WINDOWS
    char buffer[2];
    size_t length = 0;
    return getenv_s(&length, buffer, sizeof(buffer), "XRAY_SCHEDULER_TRACE") == 0 &&
        length == sizeof(buffer) && buffer[0] == '1';
#else
    const char *setting = getenv("XRAY_SCHEDULER_TRACE");
    return setting && strcmp(setting, "1") == 0;
#endif
}

static void scheduler_trace_prepare(XrtSingleScheduler *s) {
    if (!scheduler_trace_requested()) return;
    size_t size = SCHEDULER_TRACE_CAPACITY * sizeof(*s->trace);
    void *storage = NULL;
    if (xrt_managed_metadata_allocate(s->billing, size, &storage) != XRT_MANAGED_OK) {
        fputs("scheduler trace: allocation failed\n", stderr);
        return;
    }
    memset(storage, 0, size);
    s->trace = storage;
}

static XrtSchedulerTraceRow *scheduler_trace_row(XrtSingleScheduler *s, XrtTaskId id) {
    if (!s->trace || id > SCHEDULER_TRACE_CAPACITY) return NULL;
    return &s->trace[id - 1];
}

static void scheduler_trace_submit(XrtSingleScheduler *s, const XrtSingleTask *task) {
    XrtSchedulerTraceRow *row = scheduler_trace_row(s, task->id);
    if (!row) return;
    row->source = task->start.source_id;
    row->scalar = task->isolated_scalar || task->parallel_atomic;
    row->submitted = xr_time_monotonic_ns();
}

/* Publication hands one fixed row to a single executor. A pool executor
 * cannot reenter as an ordinary step, and joins precede trace collection. */
static void scheduler_trace_start(XrtSchedulerTraceRow *row, bool pool) {
    if (!row || row->started) return;
    row->started = xr_time_monotonic_ns();
    row->thread = xr_thread_current_id();
    row->pool = pool;
}

static void scheduler_trace_dispose(XrtSingleScheduler *s) {
    if (!s->trace) return;
    fprintf(stderr, "scheduler trace 1 %u %u\n", s->last_id, (unsigned)SCHEDULER_TRACE_CAPACITY);
    XrtTaskId count = s->last_id < SCHEDULER_TRACE_CAPACITY ? s->last_id : SCHEDULER_TRACE_CAPACITY;
    for (XrtTaskId i = 0; i < count; ++i) {
        const XrtSchedulerTraceRow *row = &s->trace[i];
        if (!row->submitted) continue;
        fprintf(stderr, "scheduler task %u %u %u %" PRIu64 " %" PRIu64 " %" PRIu64 " %u\n",
            i + 1, row->source, (unsigned)row->scalar, row->submitted, row->started, row->thread, (unsigned)row->pool);
    }
    xrt_managed_metadata_free(s->billing, s->trace, SCHEDULER_TRACE_CAPACITY * sizeof(*s->trace));
}
