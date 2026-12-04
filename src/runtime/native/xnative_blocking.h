/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_blocking.h - Exclusive execution lease around raw host calls
 */
#ifndef XNATIVE_BLOCKING_H
#define XNATIVE_BLOCKING_H
#include "xnative_managed_root.h"

struct XrtBlockingPool;
struct XrtTaskDispatch;
struct XrtMultiRuntime;
struct XrtMultiWorker;

typedef enum XrtBlockingPolicy {
    XRT_BLOCKING_HOST,
    XRT_BLOCKING_EXTERN_MAY,
    XRT_BLOCKING_EXTERN_EAGER
} XrtBlockingPolicy;

/* Stable storage on the calling thread. The OS observer never owns the
 * suspended activation or returns it through a different C stack. */
typedef struct XrtBlockingCall {
    struct XrtBlockingPool *pool;
    struct XrtTaskDispatch *dispatch;
    struct XrtBlockingCall *next;
    struct XrtBlockingCall **link;
    const char *operation;
    XrtBlockingPolicy policy;
    uint32_t source_id;
    XrtManagedStrand strand;
    /* MULTI: the runtime and worker this call counts against, whether it
     * gave its place at once, and whether it passed on a serial interpreter
     * turn that it takes back on return. */
    struct XrtMultiRuntime *multi;
    struct XrtMultiWorker *worker;
    bool root_cancel_mask, serial, eager;
} XrtBlockingCall;

XR_FUNC void xrt_blocking_enter(void *call);
XR_FUNC void xrt_blocking_leave(void *call);
/* Propagate a substitute's execution-level failure only after the host leaf
 * has cleaned up all unpublished provider state. */
XR_FUNC void xrt_blocking_rethrow(void);
#endif
