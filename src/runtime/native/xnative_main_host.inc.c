/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_main_host.inc.c - Bounded main-domain dispatch under a foreign loop
 *
 * KEY CONCEPT:
 *   The foreign loop holds the detached driver strand. Each drain borrows the
 *   scheduler lease without exposing that strand to a worker or reentering the
 *   suspended driver. Host callbacks run without the pool mutex.
 */

static void main_host_offer(XrtBlockingPool *pool) {
    XrtSingleScheduler *s = pool->execution.tasks;
    if (!pool->host->failure.pending && blocking_demand(s) && !blocking_ensure_monitor(pool))
        s->fault = XRT_MANAGED_OOM;
    blocking_offer(pool,0);
    blocking_notify_all(pool);
    blocking_host_post(pool);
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
    XrtSingleScheduler *s = xrt_execution_tasks();
    uint64_t thread = xr_thread_current_id();
    XR_CHECK(loop && loop->post && loop->quit && s && thread && !blocking_host_callback &&
        xrt_execution_root_driver(s) && !xrt_task_current(s) && !s->disposing &&
        (!s->main_thread || s->main_thread == thread), "the execution driver installs the host loop");
    /* The loop borrows the single-worker scheduler lease; MULTI has none. */
    XR_CHECK(!s->multi, "a foreign host loop runs only in a single-worker execution");
    XrtBlockingPool *pool = s->blocking_pool ? s->blocking_pool : blocking_prepare(s,true);
    if (!pool) xrt_native_managed_failure(XRT_MANAGED_OOM,0);
    XR_CHECK(!pool->host,"only one host loop may own the driver strand");
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing,sizeof(XrtMainHost),&memory);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,0);
    XrtMainHost *host = memory;
    *host = (XrtMainHost){.loop=*loop};
    xr_mutex_lock(&pool->lock);
    if (!blocking_release(pool,&host->driver)) {
        xr_mutex_unlock(&pool->lock);
        xrt_managed_metadata_free(s->billing,host,sizeof(*host));
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,0);
    }
    s->main_thread = thread;
    pool->host = host;
    main_host_offer(pool);
    xr_mutex_unlock(&pool->lock);
}

static void main_host_raise(XrtSingleScheduler *s) {
    xrt_blocking_rethrow();
    if (s->fault != XRT_MANAGED_OK) xrt_native_managed_failure(s->fault,0);
    raise_unobserved(s);
}

static void main_host_dispatch(void *context) {
    XrtSingleScheduler *s = context;
    run_one(s,claim_ready(&s->main_first,&s->main_last));
}

typedef struct XrtMainDrain {
    XrtSingleScheduler *scheduler;
    const XrtMainHost *host;
    uint64_t start, budget;
} XrtMainDrain;

static void main_host_drive(void *context) {
    const XrtMainDrain *drain = context;
    XrtSingleScheduler *s = drain->scheduler;
    main_host_raise(s);
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    dispatch->driving = true;
    while (s->main_first && s->fault == XRT_MANAGED_OK && !s->unobserved && !drain->host->failure.pending) {
        XrtExecutionFailure failure = {0};
        if (!xrt_execution_task_guard(main_host_dispatch,s,&failure) && !task_caught(s,&failure))
            xrt_execution_rethrow_take(&failure);
        blocking_clear_turn_frames(s);
        uint64_t now = xr_time_monotonic_ns();
        if (!drain->start || now < drain->start || now - drain->start >= drain->budget) break;
    }
    dispatch->driving = false;
    if (!drain->host->failure.pending) main_host_raise(s);
}

XRAY_API bool xrt_main_drain(uint64_t budget_ns) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    if (blocking_host_callback || !s || !s->main_thread || s->main_thread != xr_thread_current_id()) return false;
    XrtBlockingPool *pool = s->blocking_pool;
    if (!pool) return false;
    xr_mutex_lock(&pool->lock);
    XrtMainHost *host = pool->host;
    if (!host || host->draining || host->quitting || host->detaching) {
        xr_mutex_unlock(&pool->lock);
        return false;
    }
    host->posted = false;
    if (pool->owner || pool->returning) {
        host->waiting = true;
        xr_mutex_unlock(&pool->lock);
        return true;
    }
    if (!blocking_host_ready(pool)) {
        if (host->waiting) {
            host->waiting = false;
            blocking_notify_all(pool);
        }
        xr_mutex_unlock(&pool->lock);
        return false;
    }
    host->waiting = false;
    host->draining = true;
    XrtBlockingCall turn = {.pool=pool};
    blocking_acquire(&turn);
    xr_mutex_unlock(&pool->lock);

    XrtMainDrain drain = {s,host,xr_time_monotonic_ns(),budget_ns};
    XrtExecutionFailure failure = {0};
    XrtTaskDispatch dispatch = {.scheduler=s};
    XrtTaskDispatch *previous_dispatch = xrt_task_dispatch;
    xrt_task_dispatch = &dispatch;
    if (!host->failure.pending && !xrt_execution_task_guard(main_host_drive,&drain,&failure))
        main_park_failure(&host->failure,&failure);
    XR_CHECK(!dispatch.task,"the host drain retires its last task activation");
    xrt_task_dispatch = previous_dispatch;
    blocking_clear_turn_frames(s);

    xr_mutex_lock(&pool->lock);
    bool completed = !host->failure.pending;
    bool remains = completed && s->main_first;
    /* The drain already retired its frame chain. There is no stopped turn
     * to register when handing the lease back to the foreign loop. */
    XR_CHECK(pool->owner == s->main_thread && !xrt_task_current(s),"the completed host turn owns the lease");
    pool->owner = 0;
    s->root_cancel_mask = false;
    host->draining = false;
    host->quitting = !completed;
    XrtHostLoop loop = host->loop;
    if (completed) main_host_offer(pool);
    else {
        pool->offered = false;
        blocking_notify_all(pool);
    }
    xr_mutex_unlock(&pool->lock);
    if (!completed) {
        blocking_host_callback = true;
        loop.quit(loop.ctx);
        blocking_host_callback = false;
    }
    return remains;
}

XRAY_API void xrt_main_uninstall(void) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    XR_CHECK(!blocking_host_callback && s && s->main_thread == xr_thread_current_id() &&
        s->blocking_pool,"the execution driver uninstalls its host loop");
    XrtBlockingPool *pool = s->blocking_pool;
    xr_mutex_lock(&pool->lock);
    XrtMainHost *host = pool->host;
    XR_CHECK(host && !host->draining,"uninstall follows the foreign loop return");
    host->detaching = true;
    ++pool->paused;
    pool->offered = false;
    while (pool->owner || pool->returning || host->posts) xr_cond_wait(&pool->change,&pool->lock);
    pool->host = NULL;
    --pool->paused;
    blocking_acquire(&host->driver);
    xr_mutex_unlock(&pool->lock);

    XrtMainFailure failure = host->failure;
    xrt_managed_metadata_free(s->billing,host,sizeof(*host));
    if (failure.pending) xrt_execution_rethrow_take(&failure.error);
    main_host_raise(s);
}

XR_FUNC void xrt_single_require_host_uninstalled(const XrtSingleScheduler *s) {
    XR_CHECK(!s->blocking_pool || !s->blocking_pool->host,"the foreign host loop uninstalls before its execution returns");
}
