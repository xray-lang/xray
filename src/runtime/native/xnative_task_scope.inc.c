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
    XrtSingleScheduler *scheduler;
    XrtTaskScope *next, **link;
    XrtSingleTask *members;
    XrtTaskId join;
    void *reserved_frame;
    XrtTaskFrameDrop reserved_drop;
    bool enclosing_mask, body_raised;
    uint32_t pending, cancel_source;
    bool cancelling, closed, abandoned;
    XrtScopeExit exit;
    XrtTaskResult body, panic, error;
    XrtExecutionFailure body_failure;
};

static void cancel_wait(XrtSingleScheduler *s, XrtSingleTask *task) {
    if (task->state == TASK_PARKED) {
        /* Revocation completes the private registration, which unparks the
         * task; it is enqueued here only if that wakeup cannot happen. */
        task->cancel_resume = true;
        XrtTaskFrameDrop revoke = task->park_revoke;
        void *context = task->park_context;
        task->park_revoke = NULL;
        task->park_context = NULL;
        if (revoke) revoke(context);
        if (task->state == TASK_PARKED) {
            ++task->park_epoch;
            xrt_single_enqueue(s,task);
        }
        return;
    }
    XrtSingleTask *dependency = task->dependency;
    if (task->wait_previous) task->wait_previous->next = task->next;
    else dependency->waiting_first = task->next;
    if (task->next) task->next->wait_previous = task->wait_previous;
    else dependency->waiting_last = task->wait_previous;
    task->wait_previous = NULL;
    /* Keep the dependency pin through resume, just as in the ready path.
     * Cancellation does not observe its normally published result. */
    task->cancel_resume = true;
    xrt_single_enqueue(s,task);
    if (dependency->state == TASK_PROMISE && dependency->registration.promise.revoke) {
        XrtTaskFrameDrop revoke = dependency->registration.promise.revoke;
        void *context = dependency->registration.promise.context;
        dependency->registration.promise.revoke = NULL;
        dependency->registration.promise.context = NULL;
        revoke(context);
    }
}

static void request_cancel(XrtSingleScheduler *s, XrtSingleTask *task, uint32_t source, XrtTaskId issuer) {
    if (task->state == TASK_DONE || task->cancel_requested) return;
    /* A runner may test the request without the lock: publish its details
     * first. */
    task->cancel_source = source;
    task->cancel_scope = issuer;
    task->cancel_requested = true;
    if ((task->state != TASK_WAITING && task->state != TASK_PARKED) || task->step.cancel_masked) return;
    cancel_wait(s,task);
}

XR_FUNC XrtManagedStatus xrt_single_cancel(XrtSingleScheduler *s, XrtTaskId id, uint32_t source) {
    xrt_single_lock(s);
    XrtSingleTask *task = lookup(s,id);
    XrtManagedStatus status = XRT_MANAGED_ARGUMENT;
    if (task && task->owners && task->state != TASK_PROMISE) {
        request_cancel(s,task,source,0);
        status = XRT_MANAGED_OK;
    }
    xrt_single_unlock(s);
    return status;
}

XRAY_API XrtSingleScheduler *xrt_native_task_scheduler(void) {
    return xrt_execution_tasks();
}

XRAY_API bool xrt_native_task_cancel_masked(void) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    return xrt_single_cancel_masked(s);
}

XRAY_API bool xrt_native_task_mask_cleanup(void) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    bool previous = xrt_single_cancel_masked(s);
    xrt_single_set_cancel_mask(s, true);
    return previous;
}

XRAY_API void xrt_native_task_restore_cleanup_mask(bool previous) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    xrt_single_set_cancel_mask(s, previous);
}
XRAY_API XrtTaskStep xrt_native_task_end_cleanup_call(XrtTaskStep step, bool previous) {
    xrt_native_task_restore_cleanup_mask(previous);
    return step;
}

XRAY_API bool xrt_native_task_begin_cancel_unwind(uint32_t source) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    XrtTaskResult reason = {0};
    if (!s || xrt_single_cancel_masked(s)) return false;
    xrt_single_lock(s);
    bool taken = xrt_native_task_take_cancel(source, &reason);
    if (taken) {
        XrtSingleTask *t = xrt_task_current(s);
        t->unwinding_cancel = true;
        t->cancel_source = reason.source_id;
    }
    xrt_single_unlock(s);
    return taken;
}
_Noreturn XRAY_API void xrt_native_task_raise_cancel(uint32_t source) {
    const XrtSingleTask *t = xrt_task_current(xrt_execution_tasks());
    if (!t || !t->unwinding_cancel)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    xrt_native_task_check_result((XrtTaskResult){.kind=XRT_TASK_CANCELLED}, source);
    XR_UNREACHABLE();
}
XRAY_API void xrt_native_task_checkpoint(uint32_t source) {
    /* One execution lookup decides the common case: nothing to deliver. */
    xrt_single_checkpoint(xrt_execution_tasks(), source);
}
XR_FUNC void xrt_single_checkpoint(XrtSingleScheduler *s, uint32_t source) {
    if (!xrt_single_cancel_due(s)) return;
    XrtTaskResult result;
    if (xrt_native_task_take_cancel(source,&result)) xrt_native_task_check_result(result,source);
}

/* The request fields are written by whichever thread cancels; the running
 * task reads them under the scheduler lock. */
XRAY_API bool xrt_native_task_take_cancel(uint32_t source, XrtTaskResult *out) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    XrtSingleTask *task = xrt_task_current(s);
    if (!task || !out) return false;
    xrt_single_lock(s);
    bool taken = task->cancel_requested && !task->cancel_delivered;
    if (taken) {
        task->cancel_delivered = true;
        *out = (XrtTaskResult){.kind=XRT_TASK_CANCELLED, .source_id=task->cancel_source ? task->cancel_source : source, .cancel_scope=task->cancel_scope};
    }
    xrt_single_unlock(s);
    return taken;
}

static void scope_release_member(XrtTaskScope *scope, XrtSingleTask *task) {
    *task->registration.member.link = task->registration.member.next;
    if (task->registration.member.next) task->registration.member.next->registration.member.link = task->registration.member.link;
    task->scope = NULL;
    task->registration.member.link = NULL;
    task->registration.member.next = NULL;
    --task->pins;
    xrt_single_retire(scope->scheduler,task);
}

static void scope_cancel_members(XrtTaskScope *scope, uint32_t source) {
    if (scope->cancelling) return;
    scope->cancelling = true;
    scope->cancel_source = source;
    for (XrtSingleTask *task = scope->members; task; task = task->registration.member.next)
        request_cancel(scope->scheduler,task,source,scope->join);
}

static void scope_record(XrtTaskScope *scope, XrtTaskResult result) {
    if (result.kind == XRT_TASK_PANIC && scope->panic.kind != XRT_TASK_PANIC) scope->panic = result;
    if (result.kind == XRT_TASK_ERROR && scope->error.kind != XRT_TASK_ERROR) scope->error = result;
    if (result.kind == XRT_TASK_PANIC || result.kind == XRT_TASK_ERROR)
        scope_cancel_members(scope,result.source_id);
}

static void scope_destroy(XrtTaskScope *scope, bool unwinding) {
    while (scope->members) scope_release_member(scope,scope->members);
    *scope->link = scope->next;
    if (scope->next) scope->next->link = scope->link;
    XrtSingleScheduler *s = scope->scheduler;
    xrt_execution_failure_drop(&scope->body_failure);
    XrtTaskId join = scope->join;
    if (scope->reserved_frame) {
        if (scope->reserved_drop) scope->reserved_drop(scope->reserved_frame);
        else xrt_native_task_frame_free(scope->reserved_frame);
    }
    xrt_managed_metadata_free(s->billing,scope,sizeof(*scope));
    if (unwinding) (void)xrt_single_unwind_release(s,join);
    else (void)xrt_single_release(s,join);
}

static void scope_finish(XrtTaskScope *scope) {
    if (!scope->closed || scope->pending) return;
    XrtTaskResult result = scope->body;
    if (scope->exit != XRT_SCOPE_PARENT_CANCEL) {
        if (scope->panic.kind == XRT_TASK_PANIC) result = scope->panic;
        else if (scope->error.kind == XRT_TASK_ERROR) result = scope->error;
    }
    XrtSingleScheduler *s = scope->scheduler;
    XrtManagedStatus status = xrt_single_resolve(s,scope->join,result);
    if (status != XRT_MANAGED_OK) s->fault = status;
    if (scope->abandoned) scope_destroy(scope,false);
}

static void scope_member_finished(XrtSingleScheduler *s, XrtSingleTask *task) {
    XrtTaskScope *scope = task->scope;
    XR_CHECK(scope->scheduler == s && scope->pending, "completed task must be a pending scope member");
    --scope->pending;
    if (task->step.result.kind == XRT_TASK_PANIC || task->step.result.kind == XRT_TASK_ERROR)
        scope_record(scope,task->step.result);
    else scope_release_member(scope,task);
    scope_finish(scope);
}

static void scope_dispose_all(XrtSingleScheduler *s) {
    /* Tasks/continuations have already dropped their owners. Their lexical
     * scopes may themselves have been saved inside those continuations. */
    while (s->scopes) {
        XrtTaskScope *scope = s->scopes;
        s->scopes = scope->next;
        xrt_execution_failure_drop(&scope->body_failure);
        xrt_managed_metadata_free(s->billing,scope,sizeof(*scope));
    }
}

static XrtManagedStatus scope_open_locked(XrtSingleScheduler *, size_t, XrtTaskScope **);
XRAY_API XrtManagedStatus xrt_native_scope_open_checked(size_t size, XrtTaskScope **empty) {
    if (!empty || *empty) return XRT_MANAGED_ARGUMENT;
    XrtSingleScheduler *s = xrt_execution_tasks();
    xrt_single_lock(s);
    XrtManagedStatus status = scope_open_locked(s,size,empty);
    xrt_single_unlock(s);
    return status;
}

static XrtManagedStatus scope_open_locked(XrtSingleScheduler *s, size_t size, XrtTaskScope **empty) {
    XrtTaskId join = 0;
    XrtManagedStatus status = xrt_single_promise(s,&join);
    if (status != XRT_MANAGED_OK) return status;
    void *block = NULL;
    status = xrt_managed_metadata_allocate(s->billing,sizeof(XrtTaskScope),&block);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_single_unwind_release(s,join);
        return status;
    }
    XrtTaskScope *scope = block;
    *scope = (XrtTaskScope){.scheduler=s, .join=join, .next=s->scopes, .link=&s->scopes};
    if (scope->next) scope->next->link = &scope->next;
    s->scopes = scope;
    /* A scope's primary result always has its lexical consumer. It must
     * never be diagnosed again as a detached GO when its promise retires. */
    lookup(s,join)->observed = true;
    if (size) status = xrt_single_frame_allocate(s,size,&scope->reserved_frame);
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
    XrtSingleScheduler *s = scope->scheduler;
    xrt_single_lock(s);
    scope_destroy(scope,true);
    xrt_single_unlock(s);
}

_Noreturn XRAY_API void xrt_native_scope_raise_open(XrtManagedStatus status, uint32_t source) {
    XR_CHECK(status != XRT_MANAGED_OK, "the checked opener's failure edge carries its original status");
    xrt_native_managed_failure(status,source);
}

XRAY_API void xrt_native_scope_member(XrtTaskScope *scope, XrtTaskId id, uint32_t source) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    xrt_single_lock(s);
    XrtSingleTask *task = lookup(s,id);
    bool held = task && task == submit_held;
    if (held) submit_held = NULL;
    if (!scope || scope->scheduler != s || scope->closed || !task || task->started ||
        task->state != TASK_QUEUED || task->scope || !task->owners)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    /* An unpublished worker is kept only by its run. No allocation can fail
     * between submitting it and acquiring it for this scope. */
    task_watch(task);
    ++task->pins;
    task->scope = scope;
    task->observed = true;
    task->registration.member.next = scope->members;
    task->registration.member.link = &scope->members;
    if (task->registration.member.next) task->registration.member.next->registration.member.link = &task->registration.member.next;
    scope->members = task;
    ++scope->pending;
    if (held) xrt_single_enqueue(s,task);
    if (scope->cancelling) request_cancel(s,task,scope->cancel_source,scope->join);
    xrt_single_unlock(s);
}

XRAY_API XrtTaskId xrt_native_scope_leave(XrtTaskScope *scope, XrtScopeExit exit,
    XrtTaskResult body, uint32_t source) {
    if (!scope || scope->scheduler != xrt_execution_tasks() || scope->closed ||
        (unsigned)exit > XRT_SCOPE_MEMBER_CANCEL || (unsigned)body.kind > XRT_TASK_CANCELLED)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    xrt_single_lock(scope->scheduler);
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
    XrtTaskId join = scope->join;
    xrt_single_unlock(scope->scheduler);
    return join;
}

XRAY_API void xrt_native_scope_drop(XrtTaskScope *scope) {
    if (!scope || scope->scheduler->disposing) return;
    XrtSingleScheduler *s = scope->scheduler;
    xrt_single_lock(s);
    /* A language exit calls leave first and waits. If its owning frame is
     * destroyed prematurely the scheduler still drains the adopted workers. */
    if (scope->pending) {
        scope->abandoned = true;
        scope->closed = true;
        scope_cancel_members(scope,0);
    } else scope_destroy(scope,false);
    xrt_single_unlock(s);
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

static XrtTaskId scope_submit_worker(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    XrtNativeTaskStart step, const int64_t *arguments, uint32_t count, uint32_t source, TaskRoute route) {
    if (scope->closed || scope->body_raised) return 0;
    XrtTaskId child = 0;
    TaskStart start = {.leaf=leaf,.native=step,.source_id=source};
    /* No runner may claim the child before it joins the scope. */
    xrt_single_lock(scope->scheduler);
    xrt_single_hold_submission(true);
    XrtManagedStatus status = (!!leaf != !!step) ?
        submit(scope->scheduler,start,arguments,count,&child,route) : XRT_MANAGED_ARGUMENT;
    xrt_single_hold_submission(false);
    if (status == XRT_MANAGED_OK) xrt_native_scope_member(scope,child,source);
    xrt_single_unlock(scope->scheduler);
    if (status == XRT_MANAGED_OK) return child;
    ScopeSubmitFailure reason = {status, source};
    bool returned = xrt_native_scope_guard(scope,scope_publish_submit_failure,&reason);
    XR_CHECK(!returned, "failed scope submission must produce a native failure");
    return 0;
}

XRAY_API XrtTaskId xrt_native_scope_submit(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    XrtNativeTaskStart step, const int64_t *arguments, uint32_t count, uint32_t source) {
    return scope_submit_worker(scope, leaf, step, arguments, count, source, TASK_ROUTE_WORKER);
}

XRAY_API XrtTaskId xrt_native_scope_submit_main(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    XrtNativeTaskStart step, const int64_t *arguments, uint32_t count, uint32_t source) {
    return scope_submit_worker(scope, leaf, step, arguments, count, source, TASK_ROUTE_MAIN);
}

XRAY_API XrtTaskId xrt_native_scope_submit_scalar(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    const int64_t *arguments, uint32_t count, uint32_t source) {
    return scope_submit_worker(scope, leaf, NULL, arguments, count, source, TASK_ROUTE_SCALAR);
}

static void scope_raise_sleep(void *context) {
    xrt_native_sleep_raise(*(const XrtSleepFailure *)context);
}

XRAY_API void xrt_native_scope_sleep_failure(XrtTaskScope *scope, XrtSleepFailure failure) {
    bool completed = xrt_native_scope_guard(scope, scope_raise_sleep, &failure);
    XR_CHECK(!completed, "a failed scope timer supplies a pending exit");
}

XRAY_API XrtTaskId xrt_native_scope_join_handle(XrtTaskScope *scope, uint32_t source) {
    /* Only the scope's own task reads or closes it here; leave locks. */
    scope->enclosing_mask = xrt_single_cancel_masked(scope->scheduler);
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

XRAY_API XrtTaskId xrt_native_scope_poll(XrtTaskScope *scope, void **frame, XrtTaskResult *result,
    uint32_t source) {
    XrtTaskId join = xrt_native_scope_join_handle(scope, source);
    bool ready = false;
    check_status(xrt_single_poll(scope->scheduler,join,&ready,result),source);
    if (ready) return 0;
    if (!*frame) *frame = xrt_native_scope_take_frame(scope);
    return join;
}

static void scope_finish_result(XrtTaskScope *scope, XrtTaskResult result, uint32_t source, bool unwinding) {
    XrtExecutionFailure failure = {0};
    bool captured = result.failure != NULL;
    bool copied = !captured || xrt_execution_failure_copy(result.failure,&failure);
    xrt_single_set_cancel_mask(scope->scheduler, scope->enclosing_mask);
    result.failure = NULL;
    if (unwinding) {
        XrtSingleScheduler *s = scope->scheduler;
        xrt_single_lock(s);
        scope_destroy(scope,true);
        xrt_single_unlock(s);
    } else xrt_native_scope_drop(scope);
    if (!copied) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT,source);
    if (captured) xrt_execution_rethrow_take(&failure);
    xrt_native_task_check_result(result,source);
}

XRAY_API void xrt_native_scope_finish(XrtTaskScope *scope, XrtTaskResult result, uint32_t source) {
    scope_finish_result(scope,result,source,false);
}

static XrtTaskResult scope_drained_result(XrtTaskScope *scope, uint32_t source) {
    bool ready = false;
    XrtTaskResult result = {0};
    check_status(xrt_single_poll(scope->scheduler,scope->join,&ready,&result),source);
    if (!ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    return result;
}

XRAY_API void xrt_native_scope_finish_ready(XrtTaskScope *scope, uint32_t source) {
    xrt_native_scope_finish(scope,scope_drained_result(scope,source),source);
}

_Noreturn XRAY_API void xrt_native_scope_raise_drained(XrtTaskScope *scope, uint32_t source) {
    scope_finish_result(scope,scope_drained_result(scope,source),source,true);
    xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
}
