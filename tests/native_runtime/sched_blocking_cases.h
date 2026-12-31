/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * sched_blocking_cases.h - Nested host waits keep their original stacks
 */
#include "os/os_thread.h"
#include "os/os_time.h"
#include "runtime/native/xnative_blocking.h"

enum { BLOCKING_FIRST, BLOCKING_SECOND, BLOCKING_RELEASE, BLOCKING_PARTICIPANTS };

typedef enum BlockingProbeMode {
    BLOCKING_HANDOFF,
    BLOCKING_CANCELLED,
    BLOCKING_GROWTH,
    BLOCKING_BACKPRESSURE,
    BLOCKING_EXHAUSTION
} BlockingProbeMode;

static const uint64_t blocking_probe_deadline_ns = UINT64_C(60000000000);
static const uint64_t blocking_probe_stalled_ns = UINT64_C(50000000);

static atomic_bool blocked_scalar_started;

static XrtTaskResult blocked_scalar(const int64_t *arguments, uint32_t count) {
    CHECK(count == 2 && xrt_execution_tasks() != NULL);
    atomic_store(&blocked_scalar_started, true);
    return (XrtTaskResult){.value=arguments[0]};
}

static void wait_for_blocking_compensation(XrtScheduler *scheduler) {
    XrtBlockingCall call = {.operation="scalar compensation probe", .source_id=1};
    xrt_blocking_enter(&call);
    CHECK(call.core);
    uint64_t start = xr_time_monotonic_ns();
    while (!atomic_load(&blocked_scalar_started)) {
        CHECK(xr_time_monotonic_ns() - start < blocking_probe_deadline_ns);
        xr_thread_yield();
    }
    xrt_blocking_leave(&call);
    CHECK(xrt_execution_tasks() == scheduler);
}

/* Calls that may block give their workers' places only once they last: two
 * workers stuck in such calls still leave the task that frees them to run. */
typedef struct LongCallProbe {
    xr_mutex_t lock;
    xr_cond_t changed;
    unsigned waiting;
    bool released;
} LongCallProbe;

static XrtTaskStep long_call_waiter(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)args;
    CHECK(!count);
    LongCallProbe *probe = context;
    XrtBlockingCall call = {.operation="probe_long",.policy=XRT_BLOCKING_MAY,.source_id=1};
    xrt_blocking_enter(&call);
    xr_mutex_lock(&probe->lock);
    ++probe->waiting;
    xr_cond_broadcast(&probe->changed);
    while (!probe->released) CHECK(xr_cond_wait_for_ns(&probe->changed,&probe->lock,UINT64_C(60000000000)));
    xr_mutex_unlock(&probe->lock);
    xrt_blocking_leave(&call);
    return (XrtTaskStep){.result.value=(int64_t)role};
}

static XrtTaskStep long_call_releaser(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    LongCallProbe *probe = context;
    xr_mutex_lock(&probe->lock);
    CHECK(probe->waiting == 2);
    probe->released = true;
    xr_cond_broadcast(&probe->changed);
    xr_mutex_unlock(&probe->lock);
    return (XrtTaskStep){.result.value=7};
}

static void long_call_compensation(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    LongCallProbe probe = {0};
    xr_mutex_init(&probe.lock);
    xr_cond_init(&probe.changed);
    XrtTaskHandle waiters[2] = {0}, releaser = 0;
    for (uint32_t i = 0; i < 2; ++i)
        CHECK(xrt_sched_spawn(s,long_call_waiter,&probe,i,NULL,0,&waiters[i]) == XRT_MANAGED_OK);
    xr_mutex_lock(&probe.lock);
    while (probe.waiting != 2) CHECK(xr_cond_wait_for_ns(&probe.changed,&probe.lock,UINT64_C(60000000000)));
    xr_mutex_unlock(&probe.lock);
    CHECK(xrt_sched_spawn(s,long_call_releaser,&probe,0,NULL,0,&releaser) == XRT_MANAGED_OK);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,releaser,&result) == XRT_MANAGED_OK && result.value == 7);
    for (uint32_t i = 0; i < 2; ++i) {
        CHECK(xrt_sched_await(s,waiters[i],&result) == XRT_MANAGED_OK && result.value == (int64_t)i);
        CHECK(xrt_sched_release(s,waiters[i]) == XRT_MANAGED_OK);
    }
    CHECK(xrt_sched_release(s,releaser) == XRT_MANAGED_OK);
    xr_cond_destroy(&probe.changed);
    xr_mutex_destroy(&probe.lock);
}

/* A root inside a foreign call does not hold back a ready scalar task. */
static void blocking_compensates_scalar(void *unused) {
    (void)unused;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 2;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    int64_t arguments[] = {42, 1};
    atomic_store(&blocked_scalar_started, false);
    XrtTaskHandle task = xrt_native_task_spawn_scalar_status(blocked_scalar, arguments, 2, 1,NULL,0);
    wait_for_blocking_compensation(scheduler);
    CHECK(xrt_native_task_await(task, 1).value == 42);
    xrt_native_task_release(task, 1);
}

typedef struct BlockingProbe {
    XrtScheduler *scheduler;
    xr_mutex_t lock;
    xr_cond_t ready;
    XrtTaskHandle tasks[BLOCKING_PARTICIPANTS];
    uint64_t threads[BLOCKING_PARTICIPANTS];
    uint64_t second_block_ns;
    bool release[BLOCKING_RELEASE];
    bool second_waiting, first_returned;
    BlockingProbeMode mode;
} BlockingProbe;

/* This stands in for a native call. Its synchronization has no guest effects
 * and deliberately does not depend on the scheduler it is testing. */
static void blocking_probe_wait(BlockingProbe *probe, uint32_t role, uint64_t thread) {
    uint64_t start = xr_time_monotonic_ns();
    CHECK(xr_thread_current_id() == thread);
    xr_mutex_lock(&probe->lock);
    if (role == BLOCKING_SECOND) {
        probe->second_waiting = true;
        xr_cond_broadcast(&probe->ready);
    }
    while (!probe->release[role]) {
        if (probe->mode == BLOCKING_EXHAUSTION) {
            xr_cond_wait(&probe->ready,&probe->lock);
            continue;
        }
        uint64_t elapsed = xr_time_monotonic_ns() - start;
        CHECK(elapsed < blocking_probe_deadline_ns);
        (void)xr_cond_wait_for_ns(&probe->ready, &probe->lock, blocking_probe_deadline_ns - elapsed);
    }
    xr_mutex_unlock(&probe->lock);
}

static void *blocking_probe_return_first(void *context) {
    BlockingProbe *probe = context;
    uint64_t start = xr_time_monotonic_ns();
    xr_mutex_lock(&probe->lock);
    while (!probe->second_waiting) {
        uint64_t elapsed = xr_time_monotonic_ns() - start;
        CHECK(elapsed < blocking_probe_deadline_ns);
        (void)xr_cond_wait_for_ns(&probe->ready, &probe->lock, blocking_probe_deadline_ns - elapsed);
    }

    /* Hold both native calls while the third task is ready. The hard limit
     * must keep that task queued until an existing guest thread returns. */
    start = xr_time_monotonic_ns();
    const uint64_t hold_ns = UINT64_C(35000000);
    for (;;) {
        CHECK(!probe->threads[BLOCKING_RELEASE]);
        uint64_t elapsed = xr_time_monotonic_ns() - start;
        if (elapsed >= hold_ns) break;
        (void)xr_cond_wait_for_ns(&probe->ready, &probe->lock, hold_ns - elapsed);
    }
    probe->release[BLOCKING_FIRST] = true;
    xr_cond_broadcast(&probe->ready);
    xr_mutex_unlock(&probe->lock);
    return NULL;
}

static XrtTaskStep blocking_probe_task(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)args;
    BlockingProbe *probe = context;
    CHECK(!count && role < BLOCKING_PARTICIPANTS && xrt_execution_tasks() == probe->scheduler);
    CHECK(probe->mode != BLOCKING_EXHAUSTION || role != BLOCKING_RELEASE);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("owned", 5, 1));
    XrtManagedHeader *owned = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &owned) == XRT_MANAGED_OK && owned);

    uint64_t thread = xr_thread_current_id();
    CHECK(thread);
    xr_mutex_lock(&probe->lock);
    CHECK(!probe->threads[role]);
    probe->threads[role] = thread;
    if (role == BLOCKING_SECOND) probe->second_block_ns = xr_time_monotonic_ns();
    if (role == BLOCKING_RELEASE) {
        CHECK(probe->threads[BLOCKING_FIRST] && probe->threads[BLOCKING_SECOND]);
        if (probe->mode == BLOCKING_GROWTH) {
            uint64_t now = xr_time_monotonic_ns();
            CHECK(probe->second_block_ns && now >= probe->second_block_ns &&
                now - probe->second_block_ns >= blocking_probe_stalled_ns);
        }
        if (probe->mode == BLOCKING_CANCELLED)
            CHECK(xrt_sched_cancel(probe->scheduler,probe->tasks[BLOCKING_FIRST],1) == XRT_MANAGED_OK);
        if (probe->mode == BLOCKING_BACKPRESSURE) {
            CHECK(probe->first_returned && thread == probe->threads[BLOCKING_FIRST]);
            probe->release[BLOCKING_SECOND] = true;
        } else probe->release[BLOCKING_FIRST] = true;
        xr_cond_broadcast(&probe->ready);
    }
    xr_mutex_unlock(&probe->lock);

    if (role != BLOCKING_RELEASE) {
        XrtBlockingCall call = {.operation="probe_wait",.source_id=1};
        xrt_blocking_enter(&call);
        CHECK(call.core);
        blocking_probe_wait(probe, role, thread);
        xrt_blocking_leave(&call);
            CHECK(!call.core && xr_thread_current_id() == thread && xrt_execution_tasks() == probe->scheduler);
    }
    XrtManagedHeader *kept = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &kept) == XRT_MANAGED_OK && kept == owned);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);

    if (role == BLOCKING_FIRST) {
        /* The second call remains parked until the first returns on its
         * original thread. Joining the substitute before resuming deadlocks. */
        xr_mutex_lock(&probe->lock);
        CHECK(!probe->release[BLOCKING_SECOND]);
        probe->first_returned = true;
        if (probe->mode != BLOCKING_BACKPRESSURE) probe->release[BLOCKING_SECOND] = true;
        xr_cond_broadcast(&probe->ready);
        xr_mutex_unlock(&probe->lock);
        if (probe->mode == BLOCKING_CANCELLED) {
            /* The host call and its own frame retirement both complete before
             * the normal cancellation point observes the peer's request. */
            if (xrt_native_task_checkpoint_status(1)) return (XrtTaskStep){.failed=true};
        }
    }
    return (XrtTaskStep){.result.value=(int64_t)role + 1};
}

static void nested_blocking_handoff(void *context) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 1;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    BlockingProbeMode mode = context ? *(const BlockingProbeMode *)context : BLOCKING_HANDOFF;
    if (mode == BLOCKING_GROWTH || mode == BLOCKING_BACKPRESSURE || mode == BLOCKING_EXHAUSTION)
        scheduler->blocking_limits = (XrtBlockingLimits){.initial=1,.increment=1,
            .maximum=mode == BLOCKING_GROWTH ? 2u : 1u,.stalled_ns=blocking_probe_stalled_ns,
            .exhausted_ns=mode == BLOCKING_EXHAUSTION ? UINT64_C(100000000) : blocking_probe_deadline_ns};
    BlockingProbe probe = {.scheduler=scheduler,.mode=mode};
    xr_mutex_init(&probe.lock);
    xr_cond_init(&probe.ready);
    uint64_t driver = xr_thread_current_id();
    for (uint32_t role = 0; role < BLOCKING_PARTICIPANTS; ++role)
        CHECK(xrt_sched_spawn(scheduler, blocking_probe_task, &probe, role, NULL, 0,
            &probe.tasks[role]) == XRT_MANAGED_OK);
    xr_thread_t observer = {0};
    if (mode == BLOCKING_BACKPRESSURE)
        CHECK(xr_thread_create(&observer,blocking_probe_return_first,&probe));
    for (uint32_t role = 0; role < BLOCKING_PARTICIPANTS; ++role) {
        XrtTaskResult result = {0};
        CHECK(xrt_sched_await(scheduler,probe.tasks[role],&result) == XRT_MANAGED_OK);
        if (role == BLOCKING_FIRST && mode == BLOCKING_CANCELLED)
            CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 1);
        else CHECK(result.kind == XRT_TASK_VALUE && result.value == (int64_t)role + 1);
        CHECK(xrt_sched_release(scheduler,probe.tasks[role]) == XRT_MANAGED_OK);
    }
    CHECK(probe.threads[BLOCKING_FIRST] == driver && probe.threads[BLOCKING_SECOND] != driver);
    if (mode == BLOCKING_BACKPRESSURE) {
        CHECK(xr_thread_join(observer,NULL) == 0);
        CHECK(probe.threads[BLOCKING_RELEASE] == driver);
    } else CHECK(probe.threads[BLOCKING_RELEASE] != driver &&
        probe.threads[BLOCKING_RELEASE] != probe.threads[BLOCKING_SECOND]);
    CHECK(!xrt_sched_live(scheduler) && !xrt_sched_frames_held(scheduler) && sched_settles(scheduler));
    xr_cond_destroy(&probe.ready);
    xr_mutex_destroy(&probe.lock);
}

enum {
    BLOCKING_SCALED_INITIAL = 64,
    BLOCKING_SCALED_INCREMENT = 64,
    BLOCKING_SCALED_MAXIMUM = 256,
    BLOCKING_SCALED_WAITERS = BLOCKING_SCALED_INITIAL + 1,
    BLOCKING_SCALED_EXECUTORS = BLOCKING_SCALED_WAITERS + 1
};

static const uint64_t blocking_scaled_stalled_ns = UINT64_C(100000000);

typedef struct BlockingScaledProbe {
    XrtScheduler *scheduler;
    xr_mutex_t lock;
    xr_cond_t change;
    uint64_t threads[BLOCKING_SCALED_EXECUTORS];
    uint64_t last_call_start;
    unsigned waiting, returned;
    bool release_driver, driver_returned;
} BlockingScaledProbe;

static void blocking_scaled_wait_for_change(BlockingScaledProbe *probe, uint64_t start) {
    uint64_t now = xr_time_monotonic_ns();
    CHECK(start && now >= start && now - start < blocking_probe_deadline_ns);
    (void)xr_cond_wait_for_ns(&probe->change, &probe->lock, blocking_probe_deadline_ns - (now - start));
}

static void blocking_scaled_release(BlockingScaledProbe *probe) {
    uint64_t start = xr_time_monotonic_ns();
    xr_mutex_lock(&probe->lock);
    while (probe->waiting < BLOCKING_SCALED_WAITERS) blocking_scaled_wait_for_change(probe, start);
    CHECK(probe->waiting == BLOCKING_SCALED_WAITERS && !probe->returned);
    CHECK(probe->last_call_start && start >= probe->last_call_start &&
        start - probe->last_call_start >= blocking_scaled_stalled_ns);
    for (unsigned i = 0; i < BLOCKING_SCALED_EXECUTORS; ++i) {
        CHECK(probe->threads[i]);
        for (unsigned j = 0; j < i; ++j) CHECK(probe->threads[i] != probe->threads[j]);
    }
    xr_mutex_unlock(&probe->lock);

    /* The opt-in probe keeps the peak stable for an external OS thread count. */
    xr_thread_sleep_ms(100);
    xr_mutex_lock(&probe->lock);
    probe->release_driver = true;
    xr_cond_broadcast(&probe->change);
    xr_mutex_unlock(&probe->lock);
}

static XrtTaskStep blocking_scaled_task(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)args;
    BlockingScaledProbe *probe = context;
    CHECK(!count && role < BLOCKING_SCALED_EXECUTORS && xrt_execution_tasks() == probe->scheduler);
    uint64_t thread = xr_thread_current_id();
    xr_mutex_lock(&probe->lock);
    CHECK(!probe->threads[role]);
    probe->threads[role] = thread;
    xr_mutex_unlock(&probe->lock);

    if (role == BLOCKING_SCALED_WAITERS) {
        blocking_scaled_release(probe);
        return (XrtTaskStep){.result.value=(int64_t)role + 1};
    }

    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("owned", 5, 1));
    XrtManagedHeader *owned = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &owned) == XRT_MANAGED_OK && owned);

    uint64_t start = xr_time_monotonic_ns();
    if (role == BLOCKING_SCALED_INITIAL) {
        xr_mutex_lock(&probe->lock);
        probe->last_call_start = start;
        xr_mutex_unlock(&probe->lock);
    }
    XrtBlockingCall call = {.operation="probe_mutual_wait",.source_id=1};
    xrt_blocking_enter(&call);
    CHECK(call.core);
    xr_mutex_lock(&probe->lock);
    if (++probe->waiting == BLOCKING_SCALED_WAITERS) xr_cond_broadcast(&probe->change);
    const bool *released = role == 0 ? &probe->release_driver : &probe->driver_returned;
    while (!*released) blocking_scaled_wait_for_change(probe, start);
    --probe->waiting;
    xr_mutex_unlock(&probe->lock);
    xrt_blocking_leave(&call);
    CHECK(!call.core && xr_thread_current_id() == thread && xrt_execution_tasks() == probe->scheduler);

    XrtManagedHeader *kept = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &kept) == XRT_MANAGED_OK && kept == owned);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    xr_mutex_lock(&probe->lock);
    ++probe->returned;
    if (role == 0) {
        CHECK(probe->returned == 1 && probe->waiting == BLOCKING_SCALED_WAITERS - 1);
        probe->driver_returned = true;
        xr_cond_broadcast(&probe->change);
    }
    xr_mutex_unlock(&probe->lock);
    return (XrtTaskStep){.result.value=(int64_t)role + 1};
}

static void scaled_blocking_growth(void *unused) {
    (void)unused;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 1;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    scheduler->blocking_limits = (XrtBlockingLimits){.initial=BLOCKING_SCALED_INITIAL,
        .increment=BLOCKING_SCALED_INCREMENT,.maximum=BLOCKING_SCALED_MAXIMUM,
        .stalled_ns=blocking_scaled_stalled_ns,.exhausted_ns=blocking_probe_deadline_ns};
    BlockingScaledProbe probe = {.scheduler=scheduler};
    XrtTaskHandle tasks[BLOCKING_SCALED_EXECUTORS] = {0};
    xr_mutex_init(&probe.lock);
    xr_cond_init(&probe.change);
    uint64_t driver = xr_thread_current_id();
    for (uint32_t role = 0; role < BLOCKING_SCALED_EXECUTORS; ++role)
        CHECK(xrt_sched_spawn(scheduler, blocking_scaled_task, &probe, role, NULL, 0, &tasks[role]) == XRT_MANAGED_OK);
    for (uint32_t role = 0; role < BLOCKING_SCALED_EXECUTORS; ++role) {
        XrtTaskResult result = {0};
        CHECK(xrt_sched_await(scheduler, tasks[role], &result) == XRT_MANAGED_OK);
        CHECK(result.kind == XRT_TASK_VALUE && result.value == (int64_t)role + 1);
        CHECK(xrt_sched_release(scheduler, tasks[role]) == XRT_MANAGED_OK);
    }
    CHECK(probe.threads[0] == driver && !probe.waiting && probe.returned == BLOCKING_SCALED_WAITERS);
    CHECK(!xrt_sched_live(scheduler) && !xrt_sched_frames_held(scheduler) && sched_settles(scheduler));
    xr_cond_destroy(&probe.change);
    xr_mutex_destroy(&probe.lock);
}

static void blocking_without_work(void *unused) {
    (void)unused;
    XrtBlockingCall call = {0};
    XrtScheduler *scheduler = xrt_execution_tasks();
    CHECK(scheduler && !xrt_sched_threads(scheduler));
    xrt_blocking_enter(&call);
    xrt_blocking_leave(&call);
    CHECK(!call.core && !xrt_sched_threads(scheduler));
}
