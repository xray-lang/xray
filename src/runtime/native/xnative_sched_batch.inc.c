/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * The caller lends its context through one stack batch. The scheduler claims
 * each lane once. A lane then claims one short piece of the items after
 * another until none is left or the batch stops, and every lane retires before
 * return.
 */
typedef struct XrtBatch {
    struct XrtBatch *next;
    const XrtBatchRequest *request;
    uint32_t lanes, claimed, remaining;
    /* The first item that no lane has claimed, at or behind count at the end. */
    _Atomic(uint64_t) next_item;
    /* The task that waits for the batch, NULL for the root, and the host that
     * may withdraw the execution. Neither is heeded while cleanup code of the
     * caller masks its cancellation. */
    const XrtTask *task;
    const XrtHostExecutionControl *host;
    bool heeds;
    /* Set by the first lane that leaves work behind for a cancellation. */
    _Atomic(bool) cancelled;
    /* Where the caller sleeps, or NULL while it does not. */
    xr_cond_t *caller;
} XrtBatch;

/* The batch whose lane this thread runs. */
static XR_THREAD_LOCAL XrtBatch *batch_here;

typedef struct XrtBatchWork {
    XrtBatch *batch;
    uint32_t lane;
} XrtBatchWork;

/* Batch links, lane claims and completion share the core lock. A batch is
 * listed while it has lanes that no thread claimed. */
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

/* Whether the next checkpoint of the caller unwinds it. A lane that sees it
 * leaves items behind, so the batch as a whole does. */
static bool batch_cancelled(XrtBatch *batch) {
    if (!batch->heeds || !((batch->task && atomic_load_explicit(&batch->task->cancel_requested, memory_order_relaxed)) ||
        (batch->host && !batch->host->current(batch->host->context)))) return false;
    atomic_store_explicit(&batch->cancelled, true, memory_order_relaxed);
    return true;
}

/* How long a piece should take. A lane looks around between two of them. */
#define BATCH_PIECE_NS UINT64_C(200000)

/* Items may take a nanosecond or a second. The first piece is one item, and the
 * length of the next ones follows the time that the last one took. Close to
 * the end the pieces shrink, so that the lanes finish at about the same time. */
static void batch_run_lane(void *context) {
    const XrtBatchWork *work = context;
    XrtBatch *batch = work->batch;
    const XrtBatchRequest *request = batch->request;
    XrtScheduler *s = xrt_execution_tasks();
    for (uint64_t length = 1;;) {
        const uint64_t claimed = atomic_load_explicit(&batch->next_item, memory_order_relaxed);
        if (claimed >= request->count || batch_cancelled(batch)) return;
        const uint64_t share = batch->lanes == 1 ? request->count : (request->count - claimed) / (2 * batch->lanes) + 1;
        const uint64_t piece = length < share ? length : share;
        const uint64_t begin = atomic_fetch_add_explicit(&batch->next_item, piece, memory_order_relaxed);
        if (begin >= request->count) return;
        const uint64_t end = request->count - begin < piece ? request->count : begin + piece;
        const uint64_t since = xr_time_monotonic_ns();
        request->lane(request->context, work->lane, begin, end);
        XRT_PROVEN(xrt_exec_current()->status == XRT_STATUS_OK, "a batch callback neither throws nor is cancelled");
        /* A callback that asked may have cut its item short. */
        if (atomic_load_explicit(&batch->cancelled, memory_order_relaxed)) return;
        if (xr_time_monotonic_ns() - since >= BATCH_PIECE_NS) length = piece / 2 + piece % 2;
        else if (piece == length) length *= 2;
        /* With one lane no other thread need be free to run the tasks and
         * timers that wait, so the caller gives up its processor once its turn
         * is over. */
        if (batch->lanes == 1 && sched_turn_over(s)) return;
    }
}

/* Runs one lane under its own frame root and execution state, whatever the
 * thread was doing when it took the lane. */
static void batch_run(XrtSchedCore *m, XrtBatchWork work) {
    XrtExec *exec = xrt_exec_boundary();
    struct XrtReplacedError *const outer_replaced = exec->replaced;
    struct XrtUnwind *const outer_unwinding = exec->unwinding;
    exec->replaced = NULL;
    exec->unwinding = NULL;
    XrtManagedRoot *frames = NULL;
    XrtManagedRoot **previous = xrt_value_frame_root_bind(&frames);
    XRT_PROVEN(!batch_here, "a batch callback does not suspend, so it starts no batch");
    batch_here = work.batch;
    XrtExecutionFailure failure = {0};
    const bool completed = xrt_execution_task_guard(batch_run_lane, &work, &failure);
    batch_here = NULL;
    XR_CHECK(completed, "a batch lane returns");
    XR_CHECK(!frames || xrt_managed_root_destroy(&frames) == XRT_MANAGED_OK, "a batch lane retires its own frames");
    (void)xrt_value_frame_root_bind(previous);
    xrt_replaced_errors_drop(exec, NULL);
    xrt_unwinds_drop(exec, NULL);
    exec->replaced = outer_replaced;
    exec->unwinding = outer_unwinding;
    xrt_core_lock(m);
    if (!--work.batch->remaining && work.batch->caller) sched_signal(m, work.batch->caller, false);
    xrt_core_unlock(m);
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

XR_FUNC XrtManagedStatus xrt_sched_batch(XrtScheduler *s, XrtBatchRequest *request) {
    XRT_PROVEN(s && xrt_execution_tasks() == s && request && request->lane && request->workers >= 0 &&
        request->done <= request->count, "a batch runs on its own execution, with a lane body and counted items");
    XRT_PROVEN(!xrt_held_lock, "a callback of an OS lock does not suspend, so it starts no batch");
    if (request->done == request->count) return XRT_MANAGED_OK;
    const XrtTask *t = xrt_task_current(s);
    XrtBatch batch = {.request=request, .task=t, .host=xrt_execution_host_control(),
        .heeds=!xrt_sched_cancel_masked(s) && !(t && t->cancel_delivered)};
    atomic_init(&batch.next_item, request->done);
    atomic_init(&batch.cancelled, false);
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    XrtManagedStatus status = prepare(s);
    if (status != XRT_MANAGED_OK) {
        xrt_core_unlock(m);
        return status;
    }
    uint32_t lanes = m->proc_quota;
    if (request->workers && (uint64_t)request->workers < lanes) lanes = (uint32_t)request->workers;
    if (request->count - request->done < lanes) lanes = (uint32_t)(request->count - request->done);
    if (lanes > 1 && request->captures) {
        /* No other thread counts these values before the lanes are listed. */
        xrt_core_unlock(m);
        status = xrt_managed_publish(s->billing, request->captures);
        if (status != XRT_MANAGED_OK) return status;
        xrt_core_lock(m);
    }
    if (lanes == 1) sched_turn_start(s);
    batch.lanes = lanes;
    batch.claimed = 1;
    batch.remaining = lanes;
    if (lanes > 1) {
        if (m->batch_last) m->batch_last->next = &batch;
        else m->batch_first = &batch;
        m->batch_last = &batch;
        atomic_store_explicit(&m->batch_ready, true, memory_order_release);
    }
    xrt_core_unlock(m);
    if (lanes > 1) sched_published(s);
    batch_run(m, (XrtBatchWork){.batch=&batch});

    /* The caller's lane ended, so every item is claimed or the batch stops: the
     * lanes nobody claimed have no work, and only the claimed ones are waited
     * for. The caller never runs a lane of another batch meanwhile. That body
     * may wait for something this thread does after its call, such as reaching
     * a barrier, and this thread could not come to it from inside the body. */
    xrt_core_lock(m);
    if (batch.claimed < batch.lanes) {
        batch.remaining -= batch.lanes - batch.claimed;
        batch.claimed = batch.lanes;
        batch_unlist(m, &batch);
    }
    if (batch.remaining) {
        xr_cond_t done;
        xr_cond_init(&done);
        batch.caller = &done;
        do sched_wait(m, &done, 0); while (batch.remaining);
        /* The last lane signalled under the lock that this thread holds now. */
        xr_cond_destroy(&done);
    }
    xrt_core_unlock(m);
    request->cancelled = atomic_load_explicit(&batch.cancelled, memory_order_relaxed);
    if (!request->cancelled) {
        /* Every claimed piece has run. */
        const uint64_t next = atomic_load_explicit(&batch.next_item, memory_order_relaxed);
        request->done = next < request->count ? next : request->count;
    }
    return XRT_MANAGED_OK;
}

XR_FUNC int64_t xrt_sched_lanes(XrtScheduler *s, int64_t requested) {
    XRT_PROVEN(s && s == xrt_execution_tasks() && s->core && requested >= 0,
        "a checked worker count is asked of its own execution");
    xrt_core_lock(s->core);
    const int64_t quota = s->core->proc_quota;
    xrt_core_unlock(s->core);
    return requested && requested < quota ? requested : quota;
}

XRAY_API bool xrt_parallel_cancelled(uint32_t source_id) {
    (void)source_id;
    return batch_here && batch_cancelled(batch_here);
}

XRAY_API int64_t xrt_native_parallel_lanes(int64_t requested) {
    return xrt_sched_lanes(xrt_execution_tasks(), requested);
}

typedef struct XrtNativeBatch {
    const XrtFunction *body;
    XrtNativeBatchLane lane;
    int64_t start;
    uint32_t source;
} XrtNativeBatch;

static void native_batch_lane(void *context, uint32_t lane, uint64_t begin, uint64_t end) {
    const XrtNativeBatch *batch = context;
    batch->lane(batch->body, (XrtInlineValueHome){0}, lane, batch->start, begin, end, NULL, batch->source);
}

XRAY_API int64_t xrt_native_parallel_range(int64_t start, int64_t count, int64_t workers, int64_t done,
    XrtFunction body, XrtNativeBatchLane lane, uint32_t source) {
    XRT_PROVEN(lane && count >= 0 && done >= 0 && (!count || start <= INT64_MAX - (count - 1)),
        "a parallel range has a body and a count that Range keeps inside i64");
    XrtNativeBatch batch = {&body, lane, start, source};
    XrtBatchRequest request = {.count=(uint64_t)count, .done=(uint64_t)done, .workers=workers,
        .lane=native_batch_lane, .context=&batch, .captures=body.owner};
    XrtManagedStatus status = xrt_sched_batch(xrt_execution_tasks(), &request);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    return (int64_t)request.done;
}
