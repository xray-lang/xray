/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_task.h"
#include "xnative_execution.h"
#include "xnative_status.h"
#include "xnative_task_record.h"
#include "xray_native_entries.h"
#include "xray_native_values.h"
#include "base/xchecks.h"

/* A task sleeps on its own processor's wheel without the scheduler lock:
 * the timer's notification only unparks it. The root arms under the lock and
 * is notified under it. */
typedef struct XrtSleepOperation {
    XrtScheduler *scheduler;
    XrtTimerEntry timer;
    uint64_t generation;
    XrtTaskPark park;
    /* Stored by the notification as its last touch of an operation armed
     * without the lock; such an owner whose cancel lost waits for it. */
    _Atomic(bool) delivered;
    /* A cancel unlinked the timer, or it was never armed: no notification
     * comes. */
    bool cancelled;
    bool locked;
    XrtTimerEvent event;
    /* What woke the task that sleeps. */
    XrtTaskResult wake;
} XrtSleepOperation;

static void sleep_wake(void *context, XrtTimerEvent event) {
    XrtSleepOperation *operation = context;
    XrtScheduler *scheduler = operation->scheduler;
    XrtTaskPark park = operation->park;
    operation->event = event;
    atomic_store_explicit(&operation->delivered, true, memory_order_release);
    if (!scheduler->disposing) xrt_sched_unpark(scheduler, park);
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

/* Under the scheduler lock, while the task is parked. A timer that a run
 * already took completes the registration itself. */
static bool sleep_revoke(void *context) {
    XrtSleepOperation *operation = context;
    if (!xrt_sched_timer_cancel(&operation->timer,operation->generation)) return false;
    operation->cancelled = true;
    xrt_sched_unpark(operation->scheduler, operation->park);
    return true;
}

static void sleep_drop(void *request) {
    XrtSleepOperation *operation = request;
    XrtScheduler *scheduler = operation->scheduler;
    const bool locked = operation->locked;
    if (locked) xrt_sched_lock(scheduler);
    (void)sleep_cancel_timer(operation);
    xrt_sched_unpark(scheduler, operation->park);
    xrt_sched_meta_free(scheduler, operation, sizeof(*operation));
    if (locked) xrt_sched_unlock(scheduler);
}

/* The outcome of a delivered timer: OK, or the failure recorded in exec. */
static XrtStatus sleep_finish(XrtExec *exec, XrtSleepOperation *operation, uint32_t source) {
    /* A locked timer writes the outcome under the scheduler lock; the other
     * kind publishes it with its delivery mark. */
    XrtScheduler *scheduler = operation->scheduler;
    const bool locked = operation->locked;
    if (locked) xrt_sched_lock(scheduler);
    const bool delivered = atomic_load_explicit(&operation->delivered, memory_order_acquire);
    const XrtTimerEvent event = operation->event;
    sleep_drop(operation);
    if (locked) xrt_sched_unlock(scheduler);
    XRT_PROVEN(delivered, "only a delivered timer is finished");
    (void)delivered;
    if (event == XRT_TIMER_CLOCK_FAILED) xrt_fatal_timer_clock(exec, source);
    if (event == XRT_TIMER_SHUTDOWN) return xrt_sched_fail_wait_cancelled(exec, scheduler, source);
    return XRT_STATUS_OK;
}

/* A running task parks on its own registration: nothing here takes the
 * scheduler lock. Once the timer is armed a run may take it at any time,
 * so the operation is read again only through its delivery mark. */
static XrtStatus sleep_task_begin(XrtExec *exec, XrtScheduler *scheduler, int64_t ms, XrtSleepOperation **empty,
    uint32_t source) {
    XR_DCHECK(scheduler->billing, "a running task's scheduler has its billing owner");
    void *storage = NULL;
    XrtManagedStatus status = xrt_sched_meta_allocate(scheduler, sizeof(XrtSleepOperation), &storage);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(exec, status, source);
    XrtSleepOperation *operation = storage;
    *operation = (XrtSleepOperation){.scheduler=scheduler};
    atomic_init(&operation->delivered, false);
    status = xrt_sched_park_arm(scheduler, sleep_revoke, operation, &operation->park);
    if (status != XRT_MANAGED_OK) {
        xrt_sched_meta_free(scheduler, operation, sizeof(*operation));
        xrt_fatal_managed(exec, status, source);
    }
    status = xrt_sched_timer_arm_wake(scheduler, &operation->timer, ms, sleep_wake, operation, &operation->generation);
    if (status != XRT_MANAGED_OK) {
        operation->cancelled = true;
        sleep_drop(operation);
        xrt_fatal_managed(exec, status, source);
    }
    if (atomic_load_explicit(&operation->delivered, memory_order_acquire)) return sleep_finish(exec, operation, source);
    *empty = operation;
    return XRT_STATUS_OK;
}

/* Every failure releases what this call took, the scheduler lock included,
 * before it returns. */
static XrtStatus sleep_begin(XrtExec *exec, int64_t ms, XrtSleepOperation **empty, uint32_t source) {
    ms = xrt_timer_delay(ms);
    if (ms) ms = xrt_test_action_deadline_delay(ms, source);
    if (!ms) return XRT_STATUS_OK;
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(scheduler && !scheduler->disposing, "a sleep runs in a live scheduler");
    if (xrt_task_current(scheduler)) return sleep_task_begin(exec, scheduler, ms, empty, source);
    xrt_sched_lock(scheduler);
    XrtManagedStatus status = scheduler->billing ? XRT_MANAGED_OK :
        xrt_native_values_prepare(scheduler->values, &scheduler->billing);
    if (status != XRT_MANAGED_OK) {
        xrt_sched_unlock(scheduler);
        xrt_fatal_managed(exec, status, source);
    }
    void *storage = NULL;
    status = xrt_sched_meta_allocate(scheduler, sizeof(XrtSleepOperation), &storage);
    if (status != XRT_MANAGED_OK) {
        xrt_sched_unlock(scheduler);
        xrt_fatal_managed(exec, status, source);
    }
    XrtSleepOperation *operation = storage;
    *operation = (XrtSleepOperation){.scheduler=scheduler, .locked=true};
    atomic_init(&operation->delivered, false);
    status = xrt_sched_park(scheduler, sleep_revoke, operation, &operation->park);
    if (status != XRT_MANAGED_OK) {
        xrt_sched_meta_free(scheduler, operation, sizeof(*operation));
        xrt_sched_unlock(scheduler);
        xrt_fatal_managed(exec, status, source);
    }
    status = xrt_sched_timer_arm(scheduler, &operation->timer, ms, sleep_wake, operation, &operation->generation);
    if (status != XRT_MANAGED_OK) {
        sleep_drop(operation);
        xrt_sched_unlock(scheduler);
        xrt_fatal_managed(exec, status, source);
    }
    XrtStatus outcome = XRT_STATUS_OK;
    if (atomic_load_explicit(&operation->delivered, memory_order_relaxed))
        outcome = sleep_finish(exec, operation, source);
    else *empty = operation;
    xrt_sched_unlock(scheduler);
    return outcome;
}

static XrtTaskHandle sleep_resume(XrtNativeWait *wait, XrtTaskResult wake) {
    ((XrtSleepOperation *)wait->request)->wake = wake;
    return NULL;
}
XRAY_API void xrt_time_sleep(XrtNativeWait *wait, int64_t milliseconds, uint32_t source) {
    static const XrtNativeWaitOps operations = {sleep_resume, sleep_drop};
    XrtSleepOperation *operation = wait->request;
    if (!operation) {
        if (sleep_begin(xrt_exec_current(), milliseconds, &operation, source) == XRT_STATUS_OK && operation)
            *wait = (XrtNativeWait){.request=operation, .ready=XRT_TASK_PARKED, .operations=&operations};
        return;
    }
    if (xrt_native_wait_cancelled(wait, operation->wake, source)) return;
    *wait = (XrtNativeWait){0};
    (void)sleep_finish(xrt_exec_current(), operation, source);
}
XRAY_API bool xrt_native_yield_begin(bool *yields, uint32_t source) {
    if (xrt_native_task_checkpoint_status(source)) return true;
    *yields = true;
    return false;
}
static bool checkpoint_begin(bool *yields, bool masked, uint32_t source) {
    const XrtHostExecutionControl *host = masked ? NULL : xrt_execution_host_control();
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (host && !host->current(host->context))
        return (scheduler && xrt_sched_withdraw(scheduler) && xrt_native_task_checkpoint_status(source)) ||
            xrt_fail_cancel(xrt_exec_current(), source) != XRT_STATUS_OK;
    *yields = scheduler && xrt_sched_turn_spent(scheduler);
    return false;
}
XRAY_API bool xrt_native_checkpoint_begin(bool *yields, uint32_t source) {
    return xrt_native_task_checkpoint_status(source) ||
        checkpoint_begin(yields, xrt_native_task_cancel_masked(), source);
}

XRAY_API void *xrt_native_yield_spill(size_t size, uint32_t source) {
    void *frame = NULL;
    XrtManagedStatus status = xrt_sched_frame_allocate(xrt_execution_tasks(), size, &frame);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    return frame;
}

XRAY_API void xrt_native_wait_resume(XrtNativeWait *wait, XrtTaskResult wake) {
    wait->ready = wait->operations->resume(wait, wake);
}
XRAY_API void xrt_native_wait_drop(XrtNativeWait *wait) {
    const XrtNativeWait held = *wait;
    *wait = (XrtNativeWait){0};
    if (held.request) held.operations->drop(held.request);
}
XR_FUNC bool xrt_native_wait_cancelled(XrtNativeWait *wait, XrtTaskResult wake, uint32_t source) {
    if (wake.kind != XRT_TASK_CANCELLED) return false;
    xrt_native_wait_drop(wait);
    (void)xrt_native_task_result_status(wake, source);
    return true;
}
XRAY_API void *xrt_native_wait_spill(size_t size, XrtNativeWait *wait, uint32_t source) {
    void *frame = NULL;
    XrtManagedStatus status = xrt_sched_frame_allocate(xrt_execution_tasks(), size, &frame);
    if (status != XRT_MANAGED_OK) {
        xrt_native_wait_drop(wait);
        xrt_fatal_managed(xrt_exec_current(), status, source);
    }
    return frame;
}
