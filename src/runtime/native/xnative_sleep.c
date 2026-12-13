/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_task.h"
#include "xnative_execution.h"
#include "xnative_status.h"
#include "xnative_task_record.h"
#include "xray_native_values.h"
#include "base/xchecks.h"

/* A task sleeps on its own processor's wheel without the scheduler lock:
 * the timer's notification only unparks it. The root, and a sleep that
 * resolves a promise, arm under the lock and are notified under it. */
typedef struct XrtSleepOperation {
    XrtScheduler *scheduler;
    XrtTimerEntry timer;
    uint64_t generation;
    XrtTaskHandle ready;
    XrtTaskPark park;
    /* Stored by the notification as its last touch of an operation armed
     * without the lock; such an owner whose cancel lost waits for it. */
    _Atomic(bool) delivered;
    /* A cancel unlinked the timer, or it was never armed: no notification
     * comes. */
    bool cancelled;
    bool locked;
    XrtTimerEvent event;
} XrtSleepOperation;

static void sleep_wake(void *context, XrtTimerEvent event) {
    XrtSleepOperation *operation = context;
    XrtScheduler *scheduler = operation->scheduler;
    XrtTaskHandle ready = operation->ready;
    XrtTaskPark park = operation->park;
    operation->event = event;
    atomic_store_explicit(&operation->delivered, true, memory_order_release);
    if (scheduler->disposing) return;
    if (ready == XRT_TASK_PARKED) {
        xrt_sched_unpark(scheduler, park);
    } else {
        XrtManagedStatus status = xrt_sched_resolve(scheduler, ready, (XrtTaskResult){0});
        XR_CHECK(status == XRT_MANAGED_OK, "a sleep timer resolves its promise exactly once");
    }
}

/* Unlinks the timer, or, when a run took it first, waits until its
 * notification is done with the operation. Under the scheduler lock a
 * locked operation's notification is already done. */
static bool sleep_cancel_timer(XrtSleepOperation *operation) {
    if (xrt_sched_timer_cancel(&operation->timer, operation->generation)) {
        operation->cancelled = true;
        return true;
    }
    if (!operation->locked && !operation->cancelled)
        while (!atomic_load_explicit(&operation->delivered, memory_order_acquire)) XR_CPU_PAUSE();
    return false;
}

static void sleep_cancel_wait(void *context) {
    XrtSleepOperation *operation = context;
    (void)sleep_cancel_timer(operation);
    if (operation->ready == XRT_TASK_PARKED) xrt_sched_unpark(operation->scheduler, operation->park);
}

/* Under the scheduler lock, while the task is parked. A timer that a run
 * already took completes the registration itself. */
static bool sleep_revoke(void *context) {
    XrtSleepOperation *operation = context;
    if (!xrt_sched_timer_cancel(&operation->timer,operation->generation)) return false;
    operation->cancelled = true;
    xrt_sched_unpark(operation->scheduler, operation->park);
    return true;
}

XRAY_API void xrt_native_sleep_drop(XrtSleepWait *token) {
    if (!token) return;
    if (!token->operation) {
        token->ready = NULL;
        return;
    }
    XrtSleepOperation *operation = token->operation;
    XrtScheduler *scheduler = operation->scheduler;
    *token = (XrtSleepWait){0};
    if (!operation->locked) {
        sleep_cancel_wait(operation);
        xrt_sched_meta_free(scheduler, operation, sizeof(*operation));
        return;
    }
    xrt_sched_lock(scheduler);
    sleep_cancel_wait(operation);
    if (operation->ready != XRT_TASK_PARKED && !scheduler->disposing) {
        xrt_sched_close_wait(scheduler,operation->ready);
        (void)xrt_sched_release(scheduler,operation->ready);
    }
    xrt_sched_meta_free(scheduler, operation, sizeof(*operation));
    xrt_sched_unlock(scheduler);
}

/* The outcome of a delivered timer or a taken turn: OK, or the failure
 * recorded in exec. */
static XrtStatus sleep_finish(XrtExec *exec, XrtSleepWait *token, uint32_t source) {
    if (token && token->ready == XRT_TASK_YIELD && !token->operation) {
        token->ready = NULL;
        return XRT_STATUS_OK;
    }
    XRT_PROVEN(token && token->operation && token->ready, "a sleep finishes the token it began");
    /* A locked timer writes the outcome under the scheduler lock; the other
     * kind publishes it with its delivery mark. */
    XrtScheduler *scheduler = token->operation->scheduler;
    bool locked = token->operation->locked;
    if (locked) xrt_sched_lock(scheduler);
    bool delivered = atomic_load_explicit(&token->operation->delivered, memory_order_acquire);
    XrtTimerEvent event = token->operation->event;
    xrt_native_sleep_drop(token);
    if (locked) xrt_sched_unlock(scheduler);
    XRT_PROVEN(delivered, "only a delivered timer is finished");
    (void)delivered;
    if (event == XRT_TIMER_CLOCK_FAILED) return xrt_fail_timer_clock(exec, source);
    if (event == XRT_TIMER_SHUTDOWN) return xrt_sched_fail_wait_cancelled(exec, scheduler, source);
    return XRT_STATUS_OK;
}

XRAY_API bool xrt_native_sleep_finish(XrtSleepWait *token, uint32_t source) {
    return sleep_finish(xrt_exec_current(), token, source) != XRT_STATUS_OK;
}

/* A running task parks on its own registration: nothing here takes the
 * scheduler lock. Once the timer is armed a run may take it at any time,
 * so the operation is read again only through its delivery mark. */
static XrtStatus sleep_task_begin(XrtExec *exec, XrtScheduler *scheduler, int64_t ms, XrtSleepWait *empty,
    uint32_t source) {
    XR_DCHECK(scheduler->billing, "a running task's scheduler has its billing owner");
    void *storage = NULL;
    XrtManagedStatus status = xrt_sched_meta_allocate(scheduler, sizeof(XrtSleepOperation), &storage);
    if (status != XRT_MANAGED_OK) return xrt_fail_managed(exec, status, source);
    XrtSleepOperation *operation = storage;
    *operation = (XrtSleepOperation){.scheduler=scheduler, .ready=XRT_TASK_PARKED};
    atomic_init(&operation->delivered, false);
    status = xrt_sched_park_arm(scheduler, sleep_revoke, operation, &operation->park);
    if (status != XRT_MANAGED_OK) {
        xrt_sched_meta_free(scheduler, operation, sizeof(*operation));
        return xrt_fail_managed(exec, status, source);
    }
    *empty = (XrtSleepWait){.operation=operation, .ready=XRT_TASK_PARKED};
    status = xrt_sched_timer_arm_wake(scheduler, &operation->timer, ms, sleep_wake, operation, &operation->generation);
    if (status != XRT_MANAGED_OK) {
        operation->cancelled = true;
        xrt_native_sleep_drop(empty);
        return xrt_fail_managed(exec, status, source);
    }
    if (atomic_load_explicit(&operation->delivered, memory_order_acquire)) return sleep_finish(exec, empty, source);
    return XRT_STATUS_OK;
}

/* Every failure releases what this call took, the scheduler lock included,
 * before it returns. */
static XrtStatus sleep_begin(XrtExec *exec, int64_t ms, XrtSleepWait *empty, uint32_t source, bool direct) {
    XRT_PROVEN(empty && !empty->operation && !empty->ready, "a sleep begins on an empty token");
    if (ms < 0 || ms > XRT_TIMER_MAX_DELAY_MS) return xrt_fail_managed(exec, XRT_MANAGED_BOUNDS, source);
    if (!ms) return XRT_STATUS_OK;
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(scheduler && !scheduler->disposing, "a sleep runs in a live scheduler");
    if (direct && xrt_task_current(scheduler)) return sleep_task_begin(exec, scheduler, ms, empty, source);
    xrt_sched_lock(scheduler);
    XrtTaskHandle ready = direct ? XRT_TASK_PARKED : 0;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (!direct) status = xrt_sched_promise(scheduler, &ready);
    else if (!scheduler->billing) status = xrt_native_values_prepare(scheduler->values, &scheduler->billing);
    if (status != XRT_MANAGED_OK) {
        xrt_sched_unlock(scheduler);
        return xrt_fail_managed(exec, status, source);
    }
    void *storage = NULL;
    status = xrt_sched_meta_allocate(scheduler, sizeof(XrtSleepOperation), &storage);
    if (status != XRT_MANAGED_OK) {
        if (!direct) (void)xrt_sched_unwind_release(scheduler, ready);
        xrt_sched_unlock(scheduler);
        return xrt_fail_managed(exec, status, source);
    }
    XrtSleepOperation *operation = storage;
    *operation = (XrtSleepOperation){.scheduler=scheduler, .ready=ready, .locked=true};
    atomic_init(&operation->delivered, false);
    if (direct) {
        status = xrt_sched_park(scheduler, sleep_revoke, operation, &operation->park);
        if (status != XRT_MANAGED_OK) {
            xrt_sched_meta_free(scheduler, operation, sizeof(*operation));
            xrt_sched_unlock(scheduler);
            return xrt_fail_managed(exec, status, source);
        }
    }
    *empty = (XrtSleepWait){.operation=operation, .ready=ready};
    status = xrt_sched_timer_arm(scheduler, &operation->timer, ms, sleep_wake, operation, &operation->generation);
    if (status != XRT_MANAGED_OK) {
        xrt_native_sleep_drop(empty);
        xrt_sched_unlock(scheduler);
        return xrt_fail_managed(exec, status, source);
    }
    XrtStatus outcome = XRT_STATUS_OK;
    if (atomic_load_explicit(&operation->delivered, memory_order_relaxed)) outcome = sleep_finish(exec, empty, source);
    else if (!direct) xrt_sched_on_wait_cancel(scheduler,ready,sleep_cancel_wait,operation);
    xrt_sched_unlock(scheduler);
    return outcome;
}

XRAY_API bool xrt_native_sleep_begin(int64_t ms, XrtSleepWait *empty, uint32_t source) {
    return sleep_begin(xrt_exec_current(), ms, empty, source, false) != XRT_STATUS_OK;
}

XRAY_API bool xrt_native_sleep_park_begin(int64_t ms, XrtSleepWait *empty, uint32_t source) {
    return sleep_begin(xrt_exec_current(), ms, empty, source, true) != XRT_STATUS_OK;
}
static void yield_begin(XrtSleepWait *empty, uint32_t source) {
    (void)source;
    XRT_PROVEN(empty && !empty->operation && !empty->ready, "a yield begins on an empty token");
    empty->ready = XRT_TASK_YIELD;
}
XRAY_API bool xrt_native_yield_begin(XrtSleepWait *empty, uint32_t source) {
    if (xrt_native_task_checkpoint_status(source)) return true;
    yield_begin(empty, source);
    return false;
}

XRAY_API void *xrt_native_sleep_spill(size_t size, XrtSleepWait *token, uint32_t source) {
    XRT_PROVEN(token && token->ready &&
        (token->ready == XRT_TASK_YIELD ? token->operation == NULL : token->operation != NULL),
        "a sleep or yield spills the token it began");
    void *frame = NULL;
    XrtManagedStatus status = xrt_sched_frame_allocate(xrt_execution_tasks(), size, &frame);
    if (status != XRT_MANAGED_OK) {
        xrt_native_sleep_drop(token);
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
    }
    return frame;
}

typedef struct GuardedSleep {
    XrtSleepWait *wait;
    XrtTaskResult dependency;
    int64_t milliseconds;
    uint32_t source;
    bool masked, resume, direct, yield;
    size_t spill_size;
    void *frame;
} GuardedSleep;

static void run_guarded_sleep(void *context) {
    GuardedSleep *call=context;
    if (call->spill_size) {
        call->frame=xrt_native_sleep_spill(call->spill_size,call->wait,call->source);
    } else if (call->resume) {
        /* A failed dependency stays pending for the guard to take. */
        if (xrt_native_task_result_status(call->dependency,call->source)) return;
        (void)xrt_native_sleep_finish(call->wait,call->source);
    } else {
        if (!call->masked && xrt_native_task_checkpoint_status(call->source)) return;
        if (call->yield) yield_begin(call->wait, call->source);
        else (void)sleep_begin(xrt_exec_current(), call->milliseconds, call->wait, call->source, call->direct);
    }
}

static bool sleep_guard(GuardedSleep *call,XrtSleepFailure *out) {
    XRT_PROVEN(out, "a guarded sleep has a failure slot");
    *out=(XrtSleepFailure){0};
    XrtExecutionFailure failure={0};
    if (xrt_execution_task_guard(run_guarded_sleep,call,&failure)) return false;
    /* Cancellation unlinks the timer without delivering it. Only a winning
     * timer may be finished; an abrupt outcome retires the token instead. */
    xrt_native_sleep_drop(call->wait);
    if (failure.kind==XRT_FAILURE_VALUE) {
        const XrtValueFailure *v=&failure.detail.value;
        *out=(XrtSleepFailure){.kind=failure.kind,.source=v->source_id,.code=v->status,.scope=v->cancel_scope,
            .close_source=v->directory_close_source_id,.primary=v->directory_primary,
            .secondary=v->directory_secondary};
    } else if (failure.kind==XRT_FAILURE_HOST_CLOCK) {
        const XrtHostClockFailure *clock=&failure.detail.clock;
        *out=(XrtSleepFailure){.kind=failure.kind,.source=clock->source_id,.code=clock->reason,.clock=clock->kind};
    } else if (failure.kind==XRT_FAILURE_TYPED_PANIC && !failure.detail.panic.static_message) {
        *out=(XrtSleepFailure){.kind=failure.kind,.source=failure.detail.panic.source_id,.code=failure.detail.panic.code};
    } else {
        /* A double fault cannot be represented by a saved timer failure.
         * Preserve its complete payload on the enclosing execution. */
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    }
    return true;
}
XRAY_API bool xrt_native_sleep_guard_begin(int64_t ms,XrtSleepWait *wait,XrtSleepFailure *out,bool masked,uint32_t source) {
    GuardedSleep call={.wait=wait,.milliseconds=ms,.source=source,.masked=masked};
    return sleep_guard(&call,out);
}
XRAY_API bool xrt_native_sleep_guard_park_begin(int64_t ms, XrtSleepWait *wait,
    XrtSleepFailure *out, bool masked, uint32_t source) {
    GuardedSleep call = {.wait=wait,.milliseconds=ms,.source=source,.masked=masked,.direct=true};
    return sleep_guard(&call, out);
}
XRAY_API bool xrt_native_yield_guard_begin(XrtSleepWait *wait, XrtSleepFailure *out,
    bool masked, uint32_t source) {
    GuardedSleep call = {.wait=wait,.source=source,.masked=masked,.yield=true};
    return sleep_guard(&call, out);
}
XRAY_API bool xrt_native_sleep_guard_resume(XrtSleepWait *wait,XrtTaskResult dependency,XrtSleepFailure *out,uint32_t source) {
    GuardedSleep call={.wait=wait,.dependency=dependency,.source=source,.resume=true};
    return sleep_guard(&call,out);
}
XRAY_API void *xrt_native_sleep_guard_spill(size_t size,XrtSleepWait *wait,XrtSleepFailure *out,uint32_t source) {
    XRT_PROVEN(size, "a spill has a size");
    GuardedSleep call={.wait=wait,.spill_size=size,.source=source};
    (void)sleep_guard(&call,out);
    return call.frame;
}
XRAY_API bool xrt_native_sleep_guard_park(XrtSleepWait *wait, XrtSleepFailure *failure, XrtManagedRoot *root,
    XrtManagedFrame *active, XrtManagedFrame **parked, const XrtTaskFrameCaptures *captures, uint32_t source) {
    XrtManagedStatus status = xrt_native_task_park_captures(root, active, parked, captures);
    if (status != XRT_MANAGED_OK) {
        xrt_native_sleep_drop(wait);
        *failure = (XrtSleepFailure){.kind=XRT_FAILURE_VALUE, .source=source, .code=xrt_managed_value_status(status)};
        return true;
    }
    return false;
}
XRAY_API void xrt_native_sleep_fail(XrtSleepFailure saved) {
    XrtExecutionFailure failure={.kind=(XrtExecutionFailureKind)saved.kind};
    if (failure.kind==XRT_FAILURE_VALUE)
        failure.detail.value=(XrtValueFailure){.status=(XrXirValueStatus)saved.code,.source_id=saved.source,
            .cancel_scope=saved.scope,.directory_close_source_id=saved.close_source,
            .directory_primary=saved.primary,.directory_secondary=saved.secondary};
    else if (failure.kind==XRT_FAILURE_HOST_CLOCK)
        failure.detail.clock=(XrtHostClockFailure){saved.clock,saved.source,(XrtHostClockReason)saved.code};
    else if (failure.kind==XRT_FAILURE_TYPED_PANIC)
        failure.detail.panic=(XrtArithmeticPanic){.code=saved.code,.source_id=saved.source};
    else {
        XRT_PROVEN(false, "a saved sleep failure is a value, clock or typed panic");
        XR_UNREACHABLE();
    }
    (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
}
