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
#include "xnative_status.h"
#include "base/xchecks.h"
#include "base/xmax_align.h"
#include "os/os_lock.h"

/* FREE: a record resting in a cache, waiting for its next task. */
typedef enum TaskState {
    TASK_QUEUED, TASK_RUNNING, TASK_PARKED, TASK_PROMISE, TASK_RESOLVING, TASK_DONE, TASK_FREE
} TaskState;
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
/* What a spawn asks for. The record keeps the site and the traits; the
 * entry, its context and its arguments start the task and last only until
 * its first step ends. */
typedef struct TaskStart {
    XrtTaskEntry worker;
    XrtNativeTaskWorker leaf;
    XrtNativeTaskStart native;
    XrtNativeTaskOwnedStart owned;
    XrtTaskFrameDrop drop_context;
    void *context;
    /* An owned start whose context the record copies into its start
     * storage: copy_bytes bytes from copy, the context copy_offset bytes in.
     * The drop then releases what the copy holds and frees nothing. */
    const void *copy;
    uint32_t copy_bytes, copy_offset;
    const char *name;
    uint32_t worker_id, source_id, name_length;
    bool background, pinned, thread;
} TaskStart;
/* Which entry starts the task; NONE for a promise, which never runs. */
typedef enum TaskEntryKind {
    TASK_ENTRY_NONE, TASK_ENTRY_WORKER, TASK_ENTRY_OWNED, TASK_ENTRY_NATIVE, TASK_ENTRY_LEAF
} TaskEntryKind;
#define XRT_TASK_INLINE_ARGUMENTS 6u
/* Bytes of start storage a record holds: the copied arguments, or an owned
 * start's copied context. */
#define XRT_TASK_START_BYTES (XRT_TASK_INLINE_ARGUMENTS * sizeof(int64_t))
/* What starts a task. It shares the record's place with the step, which
 * the first step's end writes once the entry is spent: spawn arguments
 * last only for the first turn, and the start context is dropped there. */
typedef struct TaskEntry {
    union {
        XrtTaskEntry worker;
        XrtNativeTaskOwnedStart owned;
        XrtNativeTaskStart native;
        XrtNativeTaskWorker leaf;
    } function;
    void *context;
    XrtTaskFrameDrop drop_context;
    /* The copied arguments inline, or in a block of their own past
     * XRT_TASK_INLINE_ARGUMENTS; or the copied context of an owned start. */
    union {
        int64_t words[XRT_TASK_INLINE_ARGUMENTS];
        int64_t *spilled;
    } storage;
} TaskEntry;
_Static_assert(sizeof(TaskEntry) <= sizeof(XrtTaskStep) + sizeof(void *),
    "a task's entry adds at most one word to the place of its step");
/* The parts of a record that most tasks never use, made by their first use
 * and kept until the record is destroyed; the pointer to it never changes
 * once set. Each field keeps the rule it would have in the record: the
 * waiter list to waiters_locked, the failure to the runner until DONE is
 * published, the scope and its member links to the scheduler lock. */
typedef struct XrtTaskCold {
    /* Tasks parked until this one finishes, linked through their next and
     * wait_previous under waiters_locked. Once the state is DONE nothing joins
     * the list; the completion empties it and wakes each waiter at the epoch
     * it parked with, wait_epoch. The first waiter makes the block. */
    XrtTask *waiting_first, *waiting_last;
    xr_lock_t waiters_locked;
    /* The failure a failed step left, which the result points to. */
    XrtExecutionFailure failure;
    /* The lexical scope the task is a member of, and its links among the
     * scope's members. */
    XrtTaskScope *scope;
    XrtTask *member_next, **member_link;
    /* How many members the scope had when this one joined it. */
    uint64_t member_position;
    /* Where the enum that the member can throw stands in the scope's union. */
    uint32_t member_error;
    /* The provides in force, innermost first, for the running task alone. */
    XrtTaskProvide *provides;
} XrtTaskCold;
/* A task's record holds what a parked task needs: its state, scheduling
 * links, wakeup word and continuation, and the site that diagnostics name.
 * The rest is made on first use, in its cold block. */
struct XrtTask {
    /* Its count numbers the language handles, always in the shared band, and
     * is zero while the record is free. A slab writes the Ops once, before any
     * thread can name the record. */
    XrtManagedHeader header;
    /* A promise changes it under the scheduler lock; a task's runner changes
     * it without, and so do the wakeups that queue it. A walk of the slabs
     * reads it at any time, so a reused record keeps it; everything after it
     * starts afresh, except the count in park. */
    _Atomic(TaskState) state;
    /* Numbers tasks in creation order, for diagnostics and for the holder of
     * a lock of the sync module. */
    uint32_t id;
    XrtScheduler *scheduler;
    XrtTask *dependency;
    /* While parked on its dependency, the task's links in that task's waiter
     * list and the epoch it parked with; see XrtTaskCold. A task at rest is
     * linked the same way in the scheduler's list. */
    XrtTask *wait_previous;
    uint64_t wait_epoch;
    /* Terminal tasks have left every ready and dependency queue. */
    union { XrtTask *next; uint32_t completion_order; };
    /* The private wakeup word: see XRT_PARK_IDLE. The running task writes
     * the revocation of its registration before it arms the word. */
    _Atomic(uint64_t) park;
    union {
        struct { XrtParkRevoke park_revoke; void *park_context; };
        /* A promise never parks, so its private registration takes the
         * place of the park revocation. Resolution consumes the revoke
         * context before publishing an outcome. */
        struct { XrtTaskFrameDrop revoke; void *context; } promise;
    };
    /* Links a record whose last handle is gone until a thread retires it. */
    XrtTask *release_next;
    /* The task's held channel waiter, made by its first blocking i64
     * operation and kept until the record is destroyed. */
    void *held;
    XrtTaskWatch *watches;
    XrtTaskBinding *bindings;
    /* frame_root is the task's own chain, or the root's, which a compiled
     * root continuation borrows: a failure unwinds it only down to where the
     * root stood, and the record never destroys it. */
    XrtManagedRoot *frame_root;
    /* Published once with release by whichever use comes first; see
     * task_cold. */
    XrtTaskCold *_Atomic cold;
    /* The worker's static name for diagnostics, NULL when it has none. It
     * is set before the task is published and never changes; so are the
     * source and worker numbers and the traits below. */
    const char *name;
    /* entered tells which is live: the entry until the first step ends,
     * the step after. A promise and a root continuation are born entered. */
    union { XrtTaskStep step; TaskEntry entry; };
    /* The task's references are its pins, one while any handle remains and
     * one until its run finishes; whoever drops the last reference retires it,
     * so the record is destroyed exactly once. */
    _Atomic(uint32_t) refs;
    uint32_t cancel_source, source_id, worker_id;
    uint16_t name_length, argument_count;
    _Atomic(bool) started;
    /* TASK_LIFE_* bits: see task_watch. */
    _Atomic(uint8_t) life;
    /* Set by whoever takes the result, possibly on another runner. */
    _Atomic(bool) observed;
    /* Written under the scheduler lock; the running task tests it without. */
    _Atomic(bool) cancel_requested;
    bool cancel_delivered, cancel_resume, unwinding_cancel, native_cancel_mask;
    /* Counts the cancellations that have begun to unwind this task's code.
     * Its own steps change it. A member that ends a scope compares it with
     * the count at the scope's opening. */
    _Atomic(uint16_t) unwinds;
    /* Set by a channel operation that completed after the budget ran out:
     * the step parked only to go to the back of the queue. */
    bool yielded;
    /* Runtime operations that completed at once left in this step. */
    uint8_t budget;
    bool own_frame_root, entered;
    /* A TaskEntryKind. */
    uint8_t entry_kind;
    /* Traits written before the task is published and only read after, so
     * they share their bytes. A private event promise cannot also be a
     * lexical GO member. */
    bool private_event : 1, isolated_scalar : 1, affinity_main : 1, parallel_atomic : 1;
    /* Counted in foreground_started at its spawn, so its finish counts too. */
    bool foreground : 1;
    /* Continues the root on any worker: it is in the main domain and hands
     * the root's bindings back when it ends. Its frame_root is borrowed. */
    bool root_continuation : 1, borrowed_frame_root : 1;
    /* The end of the program cancels a background task instead of waiting
     * for it. Spelled go(background), or inherited from the spawning task. */
    bool background : 1;
    /* Every step runs on one thread of its own. Spelled go(pinned). */
    bool pinned : 1;
    /* The body of a Thread: pinned, never background and never suspended.
     * It inherits bindings like any task. Its completion wakes joiners. */
    bool thread : 1;
    /* A step ended with failures in flight (see XrtExec): they wait,
     * parked by the record's address, for its next step. */
    bool cleanup_parked;
    /* The last handle is gone, and its reference has been given back. */
    bool handles_gone;
};
/* Every record has the same size, so any free record serves any task. */
#define XRT_TASK_RECORD_BYTES sizeof(XrtTask)
/* Records are made a slab at a time and released with the scheduler. A
 * slab is parked memory: each record is charged while a task uses it. A
 * slab holds as many records as fit in 16 KiB, a size class of common
 * allocators, so rounding the block up never adds most of a record per
 * task. */
#define XRT_TASK_SLAB_ALLOCATION 16384u
#define XRT_TASK_SLAB_RECORDS ((uint32_t)((XRT_TASK_SLAB_ALLOCATION - sizeof(XrtTaskSlab)) / XRT_TASK_RECORD_BYTES))
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4200) /* C11 flexible array member */
#endif
typedef struct XrtTaskSlab {
    struct XrtTaskSlab *next;
    XrMaxAlignment records[];
} XrtTaskSlab;
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#define XRT_TASK_SLAB_BYTES (sizeof(XrtTaskSlab) + XRT_TASK_SLAB_RECORDS * XRT_TASK_RECORD_BYTES)
_Static_assert(XRT_TASK_SLAB_BYTES <= XRT_TASK_SLAB_ALLOCATION && XRT_TASK_SLAB_RECORDS >= 16u,
    "a task slab fits its allocation and holds enough records to amortize it");
static inline XrtTask *xrt_task_slab_record(XrtTaskSlab *slab, uint32_t at) {
    return (XrtTask *)((char *)slab->records + (size_t)at * XRT_TASK_RECORD_BYTES);
}
/* DONE: the task finished. WATCHED: someone under the scheduler lock waits
 * for the completion, so it must be published under the lock. A runner
 * finishes an unwatched task with one compare-and-swap from zero to DONE. */
enum { TASK_LIFE_DONE = 1u, TASK_LIFE_WATCHED = 2u };
_Static_assert(_Alignof(XrtTask) <= _Alignof(XrMaxAlignment) && _Alignof(TaskEntry) >= _Alignof(int64_t),
    "slab records and their copied arguments stay aligned");

/* A pin keeps a task's record, and its result, alive. Pinning needs a
 * reference already held, by a handle, a pin or the run; dropping the last
 * reference retires the task, reporting a failure nobody observed. */
XR_FUNC XrtManagedStatus xrt_sched_pin(XrtTask *);
XR_FUNC void xrt_sched_unpin(XrtScheduler *, XrtTask *);
/* Spawns an owned start whose context the record copies: bytes bytes from
 * copy, at most XRT_TASK_START_BYTES, with the context offset bytes in. The
 * drop releases what the copy holds and frees nothing. On failure nothing
 * was copied, and the caller still owns what copy holds. */
XR_FUNC XrtManagedStatus xrt_sched_spawn_owned_copy(XrtScheduler *, XrtNativeTaskOwnedStart worker,
    const void *copy, uint32_t bytes, uint32_t offset, XrtTaskFrameDrop drop, uint32_t source, const char *name,
    uint32_t name_length, XrtTaskScope *scope, bool main, XrtTaskHandle *empty);
/* Frees a held channel waiter that no queue links: a task's when its record
 * is destroyed, the root's when the scheduler is. */
XR_FUNC void xrt_channel_held_free(XrtScheduler *, void *held);
/* What a parked registration waits for, for a deadlock report: a channel
 * operation or a select, by the revocation that armed it. */
XR_FUNC XrtTaskWait xrt_channel_park_wait(XrtParkRevoke, const void *context, uint32_t *origin);

/* A ready task joins the run queue of the processor this thread holds, or
 * the shared queue elsewhere; next puts it in the processor's slot. */
XR_FUNC void xrt_sched_put(XrtScheduler *, XrtTask *, bool next);
/* Wakes the entry thread for the root's own wakeup or an unobserved panic. */
XR_FUNC void xrt_sched_wake_root(XrtScheduler *);
/* True when the current step ran for a whole turn since its first checkpoint. */
XR_FUNC bool xrt_sched_turn_spent(XrtScheduler *);
/* The next number of the random stream of this thread's runner. */
XR_FUNC uint64_t xrt_sched_random(XrtScheduler *);
/* Whether the wake ended the wait by a cancellation. Then the wait is dropped
 * and the status of the task says so. */
XR_FUNC bool xrt_native_wait_cancelled(XrtNativeWait *, XrtTaskResult wake, uint32_t source);
static inline void xrt_sched_enqueue(XrtScheduler *s, XrtTask *t) {
    xrt_sched_put(s, t, false);
}
/* A woken task runs next on the runner that woke it. */
static inline void xrt_sched_wake(XrtScheduler *s, XrtTask *t) {
    xrt_sched_put(s, t, true);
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
/* A step may complete this many runtime operations at once before one of
 * them parks it to let the runner's other tasks go first (tokio's value). */
#define XRT_TASK_BUDGET 128u
static inline bool xrt_sched_cancel_due(const XrtScheduler *s) {
    const XrtTask *t = xrt_task_current(s);
    return t && !t->native_cancel_mask &&
        atomic_load_explicit(&t->cancel_requested, memory_order_relaxed) && !t->cancel_delivered;
}
/* The count for the running code, or NULL on a worker that runs no task. */
static inline _Atomic(uint16_t) *xrt_sched_unwind_count(XrtScheduler *s) {
    const XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    if (dispatch && dispatch->task && !dispatch->task->root_continuation) return &dispatch->task->unwinds;
    return dispatch && dispatch->worker && !dispatch->task ? NULL : &s->root_unwinds;
}
static inline void xrt_sched_unwinds(XrtScheduler *s) {
    _Atomic(uint16_t) *count = s ? xrt_sched_unwind_count(s) : NULL;
    if (count) atomic_fetch_add_explicit(count, 1u, memory_order_relaxed);
}
/* A wait that ends cancelled, by a request or by the loss of its peer,
 * raises the running task's cancellation where it was requested, as delivery
 * at a checkpoint does. Which cause reaches a parked or parking task first
 * depends on the schedule; the report does not. The canceller publishes the
 * source before the request flag. Without a request the operation's own
 * source stands. */
static inline XrtStatus xrt_sched_fail_wait_cancelled(XrtExec *exec, const XrtScheduler *s, uint32_t source) {
    const XrtTask *t = s ? xrt_task_current(s) : NULL;
    bool requested = t && atomic_load_explicit(&t->cancel_requested, memory_order_acquire) && t->cancel_source;
    return xrt_fail_cancel(exec, requested ? t->cancel_source : source);
}

/* A step that waits on a private wakeup returns XRT_TASK_PARKED as wait_for
 * instead of a promise. The id is never assigned to a task. The running task
 * arms a registration with xrt_sched_park_arm, which names the parker: the
 * running task, or the root when no task runs. The registration completes
 * exactly once, by its event or by its revocation, and its completer calls
 * xrt_sched_unpark once, after it last touched the registration. Until that
 * wakeup nothing else resumes the task, so the completer may still read the
 * registration after it released the lock that decided it, and the task
 * record stays alive: a task that has not finished is kept by its own run.
 *
 * The task's park word holds the epoch of its latest registration above
 * the phase. Only the running task arms a new epoch; every other change is
 * a compare-and-swap at the epoch the changer holds, so a stale wakeup or
 * cancellation never matches:
 *
 *   IDLE         no registration waits.
 *   ARMED        the running step registered and has not ended.
 *   ARMED_CANCEL a cancellation arrived while armed; the step end revokes.
 *   WOKEN        the wakeup arrived while armed; the step end requeues.
 *   PARKED       the step ended parked; its wakeup enqueues the task.
 *   REVOKING     a canceller holds the parked registration and revokes it.
 *   REVOKED      the wakeup arrived while revoking; the canceller enqueues.
 *   PARKED_MASKED
 *                the step ended parked at a cancellation barrier: only its
 *                wakeup enqueues the task, and a cancellation waits for it.
 *
 * A canceller decides from the word alone. Once the task is parked another
 * runner may resume it and rewrite its step at any time.
 *
 * Cancelling a parked task calls revoke, which must complete the private
 * registration so that it unparks the task, unless its event completed it
 * first; see XrtParkRevoke. Only the host's withdrawal revokes the registration
 * of the root itself, which has no word; a root continuation that took it over
 * is revoked like any task. The root parks under the scheduler lock. */
enum {
    XRT_PARK_IDLE, XRT_PARK_ARMED, XRT_PARK_ARMED_CANCEL, XRT_PARK_WOKEN,
    XRT_PARK_PARKED, XRT_PARK_REVOKING, XRT_PARK_REVOKED, XRT_PARK_PARKED_MASKED,
};
#define XRT_PARK_PHASE_BITS 3u
static inline uint64_t xrt_park_word(uint64_t epoch, unsigned phase) {
    return epoch << XRT_PARK_PHASE_BITS | phase;
}
static inline uint64_t xrt_park_epoch(uint64_t word) {
    return word >> XRT_PARK_PHASE_BITS;
}
static inline unsigned xrt_park_phase(uint64_t word) {
    return (unsigned)(word & ((1u << XRT_PARK_PHASE_BITS) - 1u));
}
/* The running task registers a private wakeup, or the root under the
 * scheduler lock. No other lock is needed, so a channel queue lock may be
 * held. */
static XR_AINLINE XrtManagedStatus xrt_sched_park_arm(XrtScheduler *s, XrtParkRevoke revoke, void *borrowed,
    XrtTaskPark *empty) {
    XrtManagedStatus fault = atomic_load_explicit(&s->fault, memory_order_relaxed);
    if (XR_UNLIKELY(fault != XRT_MANAGED_OK)) return fault;
    XrtTask *t = xrt_task_current(s);
    if (!t) {
        XR_DCHECK(xrt_sched_lock_depth(s), "the root parks under the scheduler lock");
        s->root_woken = false;
        s->root_revoke = revoke;
        s->root_revoke_context = borrowed;
        *empty = (XrtTaskPark){.epoch=++s->root_epoch};
        return XRT_MANAGED_OK;
    }
    XRT_PROVEN(atomic_load_explicit(&t->state, memory_order_relaxed) == TASK_RUNNING, "only the running task parks");
    uint64_t epoch = xrt_park_epoch(atomic_load_explicit(&t->park, memory_order_relaxed)) + 1u;
    t->park_revoke = revoke;
    t->park_context = borrowed;
    atomic_store_explicit(&t->park, xrt_park_word(epoch, XRT_PARK_ARMED), memory_order_release);
    *empty = (XrtTaskPark){.task=t, .epoch=epoch};
    return XRT_MANAGED_OK;
}
static XR_AINLINE XrtManagedStatus xrt_sched_park(XrtScheduler *s, XrtParkRevoke revoke, void *borrowed,
    XrtTaskPark *empty) {
    XRT_PROVEN(s && revoke && empty && !empty->task && !empty->epoch && !s->disposing,
        "a park registers a revocation into an empty record of a live scheduler");
    xrt_sched_lock(s);
    XrtManagedStatus status = xrt_sched_park_arm(s,revoke,borrowed,empty);
    xrt_sched_unlock(s);
    return status;
}
/* A step that ends without parking leaves no registration armed; a wakeup
 * of it that comes later finds the word idle and changes nothing. */
static XR_AINLINE void xrt_park_settle(XrtTask *t) {
    uint64_t word = atomic_load_explicit(&t->park, memory_order_relaxed);
    if (xrt_park_phase(word) != XRT_PARK_IDLE)
        atomic_store_explicit(&t->park, xrt_park_word(xrt_park_epoch(word), XRT_PARK_IDLE), memory_order_relaxed);
}
#endif
