/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_task_record.h - The single-owner task record and its wait hot path
 *
 * KEY CONCEPT:
 *   Only the scheduler and the blocking runtime operations that park and wake
 *   tasks see the record. Parking, waking and the cancellation test are inline
 *   so that a channel rendezvous is decided without crossing into the scheduler.
 */
#ifndef XNATIVE_TASK_RECORD_H
#define XNATIVE_TASK_RECORD_H
#include "xnative_task.h"
#include "xnative_execution.h"
#include "base/xchecks.h"

typedef enum TaskState { TASK_QUEUED, TASK_RUNNING, TASK_WAITING, TASK_PARKED, TASK_PROMISE, TASK_RESOLVING, TASK_DONE } TaskState;
/* A completion observer linked on the task it observes, newest first.
 * notify runs under the scheduler lock after the node has left the list:
 * with the finished task, once it is DONE, or with NULL when the scheduler
 * disposes of the observer. */
typedef struct XrtTaskWatch XrtTaskWatch;
struct XrtTaskWatch {
    XrtTaskWatch *next, *previous;
    XrtTask *task;
    void (*notify)(XrtScheduler *, XrtTask *, XrtTaskWatch *);
    void *context;
};
typedef struct TaskStart {
    XrtTaskEntry worker;
    XrtNativeTaskWorker leaf;
    XrtNativeTaskStart native;
    XrtNativeTaskOwnedStart owned;
    XrtTaskFrameDrop drop_context;
    void *context;
    uint32_t worker_id, source_id;
} TaskStart;
struct XrtTask {
    XrtScheduler *scheduler;
    XrtTask *live_next, *live_previous, *waiting_first, *waiting_last, *dependency, *wait_previous;
    /* Terminal tasks have left every ready and dependency queue. */
    union { XrtTask *next; uint32_t completion_order; };
    /* Numbers tasks in creation order for diagnostics only. */
    uint32_t id;
    /* Handles and internal references. A task that has not finished is also
     * kept alive by its own run, which the life word records. */
    uint32_t owners, pins, argument_count;
    /* Written under the scheduler lock, except that under MULTI the runner
     * that claims a queued task and finishes an unwatched one writes it
     * without the lock. */
    _Atomic(TaskState) state;
    _Atomic(bool) started;
    /* TASK_LIFE_* bits: see task_watch and xrt_sched_retire. */
    _Atomic(uint8_t) life;
    bool observed, cancel_delivered, cancel_resume, private_event, unwinding_cancel;
    /* Written under the scheduler lock; the running task tests it without. */
    _Atomic(bool) cancel_requested;
    /* A private wakeup that arrived while its own step was still running. */
    bool wake_pending, native_cancel_mask;
    uint32_t cancel_source, park_epoch;
    XrtTaskFrameDrop park_revoke;
    void *park_context;
    XrtTaskHandle cancel_scope;
    XrtTaskScope *scope;
    XrtTaskWatch *watches;
    XrtTaskBinding *bindings;
    /* A private event promise cannot also be a lexical GO member. */
    union {
        struct { XrtTask *next, **link; } member;
        struct {
            XrtTaskFrameDrop revoke;
            /* Resolution consumes the revoke context before publishing an outcome. */
            union { void *context; bool timeout_expired; };
        } promise;
    } registration;
    uint32_t name_length;
    bool isolated_scalar, affinity_main, own_frame_root, parallel_atomic;
    /* Continues the root on any worker: it is in the main domain, borrows the
     * root's frame chain and hands the root's bindings back when it ends. */
    bool root_continuation;
    const char *name;
    XrtManagedRoot *frame_root;
    TaskStart start;
    XrtTaskStep step;
    XrtExecutionFailure failure;
};
/* DONE: the task finished. WATCHED: someone under the scheduler lock waits
 * for the completion, so it must be published under the lock. ORPHAN: the
 * task has no owners or pins left, so its completion retires it. A runner
 * finishes an unwatched task with one compare-and-swap from zero to DONE. */
enum { TASK_LIFE_DONE = 1u, TASK_LIFE_WATCHED = 2u, TASK_LIFE_ORPHAN = 4u };
_Static_assert(_Alignof(XrtTask) >= _Alignof(int64_t),
    "Copied task arguments follow the aligned task header");

/* Frees a task that has neither owners nor pins left. */
XR_FUNC void xrt_sched_retire(XrtScheduler *, XrtTask *);

/* A ready task joins the run queue of the processor this thread holds, or
 * the shared queue elsewhere; next puts it in the processor's slot. */
XR_FUNC void xrt_multi_enqueue(XrtScheduler *, XrtTask *, bool next);
/* Wakes the entry thread for the root's own wakeup or an unobserved panic. */
XR_FUNC void xrt_multi_wake_root(XrtScheduler *);
static inline void xrt_sched_enqueue(XrtScheduler *s, XrtTask *t) {
    xrt_multi_enqueue(s, t, false);
}
/* A woken task runs next on the runner that woke it. */
static inline void xrt_sched_wake(XrtScheduler *s, XrtTask *t) {
    xrt_multi_enqueue(s, t, true);
}
static inline void xrt_sched_clear_park(XrtTask *t) {
    t->wake_pending = false;
    t->park_revoke = NULL;
    t->park_context = NULL;
}
/* True when the running task has an undelivered, unmasked cancellation, which
 * xrt_sched_checkpoint then delivers. */
static inline bool *xrt_sched_cancel_mask_slot(XrtScheduler *s) {
    if (!s) return NULL;
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    if (dispatch && dispatch->task) return &dispatch->task->native_cancel_mask;
    return dispatch && dispatch->worker ? &dispatch->idle_cancel_mask : &s->root_cancel_mask;
}
static inline bool xrt_sched_cancel_masked(const XrtScheduler *s) {
    if (!s) return false;
    const XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    if (dispatch && dispatch->task) return dispatch->task->native_cancel_mask;
    return dispatch && dispatch->worker ? dispatch->idle_cancel_mask : s->root_cancel_mask;
}
static inline void xrt_sched_set_cancel_mask(XrtScheduler *s, bool masked) {
    bool *slot = xrt_sched_cancel_mask_slot(s);
    if (slot) *slot = masked;
}
static inline bool xrt_sched_cancel_due(const XrtScheduler *s) {
    const XrtTask *t = xrt_task_current(s);
    return t && !t->native_cancel_mask &&
        atomic_load_explicit(&t->cancel_requested, memory_order_relaxed) && !t->cancel_delivered;
}
/* A wait that ends cancelled, by a request or by the loss of its peer,
 * raises the running task's cancellation where it was requested, as delivery
 * at a checkpoint does. Which cause reaches a parked or parking task first
 * depends on the schedule; the report does not. The canceller publishes the
 * source and issuer before the request flag. Without a request the
 * operation's own source stands. */
static inline XR_NORET void xrt_sched_raise_wait_cancelled(const XrtScheduler *s, uint32_t source) {
    const XrtTask *t = s ? xrt_task_current(s) : NULL;
    bool requested = t && atomic_load_explicit(&t->cancel_requested, memory_order_acquire) && t->cancel_source;
    xrt_value_failure_publish((XrtValueFailure){.status=XR_XIR_VALUE_CANCELLED,
        .source_id=requested ? t->cancel_source : source, .cancel_scope=requested ? t->cancel_scope : 0});
}

/* A step that waits on a private wakeup returns XRT_TASK_PARKED as wait_for
 * instead of a promise. The id is never assigned to a task. xrt_sched_park
 * names the parker: the running task, or the root when no task runs. A
 * parked task stays pinned until xrt_sched_park_drop. xrt_sched_unpark
 * enqueues it, or wakes the root, and ignores a stale or repeated wakeup.
 * Cancelling a parked task calls revoke, which must complete the private
 * registration so that it unparks the task; the root is never revoked. The
 * scheduler must already be prepared: its billing owner exists. Each of the
 * three takes the scheduler lock; a caller holding a channel queue lock must
 * already hold it. */
static XR_AINLINE XrtManagedStatus sched_park_locked(XrtScheduler *s, XrtTaskFrameDrop revoke, void *borrowed,
    XrtTaskPark *empty) {
    XR_DCHECK(s->billing, "a parked wait was charged when its record was grown");
    if (s->fault != XRT_MANAGED_OK) return s->fault;
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    XrtTask *t = dispatch ? dispatch->task : NULL;
    if (!t) {
        s->root_woken = false;
        *empty = (XrtTaskPark){.epoch=++s->root_epoch};
        return XRT_MANAGED_OK;
    }
    if (t->state != TASK_RUNNING) return XRT_MANAGED_ARGUMENT;
    if (t->pins == UINT32_MAX) return XRT_MANAGED_REFCOUNT;
    ++t->pins;
    t->wake_pending = false;
    t->park_revoke = revoke;
    t->park_context = borrowed;
    *empty = (XrtTaskPark){.task=t, .epoch=++t->park_epoch};
    return XRT_MANAGED_OK;
}
static XR_AINLINE XrtManagedStatus xrt_sched_park(XrtScheduler *s, XrtTaskFrameDrop revoke, void *borrowed,
    XrtTaskPark *empty) {
    if (!s || !revoke || !empty || empty->task || empty->epoch || s->disposing) return XRT_MANAGED_ARGUMENT;
    xrt_sched_lock(s);
    XrtManagedStatus status = sched_park_locked(s,revoke,borrowed,empty);
    xrt_sched_unlock(s);
    return status;
}
static XR_AINLINE void sched_unpark_locked(XrtScheduler *s, XrtTaskPark park) {
    XrtTask *t = park.task;
    if (!t) {
        if (park.epoch != s->root_epoch) return;
        XrtTask *adopted = s->root_adopted;
        if (adopted) {
            /* The root continuation took this wait over: it wakes like any
             * parked task, once. */
            s->root_adopted = NULL;
            ++s->root_epoch;
            xrt_sched_clear_park(adopted);
            xrt_sched_wake(s, adopted);
            return;
        }
        s->root_woken = true;
        xrt_multi_wake_root(s);
        return;
    }
    if (t->park_epoch != park.epoch) return;
    ++t->park_epoch;
    if (t->state == TASK_PARKED) {
        xrt_sched_clear_park(t);
        xrt_sched_wake(s, t);
    } else if (t->state == TASK_RUNNING) {
        t->park_revoke = NULL;
        t->park_context = NULL;
        t->wake_pending = true;
    }
}
static XR_AINLINE void xrt_sched_unpark(XrtScheduler *s, XrtTaskPark park) {
    if (!s || s->disposing) return;
    xrt_sched_lock(s);
    sched_unpark_locked(s,park);
    xrt_sched_unlock(s);
}
static XR_AINLINE void xrt_sched_park_drop(XrtScheduler *s, XrtTaskPark park) {
    XrtTask *t = park.task;
    if (!s || s->disposing || !t) return;
    xrt_sched_lock(s);
    if (--t->pins == 0 && !t->owners) xrt_sched_retire(s, t);
    xrt_sched_unlock(s);
}
#endif
