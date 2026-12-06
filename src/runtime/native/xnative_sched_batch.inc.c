/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * The caller lends its context through one stack batch. The scheduler
 * claims each contiguous lane once and retires them all before return.
 */
typedef struct XrtBatch {
    struct XrtBatch *next;
    XrtBatchLane callback;
    void *context;
    uint64_t count;
    uint32_t lanes, claimed, remaining;
    XrtExecutionFailure failure;
} XrtBatch;

typedef struct XrtBatchWork {
    XrtBatch *batch;
    uint32_t lane;
    bool cancelled;
} XrtBatchWork;

/* Batch links, claims, completion and failure ownership share the core lock. */
static XrtBatchWork batch_claim(XrtSchedCore *m) {
    XrtBatch *batch = m->batch_first;
    if (!batch) return (XrtBatchWork){0};
    XrtBatchWork work = {batch, batch->claimed++, batch->failure.kind != 0};
    if (batch->claimed == batch->lanes) {
        m->batch_first = batch->next;
        if (!m->batch_first) {
            m->batch_last = NULL;
            atomic_store_explicit(&m->batch_ready, false, memory_order_release);
        }
    }
    return work;
}

static void batch_run_lane(void *context) {
    XrtBatchWork *work = context;
    XrtBatch *batch = work->batch;
    uint64_t width = batch->count / batch->lanes;
    uint32_t extra = (uint32_t)(batch->count % batch->lanes);
    uint32_t lane = work->lane;
    uint64_t begin = lane * width + (lane < extra ? lane : extra);
    uint64_t end = begin + width + (lane < extra);
    batch->callback(batch->context, lane, begin, end);
}

/* A failure jumps only through a lane's private frame chain. Transfer the
 * first failure to the caller once every thread has retired its borrow. */
static void batch_run(XrtSchedCore *m, XrtBatchWork work) {
    XrtExecutionFailure failure = {0};
    if (!work.cancelled) {
        XrtManagedRoot *frames = NULL;
        XrtManagedRoot **previous = xrt_value_frame_root_bind(&frames);
        bool completed = xrt_execution_task_guard(batch_run_lane, &work, &failure);
        if (frames) {
            XR_CHECK(completed || xrt_managed_frame_unwind(frames, NULL) == XRT_MANAGED_OK,
                "a failing batch lane unwinds its own frames");
            XR_CHECK(xrt_managed_root_destroy(&frames) == XRT_MANAGED_OK,
                "a batch lane retires its own frames");
        }
        (void)xrt_value_frame_root_bind(previous);
    }
    xrt_core_lock(m);
    if (failure.kind && !work.batch->failure.kind) {
        work.batch->failure = failure;
        failure = (XrtExecutionFailure){0};
    }
    if (!--work.batch->remaining && !m->hold.solo) sched_signal(m, &m->joined, true);
    xrt_core_unlock(m);
    xrt_execution_failure_drop(&failure);
}

static XR_AINLINE bool sched_batch_work(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    if (XR_LIKELY(!atomic_load_explicit(&m->batch_ready, memory_order_acquire))) return false;
    xrt_core_lock(m);
    XrtBatchWork work = batch_claim(m);
    xrt_core_unlock(m);
    if (!work.batch) return false;
    (void)sched_found(s, self, NULL);
    /* A newly started runner may claim work before it ever spins. */
    if (atomic_load_explicit(&m->batch_ready, memory_order_acquire)) sched_wakep(s);
    sched_step_mark(self);
    batch_run(m, work);
    sched_step_end(s, self);
    return true;
}

XR_FUNC XrtManagedStatus xrt_sched_batch(XrtScheduler *s, uint64_t count, uint64_t grain,
    int64_t requested, XrtBatchLane callback, void *context, XrtExecutionFailure *failure) {
    if (!s || xrt_execution_tasks() != s || !grain || requested < 0 || !callback || !failure || failure->kind)
        return XRT_MANAGED_ARGUMENT;
    if (!count) return XRT_MANAGED_OK;
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    XrtManagedStatus status = prepare(s);
    if (status != XRT_MANAGED_OK) {
        xrt_core_unlock(m);
        return status;
    }
    uint32_t lanes = m->proc_quota;
    uint64_t groups = (count - 1) / grain + 1;
    if (requested && (uint64_t)requested < lanes) lanes = (uint32_t)requested;
    if (groups < lanes) lanes = (uint32_t)groups;
    XrtBatch batch = {.callback=callback, .context=context, .count=count, .lanes=lanes,
        .claimed=1, .remaining=lanes};
    if (lanes > 1) {
        if (m->batch_last) m->batch_last->next = &batch;
        else m->batch_first = &batch;
        m->batch_last = &batch;
        atomic_store_explicit(&m->batch_ready, true, memory_order_release);
    }
    xrt_core_unlock(m);
    if (lanes > 1) sched_published(s);
    batch_run(m, (XrtBatchWork){.batch=&batch});

    /* A lane may itself be a joiner. Claim posted lanes before parking, so
     * nested dispatch still has progress when every worker is joining. */
    xrt_core_lock(m);
    while (batch.remaining) {
        XrtBatchWork work = batch_claim(m);
        if (!work.batch) {
            sched_wait(m, &m->joined, 0);
            continue;
        }
        xrt_core_unlock(m);
        batch_run(m, work);
        xrt_core_lock(m);
    }
    xrt_core_unlock(m);
    *failure = batch.failure;
    return XRT_MANAGED_OK;
}

typedef struct XrtParallelRange {
    int64_t start;
    void (*body)(uintptr_t, int64_t);
    uintptr_t environment;
} XrtParallelRange;

static void parallel_range_lane(void *context, uint32_t lane, uint64_t begin, uint64_t end) {
    (void)lane;
    const XrtParallelRange *range = context;
    for (uint64_t offset = begin; offset < end; ++offset)
        range->body(range->environment, range->start + (int64_t)offset);
}

XRAY_API void xrt_native_parallel_range(int64_t start, int64_t count, int64_t workers,
    void (*body)(uintptr_t, int64_t), uintptr_t environment, uint32_t source) {
    if (!body || count < 0 || (count && start > INT64_MAX - (count - 1)))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtParallelRange range = {start, body, environment};
    XrtExecutionFailure failure = {0};
    XrtManagedStatus status = xrt_sched_batch(xrt_execution_tasks(), (uint64_t)count, 128, workers,
        parallel_range_lane, &range, &failure);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (failure.kind) xrt_execution_rethrow_take(&failure);
}
