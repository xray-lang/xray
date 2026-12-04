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
typedef struct XrtTaskBinding XrtTaskBinding;
/* A driving thread supplies this activation across task entries and recovery.
 * The execution's queues may outlive a dispatch or move to a different worker. */
typedef struct XrtTaskDispatch {
    XrtSingleScheduler *scheduler;
    XrtSingleTask *task;
    bool driving;
    /* A MULTI worker between steps masks cancellation in its own slot; the
     * root's slot belongs to the entry thread. */
    bool worker, idle_cancel_mask;
} XrtTaskDispatch;
XR_DATA XR_THREAD_LOCAL XrtTaskDispatch *xrt_task_dispatch;
static inline XrtTaskDispatch *xrt_task_dispatch_for(const XrtSingleScheduler *s) {
    XrtTaskDispatch *dispatch = xrt_task_dispatch;
    return dispatch && dispatch->scheduler == s ? dispatch : NULL;
}
static inline XrtSingleTask *xrt_task_current(const XrtSingleScheduler *s) {
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    return dispatch ? dispatch->task : NULL;
}
static inline bool xrt_task_dispatch_driving(const XrtSingleScheduler *s) {
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    return dispatch && dispatch->driving;
}
typedef struct XrtBlockingLimits {
    unsigned initial, increment, maximum;
    uint64_t stalled_ns, exhausted_ns;
} XrtBlockingLimits;
/* One owner per execution. Zero-init with .values pointing at its live root,
 * dispose before the root drains. No allocation is needed in scheduler NONE. */
struct XrtSingleScheduler {
    XrtValueRoot *values;
    XrtBillingOwner *billing;
    struct XrtBlockingPool *blocking_pool;
    XrtBlockingLimits blocking_limits;
    /* Created once under the scheduler lock; xrt_single_timer_armed reads it
     * without. */
    XrtTimerWheel *_Atomic timers;
    XrtTimerClock timer_clock;
    XrtSingleTask **buckets;
    size_t capacity, live;
    XrtSingleTask *first, *last, *unobserved;
    XrtSingleTask *main_first, *main_last;
    XrtTaskScope *scopes;
    XrtTaskBinding *root_bindings;
    /* Published once under the scheduler lock; any runner may read them. */
    struct XrtTaskArrayDomain *_Atomic task_arrays[3];
    XrtManagedOps *failure_snapshot_ops;
    struct XrtTaskRace *races;
    struct XrtTaskAll *all_groups;
    /* Counts finished tasks; any MULTI runner may advance it. */
    _Atomic(uint32_t) completions;
    const XrtSourceMap *sources;
    union XrtTaskFrame *frames;
    /* Set once under the scheduler lock; any runner may test it. */
    _Atomic(XrtManagedStatus) fault;
    uint32_t last_id, root_epoch;
    uint64_t suspensions;
    uint64_t main_thread;
    bool disposing, root_cancel_mask, root_woken;
    bool exit_on_blocking_exhaustion;
    /* A register VM execution shares one interpreter owner between its tasks.
     * Under MULTI its ordinary steps take turns; isolated scalar steps do not. */
    bool serial_tasks;
    uint8_t requested_workers;
    /* MULTI only: mixed into each worker's victim order, so that stress runs
     * can vary the steal pattern. Zero keeps the default order. */
    uint32_t scheduler_seed;
    XrtMetadataSpare event_record, channel_promise;
    /* Held channel waiters, one per blocking i64 operation in flight. */
    XrtMetadataPool channel_waits;
    /* MULTI only: the worker threads, their run queues and the lock that
     * guards the scheduler records. Created before the root runs. */
    struct XrtMultiRuntime *multi;
#if XR_SCHEDULER_TRACE
    struct XrtSchedulerTraceRow *trace;
    struct XrtSchedulerTraceCompletion *trace_completions;
#endif
};

/* The scheduler lock is recursive on its owner thread and is a no-op in
 * SINGLE, where the execution lease already excludes every other thread. It
 * is held only inside runtime operations, never while guest code runs. A
 * failure that unwinds through a hold drops it back to the depth its landing
 * had. Lock order: scheduler, then channel queue, then billing; a thread
 * holding a channel queue never takes this lock. */
typedef struct XrtMultiRuntime XrtMultiRuntime;
XR_FUNC void xrt_multi_lock(XrtMultiRuntime *);
XR_FUNC void xrt_multi_unlock(XrtMultiRuntime *);
XR_FUNC bool xrt_multi_lock_held(const XrtMultiRuntime *);
static inline void xrt_single_lock(const XrtSingleScheduler *s) {
    if (s && s->multi) xrt_multi_lock(s->multi);
}
static inline void xrt_single_unlock(const XrtSingleScheduler *s) {
    if (s && s->multi) xrt_multi_unlock(s->multi);
}
XR_FUNC void xrt_single_serialize_tasks(XrtSingleScheduler *);
/* The next ordinary submission on this thread waits outside every run queue
 * until xrt_native_scope_member admits it. */
XR_FUNC void xrt_single_hold_submission(bool hold);
XR_FUNC uint32_t xrt_single_lock_depth(const XrtSingleScheduler *);
XR_FUNC void xrt_single_lock_unwind(XrtSingleScheduler *, uint32_t depth);
/* Creates the MULTI runtime before guest code runs; a no-op otherwise. */
XR_FUNC XrtManagedStatus xrt_single_start(XrtSingleScheduler *);
typedef XrtTaskStep (*XrtSingleWorker)(void *context, uint32_t worker_id,
    const int64_t *arguments, uint32_t argument_count);
XR_FUNC XrtManagedStatus xrt_single_frame_allocate(XrtSingleScheduler *, size_t size, void **empty);
/* Lookup borrows the matching box, or the default key until the next chain edit. */
XR_FUNC XrtManagedHeader *xrt_single_binding_lookup(XrtSingleScheduler *,XrtManagedHeader *key);
XR_FUNC XrtManagedStatus xrt_single_binding_push(XrtSingleScheduler *,XrtManagedHeader *key,XrtManagedHeader *box);
XR_FUNC XrtManagedStatus xrt_single_binding_pop(XrtSingleScheduler *);
/* The scheduler of the execution bound on this thread, or NULL. */
XR_DATA XR_THREAD_LOCAL XrtSingleScheduler *xrt_bound_tasks;
static inline XrtSingleScheduler *xrt_execution_tasks(void) {
    return xrt_bound_tasks;
}
XR_FUNC XrtTaskResult xrt_task_failure_result(const struct XrtExecutionFailure *);
XR_FUNC XrtManagedStatus xrt_single_spawn(XrtSingleScheduler *, XrtSingleWorker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, XrtTaskId *empty);
XR_FUNC XrtManagedStatus xrt_single_spawn_at(XrtSingleScheduler *, XrtSingleWorker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, uint32_t source_id, XrtTaskId *empty);
XR_FUNC XrtManagedStatus xrt_single_spawn_main_at(XrtSingleScheduler *, XrtSingleWorker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, uint32_t source_id, XrtTaskId *empty);
/* Takes context on success and failure, with the same lifetime as the native entry. */
XR_FUNC XrtManagedStatus xrt_single_spawn_owned(XrtSingleScheduler *, XrtNativeTaskOwnedStart,
    void *context, XrtTaskFrameDrop, uint32_t worker_id, uint32_t source_id, XrtTaskId *empty);
XR_FUNC XrtManagedStatus xrt_single_spawn_main_owned(XrtSingleScheduler *, XrtNativeTaskOwnedStart,
    void *context, XrtTaskFrameDrop, uint32_t worker_id, uint32_t source_id, XrtTaskId *empty);
/* Transfer an already-prepared, private scalar activation. The entry cannot
 * suspend, fail, allocate or use shared execution state. The scheduler owner
 * retires the context on every submission or execution outcome. */
XR_FUNC XrtManagedStatus xrt_single_spawn_scalar_owned(XrtSingleScheduler *, XrtNativeTaskOwnedStart,
    void *context, XrtTaskFrameDrop, uint32_t source_id, XrtTaskId *empty);
XR_FUNC XrtManagedStatus xrt_single_spawn_atomic_owned(XrtSingleScheduler *, XrtNativeTaskOwnedStart,
    void *context, XrtTaskFrameDrop, uint32_t source_id, XrtTaskId *empty);
XR_FUNC void xrt_atomic_task_publish_arguments(void *context);
/* Owner-thread event sources resolve a promise exactly once. Resolving
 * enqueues waiting continuations; it never executes them inline. Dropping
 * the last promise owner cancels any remaining waiters. */
XR_FUNC XrtManagedStatus xrt_single_promise(XrtSingleScheduler *, XrtTaskId *empty);
/* A private operation promise may synchronously revoke its pending external
 * registration when its only consumer loses the wait to cancellation. */
XR_FUNC void xrt_single_on_wait_cancel(XrtSingleScheduler *, XrtTaskId promise, XrtTaskFrameDrop revoke, void *borrowed);
XR_FUNC void xrt_single_close_wait(XrtSingleScheduler *, XrtTaskId private_promise);
XR_FUNC XrtManagedStatus xrt_single_resolve(XrtSingleScheduler *, XrtTaskId, XrtTaskResult);
/* The wait_for of a step parked on a private wakeup by xrt_single_park. */
#define XRT_TASK_PARKED UINT32_MAX
typedef struct XrtSinglePark {
    XrtSingleTask *task;
    uint32_t epoch;
} XrtSinglePark;
/* Cancellation is idempotent. A parked continuation is enqueued, never
 * executed by the requester. A terminal result is immutable. */
XR_FUNC XrtManagedStatus xrt_single_cancel(XrtSingleScheduler *, XrtTaskId, uint32_t source_id);
XR_FUNC XrtManagedStatus xrt_single_poll(XrtSingleScheduler *, XrtTaskId, bool *ready, XrtTaskResult *output);
/* TaskResult.Error and .Panic outlive the observed task. Their managed leaves
 * preserve the complete native failure and any message or error it owns. */
XR_FUNC XrtManagedStatus xrt_task_failure_snapshot(XrtSingleScheduler *, XrtTaskResult, XrtManagedHeader **empty);
XR_FUNC const XrtTaskResult *xrt_task_failure_snapshot_borrow(const XrtManagedHeader *);
XR_FUNC bool xrt_task_observation_shape(const XrtValueImage *, uint32_t optional, XrtValueKind *success_kind);
XR_FUNC XrtManagedStatus xrt_single_poll_into(XrtSingleScheduler *, XrtTaskId, const XrtValueImage *,
    uint32_t optional, const XrtValuePlan *, void *destination);
XR_FUNC XrtManagedStatus xrt_single_await(XrtSingleScheduler *, XrtTaskId, XrtTaskResult *output);
/* An observation owns the queued contenders until it settles or is abandoned. */
XR_FUNC XrtManagedStatus xrt_single_task_timeout(XrtSingleScheduler *, XrtTaskId input,
    int64_t milliseconds, uint32_t source, XrtTaskId *empty);
XR_FUNC XrtManagedStatus xrt_single_retain(XrtSingleScheduler *, XrtTaskId);
XR_FUNC XrtManagedStatus xrt_single_release(XrtSingleScheduler *, XrtTaskId);
XR_FUNC XrtManagedStatus xrt_single_unwind_release(XrtSingleScheduler *, XrtTaskId);
XR_FUNC bool xrt_single_has_runnable(const XrtSingleScheduler *);
XR_FUNC void xrt_single_require_host_uninstalled(const XrtSingleScheduler *);
XR_FUNC XrtManagedStatus xrt_single_drain(XrtSingleScheduler *);
/* Deliver a pending cancellation of the running task unless it is masked. */
XR_FUNC void xrt_single_checkpoint(XrtSingleScheduler *, uint32_t source_id);
XR_FUNC void xrt_single_report_shutdown(XrtSingleScheduler *);
XR_FUNC void xrt_single_dispose(XrtSingleScheduler *);
#endif
