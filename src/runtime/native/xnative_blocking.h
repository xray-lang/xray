/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_blocking.h - Foreign calls that may block their thread
 */
#ifndef XNATIVE_BLOCKING_H
#define XNATIVE_BLOCKING_H
#include "xnative_managed_root.h"

struct XrtMultiRuntime;
struct XrtMultiWorker;

typedef enum XrtBlockingPolicy {
    XRT_BLOCKING_HOST,
    XRT_BLOCKING_EXTERN_MAY,
    XRT_BLOCKING_EXTERN_EAGER
} XrtBlockingPolicy;

/* Stable storage on the calling thread for one foreign call. A call that
 * may block keeps its processor until the monitor finds it lasting; one
 * declared to block gives it up at once. */
typedef struct XrtBlockingCall {
    const char *operation;
    XrtBlockingPolicy policy;
    uint32_t source_id;
    /* The runtime and runner this call counts against, whether it gave its
     * processor at once, and whether it passed on a serial interpreter turn
     * that it takes back on return. */
    struct XrtMultiRuntime *multi;
    struct XrtMultiWorker *worker;
    bool serial, eager;
} XrtBlockingCall;

XR_FUNC void xrt_blocking_enter(void *call);
XR_FUNC void xrt_blocking_leave(void *call);
#endif
