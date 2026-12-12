/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */

/* Scope records change only under the scheduler lock. A
 * member pin outlives every language handle. Successful/cancelled members
 * release it at completion. Failures keep their original payload for the
 * lifetime of the scope, including secondary failures. */
struct XrtTaskScope {
    XrtScheduler *scheduler;
    XrtTaskScope *next, **link;
    XrtTask *members;
    XrtTaskHandle join, observed[XRT_SCOPE_CAPTURE_SLOTS];
    void *reserved_frame;
    XrtTaskFrameDrop reserved_drop;
    bool enclosing_mask, body_raised;
    uint32_t pending, cancel_source;
    bool cancelling, closed, abandoned;
    XrtScopeExit exit;
    XrtTaskResult body, panic, error;
    XrtExecutionFailure body_failure;
};

static void request_cancel(XrtScheduler *s, XrtTask *task, uint32_t source, XrtTaskHandle issuer) {
    if (task->state == TASK_DONE || task->cancel_requested) return;
    /* A runner may test the request without the lock: publish its details
     * first. */
    task->cancel_source = source;
    task->cancel_scope = issuer;
    task->cancel_requested = true;
    sched_cancel_watch(s,task);
    /* The task's park word decides between its wakeup and the request. */
    park_cancel(s,task);
}

XR_FUNC XrtManagedStatus xrt_sched_cancel(XrtScheduler *s, XrtTaskHandle id, uint32_t source) {
    xrt_sched_lock(s);
    XrtTask *task = task_of(s,id);
    XRT_PROVEN(task && task->owners && task->state != TASK_PROMISE, "a cancellation names a held language task");
    request_cancel(s,task,source,0);
    xrt_sched_unlock(s);
    return XRT_MANAGED_OK;
}

XRAY_API XrtScheduler *xrt_native_task_scheduler(void) {
    return xrt_execution_tasks();
}

XRAY_API bool xrt_native_task_cancel_masked(void) {
    XrtScheduler *s = xrt_execution_tasks();
    return xrt_sched_cancel_masked(s);
}

XRAY_API bool xrt_native_task_mask_cleanup(void) {
    XrtScheduler *s = xrt_execution_tasks();
    bool previous = xrt_sched_cancel_masked(s);
    xrt_sched_set_cancel_mask(s, true);
    return previous;
}

XRAY_API void xrt_native_task_restore_cleanup_mask(bool previous) {
    XrtScheduler *s = xrt_execution_tasks();
    xrt_sched_set_cancel_mask(s, previous);
}
XRAY_API XrtTaskStep xrt_native_task_end_cleanup_call(XrtTaskStep step, bool previous) {
    xrt_native_task_restore_cleanup_mask(previous);
    return step;
}

XRAY_API bool xrt_native_task_begin_cancel_unwind(uint32_t source) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtTaskResult reason = {0};
    if (!s || xrt_sched_cancel_masked(s)) return false;
    xrt_sched_lock(s);
    bool taken = xrt_native_task_take_cancel(source, &reason);
    if (taken) {
        XrtTask *t = xrt_task_current(s);
        t->unwinding_cancel = true;
        t->cancel_source = reason.source_id;
    }
    xrt_sched_unlock(s);
    return taken;
}
XRAY_API void xrt_native_task_cancel_fail(uint32_t source) {
    const XrtTask *t = xrt_task_current(xrt_execution_tasks());
    XRT_PROVEN(t && t->unwinding_cancel, "only a task unwinding its cancellation raises it again");
    (void)t;
    XrtExec *exec = xrt_exec_current();
    (void)xrt_task_result_fail(exec, (XrtTaskResult){.kind=XRT_TASK_CANCELLED}, source);
}
XRAY_API void xrt_native_task_checkpoint(uint32_t source) {
    /* One execution lookup decides the common case: nothing to deliver. */
    XrtScheduler *s = xrt_execution_tasks();
    if (!xrt_sched_cancel_due(s)) return;
    XrtExec *exec = xrt_exec_current();
    (void)xrt_sched_checkpoint(exec, s, source);
    xrt_exec_bridge(exec);
}
XRAY_API uint8_t xrt_native_task_checkpoint_status(uint32_t source) {
    XrtScheduler *s = xrt_execution_tasks();
    return xrt_sched_cancel_due(s) ? (uint8_t)xrt_sched_checkpoint(xrt_exec_current(), s, source) : 0;
}
XR_FUNC XrtStatus xrt_sched_checkpoint(XrtExec *exec, XrtScheduler *s, uint32_t source) {
    if (!xrt_sched_cancel_due(s)) return XRT_STATUS_OK;
    XrtTaskResult result;
    return xrt_native_task_take_cancel(source,&result) ? xrt_task_result_fail(exec,result,source) : XRT_STATUS_OK;
}

/* The request fields are written by whichever thread cancels; the running
 * task reads them under the scheduler lock. */
XRAY_API bool xrt_native_task_take_cancel(uint32_t source, XrtTaskResult *out) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtTask *task = xrt_task_current(s);
    if (!task || !out) return false;
    xrt_sched_lock(s);
    bool taken = task->cancel_requested && !task->cancel_delivered;
    if (taken) {
        /* Cancellation cannot be caught: once delivered, the task only
         * unwinds. */
        task->cancel_delivered = true;
        task->unwinding_cancel = true;
        *out = (XrtTaskResult){.kind=XRT_TASK_CANCELLED, .source_id=task->cancel_source ? task->cancel_source : source, .cancel_scope=task->cancel_scope};
        /* The unwinding task's result names this delivery. */
        task->cancel_source = out->source_id;
    }
    xrt_sched_unlock(s);
    return taken;
}

/* A member's links live in its cold block, which its admission made. */
static XrtTaskCold *scope_member(const XrtTask *task) {
    XrtTaskCold *cold = task_cold_existing(task);
    XR_DCHECK(cold && cold->scope, "a scope member has its cold block");
    return cold;
}
static void scope_release_member(XrtTaskScope *scope, XrtTask *task) {
    XrtTaskCold *member = scope_member(task);
    *member->member_link = member->member_next;
    if (member->member_next) scope_member(member->member_next)->member_link = member->member_link;
    member->scope = NULL;
    member->member_link = NULL;
    member->member_next = NULL;
    xrt_sched_unpin(scope->scheduler,task);
}

static void scope_cancel_members(XrtTaskScope *scope, uint32_t source) {
    if (scope->cancelling) return;
    scope->cancelling = true;
    scope->cancel_source = source;
    for (XrtTask *task = scope->members; task; task = scope_member(task)->member_next)
        request_cancel(scope->scheduler,task,source,scope->join);
}

static void scope_record(XrtTaskScope *scope, XrtTaskResult result) {
    if (result.kind == XRT_TASK_PANIC && scope->panic.kind != XRT_TASK_PANIC) scope->panic = result;
    if (result.kind == XRT_TASK_ERROR && scope->error.kind != XRT_TASK_ERROR) scope->error = result;
    if (result.kind == XRT_TASK_PANIC || result.kind == XRT_TASK_ERROR)
        scope_cancel_members(scope,result.source_id);
}

static void scope_release_observed(XrtTaskScope *scope, uint32_t slot) {
    XrtTaskHandle task = scope->observed[slot];
    scope->observed[slot] = 0;
    if (task) XR_CHECK(xrt_sched_unwind_release(scope->scheduler,task) == XRT_MANAGED_OK,
        "scope releases its explicit observation once");
}

static void scope_destroy(XrtTaskScope *scope, bool unwinding) {
    for (uint32_t slot = 0; slot < XRT_SCOPE_CAPTURE_SLOTS; ++slot)
        scope_release_observed(scope,slot);
    while (scope->members) scope_release_member(scope,scope->members);
    *scope->link = scope->next;
    if (scope->next) scope->next->link = scope->link;
    XrtScheduler *s = scope->scheduler;
    xrt_execution_failure_drop(&scope->body_failure);
    XrtTaskHandle join = scope->join;
    if (scope->reserved_frame) {
        if (scope->reserved_drop) scope->reserved_drop(scope->reserved_frame);
        else xrt_native_task_frame_free(scope->reserved_frame);
    }
    xrt_managed_metadata_free(s->billing,scope,sizeof(*scope));
    if (unwinding) (void)xrt_sched_unwind_release(s,join);
    else (void)xrt_sched_release(s,join);
}

static void scope_finish(XrtTaskScope *scope) {
    if (!scope->closed || scope->pending) return;
    XrtTaskResult result = scope->body;
    if (scope->exit != XRT_SCOPE_PARENT_CANCEL) {
        if (scope->panic.kind == XRT_TASK_PANIC) result = scope->panic;
        else if (scope->error.kind == XRT_TASK_ERROR) result = scope->error;
    }
    XrtScheduler *s = scope->scheduler;
    XrtManagedStatus status = xrt_sched_resolve(s,scope->join,result);
    if (status != XRT_MANAGED_OK) s->fault = status;
    if (scope->abandoned) scope_destroy(scope,false);
}

static void scope_member_finished(XrtScheduler *s, XrtTask *task) {
    XrtTaskScope *scope = task_scope(task);
    XR_CHECK(scope->scheduler == s && scope->pending, "completed task must be a pending scope member");
    --scope->pending;
    if (task->step.result.kind == XRT_TASK_PANIC || task->step.result.kind == XRT_TASK_ERROR)
        scope_record(scope,task->step.result);
    else scope_release_member(scope,task);
    scope_finish(scope);
}

static void scope_dispose_all(XrtScheduler *s) {
    /* Tasks/continuations have already dropped their owners. Their lexical
     * scopes may themselves have been saved inside those continuations. */
    while (s->scopes) {
        XrtTaskScope *scope = s->scopes;
        s->scopes = scope->next;
        xrt_execution_failure_drop(&scope->body_failure);
        xrt_managed_metadata_free(s->billing,scope,sizeof(*scope));
    }
}

static XrtManagedStatus scope_open_locked(XrtScheduler *, size_t, XrtTaskScope **);
XRAY_API XrtManagedStatus xrt_native_scope_open_checked(size_t size, XrtTaskScope **empty) {
    XRT_PROVEN(empty && !*empty, "a scope opens into an empty output");
    XrtScheduler *s = xrt_execution_tasks();
    xrt_sched_lock(s);
    XrtManagedStatus status = scope_open_locked(s,size,empty);
    xrt_sched_unlock(s);
    return status;
}

static XrtManagedStatus scope_open_locked(XrtScheduler *s, size_t size, XrtTaskScope **empty) {
    XrtTaskHandle join = 0;
    XrtManagedStatus status = xrt_sched_promise(s,&join);
    if (status != XRT_MANAGED_OK) return status;
    void *block = NULL;
    status = xrt_managed_metadata_allocate(s->billing,sizeof(XrtTaskScope),&block);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_sched_unwind_release(s,join);
        return status;
    }
    XrtTaskScope *scope = block;
    *scope = (XrtTaskScope){.scheduler=s, .join=join, .next=s->scopes, .link=&s->scopes};
    if (scope->next) scope->next->link = &scope->next;
    s->scopes = scope;
    /* A scope's primary result always has its lexical consumer. It must
     * never be diagnosed again as a detached GO when its promise retires. */
    task_of(s,join)->observed = true;
    if (size) status = xrt_sched_frame_allocate(s,size,&scope->reserved_frame);
    if (status != XRT_MANAGED_OK) {
        scope_destroy(scope,true);
        return status;
    }
    *empty = scope;
    return XRT_MANAGED_OK;
}

XRAY_API XrtTaskScope *xrt_native_scope_open(uint32_t source) {
    return xrt_native_scope_open_reserved(0,source);
}

XRAY_API void xrt_native_scope_drop_unopened(XrtTaskScope *scope) {
    XR_CHECK(scope && !scope->pending && !scope->members, "failed scope preparation owns no members");
    XrtScheduler *s = scope->scheduler;
    xrt_sched_lock(s);
    scope_destroy(scope,true);
    xrt_sched_unlock(s);
}

XRAY_API void xrt_native_scope_open_fail(XrtManagedStatus status, uint32_t source) {
    XR_CHECK(status != XRT_MANAGED_OK, "the checked opener's failure edge carries its original status");
    (void)xrt_fail_managed(xrt_exec_current(), status, source);
}

XR_UNUSED static bool scope_admits(const XrtScheduler *s, const XrtTaskScope *scope) {
    return scope->scheduler == s && !scope->closed;
}

/* Called under the scheduler lock on a fresh, unpublished record whose cold
 * block is made, so no allocation can fail between creating the child and
 * acquiring it here. */
static void scope_admit(XrtScheduler *s, XrtTaskScope *scope, XrtTask *task) {
    task_watch(task);
    /* A fresh record: its own references keep the count far from the top. */
    atomic_fetch_add_explicit(&task->refs, 1u, memory_order_relaxed);
    XrtTaskCold *member = task_cold_existing(task);
    XR_CHECK(member, "a scoped child's cold block precedes its admission");
    member->scope = scope;
    task->observed = true;
    member->member_next = scope->members;
    member->member_link = &scope->members;
    if (member->member_next) scope_member(member->member_next)->member_link = &member->member_next;
    scope->members = task;
    ++scope->pending;
    if (scope->cancelling) request_cancel(s,task,scope->cancel_source,scope->join);
}

XRAY_API XrtTaskHandle xrt_native_scope_leave(XrtTaskScope *scope, XrtScopeExit exit,
    XrtTaskResult body, uint32_t source) {
    XRT_PROVEN(scope && scope->scheduler == xrt_execution_tasks() && !scope->closed &&
        (unsigned)exit <= XRT_SCOPE_MEMBER_CANCEL && (unsigned)body.kind <= XRT_TASK_CANCELLED,
        "a scope leaves once, on its own scheduler, with a declared exit and result kind");
    xrt_sched_lock(scope->scheduler);
    if (body.failure) {
        if (!xrt_execution_failure_copy(body.failure,&scope->body_failure))
            xrt_native_managed_failure(XRT_MANAGED_REFCOUNT,source);
        body.failure = &scope->body_failure;
    }
    if (exit == XRT_SCOPE_PARENT_CANCEL && body.kind != XRT_TASK_CANCELLED)
        body = (XrtTaskResult){.kind=XRT_TASK_CANCELLED,.source_id=source};
    /* A body awaiting a sibling cancelled by this same scope unwinds
     * only to this boundary. All other cancellation carries on outwards. */
    if (body.kind == XRT_TASK_CANCELLED)
        exit = body.cancel_scope == scope->join ? XRT_SCOPE_MEMBER_CANCEL : XRT_SCOPE_PARENT_CANCEL;
    scope->body = body;
    scope->exit = exit;
    scope->closed = true;
    scope_record(scope,body);
    if (exit != XRT_SCOPE_NORMAL || body.kind == XRT_TASK_CANCELLED)
        scope_cancel_members(scope,source);
    scope_finish(scope);
    XrtTaskHandle join = scope->join;
    xrt_sched_unlock(scope->scheduler);
    return join;
}

XRAY_API void xrt_native_scope_drop(XrtTaskScope *scope) {
    if (!scope || scope->scheduler->disposing) return;
    XrtScheduler *s = scope->scheduler;
    xrt_sched_lock(s);
    /* A language exit calls leave first and waits. If its owning frame is
     * destroyed prematurely the scheduler still drains the adopted workers. */
    if (scope->pending) {
        scope->abandoned = true;
        scope->closed = true;
        scope_cancel_members(scope,0);
    } else scope_destroy(scope,false);
    xrt_sched_unlock(s);
}

XRAY_API XrtTaskScope *xrt_native_scope_open_reserved(size_t size, uint32_t source) {
    XrtTaskScope *scope = NULL;
    check_status(xrt_native_scope_open_checked(size,&scope),source);
    return scope;
}

typedef struct ScopeSubmitFailure {
    XrtManagedStatus status;
    uint32_t source;
} ScopeSubmitFailure;

static void scope_publish_submit_failure(void *context) {
    const ScopeSubmitFailure *failure = context;
    xrt_native_managed_failure(failure->status,failure->source);
}

XRAY_API bool xrt_native_scope_guard(XrtTaskScope *scope, void (*operation)(void *), void *context) {
    if (scope->body_raised || scope->closed) return false;
    if (xrt_execution_task_guard(operation,context,&scope->body_failure)) return true;
    if (scope->body_failure.kind == XRT_FAILURE_CLEANUP_DOUBLE) xrt_execution_rethrow_take(&scope->body_failure);
    scope->body_raised = true;
    return false;
}

XRAY_API bool xrt_native_scope_status(XrtTaskScope *scope, XrtManagedStatus status, uint32_t source) {
    if (status == XRT_MANAGED_OK) return true;
    ScopeSubmitFailure reason = {status, source};
    return xrt_native_scope_guard(scope, scope_publish_submit_failure, &reason);
}

XRAY_API bool xrt_native_scope_body_failed(const XrtTaskScope *scope) {
    return scope->body_raised;
}

static void scope_watch(XrtTaskScope *scope, uint32_t slot, XrtTaskHandle task) {
    XR_CHECK(scope && scope->scheduler == xrt_execution_tasks() && !scope->closed &&
        slot < XRT_SCOPE_CAPTURE_SLOTS && !scope->observed[slot] && (!!task != scope->body_raised),
        "checked scope takes its fresh task owner");
    scope->observed[slot] = task;
}

XRAY_API void xrt_native_scope_watch_unit(XrtTaskScope *scope, XrtTaskHandle task) {
    scope_watch(scope,0,task);
}

XRAY_API void xrt_native_scope_watch_capture(XrtTaskScope *scope, uint32_t slot, XrtTaskHandle task) {
    scope_watch(scope,slot,task);
}

XRAY_API void xrt_native_scope_watch_result(XrtTaskScope *scope, uint32_t slot, XrtTaskHandle task) {
    scope_watch(scope,slot,task);
}

typedef struct ScopeProbe {
    XrtTaskHandle task;
    XrtTaskResult *result;
    uint32_t source;
    bool ready;
} ScopeProbe;

static void scope_probe(void *context) {
    ScopeProbe *probe = context;
    probe->ready = xrt_native_task_await_probe(probe->task,probe->result,probe->source);
}

static XrtTaskHandle scope_await_observed(XrtTaskScope *scope, uint32_t slot, XrtTaskResult *result, uint32_t source) {
    XR_CHECK(scope && slot < XRT_SCOPE_CAPTURE_SLOTS && scope->observed[slot] && result,
        "await needs the scope's explicit observer");
    ScopeProbe probe = {.task=scope->observed[slot],.result=result,.source=source};
    return xrt_native_scope_guard(scope,scope_probe,&probe) && !probe.ready ? probe.task : 0;
}

XRAY_API XrtTaskHandle xrt_native_scope_await_unit(XrtTaskScope *scope, XrtTaskResult *result, uint32_t source) {
    return scope_await_observed(scope,0,result,source);
}

XRAY_API XrtTaskHandle xrt_native_scope_await_capture(XrtTaskScope *scope, uint32_t slot, XrtTaskResult *result, uint32_t source) {
    return scope_await_observed(scope,slot,result,source);
}

XRAY_API XrtTaskHandle xrt_native_scope_await_result(XrtTaskScope *scope, uint32_t slot, XrtTaskResult *result, uint32_t source) {
    return scope_await_observed(scope,slot,result,source);
}

static void scope_check_unit(void *context) {
    const TaskAwaitFailure *ready = context;
    task_await_failure(context);
    if (ready->result.kind != XRT_TASK_VALUE)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,ready->source);
}

XRAY_API bool xrt_native_scope_finish_unit(XrtTaskScope *scope, XrtTaskResult result, uint32_t source) {
    XR_CHECK(scope && scope->observed[0], "finishing await retires its explicit Unit owner");
    TaskAwaitFailure ready = {result, source};
    bool ok = xrt_native_scope_guard(scope,scope_check_unit,&ready);
    /* Copy a failure into the scope before the child may be reclaimed. */
    scope_release_observed(scope,0);
    return ok;
}

XRAY_API bool xrt_native_scope_finish_i64(XrtTaskScope *scope, uint32_t slot, XrtTaskResult result,
    int64_t *output, uint32_t source) {
    XR_CHECK(scope && slot < XRT_SCOPE_CAPTURE_SLOTS && scope->observed[slot] && output,
        "finishing scalar await requires the live observation owner");
    TaskAwaitFailure ready = {result, source};
    bool ok = xrt_native_scope_guard(scope,scope_check_unit,&ready);
    if (ok) *output = result.value;
    scope_release_observed(scope,slot);
    return ok;
}
typedef struct ScopeCaptureResult {
    XrtTaskResult result;
    const XrtValueImage *image;
    const XrtValuePlan *plan;
    const XrtNativeFileResult *output;
    size_t temporary_owner_offset;
    uint32_t type, source;
} ScopeCaptureResult;

static void scope_publish_capture(void *context) {
    const ScopeCaptureResult *capture = context;
    task_receive_nullable(capture->result,true,XRT_TASK_NULLABLE_CAPTURE,capture->image,capture->type,
        capture->plan,capture->output,capture->temporary_owner_offset,capture->source);
}

static bool scope_finish_capture(XrtTaskScope *scope, uint32_t slot, ScopeCaptureResult *capture) {
    XR_CHECK(scope && slot < XRT_SCOPE_CAPTURE_SLOTS && scope->observed[slot],
        "capture publication needs the live observation owner");
    bool published = xrt_native_scope_guard(scope,scope_publish_capture,capture);
    scope_release_observed(scope,slot);
    return published;
}

XRAY_API bool xrt_native_scope_finish_capture(XrtTaskScope *scope, uint32_t slot, XrtTaskResult result,
    const XrtValueImage *image, uint32_t type, const XrtNativeFileResult *output,
    size_t temporary_owner_offset, uint32_t source) {
    ScopeCaptureResult capture = {.result=result,.image=image,.output=output,
        .temporary_owner_offset=temporary_owner_offset,.type=type,.source=source};
    return scope_finish_capture(scope,slot,&capture);
}

XR_FUNC bool xrt_native_scope_finish_capture_plan(XrtTaskScope *scope, uint32_t slot, XrtTaskResult result,
    const XrtValuePlan *plan, const XrtNativeFileResult *output, size_t temporary_owner_offset, uint32_t source) {
    ScopeCaptureResult capture = {.result=result,.plan=plan,.output=output,
        .temporary_owner_offset=temporary_owner_offset,.source=source};
    return scope_finish_capture(scope,slot,&capture);
}

XRAY_API void *xrt_native_scope_reserved(XrtTaskScope *scope, XrtTaskFrameDrop drop) {
    XR_CHECK(scope->reserved_frame && !scope->reserved_drop && drop, "scope reserves one typed continuation");
    scope->reserved_drop = drop;
    return scope->reserved_frame;
}

XRAY_API void *xrt_native_scope_take_frame(XrtTaskScope *scope) {
    void *frame = scope->reserved_frame;
    XR_CHECK(frame, "a lexical task scope reserves its first continuation before submission");
    scope->reserved_frame = NULL;
    return frame;
}

static XrtTaskHandle scope_submit_worker(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    XrtNativeTaskStart step, const int64_t *arguments, uint32_t count, uint32_t source, TaskRoute route) {
    if (scope->closed || scope->body_raised) return 0;
    XrtTaskHandle child = 0;
    TaskStart start = {.leaf=leaf,.native=step,.source_id=source};
    XRT_PROVEN(!!leaf != !!step, "a scope child has exactly one entry form");
    XrtManagedStatus status = submit(scope->scheduler,start,arguments,count,&child,route,scope);
    if (status == XRT_MANAGED_OK) return child;
    ScopeSubmitFailure reason = {status, source & ~XRT_TASK_SITE_MARKS};
    bool returned = xrt_native_scope_guard(scope,scope_publish_submit_failure,&reason);
    XR_CHECK(!returned, "failed scope submission must produce a native failure");
    return 0;
}

XRAY_API XrtTaskHandle xrt_native_scope_submit(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    XrtNativeTaskStart step, const int64_t *arguments, uint32_t count, uint32_t source) {
    return scope_submit_worker(scope, leaf, step, arguments, count, source, TASK_ROUTE_WORKER);
}

XRAY_API XrtTaskHandle xrt_native_scope_submit_main(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    XrtNativeTaskStart step, const int64_t *arguments, uint32_t count, uint32_t source) {
    return scope_submit_worker(scope, leaf, step, arguments, count, source, TASK_ROUTE_MAIN);
}

XRAY_API XrtTaskHandle xrt_native_scope_submit_scalar(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    const int64_t *arguments, uint32_t count, uint32_t source) {
    return scope_submit_worker(scope, leaf, NULL, arguments, count, source, TASK_ROUTE_SCALAR);
}

static void scope_raise_sleep(void *context) {
    xrt_native_sleep_fail(*(const XrtSleepFailure *)context);
}

XRAY_API void xrt_native_scope_sleep_failure(XrtTaskScope *scope, XrtSleepFailure failure) {
    bool completed = xrt_native_scope_guard(scope, scope_raise_sleep, &failure);
    XR_CHECK(!completed, "a failed scope timer supplies a pending exit");
}

XRAY_API bool xrt_native_scope_accept_pipe_failure(XrtTaskScope *scope) {
    if (!scope || scope->scheduler != xrt_execution_tasks() || scope->body_raised || scope->closed ||
        !xrt_execution_take_pipe_failure(&scope->body_failure)) return false;
    scope->body_raised = true;
    return true;
}

XRAY_API XrtTaskHandle xrt_native_scope_join_handle(XrtTaskScope *scope, uint32_t source) {
    /* Only the scope's own task reads or closes it here; leave locks. */
    scope->enclosing_mask = xrt_sched_cancel_masked(scope->scheduler);
    if (!scope->closed) {
        /* leave takes its own copy. Move the pending failure out of the
         * destination first, preserving ownership even for a String panic. */
        XrtExecutionFailure pending = scope->body_failure;
        scope->body_failure = (XrtExecutionFailure){0};
        XrtTaskResult body = scope->body_raised ? xrt_task_failure_result(&pending) :
            (XrtTaskResult){.kind=XRT_TASK_VALUE};
        (void)xrt_native_scope_leave(scope,XRT_SCOPE_NORMAL,body,source);
        xrt_execution_failure_drop(&pending);
    }
    return scope->join;
}

XRAY_API XrtTaskHandle xrt_native_scope_poll(XrtTaskScope *scope, void **frame, XrtTaskResult *result,
    uint32_t source) {
    XrtTaskHandle join = xrt_native_scope_join_handle(scope, source);
    bool ready = false;
    check_status(xrt_sched_poll(scope->scheduler,join,&ready,result),source);
    if (ready) return 0;
    if (!*frame) *frame = xrt_native_scope_take_frame(scope);
    return join;
}

static XrtStatus scope_finish_result(XrtExec *exec, XrtTaskScope *scope, XrtTaskResult result, uint32_t source,
    bool unwinding) {
    XrtExecutionFailure failure = {0};
    bool captured = result.failure != NULL;
    bool copied = !captured || xrt_execution_failure_copy(result.failure,&failure);
    xrt_sched_set_cancel_mask(scope->scheduler, scope->enclosing_mask);
    result.failure = NULL;
    if (unwinding) {
        XrtScheduler *s = scope->scheduler;
        xrt_sched_lock(s);
        scope_destroy(scope,true);
        xrt_sched_unlock(s);
    } else xrt_native_scope_drop(scope);
    if (!copied) return xrt_fail_managed(exec,XRT_MANAGED_REFCOUNT,source);
    if (captured) return xrt_fail_rethrow_take(exec,&failure);
    return xrt_task_result_fail(exec,result,source);
}

XRAY_API void xrt_native_scope_finish(XrtTaskScope *scope, XrtTaskResult result, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    (void)scope_finish_result(exec,scope,result,source,false);
    xrt_exec_bridge(exec);
}

XRAY_API uint8_t xrt_native_scope_finish_status(XrtTaskScope *scope, XrtTaskResult result, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    (void)scope_finish_result(exec,scope,result,source,false);
    return (uint8_t)exec->status;
}

/* The joined result; on a failed poll, the failure recorded in exec. */
static XrtTaskResult scope_drained_result(XrtExec *exec, XrtTaskScope *scope, uint32_t source) {
    bool ready = false;
    XrtTaskResult result = {0};
    XrtManagedStatus status = xrt_sched_poll(scope->scheduler,scope->join,&ready,&result);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(exec,status,source);
        return (XrtTaskResult){0};
    }
    XRT_PROVEN(ready, "a drained scope's join is ready");
    return result;
}

XRAY_API void xrt_native_scope_finish_ready(XrtTaskScope *scope, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtTaskResult result = scope_drained_result(exec,scope,source);
    if (exec->status == XRT_STATUS_OK) (void)scope_finish_result(exec,scope,result,source,false);
}

XRAY_API void xrt_native_scope_drained_fail(XrtTaskScope *scope, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtTaskResult result = scope_drained_result(exec,scope,source);
    if (exec->status == XRT_STATUS_OK) {
        XrtStatus status = scope_finish_result(exec,scope,result,source,true);
        XRT_PROVEN(status != XRT_STATUS_OK, "a scope raised after its body failed holds that failure");
        (void)status;
    }
}

typedef struct ScopeDrainedFailure {
    XrtTaskScope *scope;
    uint32_t source;
} ScopeDrainedFailure;

/* Records the drained scope's failure on the execution; the checked call
 * around it reads the status and keeps the failure pending for its cleanup. */
static void scope_raise_drained_failure(void *context) {
    const ScopeDrainedFailure *failure = context;
    xrt_native_scope_drained_fail(failure->scope, failure->source);
}

XRAY_API void xrt_native_scope_capture_drained(XrtTaskScope *scope, uint32_t source) {
    XrtScheduler *scheduler = scope->scheduler;
    bool enclosing_mask = scope->enclosing_mask;
    ScopeDrainedFailure failure = {scope, source};
    bool completed = xrt_native_pipe_call_checked(scope_raise_drained_failure, &failure, source);
    /* The synchronous catch restores its caller's mask. Restore the lexical
     * mask from before the cancel-masked drain after that catch has returned. */
    xrt_sched_set_cancel_mask(scheduler, enclosing_mask);
    XR_CHECK(!completed, "drained scope failure reaches the outer Pipe cleanup");
}

XRAY_API void xrt_native_scope_capture_open(XrtManagedStatus status, uint32_t source) {
    XR_CHECK(status != XRT_MANAGED_OK, "failed scope preparation has a status to capture");
    ScopeSubmitFailure failure = {status, source};
    bool completed = xrt_native_pipe_call_checked(scope_publish_submit_failure, &failure, source);
    XR_CHECK(!completed, "failed scope preparation reaches the outer Pipe cleanup");
}
