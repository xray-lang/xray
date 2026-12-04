/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_scalar_deque.h - Worker-local runnable task deques
 */
#ifndef XR_NATIVE_SCALAR_DEQUE_H
#define XR_NATIVE_SCALAR_DEQUE_H

#include "runtime/native/xnative_task.h"

typedef struct XrtScalarJob {
    struct XrtScalarJob *previous, *next;
    /* The owner releases the execution pin after settlement. Only the
     * copied argument tail and entry function are visible to an executor. */
    XrtSingleTask *task;
    XrtNativeTaskWorker function;
    XrtNativeTaskOwnedStart owned;
    void *context;
    const int64_t *arguments;
    uint32_t count;
    bool atomic;
    XrtTaskResult result;
#if XR_SCHEDULER_TRACE
    struct XrtSchedulerTraceRow *trace;
#endif
} XrtScalarJob;
typedef struct XrtScalarDeque {
    XrtScalarJob *oldest, *newest;
    uint32_t count;
} XrtScalarDeque;

/* A running job leaves the deque before its executor drops the pool lock. */
static inline void scalar_unlink(XrtScalarDeque *deque, XrtScalarJob *job) {
    if (job->previous) job->previous->next=job->next;
    else deque->oldest=job->next;
    if (job->next) job->next->previous=job->previous;
    else deque->newest=job->previous;
    job->next=NULL;
    job->previous=NULL;
    --deque->count;
}

static inline void scalar_push(XrtScalarDeque *deque, XrtScalarJob *job) {
    job->previous=deque->newest;
    job->next=NULL;
    if (deque->newest) deque->newest->next=job;
    else deque->oldest=job;
    deque->newest=job;
    ++deque->count;
}

/* Take the oldest job to run now and move the rest of the stolen half
 * to the thief. Each queued job remains cancellable in exactly one deque. */
static inline XrtScalarJob *scalar_steal(XrtScalarDeque *victim, XrtScalarDeque *thief) {
    XrtScalarJob *first=victim->oldest;
    scalar_unlink(victim,first);
    uint32_t extra=victim->count/2;
    for (uint32_t n=0;n<extra;++n) {
        XrtScalarJob *job=victim->oldest;
        scalar_unlink(victim,job);
        scalar_push(thief,job);
    }
    return first;
}
#endif
