/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_multi.inc.c - MULTI runners under one scheduler lock
 *
 * KEY CONCEPT:
 *   Guest code runs on any runner without an execution-wide right. A runner
 *   holds the scheduler lock only to claim a ready task and to settle its
 *   step. The root stays on the entry thread and runs only main-domain tasks
 *   while it waits: an ordinary step could block in a foreign call and hold
 *   the root with it. It takes an ordinary task only when no worker can.
 *   A worker inside a foreign call stops counting as active, and another
 *   worker takes its place while ready tasks wait.
 */

enum { MULTI_TIMER_POLL_NS = 1000000 };
/* The monitor samples twice this far apart before it calls a foreign call
 * long, and backs off to the maximum while nothing can be retaken. */
enum { MULTI_MONITOR_MIN_NS = 20000, MULTI_MONITOR_MAX_NS = 10000000 };
/* A worker's call counter is odd inside a foreign call. The monitor marks a
 * long call retaken, and the returning worker gives its place back. */
#define MULTI_CALL_RETAKEN UINT32_C(0x80000000)

typedef struct XrtMultiWorker {
    xr_thread_t thread;
    struct XrtMultiWorker *next;
    XrtSingleScheduler *scheduler;
    _Atomic(uint32_t) calls;
    /* The monitor's previous sample, read and written under the lock. */
    uint32_t seen;
} XrtMultiWorker;

struct XrtMultiRuntime {
    xr_mutex_t lock;
    _Atomic(uint64_t) owner;
    uint32_t depth;
    /* Idle workers wait on work, surplus workers on spare, the root on main,
     * the monitor on monitor. */
    xr_cond_t work, spare, main, monitor;
    xr_thread_t monitor_thread;
    uint64_t monitor_sleep_ns;
    /* Serializes the ordinary steps of an execution whose tasks share one
     * interpreter owner. Taken before the scheduler lock, never under it. */
    xr_mutex_t serial;
    XrtExecutionLoan loan;
    XrtMultiWorker *workers;
    const XrtSingleTask *main_until;
    XrtExecutionFailure failure;
    unsigned started, idle, wakes, spares, spare_wakes, running, in_call, thread_cap;
    bool closing, failed, main_waiting, main_drain, monitor_started, monitor_kicked;
};

static XR_THREAD_LOCAL bool multi_serial_held;
static XR_THREAD_LOCAL XrtMultiWorker *multi_self;

XR_FUNC void xrt_multi_lock(XrtMultiRuntime *m) {
    uint64_t self = xr_thread_current_id();
    if (atomic_load_explicit(&m->owner, memory_order_relaxed) == self) {
        XR_CHECK(m->depth < UINT32_MAX, "scheduler lock nesting stays bounded");
        ++m->depth;
        return;
    }
    xr_mutex_lock(&m->lock);
    atomic_store_explicit(&m->owner, self, memory_order_relaxed);
    m->depth = 1;
}

XR_FUNC void xrt_multi_unlock(XrtMultiRuntime *m) {
    XR_DCHECK(atomic_load_explicit(&m->owner, memory_order_relaxed) == xr_thread_current_id() && m->depth,
        "only the holder releases the scheduler lock");
    if (--m->depth) return;
    atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
    xr_mutex_unlock(&m->lock);
}

XR_FUNC bool xrt_multi_lock_held(const XrtMultiRuntime *m) {
    return m && atomic_load_explicit(&m->owner, memory_order_relaxed) == xr_thread_current_id();
}

XR_FUNC uint32_t xrt_single_lock_depth(const XrtSingleScheduler *s) {
    const XrtMultiRuntime *m = s ? s->multi : NULL;
    return xrt_multi_lock_held(m) ? m->depth : 0;
}

/* Called only at a failure landing on the thread that unwound. */
XR_FUNC void xrt_single_lock_unwind(XrtSingleScheduler *s, uint32_t depth) {
    XrtMultiRuntime *m = s ? s->multi : NULL;
    if (!xrt_multi_lock_held(m)) {
        XR_CHECK(!depth, "a landing never loses the scheduler hold it entered with");
        return;
    }
    XR_CHECK(m->depth >= depth, "a landing never regains a released scheduler hold");
    if (m->depth == depth) return;
    m->depth = depth ? depth : 1;
    if (!depth) xrt_multi_unlock(m);
}

/* The caller holds the lock exactly once; the wait releases it completely. */
static void multi_wait(XrtMultiRuntime *m, xr_cond_t *cond, uint64_t timeout_ns) {
    XR_CHECK(m->depth == 1, "a runner waits only at its outermost scheduler hold");
    atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
    m->depth = 0;
    if (timeout_ns) (void)xr_cond_wait_for_ns(cond, &m->lock, timeout_ns);
    else xr_cond_wait(cond, &m->lock);
    atomic_store_explicit(&m->owner, xr_thread_current_id(), memory_order_relaxed);
    m->depth = 1;
}

/* A pending timer bounds every idle wait. A fake clock has no system wake. */
static uint64_t multi_timer_wait_ns(XrtSingleScheduler *s) {
    if (!xrt_single_timer_pending(s)) return 0;
    uint64_t now = xr_time_monotonic_ns();
    uint64_t wake = xrt_single_timer_next_system_wake(s, now);
    if (!wake) return MULTI_TIMER_POLL_NS;
    return wake > now ? wake - now : 1;
}

static void multi_wake_main(XrtMultiRuntime *m) {
    if (m->main_waiting) xr_cond_signal(&m->main);
}

static unsigned multi_active(const XrtMultiRuntime *m) {
    return m->started - m->in_call - m->spares;
}

static void multi_finished(XrtSingleScheduler *s, const XrtSingleTask *t) {
    XrtMultiRuntime *m = s->multi;
    if (m->main_waiting && m->main_until == t) xr_cond_signal(&m->main);
}

static void *multi_worker(void *context);
static void *multi_monitor(void *context);

/* A sleeping monitor learns of new demand at most once per sleep. */
static void multi_wake_monitor(XrtMultiRuntime *m) {
    if (!m->monitor_started || m->monitor_kicked || m->monitor_sleep_ns <= MULTI_MONITOR_MIN_NS) return;
    m->monitor_kicked = true;
    xr_cond_signal(&m->monitor);
}

/* Restore a surplus worker before creating a thread. The new thread cannot
 * claim anything before the caller releases the lock. */
static bool multi_add_worker(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (m->closing || m->failed || multi_active(m) >= s->requested_workers) return false;
    if (m->spares > m->spare_wakes) {
        ++m->spare_wakes;
        xr_cond_signal(&m->spare);
        return true;
    }
    if (m->started >= m->thread_cap) return false;
    void *memory = NULL;
    if (xrt_managed_metadata_allocate(s->billing, sizeof(XrtMultiWorker), &memory) != XRT_MANAGED_OK) return false;
    XrtMultiWorker *worker = memory;
    *worker = (XrtMultiWorker){.scheduler=s};
    atomic_init(&worker->calls, 0);
    if (!xr_thread_create(&worker->thread, multi_worker, worker)) {
        xrt_managed_metadata_free(s->billing, worker, sizeof(*worker));
        return false;
    }
    worker->next = m->workers;
    m->workers = worker;
    ++m->started;
    /* Without a monitor long calls go uncompensated; the workers still run. */
    if (!m->monitor_started) {
        m->monitor_sleep_ns = MULTI_MONITOR_MAX_NS;
        m->monitor_started = xr_thread_create(&m->monitor_thread, multi_monitor, s);
    }
    return true;
}

XR_FUNC void xrt_multi_ready(XrtSingleScheduler *s, const XrtSingleTask *t) {
    XrtMultiRuntime *m = s->multi;
    XR_DCHECK(xrt_multi_lock_held(m), "a ready task is published under the scheduler lock");
    if (!t || t->affinity_main) {
        multi_wake_main(m);
        return;
    }
    if (m->idle > m->wakes) {
        ++m->wakes;
        xr_cond_signal(&m->work);
        return;
    }
    if (multi_add_worker(s)) return;
    multi_wake_main(m);
    multi_wake_monitor(m);
}

static XrtManagedStatus multi_prepare(XrtSingleScheduler *s) {
    if (s->multi) return XRT_MANAGED_OK;
    XR_CHECK(s->requested_workers >= 2 && xrt_execution_tasks() == s,
        "a MULTI runtime starts on a thread bound to its execution");
    if (!s->values || s->disposing) return XRT_MANAGED_ARGUMENT;
    if (s->fault != XRT_MANAGED_OK) return s->fault;
    /* The runtime is the execution's own machinery, like its thread stacks:
     * starting it charges nothing to the guest's managed budget. */
    XrtMultiRuntime *m = xr_calloc(1, sizeof(*m));
    if (!m) return XRT_MANAGED_OOM;
    XrtBlockingLimits limits = blocking_limits(s->blocking_limits);
    *m = (XrtMultiRuntime){.loan=xrt_execution_loan_capture(),
        .thread_cap=s->requested_workers + limits.initial};
    XR_CHECK(m->loan.tasks == s, "the MULTI runtime captures its own execution");
    atomic_init(&m->owner, 0);
    xr_mutex_init(&m->lock);
    xr_mutex_init(&m->serial);
    xr_cond_init(&m->work);
    xr_cond_init(&m->spare);
    xr_cond_init(&m->main);
    xr_cond_init(&m->monitor);
    s->multi = m;
    return XRT_MANAGED_OK;
}

static void multi_release_serial(XrtMultiRuntime *m) {
    if (!multi_serial_held) return;
    multi_serial_held = false;
    xr_mutex_unlock(&m->serial);
}

static void multi_acquire_serial(XrtMultiRuntime *m) {
    XR_CHECK(!multi_serial_held && !xrt_multi_lock_held(m), "the serial turn precedes the scheduler lock");
    xr_mutex_lock(&m->serial);
    multi_serial_held = true;
}

/* The root of a serialized execution runs guest code under the serial turn
 * and gives it up only while it waits. */
XR_FUNC void xrt_single_serialize_tasks(XrtSingleScheduler *s) {
    if (!s) return;
    s->serial_tasks = true;
    if (s->multi && !multi_serial_held) multi_acquire_serial(s->multi);
}

/* The execution's worker count is fixed here, before its root runs: every
 * later operation follows the MULTI path exactly when the runtime exists. */
XR_FUNC XrtManagedStatus xrt_single_start(XrtSingleScheduler *s) {
    return s && s->requested_workers >= 2 ? multi_prepare(s) : XRT_MANAGED_OK;
}

/* Settle a failed step. The failure left guest code, so neither lock is held
 * unless a runtime operation unwound through one, which is a defect. */
static bool multi_task_caught(XrtSingleScheduler *s, XrtExecutionFailure *failure) {
    XrtMultiRuntime *m = s->multi;
    XR_CHECK(!xrt_multi_lock_held(m), "a failure never unwinds through the scheduler lock");
    multi_release_serial(m);
    xrt_multi_lock(m);
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    bool ran = dispatch && dispatch->task;
    bool caught = task_caught(s, failure);
    if (ran) {
        --m->running;
        if (m->main_drain && !m->running) multi_wake_main(m);
    }
    xrt_multi_unlock(m);
    return caught;
}

static bool scheduler_task_caught(XrtSingleScheduler *s, XrtExecutionFailure *failure) {
    return s->multi ? multi_task_caught(s, failure) : task_caught(s, failure);
}

/* A worker above the active target parks until a foreign call or a closing
 * execution needs it again. */
static bool multi_surplus(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (multi_active(m) <= s->requested_workers || m->closing) return false;
    ++m->spares;
    multi_wait(m, &m->spare, 0);
    --m->spares;
    if (m->spare_wakes) --m->spare_wakes;
    return true;
}

static void multi_idle(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    ++m->idle;
    multi_wait(m, &m->work, multi_timer_wait_ns(s));
    --m->idle;
    if (m->wakes) --m->wakes;
}

static bool multi_claimable(const XrtSingleScheduler *s) {
    return s->fault == XRT_MANAGED_OK && !s->unobserved && !s->multi->failed;
}

static void multi_worker_steps(void *context) {
    XrtSingleScheduler *s = context;
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    while (!m->closing) {
        if (multi_surplus(s)) continue;
        if (multi_claimable(s) && s->first) {
            run_one(s, claim_ready(&s->first, &s->last));
            continue;
        }
        if (multi_claimable(s) && xrt_single_timer_due(s)) {
            xrt_single_timer_step(s, false);
            continue;
        }
        multi_idle(s);
    }
    xrt_multi_unlock(m);
}

static bool multi_worker_caught(void *context, XrtExecutionFailure *failure) {
    return multi_task_caught(context, failure);
}

static void multi_worker_loop(void *context) {
    XrtExecutionFailure failure = {0};
    xrt_execution_loop(multi_worker_steps, multi_worker_caught, context, &failure);
}

static bool multi_worker_escaped(void *context, XrtExecutionFailure *failure) {
    (void)context;
    (void)failure;
    return false;
}

/* A failure that no task receives ends this worker and fails the execution
 * through its root, the only thread that may leave the execution. */
static void *multi_worker(void *context) {
    XrtMultiWorker *self = context;
    XrtSingleScheduler *s = self->scheduler;
    XrtMultiRuntime *m = s->multi;
    XrtTaskDispatch dispatch = {.scheduler=s,.driving=true,.worker=true};
    XR_CHECK(!xrt_task_dispatch, "a worker begins with no active dispatch");
    xrt_task_dispatch = &dispatch;
    multi_self = self;
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_loan_run(&m->loan, multi_worker_loop, multi_worker_escaped, s, &failure);
    xrt_task_dispatch = NULL;
    multi_self = NULL;
    if (!completed) {
        xrt_multi_lock(m);
        if (!m->failed) {
            m->failure = failure;
            m->failed = true;
        } else xrt_execution_failure_drop(&failure);
        xr_cond_broadcast(&m->main);
        xrt_multi_unlock(m);
    }
    return NULL;
}

static XR_NORET void multi_rethrow(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    XrtExecutionFailure failure = m->failure;
    m->failure = (XrtExecutionFailure){0};
    xrt_multi_unlock(m);
    XR_CHECK(failure.kind, "a failed worker leaves its failure for the root");
    xrt_execution_rethrow_take(&failure);
}

static bool drive_done(const XrtSingleScheduler *s, const XrtSingleTask *until, bool root);
static bool bound_here(const XrtSingleScheduler *s);

/* The root, or the attached main thread, drives until its wait completes.
 * It runs main-domain tasks and leaves ordinary ones to the workers unless
 * none can be started. Without a target it drains: it returns once nothing
 * is queued, running or timed. */
static XrtManagedStatus multi_drive(XrtSingleScheduler *s, XrtSingleTask *until, bool root) {
    XrtMultiRuntime *m = s->multi;
    bool drain = !until && !root;
    bool serial = multi_serial_held;
    multi_release_serial(m);
    xrt_multi_lock(m);
    XR_CHECK(m->depth == 1, "the root drives outside every scheduler operation");
    while (s->fault == XRT_MANAGED_OK && !m->failed && !drive_done(s, until, root)) {
        if (s->unobserved && bound_here(s)) break;
        if (s->main_first) {
            run_one(s, claim_ready(&s->main_first, &s->main_last));
            continue;
        }
        if (s->first && !s->unobserved && !multi_active(m) && !multi_add_worker(s)) {
            run_one(s, claim_ready(&s->first, &s->last));
            continue;
        }
        if (xrt_single_timer_due(s)) {
            xrt_single_timer_step(s, false);
            continue;
        }
        if (drain && !m->running && !s->first && !xrt_single_timer_pending(s)) break;
        m->main_waiting = true;
        m->main_until = until;
        m->main_drain = drain;
        multi_wait(m, &m->main, multi_timer_wait_ns(s));
        m->main_waiting = false;
        m->main_until = NULL;
        m->main_drain = false;
    }
    XrtManagedStatus status = s->fault;
    bool failed = m->failed && m->failure.kind;
    xrt_multi_unlock(m);
    if (failed) multi_rethrow(s);
    if (serial) multi_acquire_serial(m);
    return status;
}

static bool multi_has_runnable(const XrtSingleScheduler *s) {
    const XrtMultiRuntime *m = s->multi;
    return m->running || s->first || xrt_single_timer_pending(s);
}

/* Retire every worker before the scheduler records they reference. A worker
 * finishes the step it is running; a parked surplus worker wakes to leave. */
static void multi_dispose(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (!m) return;
    multi_release_serial(m);
    xrt_multi_lock(m);
    m->closing = true;
    xr_cond_broadcast(&m->work);
    xr_cond_broadcast(&m->spare);
    xr_cond_signal(&m->monitor);
    xrt_multi_unlock(m);
    if (m->monitor_started)
        XR_CHECK(xr_thread_join(m->monitor_thread, NULL) == 0, "retire the monitor before its execution");
    while (m->workers) {
        XrtMultiWorker *worker = m->workers;
        XR_CHECK(xr_thread_join(worker->thread, NULL) == 0, "retire every MULTI worker before its execution");
        m->workers = worker->next;
        xrt_managed_metadata_free(s->billing, worker, sizeof(*worker));
    }
    xrt_execution_failure_drop(&m->failure);
    xr_cond_destroy(&m->monitor);
    xr_cond_destroy(&m->main);
    xr_cond_destroy(&m->spare);
    xr_cond_destroy(&m->work);
    xr_mutex_destroy(&m->serial);
    xr_mutex_destroy(&m->lock);
    s->multi = NULL;
    xr_free(m);
}

/* A foreign call keeps its thread and its task, and its serial turn, if
 * any, passes on. A call that may block costs its worker two stores of its
 * own counter; the monitor gives its place to another worker only once the
 * call has lasted. A call declared to block gives its place at once. The
 * root never counts as a worker, so its calls are not compensated. */
static void multi_blocking_enter(XrtSingleScheduler *s, XrtBlockingCall *call) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiWorker *self = multi_self;
    call->multi = m;
    call->serial = multi_serial_held;
    multi_release_serial(m);
    if (!self || self->scheduler != s) return;
    call->worker = self;
    if (call->policy == XRT_BLOCKING_EXTERN_MAY) {
        uint32_t calls = atomic_load_explicit(&self->calls, memory_order_relaxed);
        XR_DCHECK(!(calls & 1u), "foreign calls on one worker do not nest");
        atomic_store_explicit(&self->calls, calls + 1u, memory_order_release);
        return;
    }
    call->eager = true;
    xrt_multi_lock(m);
    ++m->in_call;
    if (s->first && m->idle <= m->wakes) (void)multi_add_worker(s);
    xrt_multi_unlock(m);
}

static void multi_blocking_leave(XrtBlockingCall *call) {
    XrtMultiRuntime *m = call->multi;
    XrtMultiWorker *self = call->worker;
    bool given = call->eager;
    call->multi = NULL;
    call->worker = NULL;
    call->eager = false;
    if (self && !given) {
        uint32_t calls = atomic_load_explicit(&self->calls, memory_order_relaxed) & ~MULTI_CALL_RETAKEN;
        uint32_t next = (calls + 1u) & ~MULTI_CALL_RETAKEN;
        given = atomic_exchange_explicit(&self->calls, next, memory_order_acq_rel) & MULTI_CALL_RETAKEN;
    }
    if (given) {
        xrt_multi_lock(m);
        XR_CHECK(m->in_call, "only a published foreign call returns");
        --m->in_call;
        xrt_multi_unlock(m);
    }
    if (call->serial) {
        call->serial = false;
        multi_acquire_serial(m);
    }
}

/* Gives the place of each worker stuck in one foreign call since the last
 * sample to another worker, while ready tasks find no idle one. */
static bool multi_monitor_tick(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    bool demand = s->first && m->idle <= m->wakes && !m->failed;
    bool calling = false;
    unsigned retaken = 0;
    for (XrtMultiWorker *w = m->workers; w; w = w->next) {
        uint32_t calls = atomic_load_explicit(&w->calls, memory_order_relaxed);
        bool open = (calls & 1u) && !(calls & MULTI_CALL_RETAKEN);
        if (open && demand && calls == w->seen &&
            atomic_compare_exchange_strong_explicit(&w->calls, &calls, calls | MULTI_CALL_RETAKEN,
                memory_order_relaxed, memory_order_relaxed)) {
            ++m->in_call;
            ++retaken;
            calls |= MULTI_CALL_RETAKEN;
            open = false;
        }
        calling = calling || open;
        w->seen = calls;
    }
    while (retaken-- && s->first && m->idle <= m->wakes && multi_add_worker(s)) {}
    return demand && calling;
}

static void *multi_monitor(void *context) {
    XrtSingleScheduler *s = context;
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    while (!m->closing) {
        bool hot = multi_monitor_tick(s);
        uint64_t sleep = m->monitor_sleep_ns;
        m->monitor_sleep_ns = hot ? MULTI_MONITOR_MIN_NS :
            sleep >= MULTI_MONITOR_MAX_NS / 2 ? MULTI_MONITOR_MAX_NS : sleep * 2;
        m->monitor_kicked = false;
        multi_wait(m, &m->monitor, m->monitor_sleep_ns);
    }
    xrt_multi_unlock(m);
    return NULL;
}

/* Leave the scheduler for one step. Returns whether the step takes the
 * execution's serial interpreter turn. */
static bool multi_step_begin(XrtSingleScheduler *s, const XrtSingleTask *t) {
    XrtMultiRuntime *m = s->multi;
    XR_CHECK(m->depth == 1, "a step starts outside every scheduler operation");
    ++m->running;
    bool serial = s->serial_tasks && !t->isolated_scalar;
    xrt_multi_unlock(m);
    if (serial) multi_acquire_serial(m);
    return serial;
}

static void multi_step_end(XrtSingleScheduler *s, bool serial) {
    XrtMultiRuntime *m = s->multi;
    if (serial) multi_release_serial(m);
    xrt_multi_lock(m);
}

static void multi_step_settled(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    --m->running;
    if (m->main_drain && !m->running) multi_wake_main(m);
}
