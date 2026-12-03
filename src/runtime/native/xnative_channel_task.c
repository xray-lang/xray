/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_channel_task.h"
#include "base/xchecks.h"
#include <limits.h>

typedef struct ChannelPromise {
    XrtSingleScheduler *scheduler;
    XrtBillingOwner *billing;
    XrtTaskId id;
    unsigned references;
} ChannelPromise;

static bool promise_retain(void *context) {
    ChannelPromise *promise = context;
    if (promise->references == UINT_MAX) return false;
    ++promise->references;
    return true;
}
static void promise_drop(void *context) {
    ChannelPromise *promise = context;
    if (--promise->references) return;
    if (!promise->scheduler->disposing) {
        XrtManagedStatus status = xrt_single_release(promise->scheduler, promise->id);
        XR_CHECK(status == XRT_MANAGED_OK, "channel registration owns its promise");
    }
    xrt_managed_metadata_free(promise->billing, promise, sizeof(*promise));
}
static void promise_ready(void *context) {
    ChannelPromise *promise = context;
    if (promise->scheduler->disposing) return;
    XrtManagedStatus status = xrt_single_resolve(promise->scheduler, promise->id, (XrtTaskResult){0});
    XR_CHECK(status == XRT_MANAGED_OK, "a channel operation resolves its promise exactly once");
}
static XrtManagedStatus promise_new(XrtSingleScheduler *scheduler, ChannelPromise **output) {
    XrtTaskId ready = 0;
    XrtManagedStatus status = xrt_single_promise(scheduler, &ready);
    if (status != XRT_MANAGED_OK) return status;
    void *storage = NULL;
    status = xrt_managed_metadata_allocate(scheduler->billing, sizeof(ChannelPromise), &storage);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_single_release(scheduler, ready);
        return status;
    }
    ChannelPromise *promise = storage;
    *promise = (ChannelPromise){scheduler, scheduler->billing, ready, 1};
    *output = promise;
    return XRT_MANAGED_OK;
}
static XrtChannelWake promise_wake(ChannelPromise *promise) {
    return (XrtChannelWake){.ready=promise_ready, .lease={promise, promise_retain, promise_drop}};
}
static XrtManagedStatus channel_task_wait(XrtSingleScheduler *scheduler, XrtManagedHeader *endpoint,
    const XrtValuePlan *element, const void *message, bool send, XrtChannelTaskWait *empty) {
    if (!scheduler || !empty || empty->operation || empty->ready) return XRT_MANAGED_ARGUMENT;
    ChannelPromise *promise = NULL;
    XrtManagedStatus status = promise_new(scheduler, &promise);
    if (status != XRT_MANAGED_OK) return status;
    XrtChannelWake wake = promise_wake(promise);
    XrtChannelWait *operation = NULL;
    status = send ? xrt_channel_wait_send(endpoint, element, message, wake, &operation) :
        xrt_channel_wait_recv(endpoint, element, wake, &operation);
    if (status == XRT_MANAGED_OK) *empty = (XrtChannelTaskWait){operation, promise->id};
    promise_drop(promise);
    return status;
}
XR_FUNC XrtManagedStatus xrt_channel_task_send(XrtSingleScheduler *scheduler, XrtManagedHeader *sender,
    const XrtValuePlan *element, const void *message, XrtChannelTaskWait *empty) {
    return channel_task_wait(scheduler, sender, element, message, true, empty);
}
XR_FUNC XrtManagedStatus xrt_channel_task_recv(XrtSingleScheduler *scheduler, XrtManagedHeader *receiver,
    const XrtValuePlan *element, XrtChannelTaskWait *empty) {
    return channel_task_wait(scheduler, receiver, element, NULL, false, empty);
}
XR_FUNC void xrt_channel_task_wait_drop(XrtChannelTaskWait *wait) {
    if (!wait) return;
    XrtChannelWait *operation = wait->operation;
    *wait = (XrtChannelTaskWait){0};
    xrt_channel_wait_drop(operation);
}


XR_FUNC XrtManagedStatus xrt_channel_task_watch(XrtSingleScheduler *scheduler, XrtChannelSelection *selection,
    XrtChannelTaskWatch *empty) {
    if (!scheduler || !empty || empty->registration || empty->ready) return XRT_MANAGED_ARGUMENT;
    ChannelPromise *promise = NULL;
    XrtManagedStatus status = promise_new(scheduler, &promise);
    if (status != XRT_MANAGED_OK) return status;
    XrtChannelSelectWatch *watch = NULL;
    status = xrt_channel_select_watch(selection, promise_wake(promise), &watch);
    if (status == XRT_MANAGED_OK) *empty = (XrtChannelTaskWatch){watch, promise->id};
    promise_drop(promise);
    return status;
}
XR_FUNC void xrt_channel_task_watch_drop(XrtChannelTaskWatch *watch) {
    if (!watch) return;
    XrtChannelSelectWatch *registration = watch->registration;
    *watch = (XrtChannelTaskWatch){0};
    xrt_channel_select_watch_drop(registration);
}
