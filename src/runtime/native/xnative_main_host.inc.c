/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_main_host.inc.c - Bounded main-domain dispatch under a foreign loop
 *
 * KEY CONCEPT:
 *   While a foreign loop owns the entry thread, the entry holds no
 *   processor. Main-domain work makes the loop post a drain; each drain
 *   takes the entry's dedicated processor, runs main-domain tasks for its
 *   budget and puts the processor aside again. A post is made by whichever thread made the
 *   work ready, after it has let the scheduler lock go, so the loop may take
 *   its own locks inside the post.
 */

typedef struct XrtMainFailure {
    XrtExecutionFailure error;
    bool pending;
} XrtMainFailure;

typedef struct XrtMainHost {
    XrtHostLoop loop;
    XrtMainFailure failure;
    /* Signalled under the runtime's events mutex when a post returns. */
    xr_cond_t change;
    unsigned posts;
    bool posted, draining, quitting, detaching;
} XrtMainHost;

static XR_THREAD_LOCAL bool main_host_callback;

static bool main_host_ready(const XrtScheduler *s) {
    const XrtSchedCore *m = s->core;
    return m->host->failure.pending || s->main_first || m->failed ||
        atomic_load_explicit(&s->foreign_releases, memory_order_relaxed) || s->fault != XRT_MANAGED_OK;
}

/* Under the lock: decides a post for ready work. The holder makes it after
 * its outermost release. */
static void main_host_offer(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    XrtMainHost *host = m->host;
    if (XR_LIKELY(!host) || host->posted || host->draining || host->quitting || host->detaching ||
        !main_host_ready(s)) return;
    host->posted = true;
    ++host->posts;
    m->hold.post_owed = true;
}

/* Runs without the scheduler lock; the host outlives every post in flight. */
static void main_host_post(XrtSchedCore *m) {
    XrtMainHost *host = m->host;
    XrtHostLoop loop = host->loop;
    bool nested = main_host_callback;
    main_host_callback = true;
    loop.post(loop.ctx);
    main_host_callback = nested;
    xrt_core_lock(m);
    --host->posts;
    sched_signal(m, &host->change, true);
    xrt_core_unlock(m);
}

static void main_park_failure(XrtMainFailure *slot, XrtExecutionFailure *owned) {
    if (slot->pending) xrt_execution_failure_drop(owned);
    else {
        slot->error = *owned;
        slot->pending = true;
        *owned = (XrtExecutionFailure){0};
    }
}

/* Under the lock: the foreign loop gets the entry thread back, which then
 * watches no timer. One it armed is another runner's to run. */
static void main_host_yield(XrtScheduler *s) {
    XrtRunner *self = &s->core->entry;
    if (self->proc) (void)sched_give_proc(s, self);
    if (xrt_sched_timer_pending(s)) sched_wakep(s);
    if (XR_UNLIKELY(atomic_load_explicit(&s->core->unwatched, memory_order_relaxed))) sched_hold(s, self);
}

XRAY_API XrtStatus xrt_main_install(const XrtHostLoop *loop) {
    XrtScheduler *s = xrt_execution_tasks();
    uint64_t thread = xr_thread_current_id();
    XR_CHECK(loop && loop->post && loop->quit && s && thread && !main_host_callback &&
        xrt_execution_root_driver(s) && !xrt_task_current(s) && !s->disposing &&
        s->core->entry_thread == thread && (!s->main_thread || s->main_thread == thread),
        "the execution driver installs the host loop");
    XrtSchedCore *m = s->core;
    XR_CHECK(!m->host, "only one host loop owns the main thread");
    void *memory = NULL;
    XrtManagedStatus status = prepare(s);
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(s->billing, sizeof(XrtMainHost), &memory);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, 0);
    XrtMainHost *host = memory;
    *host = (XrtMainHost){.loop=*loop};
    xr_cond_init(&host->change);
    xrt_core_lock(m);
    status = sched_main_dedicate(s);
    if (status != XRT_MANAGED_OK) {
        xrt_core_unlock(m);
        xr_cond_destroy(&host->change);
        xrt_managed_metadata_free(s->billing, host, sizeof(*host));
        xrt_fatal_managed(xrt_exec_current(), status, 0);
    }
    s->main_thread = thread;
    m->host = host;
    /* The loop sleeps outside the scheduler, so another thread that releases
     * a task asks it for a callback under the lock. */
    sched_leave_solo(m);
    main_host_yield(s);
    main_host_offer(s);
    xrt_core_unlock(m);
    return XRT_STATUS_OK;
}

static XrtStatus main_host_status(XrtScheduler *s) {
    XrtExec *exec = xrt_exec_current();
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    bool failed = m->failed && m->failure.kind;
    xrt_core_unlock(m);
    if (failed) return sched_fail_worker(exec, s);
    if (s->fault != XRT_MANAGED_OK) xrt_fatal_managed(exec, s->fault, 0);
    xrt_sched_drain_releases(s);
    return XRT_STATUS_OK;
}

static void main_host_dispatch(void *context) {
    XrtScheduler *s = context;
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    /* Due timers first, as on the entry's own drive. */
    if (s->main_first && sched_claimable(s)) (void)xrt_sched_timer_run(s);
    XrtTask *t = s->main_first ? claim_main_ready(s) : NULL;
    xrt_core_unlock(m);
    if (!t) return;
    /* A host drains inside the caller's execution, whose cleanup can already
     * be unwinding. The task neither sees nor ends those chains. */
    XrtExec *exec = xrt_exec_boundary();
    struct XrtReplacedError *const outer_replaced = exec->replaced;
    struct XrtUnwind *const outer_unwinding = exec->unwinding;
    exec->replaced = NULL;
    exec->unwinding = NULL;
    if (run_one(s, t)) {
        xrt_replaced_errors_drop(exec, NULL);
        xrt_unwinds_drop(exec, NULL);
    }
    exec->replaced = outer_replaced;
    exec->unwinding = outer_unwinding;
}

typedef struct XrtMainDrain {
    XrtScheduler *scheduler;
    const XrtMainHost *host;
    uint64_t start, budget;
} XrtMainDrain;

static bool main_host_more(const XrtMainDrain *drain) {
    XrtScheduler *s = drain->scheduler;
    xrt_core_lock(s->core);
    bool more = s->main_first && s->fault == XRT_MANAGED_OK && !drain->host->failure.pending;
    xrt_core_unlock(s->core);
    return more;
}

static void main_host_drive(void *context) {
    const XrtMainDrain *drain = context;
    XrtScheduler *s = drain->scheduler;
    if (main_host_status(s) != XRT_STATUS_OK) return;
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    dispatch->driving = true;
    while (main_host_more(drain)) {
        XrtExecutionFailure failure = {0};
        if (!xrt_execution_task_guard(main_host_dispatch, s, &failure) && !sched_task_caught(s, &failure)) {
            dispatch->driving = false;
            (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
            return;
        }
        uint64_t now = xr_time_monotonic_ns();
        if (!drain->start || now < drain->start || now - drain->start >= drain->budget) break;
    }
    dispatch->driving = false;
    if (!drain->host->failure.pending) (void)main_host_status(s);
}

XRAY_API bool xrt_main_drain(uint64_t budget_ns) {
    XrtScheduler *s = xrt_execution_tasks();
    if (main_host_callback || !s || !s->main_thread || s->main_thread != xr_thread_current_id())
        return false;
    XrtSchedCore *m = s->core;
    XrtRunner *self = &m->entry;
    xrt_core_lock(m);
    XrtMainHost *host = m->host;
    if (!host || host->draining || host->quitting || host->detaching) {
        xrt_core_unlock(m);
        return false;
    }
    host->posted = false;
    if (!main_host_ready(s)) {
        xrt_core_unlock(m);
        return false;
    }
    host->draining = true;
    runner_self_set(self);
    (void)sched_reclaim_proc(s, self);
    xrt_core_unlock(m);

    XrtMainDrain drain = {s, host, xr_time_monotonic_ns(), budget_ns};
    XrtExecutionFailure failure = {0};
    XrtTaskDispatch dispatch = {.scheduler=s};
    XrtTaskDispatch *previous_dispatch = xrt_task_dispatch;
    xrt_task_dispatch = &dispatch;
    if (!host->failure.pending && !xrt_execution_task_guard(main_host_drive, &drain, &failure))
        main_park_failure(&host->failure, &failure);
    XR_CHECK(!dispatch.task, "the host drain retires its last task activation");
    xrt_task_dispatch = previous_dispatch;

    xrt_core_lock(m);
    bool completed = !host->failure.pending;
    bool remains = completed && s->main_first;
    s->root_cancel_mask = false;
    main_host_yield(s);
    host->draining = false;
    host->quitting = !completed;
    XrtHostLoop loop = host->loop;
    if (completed) main_host_offer(s);
    xrt_core_unlock(m);
    if (!completed) {
        main_host_callback = true;
        loop.quit(loop.ctx);
        main_host_callback = false;
    }
    return remains;
}

XRAY_API XrtStatus xrt_main_uninstall(void) {
    XrtScheduler *s = xrt_execution_tasks();
    XR_CHECK(!main_host_callback && s && s->main_thread == xr_thread_current_id(),
        "the execution driver uninstalls its host loop");
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    XrtMainHost *host = m->host;
    XR_CHECK(host && !host->draining, "uninstall follows the foreign loop return");
    host->detaching = true;
    while (host->posts) sched_wait(m, &host->change, 0);
    m->host = NULL;
    runner_self_set(&m->entry);
    if (!m->entry.proc) (void)sched_reclaim_proc(s, &m->entry);
    xrt_core_unlock(m);
    XrtMainFailure failure = host->failure;
    xr_cond_destroy(&host->change);
    xrt_managed_metadata_free(s->billing, host, sizeof(*host));
    if (failure.pending) return xrt_fail_rethrow_take(xrt_exec_current(), &failure.error);
    return main_host_status(s);
}

XR_FUNC void xrt_sched_require_host_uninstalled(const XrtScheduler *s) {
    XR_CHECK(!s->core->host, "the foreign host loop uninstalls before its execution returns");
}
