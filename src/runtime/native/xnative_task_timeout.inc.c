/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
/* A timeout watches its input and holds a timer, and whichever comes first
 * settles the observation that the caller waits for. Both report under the
 * scheduler lock. The record lasts until the observation is settled and the
 * timer can no longer notify. */
typedef struct XrtTaskTimeout {
    XrtScheduler *scheduler;
    XrtTaskHandle input, observation;
    XrtTaskWatch watch;
    XrtTimerEntry timer;
    uint64_t generation;
    uint32_t source;
    bool timed;
} XrtTaskTimeout;

static void timeout_free(XrtTaskTimeout *wait) {
    XrtScheduler *s = wait->scheduler;
    XR_CHECK(release_owner(s,wait->input) == XRT_MANAGED_OK, "the timeout owns its input");
    xrt_managed_metadata_free(s->billing,wait,sizeof(*wait));
}

/* A timer that was already taken from its wheel still notifies, and the
 * notification then frees the record. */
static void timeout_leave(XrtTaskTimeout *wait) {
    watch_unlink(&wait->watch);
    wait->observation = 0;
    if (wait->timed && xrt_sched_timer_cancel(&wait->timer,wait->generation)) wait->timed = false;
    if (!wait->timed) timeout_free(wait);
}

static void timeout_cancel_input(XrtTaskTimeout *wait) {
    XR_CHECK(xrt_sched_cancel(wait->scheduler,wait->input,wait->source) == XRT_MANAGED_OK,
        "the timeout retains its input through cancellation");
}

/* Whoever waited is gone. The record leaves the input before it cancels it,
 * because a cancellation can revoke another pending wait. */
static void timeout_abandon(void *context) {
    XrtTaskTimeout *wait = context;
    XrtScheduler *s = wait->scheduler;
    if (!s->disposing && !aggregate_abandoned(s,wait->observation,timeout_abandon,wait)) return;
    watch_unlink(&wait->watch);
    wait->observation = 0;
    if (!s->disposing) timeout_cancel_input(wait);
    timeout_leave(wait);
}

/* RESULT is whether the time ran out, or a cancellation. The outcome of the
 * input stays with it. An input that was too late is cancelled before the
 * caller can see that. */
static void timeout_settle(XrtTaskTimeout *wait, XrtTaskResult result) {
    XrtScheduler *s = wait->scheduler;
    XrtTaskHandle observation = wait->observation;
    XrtTask *promise = task_of(s,observation);
    promise->promise.revoke = NULL;
    promise->promise.context = NULL;
    watch_unlink(&wait->watch);
    wait->observation = 0;
    if (result.kind == XRT_TASK_VALUE && !result.value) task_of(s,wait->input)->observed = true;
    else timeout_cancel_input(wait);
    XrtManagedStatus status = resolve_promise(s,observation,result);
    if (status != XRT_MANAGED_OK) task_managed_fatal(s,status,wait->source);
    timeout_leave(wait);
}

static void timeout_input_done(XrtScheduler *s, XrtTask *input, XrtTaskWatch *watch) {
    (void)s;
    XrtTaskTimeout *wait = watch->context;
    if (input) timeout_settle(wait,(XrtTaskResult){.kind=XRT_TASK_VALUE});
}

/* An input that is done by now was in time. */
static void timeout_due(void *context, XrtTimerEvent event) {
    XrtTaskTimeout *wait = context;
    XrtScheduler *s = wait->scheduler;
    wait->timed = false;
    if (!wait->observation) {
        timeout_free(wait);
        return;
    }
    /* The disposal comes to the observation next and abandons it. */
    if (s->disposing) return;
    if (event == XRT_TIMER_CLOCK_FAILED)
        xrt_physical_exit(s->sources, (XrtExecutionFailure){.kind=XRT_FAILURE_HOST_CLOCK,
            .detail.clock={.kind=3,.source_id=wait->source,.reason=XRT_CLOCK_READ_FAILED}});
    timeout_settle(wait,event == XRT_TIMER_SHUTDOWN ?
        (XrtTaskResult){.kind=XRT_TASK_CANCELLED,.source_id=wait->source} :
        (XrtTaskResult){.kind=XRT_TASK_VALUE,.value=task_of(s,wait->input)->state != TASK_DONE});
}

/* The time counts from here, whenever a runner gets to the input. */
static XrtManagedStatus task_timeout_locked(XrtScheduler *s, XrtTaskHandle input,
    int64_t milliseconds, uint32_t source, XrtTaskHandle *empty) {
    XrtTask *task = task_of(s,input);
    XRT_PROVEN(empty && !*empty && task && task_handles(task) && !task->private_event,
        "a timeout observes a held language task into an empty output");
    XrtTaskHandle observation = 0;
    XrtManagedStatus status = xrt_sched_promise(s,&observation);
    if (status != XRT_MANAGED_OK) return status;
    void *storage = NULL;
    status = xrt_managed_metadata_allocate(s->billing,sizeof(XrtTaskTimeout),&storage);
    if (status == XRT_MANAGED_OK) status = xrt_sched_retain(s,input);
    if (status != XRT_MANAGED_OK) {
        if (storage) xrt_managed_metadata_free(s->billing,storage,sizeof(XrtTaskTimeout));
        (void)release_owner(s,observation);
        return status;
    }
    XrtTaskTimeout *wait = storage;
    *wait = (XrtTaskTimeout){.scheduler=s,.input=input,.observation=observation,.source=source};
    wait->watch = (XrtTaskWatch){.notify=timeout_input_done,.context=wait};
    *empty = observation;
    /* From here on, an unfinished input reports its completion under the lock. */
    task_watch(task);
    int64_t delay = xrt_timer_delay(milliseconds);
    if (task->state == TASK_DONE || !delay) {
        timeout_settle(wait,(XrtTaskResult){.kind=XRT_TASK_VALUE,.value=task->state != TASK_DONE});
        return XRT_MANAGED_OK;
    }
    watch_link(task,&wait->watch);
    xrt_sched_on_wait_cancel(s,observation,timeout_abandon,wait);
    wait->timed = true;
    status = xrt_sched_timer_arm(s,&wait->timer,delay,timeout_due,wait,&wait->generation);
    if (status == XRT_MANAGED_OK) return status;
    *empty = 0;
    wait->timed = false;
    task_of(s,observation)->promise.revoke = NULL;
    task_of(s,observation)->promise.context = NULL;
    timeout_leave(wait);
    (void)release_owner(s,observation);
    return status;
}

XR_FUNC XrtManagedStatus xrt_sched_task_timeout(XrtScheduler *s, XrtTaskHandle input,
    int64_t milliseconds, uint32_t source, XrtTaskHandle *empty) {
    xrt_sched_lock(s);
    XrtManagedStatus status = task_timeout_locked(s,input,milliseconds,source,empty);
    xrt_sched_unlock(s);
    return status;
}
