/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_main_callback.inc.c - Synchronous entry from reentrant native code
 *
 * KEY CONCEPT:
 *   A thunk borrows its C inputs while the entry thread holds a processor.
 *   Its local panic landing pad protects the C frames and transfers the
 *   failure to the outermost foreign call or the installed host loop.
 */

typedef struct XrtMainForeignCall {
    XrtScheduler *scheduler;
    XrtMainFailure *failure;
} XrtMainForeignCall;

static XR_THREAD_LOCAL const XrtMainForeignCall *main_foreign_call;

static XR_NORET void main_callback_abort(const char *name, const char *message) {
    static const char prefix[] = "[Fatal] main callback ";
    (void)xrt_io_write(2, prefix, sizeof(prefix) - 1);
    if (name) xrt_diagnostic_write_escaped(name, strlen(name));
    (void)xrt_io_write(2, message, strlen(message));
    xr_proc_self_abort(EXIT_FAILURE);
}

/* The entry thread runs guest code of s: it holds a processor and is not
 * inside a foreign call. */
static bool main_callback_running(const XrtScheduler *s) {
    const XrtMultiRuntime *m = s->multi;
    return m && m->entry_thread == xr_thread_current_id() && m->entry.proc &&
        !atomic_load_explicit(&m->entry.call_operation, memory_order_relaxed);
}

XRAY_API void xrt_main_reentrant_call(XrtSynchronousRoot foreign_call, void *context) {
    XrtScheduler *s = xrt_execution_tasks();
    XR_CHECK(foreign_call && s && !main_host_callback && xrt_execution_root_driver(s),
        "a reentrant native call starts in the main execution domain");
    XR_CHECK(main_callback_running(s), "the main guest owns the reentrant call");
    const XrtMainForeignCall *outer = main_foreign_call;
    if (outer && outer->scheduler == s) {
        foreign_call(context);
        return;
    }
    XrtMainFailure failure = {0};
    XrtMainForeignCall scope = {.scheduler=s, .failure=&failure};
    main_foreign_call = &scope;
    foreign_call(context);
    main_foreign_call = outer;
    if (failure.pending) xrt_execution_rethrow_take(&failure.error);
}

/* An event from the installed loop, outside any drain, takes the entry's
 * processor back for the callback; a returning thread may go first. */
static bool main_callback_acquire(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (!m) return false;
    xrt_multi_lock(m);
    XrtMainHost *host = m->host;
    bool detached = host && !m->entry.proc;
    if (detached) {
        XR_CHECK(!host->detaching && !host->draining, "the owner enters from its installed host loop");
        multi_self = &m->entry;
        (void)multi_reclaim_proc(s, &m->entry);
        host->draining = true;
    }
    xrt_multi_unlock(m);
    if (detached && multi_serial(s)) multi_acquire_serial(m);
    return detached;
}

static void main_callback_release(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    multi_release_serial(m);
    xrt_multi_lock(m);
    if (m->entry.proc) (void)multi_give_proc(s, &m->entry);
    m->host->draining = false;
    main_host_offer(s);
    xrt_multi_unlock(m);
}

static bool main_callback_body(XrtScheduler *s, XrtMainFailure *pending,
    XrtSynchronousRoot body, void *context) {
    XrtManagedRoot *root = xrt_native_values_existing_root(s->values);
    XrtManagedFrame *boundary = xrt_managed_frame_boundary(root);
    XrtExecutionFailure failure = {0};
    bool completed = guarded_drive_callback(s, body, context, &failure);
    root = xrt_native_values_existing_root(s->values);
    if (completed)
        XR_CHECK(xrt_managed_frame_boundary(root) == boundary, "the callback leaves its synchronous frames");
    else {
        XR_CHECK(xrt_managed_frame_unwind(root, boundary) == XRT_MANAGED_OK, "the caller's frames outlive the callback");
        main_park_failure(pending, &failure);
    }
    return completed;
}

XRAY_API bool xrt_main_callback_run(const char *name, XrtSynchronousRoot body, void *context) {
    XrtScheduler *s = xrt_execution_tasks();
    uint64_t thread = xr_thread_current_id();
    if (!s || !thread || !xrt_execution_root_driver(s) || (s->main_thread && s->main_thread != thread))
        main_callback_abort(name, " called outside its main thread\n");
    if (!body || main_host_callback) main_callback_abort(name, " has an invalid thunk or caller\n");
    bool acquired = main_callback_acquire(s);
    XrtMainHost *host = s->multi ? s->multi->host : NULL;
    const XrtMainForeignCall *scope = main_foreign_call;
    /* A guest call has a safe return point even during a host drain. */
    XrtMainFailure *pending = scope && scope->scheduler == s ? scope->failure :
        host ? &host->failure : NULL;
    if (!pending || !main_callback_running(s) || !xrt_native_task_is_main())
        main_callback_abort(name, " has no reentrant main-domain caller\n");
    bool completed = false;
    if (!pending->pending && (!host || (!host->failure.pending && !s->multi->failed &&
        !s->unobserved && s->fault == XRT_MANAGED_OK)))
        completed = main_callback_body(s, pending, body, context);
    if (acquired) main_callback_release(s);
    return completed;
}
