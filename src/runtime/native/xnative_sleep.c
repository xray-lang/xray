/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_task.h"
#include "xnative_execution.h"
#include "xray_native_values.h"
#include "base/xchecks.h"

typedef struct XrtSleepOperation {
    XrtSingleScheduler *scheduler;
    XrtTimerEntry timer;
    uint64_t generation;
    XrtTaskId ready;
    bool delivered;
    XrtTimerEvent event;
} XrtSleepOperation;

static void sleep_wake(void *context, XrtTimerEvent event) {
    XrtSleepOperation *operation = context;
    operation->event = event;
    operation->delivered = true;
    if (operation->scheduler->disposing) return;
    XrtManagedStatus status = xrt_single_resolve(operation->scheduler, operation->ready, (XrtTaskResult){0});
    XR_CHECK(status == XRT_MANAGED_OK, "a sleep timer resolves its promise exactly once");
}

static void sleep_cancel_wait(void *context) {
    XrtSleepOperation *operation = context;
    (void)xrt_single_timer_cancel(&operation->timer,operation->generation);
}

XRAY_API void xrt_native_sleep_drop(XrtSleepWait *token) {
    if (!token || !token->operation) return;
    XrtSleepOperation *operation = token->operation;
    XrtSingleScheduler *scheduler = operation->scheduler;
    *token = (XrtSleepWait){0};
    xrt_single_timer_cancel(&operation->timer, operation->generation);
    if (!scheduler->disposing) {
        xrt_single_close_wait(scheduler,operation->ready);
        (void)xrt_single_release(scheduler,operation->ready);
    }
    xrt_managed_metadata_free(scheduler->billing, operation, sizeof(*operation));
}

XRAY_API void xrt_native_sleep_finish(XrtSleepWait *token, uint32_t source) {
    if (!token || !token->operation || !token->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    bool delivered = token->operation->delivered;
    XrtTimerEvent event = token->operation->event;
    xrt_native_sleep_drop(token);
    if (!delivered) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (event == XRT_TIMER_CLOCK_FAILED) xrt_execution_timer_clock_failure(source);
    if (event == XRT_TIMER_SHUTDOWN) xrt_value_failure(XR_XIR_VALUE_CANCELLED, source);
}

XRAY_API void xrt_native_sleep_begin(int64_t ms, XrtSleepWait *empty, uint32_t source) {
    if (!empty || empty->operation || empty->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (ms < 0 || ms > XRT_TIMER_MAX_DELAY_MS) xrt_native_managed_failure(XRT_MANAGED_BOUNDS, source);
    if (!ms) return;
    XrtSingleScheduler *scheduler = xrt_execution_tasks();
    XrtTaskId ready = 0;
    XrtManagedStatus status = xrt_single_promise(scheduler, &ready);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    void *storage = NULL;
    status = xrt_managed_metadata_allocate(scheduler->billing, sizeof(XrtSleepOperation), &storage);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_single_release(scheduler, ready);
        xrt_native_managed_failure(status, source);
    }
    XrtSleepOperation *operation = storage;
    *operation = (XrtSleepOperation){.scheduler=scheduler, .ready=ready};
    *empty = (XrtSleepWait){.operation=operation, .ready=ready};
    status = xrt_single_timer_arm(scheduler, &operation->timer, ms, sleep_wake, operation, &operation->generation);
    if (status != XRT_MANAGED_OK) {
        xrt_native_sleep_drop(empty);
        xrt_native_managed_failure(status, source);
    }
    if (operation->delivered) xrt_native_sleep_finish(empty, source);
    else xrt_single_on_wait_cancel(scheduler,ready,sleep_cancel_wait,operation);
}

XRAY_API void *xrt_native_sleep_spill(size_t size, XrtSleepWait *token, uint32_t source) {
    if (!token || !token->operation || !token->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    void *frame = NULL;
    XrtManagedStatus status = xrt_single_frame_allocate(xrt_execution_tasks(), size, &frame);
    if (status != XRT_MANAGED_OK) {
        xrt_native_sleep_drop(token);
        xrt_native_managed_failure(status, source);
    }
    return frame;
}
