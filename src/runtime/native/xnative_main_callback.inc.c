/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_main_callback.inc.c - Synchronous entry from reentrant native code
 *
 * KEY CONCEPT:
 *   A thunk borrows its C inputs while the main executor holds the lease.
 *   Its local panic landing pad protects the C frames and transfers the
 *   failure to the outermost foreign call or the installed host loop.
 */

typedef struct XrtMainForeignCall {
    XrtSingleScheduler *scheduler;
    XrtMainFailure *failure;
} XrtMainForeignCall;

static XR_THREAD_LOCAL const XrtMainForeignCall *main_foreign_call;

static XR_NORET void main_callback_abort(const char *name, const char *message) {
    static const char prefix[] = "[Fatal] main callback ";
    (void)xrt_io_write(2,prefix,sizeof(prefix)-1);
    if (name) xrt_diagnostic_write_escaped(name,strlen(name));
    (void)xrt_io_write(2,message,strlen(message));
    xr_proc_self_abort(EXIT_FAILURE);
}

XRAY_API void xrt_main_reentrant_call(XrtSynchronousRoot foreign_call, void *context) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    XR_CHECK(foreign_call && s && !blocking_host_callback && xrt_execution_root_driver(s),
        "a reentrant native call starts in the main execution domain");
    XrtBlockingPool *pool = s->blocking_pool;
    XR_CHECK(!pool || pool->owner == xr_thread_current_id(),"the main guest owns the reentrant call");
    const XrtMainForeignCall *outer = main_foreign_call;
    if (outer && outer->scheduler == s) {
        foreign_call(context);
        return;
    }
    XrtMainFailure failure = {0};
    XrtMainForeignCall scope = {.scheduler=s,.failure=&failure};
    main_foreign_call = &scope;
    foreign_call(context);
    main_foreign_call = outer;
    if (failure.pending) xrt_execution_rethrow_take(&failure.error);
}

/* The synchronous host event can wait for its existing worker lease to
 * finish. Returning workers take precedence over new ordinary dispatch. */
static bool main_callback_acquire(XrtBlockingPool *pool, uint64_t thread) {
    if (!pool) return false;
    xr_mutex_lock(&pool->lock);
    XrtMainHost *host = pool->host;
    bool detached = host && pool->owner != thread;
    if (detached) {
        XR_CHECK(!host->detaching && !host->draining,"the owner enters from its installed host loop");
        ++pool->paused;
        while (pool->owner || pool->returning || pool->terminating) xr_cond_wait(&pool->change,&pool->lock);
        --pool->paused;
        blocking_acquire(&host->driver);
        host->draining = true;
    }
    xr_mutex_unlock(&pool->lock);
    return detached;
}

static void main_callback_release(XrtBlockingPool *pool, XrtMainHost *host) {
    xr_mutex_lock(&pool->lock);
    XR_CHECK(blocking_release(pool,&host->driver),"the callback restores the stopped driver strand");
    host->draining = false;
    main_host_offer(pool);
    xr_mutex_unlock(&pool->lock);
}

static bool main_callback_body(XrtSingleScheduler *s, XrtMainFailure *pending,
    XrtSynchronousRoot body, void *context) {
    XrtManagedRoot *root = xrt_native_values_existing_root(s->values);
    XrtManagedFrame *boundary = xrt_managed_frame_boundary(root);
    bool was_driving = s->driving;
    s->driving = true;
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(body,context,&failure);
    s->driving = was_driving;
    root = xrt_native_values_existing_root(s->values);
    if (completed)
        XR_CHECK(xrt_managed_frame_boundary(root) == boundary,"the callback leaves its synchronous frames");
    else {
        XR_CHECK(xrt_managed_frame_unwind(root,boundary) == XRT_MANAGED_OK,"the caller's frames outlive the callback");
        main_park_failure(pending,&failure);
    }
    return completed;
}

XRAY_API bool xrt_main_callback_run(const char *name, XrtSynchronousRoot body, void *context) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    uint64_t thread = xr_thread_current_id();
    if (!s || !thread || !xrt_execution_root_driver(s) || (s->main_thread && s->main_thread != thread))
        main_callback_abort(name," called outside its main thread\n");
    if (!body || blocking_host_callback) main_callback_abort(name," has an invalid thunk or caller\n");
    XrtBlockingPool *pool = s->blocking_pool;
    bool acquired = main_callback_acquire(pool,thread);
    XrtMainHost *host = pool ? pool->host : NULL;
    const XrtMainForeignCall *scope = main_foreign_call;
    /* A guest call has a safe return point even during a host drain. */
    XrtMainFailure *pending = scope && scope->scheduler == s ? scope->failure :
        host ? &host->failure : NULL;
    if (!pending || (pool && pool->owner != thread) || !xrt_native_task_is_main())
        main_callback_abort(name," has no reentrant main-domain caller\n");
    bool completed = false;
    if (!pending->pending && (!host || (!host->failure.pending && !pool->failed &&
        !s->unobserved && s->fault == XRT_MANAGED_OK)))
        completed = main_callback_body(s,pending,body,context);
    if (acquired) main_callback_release(pool,host);
    return completed;
}
