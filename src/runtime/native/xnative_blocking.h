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

struct XrtSchedCore;
struct XrtRunner;

/* The monitor samples ordinary calls on its own schedule and eager calls
 * at its shortest interval when work waits. A host operation waiting on a
 * peer can hand its processor to queued work before it blocks. */
typedef enum XrtBlockingPolicy {
    XRT_BLOCKING_MAY,
    XRT_BLOCKING_EAGER,
    XRT_BLOCKING_PEER
} XrtBlockingPolicy;

/* Stable storage on the calling thread for one foreign call. */
typedef struct XrtBlockingCall {
    const char *operation;
    XrtBlockingPolicy policy;
    uint32_t source_id;
    /* The runtime and runner this call counts against. */
    struct XrtSchedCore *core;
    struct XrtRunner *runner;
} XrtBlockingCall;

XR_FUNC void xrt_blocking_enter(void *call);
XR_FUNC void xrt_blocking_leave(void *call);
#endif
