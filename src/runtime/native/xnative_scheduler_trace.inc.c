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

typedef struct XrtSchedulerTraceCompletion {
    uint64_t finished, thread;
} XrtSchedulerTraceCompletion;

typedef enum XrtSchedulerTraceMode {
    SCHEDULER_TRACE_OFF, SCHEDULER_TRACE_STARTS, SCHEDULER_TRACE_COMPLETIONS
} XrtSchedulerTraceMode;

static XrtSchedulerTraceMode scheduler_trace_mode(void) {
#if XR_OS_WINDOWS
    char buffer[sizeof("completion")];
    size_t length = 0;
    const char *setting = getenv_s(&length, buffer, sizeof(buffer), "XRAY_SCHEDULER_TRACE") == 0 && length
        ? buffer : NULL;
#else
    const char *setting = getenv("XRAY_SCHEDULER_TRACE");
#endif
    if (setting && strcmp(setting, "completion") == 0) return SCHEDULER_TRACE_COMPLETIONS;
    return setting && strcmp(setting, "1") == 0 ? SCHEDULER_TRACE_STARTS : SCHEDULER_TRACE_OFF;
}

static void scheduler_trace_prepare(XrtSingleScheduler *s) {
    XrtSchedulerTraceMode mode = scheduler_trace_mode();
    if (mode == SCHEDULER_TRACE_OFF) return;
    size_t size = SCHEDULER_TRACE_CAPACITY * sizeof(*s->trace);
    void *storage = NULL;
    if (xrt_managed_metadata_allocate(s->billing, size, &storage) != XRT_MANAGED_OK) {
        fputs("scheduler trace: allocation failed\n", stderr);
        return;
    }
    if (mode == SCHEDULER_TRACE_COMPLETIONS) {
        size_t completion_size = SCHEDULER_TRACE_CAPACITY * sizeof(*s->trace_completions);
        void *completions = NULL;
        if (xrt_managed_metadata_allocate(s->billing, completion_size, &completions) != XRT_MANAGED_OK) {
            xrt_managed_metadata_free(s->billing, storage, size);
            fputs("scheduler trace: completion allocation failed\n", stderr);
            return;
        }
        memset(completions, 0, completion_size);
        s->trace_completions = completions;
    }
    memset(storage, 0, size);
    s->trace = storage;
}

static XrtSchedulerTraceRow *scheduler_trace_row(XrtSingleScheduler *s, XrtTaskId id) {
    if (!s->trace || !id || id > SCHEDULER_TRACE_CAPACITY) return NULL;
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

/* The owner publishes completion before waking any observer on either queue. */
static void scheduler_trace_complete(XrtSingleScheduler *s, const XrtSingleTask *task) {
    if (!s->trace_completions || task->private_event || task->id > SCHEDULER_TRACE_CAPACITY) return;
    XrtSchedulerTraceCompletion *completion = &s->trace_completions[task->id - 1];
    completion->finished = xr_time_monotonic_ns();
    completion->thread = xr_thread_current_id();
}

static void scheduler_trace_dispose(XrtSingleScheduler *s) {
    if (!s->trace) return;
    fprintf(stderr, "scheduler trace %u %u %u\n", s->trace_completions ? 2u : 1u,
        s->last_id, (unsigned)SCHEDULER_TRACE_CAPACITY);
    XrtTaskId count = s->last_id < SCHEDULER_TRACE_CAPACITY ? s->last_id : SCHEDULER_TRACE_CAPACITY;
    for (XrtTaskId i = 0; i < count; ++i) {
        const XrtSchedulerTraceRow *row = &s->trace[i];
        if (!row->submitted) continue;
        fprintf(stderr, "scheduler task %u %u %u %" PRIu64 " %" PRIu64 " %" PRIu64 " %u\n",
            i + 1, row->source, (unsigned)row->scalar, row->submitted, row->started, row->thread, (unsigned)row->pool);
        if (s->trace_completions) {
            const XrtSchedulerTraceCompletion *completion = &s->trace_completions[i];
            fprintf(stderr, "scheduler completion %u %" PRIu64 " %" PRIu64 "\n",
                i + 1, completion->finished, completion->thread);
        }
    }
    if (s->trace_completions)
        xrt_managed_metadata_free(s->billing, s->trace_completions, SCHEDULER_TRACE_CAPACITY * sizeof(*s->trace_completions));
    xrt_managed_metadata_free(s->billing, s->trace, SCHEDULER_TRACE_CAPACITY * sizeof(*s->trace));
}
