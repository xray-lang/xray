/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_TASK_H
#define XNATIVE_TASK_H
#include "xray_native_task.h"
#include "xnative_values.h"
#include "xnative_timer.h"
#include "xnative_managed.h"

typedef struct XrtSingleTask XrtSingleTask;
/* One owner per execution. Zero-init with .values pointing at its live root,
 * dispose before the root drains. No allocation is needed in scheduler NONE. */
typedef struct XrtSingleScheduler {
    XrtValueRoot *values;
    XrtBillingOwner *billing;
    XrtTimerWheel *timers;
    XrtTimerClock timer_clock;
    XrtSingleTask **buckets;
    size_t capacity, live;
    XrtSingleTask *first, *last, *unobserved, *current;
    XrtTaskScope *scopes;
    struct XrtTaskArrayDomain *task_arrays[2];
    const XrtSourceMap *sources;
    union XrtTaskFrame *frames;
    XrtManagedStatus fault;
    uint32_t last_id;
    uint64_t suspensions;
    bool driving, disposing, native_cancel_mask;
    XrtMetadataSpare event_record, channel_promise;
} XrtSingleScheduler;

typedef XrtTaskStep (*XrtSingleWorker)(void *context, uint32_t worker_id,
    const int64_t *arguments, uint32_t argument_count);
XR_FUNC XrtManagedStatus xrt_single_frame_allocate(XrtSingleScheduler *, size_t size, void **empty);
XR_FUNC XrtSingleScheduler *xrt_execution_tasks(void);
XR_FUNC XrtTaskResult xrt_task_failure_result(const struct XrtExecutionFailure *);
XR_FUNC XrtManagedStatus xrt_single_spawn(XrtSingleScheduler *, XrtSingleWorker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, XrtTaskId *empty);
XR_FUNC XrtManagedStatus xrt_single_spawn_at(XrtSingleScheduler *, XrtSingleWorker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, uint32_t source_id, XrtTaskId *empty);
/* Takes context on success and failure, with the same lifetime as the native entry. */
XR_FUNC XrtManagedStatus xrt_single_spawn_owned(XrtSingleScheduler *, XrtNativeTaskOwnedStart,
    void *context, XrtTaskFrameDrop, uint32_t worker_id, uint32_t source_id, XrtTaskId *empty);
/* Owner-thread event sources resolve a promise exactly once. Resolving
 * enqueues waiting continuations; it never executes them inline. Dropping
 * the last promise owner cancels any remaining waiters. */
XR_FUNC XrtManagedStatus xrt_single_promise(XrtSingleScheduler *, XrtTaskId *empty);
/* A private operation promise may synchronously revoke its pending external
 * registration when its only consumer loses the wait to cancellation. */
XR_FUNC void xrt_single_on_wait_cancel(XrtSingleScheduler *, XrtTaskId promise, XrtTaskFrameDrop revoke, void *borrowed);
XR_FUNC void xrt_single_close_wait(XrtSingleScheduler *, XrtTaskId private_promise);
XR_FUNC XrtManagedStatus xrt_single_resolve(XrtSingleScheduler *, XrtTaskId, XrtTaskResult);
/* Cancellation is idempotent. A parked continuation is enqueued, never
 * executed by the requester. A terminal result is immutable. */
XR_FUNC XrtManagedStatus xrt_single_cancel(XrtSingleScheduler *, XrtTaskId, uint32_t source_id);
XR_FUNC XrtManagedStatus xrt_single_poll(XrtSingleScheduler *, XrtTaskId, bool *ready, XrtTaskResult *output);
XR_FUNC XrtManagedStatus xrt_single_await(XrtSingleScheduler *, XrtTaskId, XrtTaskResult *output);
XR_FUNC XrtManagedStatus xrt_single_retain(XrtSingleScheduler *, XrtTaskId);
XR_FUNC XrtManagedStatus xrt_single_release(XrtSingleScheduler *, XrtTaskId);
XR_FUNC XrtManagedStatus xrt_single_drain(XrtSingleScheduler *);
XR_FUNC void xrt_single_report_shutdown(XrtSingleScheduler *);
XR_FUNC void xrt_single_dispose(XrtSingleScheduler *);
#endif
