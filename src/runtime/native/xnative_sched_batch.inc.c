/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * The caller lends its context through one stack batch. The scheduler
 * claims each lane once; a lane then claims logical blocks one at a time
 * until none is left, and every lane retires before return.
 */
/* One block of a batch: the block's number and its item range. */
typedef void (*XrtBatchBlock)(void *context, uint32_t lane, uint32_t block, uint64_t begin, uint64_t end);

typedef struct XrtBatch {
    struct XrtBatch *next;
    XrtBatchBlock callback;
    void *context;
    uint64_t count;
    uint32_t blocks, lanes, claimed, remaining;
    /* The dispatching thread holds an OS lock until the batch returns. */
    bool held;
    /* The next unstarted block, and whether a lane has failed: lanes read
     * both without the core lock between blocks. */
    _Atomic(uint32_t) next_block;
    _Atomic(bool) failed;
    XrtExecutionFailure failure;
    /* Where the caller sleeps, or NULL while it does not. */
    xr_cond_t *caller;
} XrtBatch;

typedef struct XrtBatchWork {
    XrtBatch *batch;
    uint32_t lane;
} XrtBatchWork;

/* Batch links, lane claims, completion and failure ownership share the core
 * lock. A batch is listed while it has lanes that no thread claimed. */
static void batch_unlist(XrtSchedCore *m, XrtBatch *batch) {
    XrtBatch *before = NULL;
    for (XrtBatch *at = m->batch_first; at != batch; at = at->next) before = at;
    if (before) before->next = batch->next;
    else m->batch_first = batch->next;
    if (m->batch_last == batch) m->batch_last = before;
    if (!m->batch_first) atomic_store_explicit(&m->batch_ready, false, memory_order_release);
}

static XrtBatchWork batch_claim(XrtSchedCore *m) {
    XrtBatch *batch = m->batch_first;
    if (!batch) return (XrtBatchWork){0};
    XrtBatchWork work = {batch, batch->claimed++};
    if (batch->claimed == batch->lanes) batch_unlist(m, batch);
    return work;
}

/* A lane runs blocks in the order it claims them and stops at the first
 * failure of any lane: the batch result is not delivered after one. A block
 * that fails returns with its failure pending in the lane's own activation,
 * so the lane reads its status before it claims another. */
static void batch_run_lane(void *context) {
    XrtBatchWork *work = context;
    XrtBatch *batch = work->batch;
    const uint64_t width = batch->count / batch->blocks;
    const uint32_t extra = (uint32_t)(batch->count % batch->blocks);
    while (!atomic_load_explicit(&batch->failed, memory_order_acquire)) {
        const uint32_t block = atomic_fetch_add_explicit(&batch->next_block, 1, memory_order_relaxed);
        if (block >= batch->blocks) break;
        const uint64_t begin = block * width + (block < extra ? block : extra);
        batch->callback(batch->context, work->lane, block, begin, begin + width + (block < extra));
        if (xrt_exec_current()->status != XRT_STATUS_OK) break;
    }
}

/* A callback's failure unwinds the frames opened by that callback. */
static void batch_guard(XrtSynchronousRoot callback, void *context, XrtExecutionFailure *failure) {
    XrtManagedRoot *frames = NULL;
    XrtManagedRoot **previous = xrt_value_frame_root_bind(&frames);
    const bool completed = xrt_execution_task_guard(callback, context, failure);
    if (frames) {
        XR_CHECK(completed || xrt_managed_frame_unwind(frames, NULL) == XRT_MANAGED_OK,
            "a failing batch callback unwinds its own frames");
        XR_CHECK(xrt_managed_root_destroy(&frames) == XRT_MANAGED_OK,
            "a batch callback retires its own frames");
    }
    (void)xrt_value_frame_root_bind(previous);
}

/* Transfer the first failure once every thread has retired its borrow. */
static void batch_run(XrtSchedCore *m, XrtBatchWork work) {
    XrtExecutionFailure failure = {0};
    XrtExec *exec = xrt_exec_boundary();
    struct XrtReplacedError *const outer_replaced = exec->replaced;
    struct XrtUnwind *const outer_unwinding = exec->unwinding;
    exec->replaced = NULL;
    exec->unwinding = NULL;
    /* Every lane runs under the lock its dispatcher holds, on whichever thread
     * it lands, so what a lane may wait for does not depend on the thread. */
    const int64_t outer_held = xrt_held_lock;
    XR_DCHECK(work.batch->held || !outer_held, "a thread that holds an OS lock runs only its own lanes");
    if (work.batch->held) xrt_held_lock = XRT_HELD_LOCK_OTHER;
    batch_guard(batch_run_lane, &work, &failure);
    xrt_held_lock = outer_held;
    if (failure.kind) atomic_store_explicit(&work.batch->failed, true, memory_order_release);
    xrt_replaced_errors_drop(exec, NULL);
    xrt_unwinds_drop(exec, NULL);
    exec->replaced = outer_replaced;
    exec->unwinding = outer_unwinding;
    xrt_core_lock(m);
    if (failure.kind && !work.batch->failure.kind) {
        work.batch->failure = failure;
        failure = (XrtExecutionFailure){0};
    }
    if (!--work.batch->remaining && work.batch->caller) sched_signal(m, work.batch->caller, false);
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

static XrtManagedStatus sched_batch(XrtScheduler *s, XrtBatch *batch,
    int64_t requested, XrtExecutionFailure *failure) {
    XRT_PROVEN(s && xrt_execution_tasks() == s && requested >= 0 && batch->callback &&
        failure && !failure->kind, "a batch runs on its own execution with a lane body and an empty failure");
    if (!batch->count) return XRT_MANAGED_OK;
    batch->blocks = batch->count < XRT_BATCH_BLOCKS ? (uint32_t)batch->count : XRT_BATCH_BLOCKS;
    atomic_init(&batch->next_block, 0);
    atomic_init(&batch->failed, false);
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    XrtManagedStatus status = prepare(s);
    if (status != XRT_MANAGED_OK) {
        xrt_core_unlock(m);
        return status;
    }
    uint32_t lanes = m->proc_quota;
    if (requested && (uint64_t)requested < lanes) lanes = (uint32_t)requested;
    if (batch->blocks < lanes) lanes = batch->blocks;
    batch->lanes = lanes;
    batch->claimed = 1;
    batch->remaining = lanes;
    batch->held = xrt_held_lock != 0;
    if (lanes > 1) {
        if (m->batch_last) m->batch_last->next = batch;
        else m->batch_first = batch;
        m->batch_last = batch;
        atomic_store_explicit(&m->batch_ready, true, memory_order_release);
    }
    xrt_core_unlock(m);
    if (lanes > 1) sched_published(s);
    batch_run(m, (XrtBatchWork){.batch=batch});

    /* The caller's lane ended, so every block has started or a lane failed:
     * the lanes nobody claimed have no work, and only the claimed ones are
     * waited for. The caller never runs a lane of another batch meanwhile. That
     * body may wait for something this thread does after its call, such as
     * releasing a lock or reaching a barrier, and this thread could not come to
     * it from inside the body. */
    xrt_core_lock(m);
    if (batch->claimed < batch->lanes) {
        batch->remaining -= batch->lanes - batch->claimed;
        batch->claimed = batch->lanes;
        batch_unlist(m, batch);
    }
    if (batch->remaining) {
        xr_cond_t done;
        xr_cond_init(&done);
        batch->caller = &done;
        do sched_wait(m, &done, 0); while (batch->remaining);
        /* The last lane signalled under the lock that this thread holds now. */
        xr_cond_destroy(&done);
    }
    xrt_core_unlock(m);
    *failure = batch->failure;
    return XRT_MANAGED_OK;
}

typedef struct XrtBatchCallback {
    XrtBatchLane lane;
    void *context;
} XrtBatchCallback;

static void batch_lane_block(void *context, uint32_t lane, uint32_t block, uint64_t begin, uint64_t end) {
    (void)block;
    const XrtBatchCallback *callback = context;
    callback->lane(callback->context, lane, begin, end);
}

XR_FUNC XrtManagedStatus xrt_sched_batch(XrtScheduler *s, uint64_t count,
    int64_t requested, XrtBatchLane callback, void *context, XrtExecutionFailure *failure) {
    XRT_PROVEN(callback, "a batch names its lane body");
    XrtBatchCallback lane = {callback, context};
    XrtBatch batch = {.callback=batch_lane_block, .context=&lane, .count=count};
    return sched_batch(s, &batch, requested, failure);
}

typedef struct XrtBatchWordPartials {
    const XrtBatchWordReduce *request;
    uint32_t count;
    int64_t result;
    int64_t values[XRT_BATCH_BLOCKS];
} XrtBatchWordPartials;

static void batch_reduce_block(void *context, uint32_t lane, uint32_t block, uint64_t begin, uint64_t end) {
    XrtBatchWordPartials *partials = context;
    XR_DCHECK(block < XRT_BATCH_BLOCKS && begin < end, "each reduction block is one nonempty span");
    partials->values[block] = partials->request->lane(partials->request->context, lane, begin, end);
}

/* initial enters once, then each block partial in block order. */
static void batch_reduce_merge(void *context) {
    XrtBatchWordPartials *partials = context;
    const XrtBatchWordReduce *request = partials->request;
    int64_t result = request->initial;
    /* A combine that fails returns with its failure pending. */
    for (uint32_t block = 0; block < partials->count; ++block) {
        result = request->combine(request->context, result, partials->values[block]);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return;
    }
    partials->result = result;
}

XR_FUNC XrtManagedStatus xrt_sched_reduce_word(XrtScheduler *scheduler, const XrtBatchWordReduce *request,
    int64_t *result, XrtExecutionFailure *failure) {
    XRT_PROVEN(request && result && request->lane && request->combine,
        "a word reduction names its lane body, its combiner and its output");
    XrtBatchWordPartials partials;
    partials.request = request;
    XrtBatch batch = {.callback=batch_reduce_block, .context=&partials, .count=request->count};
    XrtManagedStatus status = sched_batch(scheduler, &batch, request->requested, failure);
    if (status != XRT_MANAGED_OK || failure->kind) return status;
    if (!batch.blocks) {
        *result = request->initial;
        return XRT_MANAGED_OK;
    }
    /* Joining publishes all partials before the caller visits them. */
    partials.count = batch.blocks;
    batch_guard(batch_reduce_merge, &partials, failure);
    if (!failure->kind) *result = partials.result;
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
    XRT_PROVEN(body && count >= 0 && (!count || start <= INT64_MAX - (count - 1)),
        "a parallel range has a body and a count that Range keeps inside i64");
    XrtParallelRange range = {start, body, environment};
    XrtExecutionFailure failure = {0};
    XrtManagedStatus status = xrt_sched_batch(xrt_execution_tasks(), (uint64_t)count, workers,
        parallel_range_lane, &range, &failure);
    (void)xrt_execution_batch_end(status, &failure, source);
}

#include "xnative_sched_plan.inc.c"
