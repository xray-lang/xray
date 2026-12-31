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
    XrtTaskHandle join;
    void *reserved_frame;
    /* The unwind count of the code that opened the scope, which also ends it,
     * and the count, the mask and the delivery of a cancellation that it had
     * then. */
    _Atomic(uint16_t) *unwinds;
    uint16_t enclosing_unwinds;
    bool enclosing_mask, enclosing_delivered;
    /* A cancellation was already unwinding the body when the first member
     * failed, so the error is not the reason the scope ends. */
    bool error_late;
    bool isolated, cancelling, closed, abandoned;
    uint32_t pending, cancel_source;
    uint64_t admitted; /* All members so far. */
    size_t failed; /* The members of an isolated scope that threw. */
    XrtManagedHeader *failures; /* The rows that the scope passes on for them. */
    uint32_t member_error; /* For the next member. */
    XrtScopeExit exit;
    XrtTaskResult body, error;
    XrtExecutionFailure body_failure;
};

static void request_cancel(XrtScheduler *s, XrtTask *task, uint32_t source) {
    if (task->state == TASK_DONE || task->cancel_requested) return;
    /* A runner may test the request without the lock: publish its details
     * first. */
    task->cancel_source = source;
    task->cancel_requested = true;
    sched_cancel_watch(s,task);
    /* The task's park word decides between its wakeup and the request. */
    park_cancel(s,task);
}

XR_FUNC XrtManagedStatus xrt_sched_cancel(XrtScheduler *s, XrtTaskHandle id, uint32_t source) {
    xrt_sched_lock(s);
    XrtTask *task = task_of(s,id);
    XRT_PROVEN(task && task_handles(task) && task->state != TASK_PROMISE, "a cancellation names a held language task");
    request_cancel(s,task,source);
    xrt_sched_unlock(s);
    return XRT_MANAGED_OK;
}

XR_FUNC bool xrt_sched_withdraw(XrtScheduler *s) {
    atomic_store_explicit(&s->withdrawn, true, memory_order_relaxed);
    XrtTask *t = xrt_task_current(s);
    if (t) withdraw_running(s, t);
    return t != NULL;
}

XRAY_API XrtScheduler *xrt_native_task_scheduler(void) {
    return xrt_execution_tasks();
}

XRAY_API bool xrt_native_task_cancel_masked(void) {
    XrtScheduler *s = xrt_execution_tasks();
    return xrt_sched_cancel_masked(s);
}

XRAY_API uint8_t xrt_native_task_is_cancelled(void) {
    /* A callback of a batch runs for the task that waits for the batch. */
    const XrtTask *t = task_here(xrt_execution_tasks());
    if (t && atomic_load_explicit(&t->cancel_requested, memory_order_acquire)) return true;
    const XrtHostExecutionControl *host = xrt_execution_host_control();
    return host && !host->current(host->context);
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

XRAY_API bool xrt_native_task_park_mask(bool caller) {
    XrtScheduler *s = xrt_execution_tasks();
    bool parked = xrt_sched_cancel_masked(s);
    xrt_sched_set_cancel_mask(s, caller);
    return parked;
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
        *out = (XrtTaskResult){.kind=XRT_TASK_CANCELLED, .source_id=task->cancel_source ? task->cancel_source : source};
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
        request_cancel(scope->scheduler,task,source);
}

static void scope_record(XrtTaskScope *scope, XrtTaskResult result) {
    if (result.kind != XRT_TASK_ERROR) return;
    if (scope->error.kind != XRT_TASK_ERROR) {
        scope->error = result;
        scope->error_late = !scope->abandoned &&
            atomic_load_explicit(scope->unwinds, memory_order_relaxed) != scope->enclosing_unwinds;
    }
    scope_cancel_members(scope,result.source_id);
}

static void scope_destroy(XrtTaskScope *scope) {
    while (scope->members) scope_release_member(scope,scope->members);
    *scope->link = scope->next;
    if (scope->next) scope->next->link = scope->link;
    XrtScheduler *s = scope->scheduler;
    xrt_execution_failure_drop(&scope->body_failure);
    XrtTaskHandle join = scope->join;
    xrt_native_task_frame_free(scope->reserved_frame);
    xrt_managed_metadata_free(s->billing,scope,sizeof(*scope));
    (void)xrt_sched_release(s,join);
}

static void scope_finish(XrtTaskScope *scope) {
    if (!scope->closed || scope->pending) return;
    XrtTaskResult result = scope->body;
    if (scope->exit != XRT_SCOPE_PARENT_CANCEL) {
        if (scope->error.kind == XRT_TASK_ERROR) result = scope->error;
        else if (scope->failed)
            result = (XrtTaskResult){.kind=XRT_TASK_ERROR,.source_id=scope->members->step.result.source_id};
    }
    XrtScheduler *s = scope->scheduler;
    XrtManagedStatus status = xrt_sched_resolve(s,scope->join,result);
    if (status != XRT_MANAGED_OK) s->fault = status;
    if (scope->abandoned) scope_destroy(scope);
}

static void scope_member_finished(XrtScheduler *s, XrtTask *task) {
    XrtTaskScope *scope = task_scope(task);
    XR_CHECK(scope->scheduler == s && scope->pending, "completed task must be a pending scope member");
    --scope->pending;
    /* Whoever awaited the task may be taking its value away right now; an
     * error stays. */
    if (task->step.result.kind == XRT_TASK_ERROR) {
        XrtTaskResult result = task->step.result;
        if (scope->isolated && xrt_native_task_error_taken(result).kind != XRT_TASK_ERROR) ++scope->failed;
        else {
            if (!result.failure) result.value |= (int64_t)((uint64_t)scope_member(task)->member_error << 32);
            scope_record(scope,result);
        }
    } else scope_release_member(scope,task);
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

XRAY_API XrtTaskScope *xrt_native_scope_open_reserved(size_t size, uint32_t source) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtTaskHandle join = 0;
    void *block = NULL, *frame = NULL;
    xrt_sched_lock(s);
    XrtManagedStatus status = xrt_sched_promise(s,&join);
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(s->billing,sizeof(XrtTaskScope),&block);
    if (status == XRT_MANAGED_OK && size) status = xrt_sched_frame_allocate(s,size,&frame);
    if (status != XRT_MANAGED_OK) {
        xrt_sched_unlock(s);
        xrt_fatal_managed(xrt_exec_current(),status,source);
    }
    XrtTaskScope *scope = block;
    const XrtTask *owner = xrt_task_current(s);
    *scope = (XrtTaskScope){.scheduler=s, .join=join, .next=s->scopes, .link=&s->scopes, .reserved_frame=frame,
        .unwinds=xrt_sched_unwind_count(s), .enclosing_mask=xrt_sched_cancel_masked(s),
        .enclosing_delivered=owner && owner->cancel_delivered};
    XR_CHECK(scope->unwinds, "a task or the root opens a scope");
    scope->enclosing_unwinds = atomic_load_explicit(scope->unwinds, memory_order_relaxed);
    if (scope->next) scope->next->link = &scope->next;
    s->scopes = scope;
    /* A scope's primary result always has its lexical consumer. It must
     * never be diagnosed again as a detached GO when its promise retires. */
    task_of(s,join)->observed = true;
    xrt_sched_unlock(s);
    return scope;
}

XRAY_API void xrt_native_scope_isolate(XrtTaskScope *scope) {
    XRT_PROVEN(!scope->members && !scope->closed, "a scope is isolated before it has members");
    scope->isolated = true;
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
    member->member_position = scope->admitted++;
    member->member_error = scope->member_error;
    scope->member_error = 0;
    task->observed = true;
    member->member_next = scope->members;
    member->member_link = &scope->members;
    if (member->member_next) scope_member(member->member_next)->member_link = &member->member_next;
    scope->members = task;
    ++scope->pending;
    if (scope->cancelling) request_cancel(s,task,scope->cancel_source);
}

XRAY_API XrtTaskHandle xrt_native_scope_leave(XrtTaskScope *scope, XrtScopeExit exit,
    XrtTaskResult body, uint32_t source) {
    XRT_PROVEN(scope && scope->scheduler == xrt_execution_tasks() &&
        (!scope->closed || (scope->exit == XRT_SCOPE_NORMAL && exit == XRT_SCOPE_PARENT_CANCEL)) &&
        (unsigned)exit <= XRT_SCOPE_MEMBER_CANCEL && (unsigned)body.kind <= XRT_TASK_CANCELLED,
        "a scope leaves once, or again when a cancellation ends the wait at its end");
    /* The body owns this payload until leave commits. A failed copy can
     * neither leave the scheduler locked nor publish a partial exit. */
    if (body.failure && body.failure != &scope->body_failure) {
        if (!xrt_execution_failure_copy(body.failure, &scope->body_failure)) {
            xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, source);
        }
        body.failure = &scope->body_failure;
    }
    xrt_sched_lock(scope->scheduler);
    if (exit == XRT_SCOPE_PARENT_CANCEL && body.kind != XRT_TASK_CANCELLED)
        body = (XrtTaskResult){.kind=XRT_TASK_CANCELLED,.source_id=source};
    /* What ends a scope is decided once. A cancellation that begins to unwind
     * the body after a member has failed goes no further than this boundary,
     * whether it was requested of the task or came with a sibling that the
     * scope stopped. Any other carries on outwards. */
    if (body.kind == XRT_TASK_CANCELLED)
        exit = scope->error.kind == XRT_TASK_ERROR && !scope->error_late ? XRT_SCOPE_MEMBER_CANCEL : XRT_SCOPE_PARENT_CANCEL;
    bool finished = scope->closed && !scope->pending;
    scope->body = body;
    scope->exit = exit;
    scope->closed = true;
    scope_record(scope,body);
    if (exit != XRT_SCOPE_NORMAL || body.kind == XRT_TASK_CANCELLED)
        scope_cancel_members(scope,source);
    if (!finished) scope_finish(scope);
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
    } else scope_destroy(scope);
    xrt_sched_unlock(s);
}

XRAY_API void xrt_native_scope_member_error(XrtTaskScope *scope, uint32_t member) {
    scope->member_error = member;
}

static XrtTaskHandle scope_submit_worker(XrtTaskScope *scope, TaskStart start, const int64_t *arguments,
    uint32_t count, TaskRoute route) {
    XrtTaskHandle child = 0;
    XRT_PROVEN(!!start.leaf != !!start.native, "a scope child has exactly one entry form");
    check_status(submit(scope->scheduler,start,arguments,count,&child,route,scope),site_source(start.source_id));
    return child;
}

XRAY_API XrtTaskHandle xrt_native_scope_submit(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    XrtNativeTaskStart step, const int64_t *arguments, uint32_t count, uint32_t source,
    const char *name, uint32_t name_length) {
    return scope_submit_worker(scope, (TaskStart){.leaf=leaf,.native=step,.source_id=source,.name=name,
        .name_length=name_length}, arguments, count, TASK_ROUTE_WORKER);
}

XRAY_API XrtTaskHandle xrt_native_scope_submit_main(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    XrtNativeTaskStart step, const int64_t *arguments, uint32_t count, uint32_t source,
    const char *name, uint32_t name_length) {
    return scope_submit_worker(scope, (TaskStart){.leaf=leaf,.native=step,.source_id=source,.name=name,
        .name_length=name_length}, arguments, count, TASK_ROUTE_MAIN);
}

XRAY_API XrtTaskHandle xrt_native_scope_submit_scalar(XrtTaskScope *scope, XrtNativeTaskWorker leaf,
    const int64_t *arguments, uint32_t count, uint32_t source, const char *name, uint32_t name_length) {
    return scope_submit_worker(scope, (TaskStart){.leaf=leaf,.source_id=source,.name=name,
        .name_length=name_length}, arguments, count, TASK_ROUTE_SCALAR);
}

XRAY_API XrtTaskHandle xrt_native_scope_join_handle(XrtTaskScope *scope, XrtScopeExit exit, uint32_t source) {
    /* Only the scope's own task reads or closes it here; leave locks. */
    if (scope->closed && (exit != XRT_SCOPE_PARENT_CANCEL || scope->exit != XRT_SCOPE_NORMAL)) return scope->join;
    XrtTaskResult body = {.kind=XRT_TASK_VALUE};
    if (exit == XRT_SCOPE_PARENT_CANCEL) {
        body = xrt_task_failure_result(xrt_unwind_failure(xrt_exec_current()));
        body.failure = NULL; /* the landing keeps it for the code around the scope */
    }
    return xrt_native_scope_leave(scope, exit, body, source);
}

XRAY_API XrtTaskHandle xrt_native_scope_poll(XrtTaskScope *scope, XrtScopeExit exit, void **frame,
    XrtTaskResult *result, uint32_t source) {
    XrtTaskHandle join = xrt_native_scope_join_handle(scope, exit, source);
    bool ready = false;
    check_status(xrt_sched_poll(scope->scheduler,join,&ready,result),source);
    if (ready) return 0;
    if (!*frame) {
        *frame = scope->reserved_frame;
        XR_CHECK(*frame, "a lexical task scope reserves its first continuation before submission");
        scope->reserved_frame = NULL;
    }
    return join;
}

XRAY_API bool xrt_native_scope_unwinds(XrtTaskScope *scope) {
    if (scope->exit != XRT_SCOPE_MEMBER_CANCEL) {
        xrt_native_scope_drop(scope);
        return true;
    }
    atomic_store_explicit(scope->unwinds, scope->enclosing_unwinds, memory_order_relaxed);
    XrtTask *owner = xrt_task_current(scope->scheduler);
    if (owner && !scope->enclosing_delivered) owner->cancel_delivered = owner->unwinding_cancel = false;
    xrt_unwind_drop(xrt_exec_current());
    return false;
}

/* One field of the row of a failed member. */
static uint8_t *scope_failure_field(const XrtScopeErrorHome *home, uint8_t *row, const XrtValueImageType *type,
    uint32_t field) {
    XR_CHECK(type->kind == XRT_VALUE_RECORD && type->field_count == 3, "a failure has a name, a position and an error");
    return row + home->image->slots[type->first_field + field].offset;
}
/* Makes the TaskFailures<E> of an isolated scope. Every member is done, and
 * those that threw are all that is left of them, the last one first. The rows
 * borrow what their errors hold, and the Array keeps it. */
static void scope_failures(XrtTaskScope *scope, const XrtScopeErrorHome *home, uint32_t source) {
    const XrtValueImage *image = home->image;
    const XrtValueImageType *sum = &image->types[home->type - 1];
    XR_CHECK(sum->kind == XRT_VALUE_SUM && sum->variant_count == 1 && sum->field_count == 1 &&
        sum->size == home->size, "an isolated scope passes on its failures in one Array");
    const XrtValueImageSlot *errors = &image->slots[sum->first_field];
    const XrtValueImageType *row = &image->types[image->types[errors->type - 1].element - 1];
    const size_t error_size = image->types[image->slots[row->first_field + 2].type - 1].size;
    XrtExec *exec = xrt_exec_current();
    uint8_t *rows = scope->failed <= SIZE_MAX / row->size ? xr_malloc(scope->failed * row->size) : NULL;
    if (!rows) xrt_fatal_managed(exec, XRT_MANAGED_OOM, source);
    memset(rows, 0, scope->failed * row->size);
    size_t at = scope->failed;
    for (const XrtTask *task = scope->members; task; task = scope_member(task)->member_next) {
        const XrtTaskCold *member = scope_member(task);
        XrtTaskResult result = task->step.result;
        if (!result.failure) result.value |= (int64_t)((uint64_t)member->member_error << 32);
        XR_CHECK(at, "a scope counts the members that threw");
        uint8_t *failure = rows + --at * row->size;
        XrtManagedHeader *name = xrt_native_string_create(task->name ? task->name : "", task->name_length, source);
        const int64_t position = (int64_t)member->member_position;
        memcpy(scope_failure_field(home, failure, row, 0), &name, sizeof(name));
        memcpy(scope_failure_field(home, failure, row, 1), &position, sizeof(position));
        bool received = xrt_native_task_error_receive(result, image, home->metadata, home->metadata_size,
            scope_failure_field(home, failure, row, 2), error_size, source);
        XR_CHECK(received, "a failed member holds the error that it threw");
    }
    XR_CHECK(!at && !scope->failures, "a scope passes on the failure of each member once");
    XrtManagedStatus status = home->rows(home->context, errors->type, rows, scope->failed, &scope->failures);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(exec, status, source);
    for (; at < scope->failed; ++at) {
        XrtManagedHeader *name;
        memcpy(&name, scope_failure_field(home, rows + at * row->size, row, 0), sizeof(name));
        xrt_managed_drop(name);
    }
    xr_free(rows);
    memset(home->error, 0, home->size);
    memcpy((uint8_t *)home->error + errors->offset, &scope->failures, sizeof(scope->failures));
}
XR_FUNC bool xrt_scope_error_receive(XrtTaskScope *scope, XrtTaskResult result, const XrtScopeErrorHome *home,
    uint32_t source) {
    if (result.kind != XRT_TASK_ERROR || !scope->isolated || !scope->failed || scope->error.kind == XRT_TASK_ERROR)
        return xrt_native_task_error_receive(result, home->image, home->metadata, home->metadata_size,
            home->error, home->size, source);
    scope_failures(scope, home, source);
    return true;
}
static XrtManagedStatus native_scope_rows(void *context, uint32_t type, const void *rows, size_t count,
    XrtManagedHeader **empty) {
    *empty = xrt_native_array_inline_create(context, type, rows, count, 0);
    return XRT_MANAGED_OK;
}
XRAY_API bool xrt_native_scope_error_receive(XrtTaskScope *scope, XrtTaskResult result, const XrtValueImage *image,
    uint32_t type, const uint8_t *metadata, size_t metadata_size, void *error, size_t error_size, uint32_t source) {
    const XrtScopeErrorHome home = {.image=image, .type=type, .metadata=metadata, .metadata_size=metadata_size,
        .error=error, .size=error_size, .rows=native_scope_rows, .context=(void *)image};
    return xrt_scope_error_receive(scope, result, &home, source);
}

XRAY_API uint8_t xrt_native_scope_finish_status(XrtTaskScope *scope, XrtTaskResult result, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtExecutionFailure failure = {0};
    /* The scope owns the failure its result borrows. */
    if (result.failure && !xrt_execution_failure_copy(result.failure,&failure))
        xrt_fatal_managed(exec,XRT_MANAGED_REFCOUNT,source);
    xrt_sched_set_cancel_mask(scope->scheduler, scope->enclosing_mask);
    if (scope->failures) xrt_managed_drop(scope->failures);
    scope->failures = NULL;
    xrt_native_scope_drop(scope);
    return (uint8_t)(result.failure ? xrt_fail_rethrow_take(exec,&failure) : xrt_task_result_fail(exec,result,source));
}
