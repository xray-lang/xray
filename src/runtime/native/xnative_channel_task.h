/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_CHANNEL_TASK_H
#define XNATIVE_CHANNEL_TASK_H
#include "xnative_channel.h"
#include "xnative_task.h"

/* The operation owns the promise. A suspended SINGLE step can use ready as
 * its wait_for; on resume take the channel result from operation. Destroy
 * the operation before leaving its scheduler, including on cancellation. */
typedef struct XrtChannelTaskWait {
    XrtChannelWait *operation;
    XrtTaskId ready;
} XrtChannelTaskWait;

XR_FUNC XrtManagedStatus xrt_channel_task_send(XrtSingleScheduler *, XrtManagedHeader *,
    const XrtValuePlan *, const void *message, XrtChannelTaskWait *empty);
XR_FUNC XrtManagedStatus xrt_channel_task_recv(XrtSingleScheduler *, XrtManagedHeader *,
    const XrtValuePlan *, XrtChannelTaskWait *empty);
XR_FUNC void xrt_channel_task_wait_drop(XrtChannelTaskWait *);
typedef struct XrtChannelTaskWatch {
    XrtChannelSelectWatch *registration;
    XrtTaskId ready;
} XrtChannelTaskWatch;
XR_FUNC XrtManagedStatus xrt_channel_task_watch(XrtSingleScheduler *, XrtChannelSelection *,
    XrtChannelTaskWatch *empty);
XR_FUNC void xrt_channel_task_watch_drop(XrtChannelTaskWatch *);
#endif
