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
 *   takes a processor back, runs main-domain tasks for its budget and lends
 *   the processor out again. A post is made by whichever thread made the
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
    bool posted, draining, quitting, detaching, serial;
} XrtMainHost;

static XR_THREAD_LOCAL bool main_host_callback;

static bool main_host_ready(const XrtScheduler *s) {
    const XrtMultiRuntime *m = s->multi;
    return m->host->failure.pending || s->main_first || s->unobserved || m->failed ||
        s->fault != XRT_MANAGED_OK;
}

/* Under the lock: decides a post for ready work. The post itself waits for
 * the outermost release on this thread. */
static void main_host_offer(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    XrtMainHost *host = m->host;
    if (XR_LIKELY(!host) || host->posted || host->draining || host->quitting || host->detaching ||
        !main_host_ready(s)) return;
    XR_CHECK(!multi_post_owed || multi_post_owed == m, "a thread owes posts to one host loop at a time");
    host->posted = true;
    ++host->posts;
    multi_post_owed = m;
}

/* Runs without the scheduler lock; the host outlives every post in flight. */
static void main_host_post(XrtMultiRuntime *m) {
    multi_post_owed = NULL;
    XrtMainHost *host = m->host;
    XrtHostLoop loop = host->loop;
    bool nested = main_host_callback;
    main_host_callback = true;
    loop.post(loop.ctx);
    main_host_callback = nested;
    xrt_multi_lock(m);
    --host->posts;
    multi_signal(m, &host->change, true);
    xrt_multi_unlock(m);
}

static void main_park_failure(XrtMainFailure *slot, XrtExecutionFailure *owned) {
    if (slot->pending) xrt_execution_failure_drop(owned);
    else {
        slot->error = *owned;
        slot->pending = true;
        *owned = (XrtExecutionFailure){0};
    }
}

XRAY_API void xrt_main_install(const XrtHostLoop *loop) {
    XrtScheduler *s = xrt_execution_tasks();
    uint64_t thread = xr_thread_current_id();
    XR_CHECK(loop && loop->post && loop->quit && s && s->multi && thread && !main_host_callback &&
        xrt_execution_root_driver(s) && !xrt_task_current(s) && !s->disposing &&
        s->multi->entry_thread == thread && (!s->main_thread || s->main_thread == thread),
        "the execution driver installs the host loop");
    XrtMultiRuntime *m = s->multi;
    XR_CHECK(!m->host, "only one host loop owns the main thread");
    void *memory = NULL;
    XrtManagedStatus status = prepare(s);
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(s->billing, sizeof(XrtMainHost), &memory);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, 0);
    XrtMainHost *host = memory;
    *host = (XrtMainHost){.loop=*loop, .serial=multi_serial_held};
    xr_cond_init(&host->change);
    multi_release_serial(m);
    xrt_multi_lock(m);
    s->main_thread = thread;
    m->host = host;
    if (m->entry.proc) (void)multi_give_proc(s, &m->entry);
    main_host_offer(s);
    xrt_multi_unlock(m);
}

static void main_host_raise(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    bool failed = m->failed && m->failure.kind;
    xrt_multi_unlock(m);
    if (failed) multi_rethrow(s);
    if (s->fault != XRT_MANAGED_OK) xrt_native_managed_failure(s->fault, 0);
    raise_unobserved(s);
}

static void main_host_dispatch(void *context) {
    XrtScheduler *s = context;
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    XrtTask *t = s->main_first ? claim_ready(&s->main_first, &s->main_last) : NULL;
    xrt_multi_unlock(m);
    if (t) run_one(s, t);
}

typedef struct XrtMainDrain {
    XrtScheduler *scheduler;
    const XrtMainHost *host;
    uint64_t start, budget;
} XrtMainDrain;

static bool main_host_more(const XrtMainDrain *drain) {
    XrtScheduler *s = drain->scheduler;
    xrt_multi_lock(s->multi);
    bool more = s->main_first && s->fault == XRT_MANAGED_OK && !s->unobserved && !drain->host->failure.pending;
    xrt_multi_unlock(s->multi);
    return more;
}

static void main_host_drive(void *context) {
    const XrtMainDrain *drain = context;
    XrtScheduler *s = drain->scheduler;
    main_host_raise(s);
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    dispatch->driving = true;
    while (main_host_more(drain)) {
        XrtExecutionFailure failure = {0};
        if (!xrt_execution_task_guard(main_host_dispatch, s, &failure) && !multi_task_caught(s, &failure))
            xrt_execution_rethrow_take(&failure);
        uint64_t now = xr_time_monotonic_ns();
        if (!drain->start || now < drain->start || now - drain->start >= drain->budget) break;
    }
    dispatch->driving = false;
    if (!drain->host->failure.pending) main_host_raise(s);
}

XRAY_API bool xrt_main_drain(uint64_t budget_ns) {
    XrtScheduler *s = xrt_execution_tasks();
    if (main_host_callback || !s || !s->multi || !s->main_thread || s->main_thread != xr_thread_current_id())
        return false;
    XrtMultiRuntime *m = s->multi;
    XrtMultiWorker *self = &m->entry;
    xrt_multi_lock(m);
    XrtMainHost *host = m->host;
    if (!host || host->draining || host->quitting || host->detaching) {
        xrt_multi_unlock(m);
        return false;
    }
    host->posted = false;
    if (!main_host_ready(s)) {
        xrt_multi_unlock(m);
        return false;
    }
    host->draining = true;
    multi_self = self;
    (void)multi_reclaim_proc(s, self);
    xrt_multi_unlock(m);

    XrtMainDrain drain = {s, host, xr_time_monotonic_ns(), budget_ns};
    XrtExecutionFailure failure = {0};
    XrtTaskDispatch dispatch = {.scheduler=s};
    XrtTaskDispatch *previous_dispatch = xrt_task_dispatch;
    xrt_task_dispatch = &dispatch;
    if (!host->failure.pending && !xrt_execution_task_guard(main_host_drive, &drain, &failure))
        main_park_failure(&host->failure, &failure);
    XR_CHECK(!dispatch.task, "the host drain retires its last task activation");
    xrt_task_dispatch = previous_dispatch;
    multi_release_serial(m);

    xrt_multi_lock(m);
    bool completed = !host->failure.pending;
    bool remains = completed && s->main_first;
    s->root_cancel_mask = false;
    if (self->proc) (void)multi_give_proc(s, self);
    host->draining = false;
    host->quitting = !completed;
    XrtHostLoop loop = host->loop;
    if (completed) main_host_offer(s);
    xrt_multi_unlock(m);
    if (!completed) {
        main_host_callback = true;
        loop.quit(loop.ctx);
        main_host_callback = false;
    }
    return remains;
}

XRAY_API void xrt_main_uninstall(void) {
    XrtScheduler *s = xrt_execution_tasks();
    XR_CHECK(!main_host_callback && s && s->multi && s->main_thread == xr_thread_current_id(),
        "the execution driver uninstalls its host loop");
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    XrtMainHost *host = m->host;
    XR_CHECK(host && !host->draining, "uninstall follows the foreign loop return");
    host->detaching = true;
    while (host->posts) multi_wait(m, &host->change, 0);
    m->host = NULL;
    multi_self = &m->entry;
    if (!m->entry.proc) (void)multi_reclaim_proc(s, &m->entry);
    xrt_multi_unlock(m);
    bool serial = host->serial;
    XrtMainFailure failure = host->failure;
    xr_cond_destroy(&host->change);
    xrt_managed_metadata_free(s->billing, host, sizeof(*host));
    if (serial && multi_serial(s)) multi_acquire_serial(m);
    if (failure.pending) xrt_execution_rethrow_take(&failure.error);
    main_host_raise(s);
}

XR_FUNC void xrt_sched_require_host_uninstalled(const XrtScheduler *s) {
    XR_CHECK(!s->multi || !s->multi->host, "the foreign host loop uninstalls before its execution returns");
}
