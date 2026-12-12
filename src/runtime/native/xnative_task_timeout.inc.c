/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
typedef struct XrtTaskTimeout {
    XrtScheduler *scheduler;
    XrtTaskHandle input, observation, forward, clock;
    int64_t milliseconds;
    uint32_t source, owners;
    XrtTimerEntry timer;
    XrtTaskPark park;
    uint64_t generation;
    XrtTimerEvent event;
    bool delivered;
} XrtTaskTimeout;

/* The timeout and its contender share the record; the last owner, under
 * the scheduler lock, frees it. */
static void timeout_drop(void *context) {
    XrtTaskTimeout *wait = context;
    XrtScheduler *s = wait->scheduler;
    xrt_sched_lock(s);
    bool last = !--wait->owners;
    if (last) XR_CHECK(release_owner(s,wait->input) == XRT_MANAGED_OK, "the timeout owns its input");
    xrt_sched_unlock(s);
    if (last) xrt_managed_metadata_free(s->billing,wait,sizeof(*wait));
}

static void timeout_cancel_worker(XrtTaskTimeout *wait, XrtTaskHandle worker) {
    if (!worker) return;
    XrtScheduler *s = wait->scheduler;
    const XrtTask *t = xrt_task_current(s);
    if (t != worker)
        XR_CHECK(xrt_sched_cancel(s,worker,wait->source) == XRT_MANAGED_OK, "the timeout owns its contender");
    XR_CHECK(release_owner(s,worker) == XRT_MANAGED_OK, "the timeout releases its contender once");
}

/* Detachment precedes cancellation, which can revoke another pending wait. */
static void timeout_detach(XrtTaskTimeout *wait, bool cancel_input) {
    wait->observation = 0;
    if (cancel_input)
        XR_CHECK(xrt_sched_cancel(wait->scheduler,wait->input,wait->source) == XRT_MANAGED_OK,
            "the timeout retains its input through cancellation");
    timeout_cancel_worker(wait,wait->forward);
    timeout_cancel_worker(wait,wait->clock);
}

static void timeout_abandon(void *context) {
    XrtTaskTimeout *wait = context;
    XrtScheduler *s = wait->scheduler;
    if (!s->disposing) {
        if (!aggregate_abandoned(s,wait->observation,timeout_abandon,wait)) return;
        timeout_detach(wait,true);
    }
    timeout_drop(wait);
}

static void timeout_finish(XrtTaskTimeout *wait, XrtTaskResult result, bool expired) {
    if (!wait->observation) return;
    XrtScheduler *s = wait->scheduler;
    XrtTaskHandle observer = wait->observation;
    XrtTask *promise = task_of(s,observer);
    promise->promise.revoke = NULL;
    promise->promise.context = NULL;
    timeout_detach(wait,true);
    XrtManagedStatus status = resolve_promise(s,observer,result,expired);
    if (status != XRT_MANAGED_OK) {
        XrtExecutionFailure failure = {.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=xrt_managed_value_status(status),.source_id=wait->source}};
        XR_CHECK(xrt_sched_resolve(s,observer,xrt_task_failure_result(&failure)) == XRT_MANAGED_OK,
            "a timeout can report a result retention failure without allocation");
    }
    timeout_drop(wait);
}

/* Both contenders and the observer share the record, so each step of a
 * contender runs under the scheduler lock. */
static XrtTaskStep timeout_forward_resume(void *frame, XrtTaskResult result) {
    XrtTaskTimeout *wait = frame;
    XrtScheduler *s = wait->scheduler;
    xrt_sched_lock(s);
    timeout_finish(wait,result,false);
    xrt_sched_unlock(s);
    return (XrtTaskStep){0};
}

static XrtTaskStep timeout_forward(void *context) {
    XrtTaskTimeout *wait = context;
    XrtScheduler *s = wait->scheduler;
    XrtTaskResult result = {0};
    bool ready = false;
    xrt_sched_lock(s);
    XR_CHECK(xrt_sched_poll(s,wait->input,&ready,&result) == XRT_MANAGED_OK,
        "the forward contender owns its input");
    XrtTaskStep step = {.wait_for=wait->input,.resume=timeout_forward_resume,.frame=wait,.drop_frame=timeout_drop};
    if (ready) step = timeout_forward_resume(wait,result);
    else ++wait->owners;
    xrt_sched_unlock(s);
    return step;
}

/* Under the scheduler lock, under which the timer also fires. */
static bool timeout_clock_revoke(void *context) {
    XrtTaskTimeout *wait = context;
    if (!xrt_sched_timer_cancel(&wait->timer,wait->generation)) return false;
    xrt_sched_unpark(wait->scheduler,wait->park);
    return true;
}

static void timeout_clock_drop(void *context) {
    XrtTaskTimeout *wait = context;
    XrtScheduler *s = wait->scheduler;
    xrt_sched_lock(s);
    (void)timeout_clock_revoke(wait);
    wait->park = (XrtTaskPark){0};
    timeout_drop(wait);
    xrt_sched_unlock(s);
}

static void timeout_clock_wake(void *context, XrtTimerEvent event) {
    XrtTaskTimeout *wait = context;
    wait->event = event;
    wait->delivered = true;
    xrt_sched_unpark(wait->scheduler,wait->park);
}

static XrtTaskStep timeout_clock_resume(void *frame, XrtTaskResult dependency) {
    XrtTaskTimeout *wait = frame;
    XrtScheduler *s = wait->scheduler;
    xrt_sched_lock(s);
    if (dependency.kind == XRT_TASK_CANCELLED) timeout_finish(wait,dependency,false);
    else {
        XrtExecutionFailure failure = {.kind=XRT_FAILURE_HOST_CLOCK,
            .detail.clock={.kind=3,.source_id=wait->source,.reason=XRT_CLOCK_READ_FAILED}};
        XrtTaskResult result = {.kind=XRT_TASK_ERROR,.source_id=wait->source};
        if (wait->event == XRT_TIMER_CLOCK_FAILED) result = xrt_task_failure_result(&failure);
        if (wait->event == XRT_TIMER_SHUTDOWN) result.kind = XRT_TASK_CANCELLED;
        timeout_finish(wait,result,wait->event == XRT_TIMER_DUE);
    }
    xrt_sched_unlock(s);
    return (XrtTaskStep){0};
}

static XrtTaskStep timeout_clock_locked(XrtTaskTimeout *wait);
static XrtTaskStep timeout_clock(void *context) {
    XrtTaskTimeout *wait = context;
    XrtScheduler *s = wait->scheduler;
    xrt_sched_lock(s);
    XrtTaskStep step = timeout_clock_locked(wait);
    xrt_sched_unlock(s);
    return step;
}

static XrtTaskStep timeout_clock_locked(XrtTaskTimeout *wait) {
    if (!wait->milliseconds) return timeout_clock_resume(wait,(XrtTaskResult){0});
    XrtScheduler *s = wait->scheduler;
    XrtManagedStatus status = xrt_sched_park(s,timeout_clock_revoke,wait,&wait->park);
    if (status == XRT_MANAGED_OK)
        status = xrt_sched_timer_arm(s,&wait->timer,wait->milliseconds,timeout_clock_wake,wait,&wait->generation);
    if (status == XRT_MANAGED_OK && !wait->delivered) {
        ++wait->owners;
        return (XrtTaskStep){.wait_for=XRT_TASK_PARKED,.resume=timeout_clock_resume,.frame=wait,.drop_frame=timeout_clock_drop};
    }
    wait->park = (XrtTaskPark){0};
    if (status == XRT_MANAGED_OK) return timeout_clock_resume(wait,(XrtTaskResult){0});
    XrtExecutionFailure failure = {.kind=XRT_FAILURE_VALUE,
        .detail.value={.status=xrt_managed_value_status(status),.source_id=wait->source}};
    timeout_finish(wait,xrt_task_failure_result(&failure),false);
    return (XrtTaskStep){0};
}

static XrtManagedStatus task_timeout_locked(XrtScheduler *, XrtTaskHandle, int64_t, uint32_t, XrtTaskHandle *);
/* Both contenders exist and the observer's revocation is registered before
 * any runner can start a contender. */
XR_FUNC XrtManagedStatus xrt_sched_task_timeout(XrtScheduler *s, XrtTaskHandle input,
    int64_t milliseconds, uint32_t source, XrtTaskHandle *empty) {
    xrt_sched_lock(s);
    XrtManagedStatus status = task_timeout_locked(s,input,milliseconds,source,empty);
    xrt_sched_unlock(s);
    return status;
}

static XrtManagedStatus task_timeout_locked(XrtScheduler *s, XrtTaskHandle input,
    int64_t milliseconds, uint32_t source, XrtTaskHandle *empty) {
    XrtTask *task = task_of(s,input);
    XRT_PROVEN(empty && !*empty && task && task->owners && !task->private_event,
        "a timeout observes a held language task into an empty output");
    XrtTaskHandle observer = 0;
    XrtManagedStatus status = xrt_sched_promise(s,&observer);
    if (status != XRT_MANAGED_OK) return status;
    void *storage = NULL;
    status = xrt_managed_metadata_allocate(s->billing,sizeof(XrtTaskTimeout),&storage);
    /* The observation's cold block is made now, so that reporting a result
     * it could not keep needs no allocation. */
    XrtTaskCold *cold = NULL;
    if (status == XRT_MANAGED_OK) status = task_cold(s,task_of(s,observer),&cold);
    if (status == XRT_MANAGED_OK) status = xrt_sched_retain(s,input);
    if (status != XRT_MANAGED_OK) {
        if (storage) xrt_managed_metadata_free(s->billing,storage,sizeof(XrtTaskTimeout));
        (void)release_owner(s,observer);
        return status;
    }
    XrtTaskTimeout *wait = storage;
    int64_t delay = milliseconds < 0 ? 0 : milliseconds > XRT_TIMER_MAX_DELAY_MS ? XRT_TIMER_MAX_DELAY_MS : milliseconds;
    *wait = (XrtTaskTimeout){.scheduler=s,.input=input,.observation=observer,.milliseconds=delay,.source=source,.owners=1};
    /* The timer starts only when its contender is dispatched. An input that
     * finishes while the forward contender is parked first queues its resume. */
    ++wait->owners;
    status = xrt_sched_spawn_owned(s,timeout_forward,wait,timeout_drop,0,source,NULL,0,NULL,&wait->forward);
    if (status == XRT_MANAGED_OK) {
        ++wait->owners;
        status = xrt_sched_spawn_owned(s,timeout_clock,wait,timeout_drop,0,source,NULL,0,NULL,&wait->clock);
    }
    if (status != XRT_MANAGED_OK) {
        timeout_detach(wait,false);
        timeout_drop(wait);
        (void)release_owner(s,observer);
        return status;
    }
    xrt_sched_on_wait_cancel(s,observer,timeout_abandon,wait);
    *empty = observer;
    return XRT_MANAGED_OK;
}
