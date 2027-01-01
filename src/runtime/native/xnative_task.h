/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_TASK_H
#define XNATIVE_TASK_H
#include "xray_native_iterator.h"
#include "xray_native_task.h"
#include "xnative_values.h"
#include "xnative_timer.h"
#include "xnative_managed.h"
#include "os/os_lock.h"
#include "os/os_thread.h"

typedef struct XrtTask XrtTask;
/* Padding that keeps a field written by one set of threads off the cache
 * lines another set reads or writes, whatever the base alignment: Apple's
 * lines are 128 bytes, and x86 prefetches lines in pairs. */
#define XRT_LINE_BYTES 128u
/* Ends a parked registration on behalf of a cancellation. Returns true when
 * it ended the registration itself, whose wakeup then resumes the task to its
 * cancellation, and false when the event completed it first: that wakeup
 * resumes the task with the event's outcome, and the request waits for the
 * task's next checkpoint, so a value a wait already took is never lost. */
typedef bool (*XrtParkRevoke)(void *context);
typedef struct XrtTaskBinding XrtTaskBinding;
typedef struct XrtTaskProvide XrtTaskProvide;
/* A driving thread supplies this activation across task entries and recovery.
 * The execution's queues may outlive a dispatch or move to a different worker. */
typedef struct XrtTaskDispatch {
    XrtScheduler *scheduler;
    XrtTask *task;
    bool driving;
    /* A worker runner between steps masks cancellation in its own slot; the
     * root's slot belongs to the entry thread. */
    bool worker, idle_cancel_mask;
    /* The frame chain this thread makes values in between task steps: its
     * runner's own, or NULL for the root's. */
    struct XrtManagedRoot **idle_frames;
    /* This thread's frame-chain binding, found at the first task step. */
    struct XrtManagedRoot ***frame_slot;
    /* This thread's bound failure context, found at the first task step. */
    struct XrtExec **exec_slot;
} XrtTaskDispatch;
XR_DATA XR_THREAD_LOCAL XrtTaskDispatch *xrt_task_dispatch;
static inline XrtTaskDispatch *xrt_task_dispatch_for(const XrtScheduler *s) {
    XrtTaskDispatch *dispatch = xrt_task_dispatch;
    return dispatch && dispatch->scheduler == s ? dispatch : NULL;
}
static inline XrtTask *xrt_task_current(const XrtScheduler *s) {
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    return dispatch ? dispatch->task : NULL;
}
static inline bool xrt_task_dispatch_driving(const XrtScheduler *s) {
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    return dispatch && dispatch->driving;
}
typedef struct XrtBlockingLimits {
    unsigned initial, increment, maximum;
    uint64_t stalled_ns, exhausted_ns;
} XrtBlockingLimits;
/* One per execution. Set .values to its live root and the configuration
 * fields, then xrt_sched_init; dispose before the root drains. */
/* Task frames linked for disposal, which frees any that a failure left
 * unowned. The thread that frees a frame unlinks it under its list's
 * guard, whichever thread made it. */
typedef struct XrtFrameList {
    xr_lock_t locked;
    union XrtTaskFrame *first;
    struct XrtScheduler *owner;
} XrtFrameList;

/* The generator bodies that wait for their end, in the order in which their
 * Iterators let go of them. */
typedef struct XrtProducerQueue {
    struct XrtProducer *first, *last;
} XrtProducerQueue;

struct XrtScheduler {
    XrtValueRoot *values;
    XrtBillingOwner *billing;
    XrtBlockingLimits blocking_limits;
    /* How long a thread that looks names up waits for the next one before it
     * ends. Zero selects the default. */
    uint64_t lookup_idle_ns;
    XrtTimerClock timer_clock;
    /* The slabs of every task record the scheduler made, newest first; they
     * stay until the scheduler is disposed. A finished task's record rests
     * in the cache of the processor that retired it, or in free_records, and
     * serves the next task. records_locked guards adding a slab,
     * free_records and both counts. */
    struct XrtTaskSlab *_Atomic slabs;
    xr_lock_t records_locked;
    XrtTask *free_records;
    size_t record_count, free_count;
    XrtTask *first, *last;
    XrtTask *main_first, *main_last;
    /* Main queue positions, advanced under the scheduler lock. */
    uint64_t main_published, main_claimed;
    XrtTaskScope *scopes;
    XrtTaskBinding *root_bindings;
    XrtTaskProvide *root_provides;
    /* Of the program root and its main tasks: how many generators they made
     * that have not ended, and those that lost their Iterator while a value
     * was being edited, in the order of release. */
    size_t main_producers;
    XrtProducerQueue closing;
    /* What the handles share, made on first use of the scheduler. */
    struct XrtTaskDomain *task_domain;
    /* The records whose last handle another thread released, newest first.
     * The entry retires them, so that locally counted results stay on their
     * executor. */
    XrtTask *_Atomic foreign_releases;
    const XrtSourceMap *sources;
    /* Frames made by a thread that held no processor of this execution;
     * each processor keeps its own list. */
    XrtFrameList frames;
    /* Set once under the scheduler lock; any runner may test it. */
    _Atomic(XrtManagedStatus) fault;
    /* The host withdrew the execution: every task has a request to cancel,
     * which a running one takes up at its next step and the monitor brings
     * to a parked one. */
    _Atomic(bool) withdrawn;
    /* Every finishing runner advances completions and every spawner
     * advances last_id, while the fields around them are read on each
     * spawn and each step: each counter keeps cache lines of its own. The
     * non-background tasks started and finished share those lines, which
     * the same operations already hold. */
    uint8_t completions_line[XRT_LINE_BYTES];
    _Atomic(uint32_t) completions;
    _Atomic(uint64_t) foreground_finished;
    uint8_t last_id_line[XRT_LINE_BYTES];
    _Atomic(uint32_t) last_id;
    _Atomic(uint64_t) foreground_started;
    uint8_t counters_end[XRT_LINE_BYTES];
    /* Set by the entry thread while the end of the program waits for the
     * non-background tasks: the last of them to finish wakes it. */
    _Atomic(bool) awaiting_foreground;
    /* Set under the scheduler lock: background_started by the first
     * background task, closing_background once the end of the program has
     * asked the background tasks to cancel, after which a new one is
     * cancelled at birth. */
    bool background_started, closing_background;
    /* The background tasks at rest, changed under the scheduler lock: see
     * xrt_sched_rest. entry_waits: the entry thread drives a wait of the root
     * itself; a root continuation waits when its record is parked. */
    XrtTask *_Atomic resting;
    _Atomic(bool) entry_waits;
    uint64_t root_epoch;
    /* Suspensions counted where no processor is held; each processor counts
     * its own. xrt_sched_suspensions adds them up. */
    uint64_t suspensions;
    uint64_t main_thread;
    /* root_heeds: the wait of a root that has no record of its own ends when
     * the host withdraws. */
    bool disposing, root_cancel_mask, root_woken, root_heeds;
    /* As XrtTask.unwinds, for the root and the task that continues it. */
    _Atomic(uint16_t) root_unwinds;
    /* The root is the main domain, or may continue on any worker. A root that
     * is neither stays on its thread without the main domain's rights. */
    bool root_main, root_roams;
    /* The test runner owns this report through the last worker join. */
    const struct XrtTestActionReport *test_report;
    /* While a root continuation runs, the root's parked private wakeup it
     * adopted, if still pending, and the top frame of the root's chain when
     * it took over, below which its failures never unwind. */
    struct XrtTask *root_adopted;
    struct XrtManagedFrame *root_frame_base;
    /* The root continuation while it holds the root's step: the exhaustion
     * report counts it as the root, not among the tasks waiting. Set and
     * cleared under the scheduler lock. */
    struct XrtTask *_Atomic root_task;
    /* A deadlocked root returns its wait to the entry thread under the lock. */
    bool root_returned;
    XrtTaskStep root_return;
    /* The revocation of the root's latest private registration, which a
     * root continuation takes over with it. */
    XrtParkRevoke root_revoke;
    void *root_revoke_context;
    /* Taken by the entry thread when a wait of its own can no longer
     * complete; the failure that reports it takes it over. */
    struct XrtDeadlockReport *deadlock;
    /* Where the entry thread's own wait is, while it drives the root's. */
    uint32_t root_wait_source;
    /* The execution is the program: it ends the process when blocking calls
     * exhaust their threads, and while the end of the program waits for its
     * tasks it takes SIGINT to report them first. Embedding hosts keep both
     * the process and its signals. */
    bool owns_process;
    /* Set under the lock while the program-alive report reads the tasks:
     * like a failure, it stops runners from taking queued tasks. */
    bool alive_halt;
    /* The program-alive report also comes once the end of the program has
     * waited this long for its tasks; 0 for never. */
    uint32_t alive_report_ms;
    /* The entry thread's watch while the end of the program waits. */
    struct XrtAliveWatch *alive;
    uint8_t requested_workers;
    /* When the run names no worker count, the count follows the CPU limit,
     * which cpu_limit reads. The core then makes worker_capacity base
     * processors, of which requested_workers circulate first, and the
     * monitor reads the limit again once a second to move base processors
     * into or out of circulation. Without cpu_limit the count is fixed. */
    uint8_t worker_capacity;
    XrOsCpuLimit (*cpu_limit)(void);
    /* The fixed value plans every runner reads are built by the first
     * spawn, while the spawning activity is still the only one running
     * guest code, and never rebuilt. A program that spawns nothing never
     * pays for them. */
    bool values_shared;
    /* All random decisions follow from it: whom a runner steals from and which
     * ready arm a select takes. A run that gives the same seed repeats the
     * sequence of decisions, but not the order in which tasks run. */
    uint64_t scheduler_seed;
    /* The root's held channel waiter, made by its first blocking i64
     * operation. Each task makes its own. */
    void *root_held;
    /* Lazy provider readiness, retired after the external waits and frames. */
    int64_t execution_id; /* Stable across pool resizing, unique across executions. */
    struct XrtNetPoller *net_poller;
    /* The processors, their run queues, the threads that hold them and the
     * lock that guards the scheduler records. xrt_sched_init creates it and
     * xrt_sched_dispose frees it last. */
    struct XrtSchedCore *core;
#if XR_SCHEDULER_TRACE
    struct XrtSchedulerTraceRow *trace;
    struct XrtSchedulerTraceCompletion *trace_completions;
#endif
};

/* The scheduler lock is recursive on its owner thread. It only counts its
 * depth while no other thread can reach the scheduler. It is held only
 * inside runtime operations, never while guest code runs. A
 * failure that unwinds through a hold drops it back to the depth its landing
 * had. Lock order: scheduler, then channel queue, then billing; a thread
 * holding a channel queue never takes this lock. */
typedef struct XrtSchedCore XrtSchedCore;
/* The hold state of the scheduler lock, which the core begins
 * with. While solo, the thread that created the core is the only one
 * that can reach it, so a hold only counts its depth; the hold becomes real
 * before the first other thread starts. post_owed: the holder decided a
 * host post, which it makes once it has let the lock go, since the foreign
 * loop may take its own locks inside the post. */
typedef struct XrtSchedHold {
    uint32_t depth;
    bool solo, post_owed;
} XrtSchedHold;
/* Every hold and release the inline solo count declines. */
XR_FUNC void xrt_core_lock_slow(XrtSchedCore *);
XR_FUNC void xrt_core_unlock_slow(XrtSchedCore *);
XR_FUNC bool xrt_core_lock_held(const XrtSchedCore *);
static inline XrtSchedHold *xrt_core_hold(const XrtSchedCore *m) {
    return (XrtSchedHold *)(void *)m;
}
/* No other thread can reach the scheduler. */
static inline bool xrt_sched_solo(const XrtScheduler *s) {
    return xrt_core_hold(s->core)->solo;
}
static XR_AINLINE void xrt_core_lock(XrtSchedCore *m) {
    XrtSchedHold *h = xrt_core_hold(m);
    if (XR_LIKELY(h->solo && h->depth < UINT32_MAX)) ++h->depth;
    else xrt_core_lock_slow(m);
}
/* The outermost release of a hold that owes a host post makes the post. */
static XR_AINLINE void xrt_core_unlock(XrtSchedCore *m) {
    XrtSchedHold *h = xrt_core_hold(m);
    if (XR_LIKELY(h->solo && h->depth && (h->depth > 1 || !h->post_owed))) --h->depth;
    else xrt_core_unlock_slow(m);
}
/* The core lives as long as its scheduler, so every caller passes a live
 * scheduler. */
static XR_AINLINE void xrt_sched_lock(const XrtScheduler *s) {
    xrt_core_lock(s->core);
}
static XR_AINLINE void xrt_sched_unlock(const XrtScheduler *s) {
    xrt_core_unlock(s->core);
}
/* Threads the runtime has started besides the entry thread: workers, spares
 * and the monitor. */
XR_FUNC unsigned xrt_sched_threads(const XrtScheduler *);
/* How many rounds the monitor has looked at the runners: zero until it
 * starts, for tests. */
XR_FUNC uint64_t xrt_sched_monitor_rounds(const XrtScheduler *);
/* For tests: sample the round count only in the monitor's untimed wait. */
XR_FUNC bool xrt_sched_monitor_parked_rounds(const XrtScheduler *, uint64_t *rounds);
/* Long computations: steps the monitor found running past its threshold,
 * and the overflow processors circulating now and at most so far. */
typedef struct XrtSchedLongStats {
    uint64_t steps;
    unsigned overflow_live, overflow_peak;
} XrtSchedLongStats;
XR_FUNC XrtSchedLongStats xrt_sched_long_stats(const XrtScheduler *);
/* Base processors: those the core made, those the CPU limit lets
 * circulate, and those circulating now, which reaches the quota once their
 * holders have taken their next turn. */
typedef struct XrtSchedProcStats {
    unsigned capacity, quota, circulating;
} XrtSchedProcStats;
XR_FUNC XrtSchedProcStats xrt_sched_proc_stats(const XrtScheduler *);
/* Moves base processors into or out of circulation for this CPU limit, as
 * the monitor does once a second when the count follows the limit. */
XR_FUNC void xrt_sched_follow_cpu_limit(XrtScheduler *, XrOsCpuLimit);
/* How deep this thread holds the scheduler lock. */
static inline uint32_t xrt_sched_lock_depth(const XrtScheduler *s) {
    if (!s) return 0;
    const XrtSchedHold *h = xrt_core_hold(s->core);
    return h->solo || xrt_core_lock_held(s->core) ? h->depth : 0;
}
XR_FUNC void xrt_sched_lock_unwind(XrtScheduler *, uint32_t depth);
/* Creates the core with requested_workers processors on the thread that
 * runs the root; nothing else uses a scheduler before it. A core that
 * nothing has used yet is made again for a different count. */
XR_FUNC XrtManagedStatus xrt_sched_init(XrtScheduler *);
/* Each processor is one bit of a 64-bit word. */
enum { XRT_MAX_WORKERS = 64 };
/* The processor count when the run configuration names none: the CPUs the
 * process may keep busy (`limit`, within `available`), at least two unless
 * only one CPU is available, and at most the runtime's worker limit. */
XR_FUNC uint8_t xrt_sched_default_workers(unsigned available, unsigned limit);
typedef XrtTaskStep (*XrtTaskEntry)(void *context, uint32_t worker_id,
    const int64_t *arguments, uint32_t argument_count);
XR_FUNC XrtManagedStatus xrt_sched_frame_allocate(XrtScheduler *, size_t size, void **empty);
/* Scheduler metadata: small blocks come from the calling thread's
 * processor cache, still charged to the billing owner. Free with the size
 * that was allocated. */
XR_FUNC XrtManagedStatus xrt_sched_meta_allocate(XrtScheduler *, size_t size, void **empty);
XR_FUNC void xrt_sched_meta_free(XrtScheduler *, void *block, size_t size);
/* Bytes the processors' metadata caches hold charged: cached blocks and
 * unused credit. */
XR_FUNC size_t xrt_sched_meta_held(XrtScheduler *);
/* Bytes a live task frame is charged. */
XR_FUNC size_t xrt_sched_frame_bytes(const void *frame);
/* A frame is allocated and not yet freed. */
XR_FUNC bool xrt_sched_frames_held(XrtScheduler *);
/* Lookup borrows the matching box, or the default key until the next push, spread or pop. */
XR_FUNC XrtManagedHeader *xrt_sched_binding_lookup(XrtScheduler *,XrtManagedHeader *key);
XR_FUNC XrtManagedStatus xrt_sched_binding_push(XrtScheduler *,XrtManagedHeader *key,XrtManagedHeader *box);
XR_FUNC XrtManagedStatus xrt_sched_binding_pop(XrtScheduler *);
/* A Context holds a task's map of bindings as an integer: captured borrowed,
 * retained when the Context is made, released when it is dropped, which is then
 * the dying object of xrt_managed_drop_within. A spread binds the snapshot's
 * keys as one group that one pop removes. */
XR_FUNC int64_t xrt_sched_context_capture(XrtScheduler *);
XR_FUNC XrtManagedStatus xrt_sched_binding_spread(XrtScheduler *,int64_t context);
XR_FUNC void xrt_task_context_retain(int64_t context);
XR_FUNC void xrt_task_context_release(int64_t context, XrtManagedHeader *dying);
XR_FUNC XrtManagedStatus xrt_task_context_owners(int64_t context,XrtManagedOwnerVisitor visit,void *visitor_context);
/* The scheduler of the execution bound on this thread, or NULL. */
XR_DATA XR_THREAD_LOCAL XrtScheduler *xrt_bound_tasks;
/* The word xrt_sys_swap_held_lock exchanges. The sys module keeps it. Joining a
 * Thread is refused while it is set. */
XR_DATA XR_THREAD_LOCAL int64_t xrt_held_lock;
static inline XrtScheduler *xrt_execution_tasks(void) {
    return xrt_bound_tasks;
}
XR_FUNC XrtTaskResult xrt_task_failure_result(const struct XrtExecutionFailure *);
/* One call covers the items [begin, end), in their order. lane names the
 * executor running it: the caller is lane 0, and no two threads run one lane
 * at once, so a lane may own private state; it says nothing about which items
 * it gets. A callback neither suspends nor fails, and does not keep the
 * context. */
typedef void (*XrtBatchLane)(void *context, uint32_t lane, uint64_t begin, uint64_t end);
typedef struct XrtBatchRequest {
    /* The items before done have run: 0 at first, then what the last call left. */
    uint64_t count, done;
    int64_t workers; /* The most lanes, or 0 for the quota of the scheduler. */
    /* The items form blocks in their order. The first `longer` blocks hold
     * size + 1 items, the others size, and the last one may hold fewer. One
     * lane runs a block, from its first item to its last. */
    uint64_t size, longer;
    XrtBatchLane lane;
    void *context;
    /* The environment of the callback, or NULL when it holds nothing that is
     * counted. Every lane counts what it reads from there. */
    XrtManagedHeader *captures;
    bool cancelled; /* Any of the items from done on may have run. */
} XrtBatchRequest;
/* Runs the items from done on and moves done past them. Idle runners take the
 * other lanes, and every lane has retired when the call returns. The caller
 * owns the context until then. The batch stops early, with done before count,
 * once the caller has a cancellation to deliver, which is then in cancelled, or
 * on one lane once its turn is over. The caller then passes a checkpoint, which
 * unwinds it or lets others run, and calls again. */
XR_FUNC XrtManagedStatus xrt_sched_batch(XrtScheduler *, XrtBatchRequest *);
/* How many lanes a batch with this worker count may have. */
XR_FUNC int64_t xrt_sched_lanes(XrtScheduler *, int64_t requested);
/* A non-NULL scope admits the task as its member before any runner can see
 * it; a closed scope or one of another scheduler fails with ARGUMENT. name
 * is the worker's static name for diagnostics, NULL with length 0 when it
 * has none; it must outlive the execution. */
XR_FUNC XrtManagedStatus xrt_sched_spawn_at(XrtScheduler *, XrtTaskEntry, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, uint32_t source_id, const char *name,
    uint32_t name_length, XrtTaskScope *, XrtTaskHandle *empty);
XR_FUNC XrtManagedStatus xrt_sched_spawn_main_at(XrtScheduler *, XrtTaskEntry, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, uint32_t source_id, const char *name,
    uint32_t name_length, XrtTaskScope *, XrtTaskHandle *empty);
/* Takes context on success and failure, with the same lifetime as the native entry. */
XR_FUNC XrtManagedStatus xrt_sched_spawn_owned(XrtScheduler *, XrtNativeTaskOwnedStart,
    void *context, XrtTaskFrameDrop, uint32_t worker_id, uint32_t source_id, const char *name,
    uint32_t name_length, XrtTaskScope *, XrtTaskHandle *empty);
XR_FUNC XrtManagedStatus xrt_sched_spawn_main_owned(XrtScheduler *, XrtNativeTaskOwnedStart,
    void *context, XrtTaskFrameDrop, uint32_t worker_id, uint32_t source_id, const char *name,
    uint32_t name_length, XrtTaskScope *, XrtTaskHandle *empty);
/* Transfer an already-prepared, private scalar activation. The entry cannot
 * suspend, fail, allocate or use shared execution state. The scheduler owner
 * retires the context on every submission or execution outcome. */
XR_FUNC XrtManagedStatus xrt_sched_spawn_scalar_owned(XrtScheduler *, XrtNativeTaskOwnedStart,
    void *context, XrtTaskFrameDrop, uint32_t source_id, const char *name, uint32_t name_length,
    XrtTaskScope *, XrtTaskHandle *empty);
XR_FUNC XrtManagedStatus xrt_sched_spawn_atomic_owned(XrtScheduler *, XrtNativeTaskOwnedStart,
    void *context, XrtTaskFrameDrop, uint32_t source_id, const char *name, uint32_t name_length,
    XrtTaskHandle *empty);
XR_FUNC void xrt_atomic_task_publish_arguments(void *context);
/* Owner-thread event sources resolve a promise exactly once. Resolving
 * enqueues waiting continuations; it never executes them inline. Dropping
 * the last promise owner cancels any remaining waiters. */
XR_FUNC XrtManagedStatus xrt_sched_promise(XrtScheduler *, XrtTaskHandle *empty);
/* A private operation promise may synchronously revoke its pending external
 * registration when its only consumer loses the wait to cancellation. */
XR_FUNC void xrt_sched_on_wait_cancel(XrtScheduler *, XrtTaskHandle promise, XrtTaskFrameDrop revoke, void *borrowed);
XR_FUNC void xrt_sched_close_wait(XrtScheduler *, XrtTaskHandle private_promise);
XR_FUNC XrtManagedStatus xrt_sched_resolve(XrtScheduler *, XrtTaskHandle, XrtTaskResult);
/* The wait_for of a step parked on a private wakeup by xrt_sched_park. */
#define XRT_TASK_PARKED ((XrtTaskHandle)(uintptr_t)1)
typedef struct XrtTaskPark {
    XrtTask *task;
    uint64_t epoch;
} XrtTaskPark;
/* Enqueues the parker of a private wakeup, or wakes the root, once; a stale
 * or repeated wakeup changes nothing and returns false. It takes the
 * scheduler lock only for the root or when this thread holds no processor;
 * a caller may hold it, but never a channel queue lock. */
XR_FUNC bool xrt_sched_unpark(XrtScheduler *, XrtTaskPark);
/* The thread of a service of the runtime, in storage that the service owns.
 * It may start late: the system can refuse a thread for a while. */
typedef struct XrtServiceThread {
    struct XrtServiceThread *next;
    xr_thread_t thread;
    xr_thread_fn run;
    void *context;
    const char *purpose;
    bool started, spare;
} XrtServiceThread;
/* Under the scheduler lock. PURPOSE, a plural, names what waits for the
 * thread in the report of a program that gets none. Another thread of the
 * service does the work of a SPARE one until that starts. */
XR_FUNC void xrt_sched_service_start(XrtScheduler *s, XrtServiceThread *empty, xr_thread_fn run, void *context,
    const char *purpose, bool spare);
/* Outside the lock, once RUN would find the service closed and return. A
 * service that never got its thread runs it here, to let its requests go. */
XR_FUNC void xrt_sched_service_join(XrtScheduler *s, XrtServiceThread *service);
/* The process ends without this thread, which touches nothing of the execution
 * from now on. */
XR_FUNC void xrt_sched_service_leave(XrtScheduler *s, const XrtServiceThread *service);

/* A host operation can finish on a thread outside the scheduler. Its stable
 * wait is counted while its result is pending. The host retires that thread
 * before releasing the wait. If execution stops first, retire takes over:
 * it must stop and join the producer and leave the wait storage alive. The
 * scheduler clears the wait before any frame drops its storage. */
typedef struct XrtExternalWait {
    struct XrtExternalWait *next;
    XrtScheduler *scheduler;
    XrtTaskPark park;
    XrtTaskFrameDrop retire;
    XrtTaskFrameDrop release;
    void *context;
    bool pending;
} XrtExternalWait;
/* The running task or root arms the wait before starting the producer. */
XR_FUNC XrtManagedStatus xrt_sched_external_arm(XrtScheduler *, XrtParkRevoke, XrtTaskFrameDrop,
    void *context, XrtExternalWait *empty);
/* The producer publishes the result before calling this notification. */
XR_FUNC void xrt_sched_external_complete(void *wait);
/* A reawakened owner may observe its result before the producer's scheduler
 * callback has taken the core hold. Confirm delivery before joining it. */
XR_FUNC bool xrt_sched_external_delivered(const XrtExternalWait *wait);
/* An unwinding receiver leaves the stable producer registered without
 * leaving its Task or root epoch available for a later notification. */
XR_FUNC void xrt_sched_external_forget_receiver(XrtExternalWait *wait);
/* The wait's owner calls this after joining, or if no producer started. */
XR_FUNC void xrt_sched_external_release(XrtExternalWait *wait);
/* How many times tasks and the root suspended, for tests. */
XR_FUNC uint64_t xrt_sched_suspensions(const XrtScheduler *);
/* Tasks whose records are in use: running, waiting, or held by a handle. */
XR_FUNC size_t xrt_sched_live(XrtScheduler *);
/* Cancellation is idempotent. A parked continuation is enqueued, never
 * executed by the requester. A terminal result is immutable. */
XR_FUNC XrtManagedStatus xrt_sched_cancel(XrtScheduler *, XrtTaskHandle, uint32_t source_id);
XR_FUNC XrtManagedStatus xrt_sched_poll(XrtScheduler *, XrtTaskHandle, bool *ready, XrtTaskResult *output);
/* TaskResult.Error owns a snapshot that outlives the observed task. */
XR_FUNC XrtManagedStatus xrt_failure_snapshot(XrtValueRoot *, XrtTaskResult, XrtManagedHeader **empty);
XR_FUNC const XrtTaskResult *xrt_task_failure_snapshot_borrow(const XrtManagedHeader *);
/* Whether OPTIONAL is a nullable TaskResult row, and the type of its success
 * value, or zero for one without a value. */
XR_FUNC bool xrt_task_observation_shape(const XrtValueImage *, uint32_t optional, uint32_t *success);
XR_FUNC XrtManagedStatus xrt_sched_poll_into(XrtScheduler *, XrtTaskHandle, const XrtValueImage *,
    uint32_t optional, const XrtValuePlan *, void *destination);
/* A drive can return a scheduler fault or leave a failure on a bound
 * execution. Only success in both publishes the borrowed result. */
XR_FUNC XrtManagedStatus xrt_sched_await(XrtScheduler *, XrtTaskHandle, XrtTaskResult *output);
/* Drives a program root's step to its end, as xrt_native_task_drive_step
 * does for a compiled root. native_frames: the frames the step leaves on the
 * root's chain are native calls that a root continuation takes over; false
 * for a root whose execution keeps frames there across waits and unwinds
 * them itself. */
XR_FUNC XrtTaskResult xrt_sched_drive_root(XrtTaskStep, uint32_t source_id, bool native_frames);
/* The body of a generator, owned by the one Iterator that names it. */
typedef struct XrtProducer XrtProducer;
XR_FUNC XrtProducer *xrt_producer_new(XrtNativeTaskOwnedStart, XrtGeneratorArguments, uint32_t source);
/* OWNER names the producer from here on and is cleared when it ends. */
XR_FUNC void xrt_producer_own(XrtProducer *, XrtProducer **owner);
/* Runs the body from its start, a yield or the wait that INPUT ends. The step
 * names what stopped it, or nothing once the body has ended. */
XR_FUNC XrtTaskStep xrt_producer_run(XrtProducer *, XrtTaskResult input);
/* Ends the body wherever it stands and frees the producer: now, or right behind
 * the body that is ending on this thread. */
XR_FUNC void xrt_producer_close(XrtProducer *);
/* The same for a body whose Iterator lost its last owner, which can happen in
 * the middle of an edit. Then the body ends right behind that edit. */
XR_FUNC void xrt_producer_release(XrtProducer *);
/* Its Iterator moves to another task before the body has started. */
XR_FUNC XrtManagedStatus xrt_producer_publish(XrtProducer *);
XR_FUNC XrtManagedStatus xrt_native_iterator_move(XrtManagedHeader *, uint32_t source, XrtManagedHeader **output);
/* The program ends. Closes what its variables still hold, in the order of the
 * variables, while each of them is whole. */
XR_FUNC void xrt_native_iterators_end(XrtScheduler *);
/* An observation owns the queued contenders until it settles or is abandoned. */
XR_FUNC XrtManagedStatus xrt_sched_task_timeout(XrtScheduler *, XrtTaskHandle input,
    int64_t milliseconds, uint32_t source, XrtTaskHandle *empty);
/* TASKS is an Array of tasks. The task that first makes ends like the first of
 * them to finish, and the others are cancelled. The one that all makes ends
 * with the first failure, or with an Array of OUTPUT whose rows are their
 * results in order. Its Ops name the Array type of those results. */
XR_FUNC XrtManagedStatus xrt_sched_task_first(XrtScheduler *, XrtManagedHeader *tasks,
    uint32_t source, XrtTaskHandle *empty);
XR_FUNC XrtManagedStatus xrt_sched_task_all(XrtScheduler *, XrtManagedHeader *tasks, XrtManagedOps *output,
    uint32_t source, XrtTaskHandle *empty);
XR_FUNC XrtManagedStatus xrt_sched_retain(XrtScheduler *, XrtTaskHandle);
XR_FUNC XrtManagedStatus xrt_sched_release(XrtScheduler *, XrtTaskHandle);
/* Where the error that a scope passes on goes: a value of TYPE of IMAGE, SIZE
 * bytes at ERROR. METADATA describes the error of the members. ROWS makes the
 * Array of the failures of an isolated scope in its empty output, and copies
 * what the rows hold. */
typedef struct XrtScopeErrorHome {
    const struct XrtValueImage *image;
    uint32_t type;
    const uint8_t *metadata;
    size_t metadata_size;
    void *error;
    size_t size;
    XrtManagedStatus (*rows)(void *context, uint32_t type, const void *rows, size_t count, XrtManagedHeader **empty);
    void *context;
} XrtScopeErrorHome;
XR_FUNC bool xrt_scope_error_receive(XrtTaskScope *, XrtTaskResult, const XrtScopeErrorHome *, uint32_t source);
/* Drops the value a finished task delivered to the only wait that can name
 * it, before that wait releases its handle. */
XR_FUNC void xrt_sched_drop_delivered(XrtScheduler *, XrtTaskHandle);
XR_FUNC XrtManagedStatus xrt_sched_unwind_release(XrtScheduler *, XrtTaskHandle);
XR_FUNC bool xrt_sched_has_runnable(const XrtScheduler *);
XR_FUNC void xrt_sched_require_host_uninstalled(const XrtScheduler *);
/* Ends the program's tasks once its root ended: runs every non-background
 * task to its end, then cancels the background tasks and runs them to
 * theirs. A wait that can never complete stops it early. */
XR_FUNC XrtManagedStatus xrt_sched_settle(XrtScheduler *);
/* The running task waits for something that can never happen any more. That
 * is an error of the program, unless the task is a background one and the
 * program is over, which cancels it. Where only the entry can tell, the
 * task parks and the answer is true: it resumes to its cancellation, or to
 * report the error once the entry waits again. False: it reports now. */
XR_FUNC bool xrt_sched_rest(XrtScheduler *);
XR_FUNC bool xrt_sched_rest_revoke(void *task);
/* Runs the tasks until none can make progress. */
XR_FUNC XrtManagedStatus xrt_sched_drain(XrtScheduler *);
/* Records that the host withdrew the execution. True when a task runs, which
 * then has a request to cancel. */
XR_FUNC bool xrt_sched_withdraw(XrtScheduler *);
/* Deliver a pending cancellation of the running task unless it is masked. */
XR_FUNC XrtStatus xrt_sched_checkpoint(XrtExec *, XrtScheduler *, uint32_t source_id);
/* Report unobserved business errors without changing the root outcome. */
XR_FUNC void xrt_sched_report_shutdown(XrtScheduler *);
XR_FUNC void xrt_sched_drain_releases(XrtScheduler *);
/* After the drain and the shutdown report, on the entry thread: ends the
 * execution with a deadlock report when a task is still waiting. */
XR_FUNC XrtStatus xrt_sched_require_finished(XrtExec *, XrtScheduler *);
/* Ends the execution with the report the scheduler took when a wait of the
 * entry thread returned XRT_MANAGED_DEADLOCK; source names that wait. */
XR_FUNC XR_NORET void xrt_sched_fatal_deadlock(XrtExec *, XrtScheduler *, uint32_t source_id);
/* Record a failed, panicked or cancelled task result as this context's
 * failure; OK for a value result. */
XR_FUNC XrtStatus xrt_task_result_fail(XrtExec *, XrtTaskResult, uint32_t source);
XR_FUNC void xrt_sched_dispose(XrtScheduler *);
#endif
