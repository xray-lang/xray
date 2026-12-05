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

/* A call that may block keeps its processor until the monitor finds it
 * lasting. An eager one gives it up at once: an extern declared to block,
 * or a host operation that waits for a peer. */
typedef enum XrtBlockingPolicy {
    XRT_BLOCKING_MAY,
    XRT_BLOCKING_EAGER
} XrtBlockingPolicy;

/* Stable storage on the calling thread for one foreign call. */
typedef struct XrtBlockingCall {
    const char *operation;
    XrtBlockingPolicy policy;
    uint32_t source_id;
    /* The runtime and runner this call counts against, whether it gave its
     * processor at once, and whether it passed on a serial interpreter turn
     * that it takes back on return. */
    struct XrtSchedCore *core;
    struct XrtRunner *runner;
    bool serial, eager;
} XrtBlockingCall;

XR_FUNC void xrt_blocking_enter(void *call);
XR_FUNC void xrt_blocking_leave(void *call);
#endif
