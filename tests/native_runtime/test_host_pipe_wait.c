/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License.
 *
 * test_host_pipe_wait.c - Root and shutdown ownership of external pipe work
 */
#include "base/xmalloc.h"
#include "os/os_pipe_owned.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include "../vm/vm_death.h"
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "pipe wait %d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef struct PipeWaitProbe {
    XrOsPipeOwner pipe;
    XrOsPipeOperation operation;
    XrtExternalWait wait;
    XrtTaskHandle started;
    XrtTaskResult cancellation;
    atomic_uint notifications;
    unsigned live, retired;
    bool fail, end_of_file, cancel_started;
} PipeWaitProbe;

static XrOsIoStatus allocate(void *context, size_t length, void **out) {
    PipeWaitProbe *probe = context;
    *out = xr_malloc(length);
    if (!*out) return XR_OS_IO_OUT_OF_MEMORY;
    ++probe->live;
    return XR_OS_IO_OK;
}

static void deallocate(void *context, void *memory) {
    PipeWaitProbe *probe = context;
    CHECK(probe->live);
    --probe->live;
    xr_free(memory);
}

static bool revoke(void *context) {
    PipeWaitProbe *probe = context;
    /* The operation remains registered. This wake lets the original task
     * request cancellation and observe its outcome outside the scheduler
     * lock, including a synchronous Windows syscall that just started. */
    xrt_sched_unpark(probe->wait.scheduler, probe->wait.park);
    return false;
}

static void notify(void *context) {
    PipeWaitProbe *probe = context;
    atomic_fetch_add_explicit(&probe->notifications, 1, memory_order_relaxed);
    xrt_sched_external_complete(&probe->wait);
}

static void close_operation(XrOsPipeOperation *operation) {
    for (unsigned retry = 0; retry < 5000; ++retry) {
        bool closed = false;
        CHECK(xr_os_io_pipe_operation_close(operation, &closed) == XR_OS_IO_OK);
        if (closed) return;
        xr_time_sleep_ns(UINT64_C(1000000));
    }
    CHECK(false);
}

static void retire(void *context) {
    PipeWaitProbe *probe = context;
    close_operation(&probe->operation);
    bool closed = false;
    CHECK(xr_os_io_pipe_dispose(&probe->pipe, &closed) == XR_OS_IO_OK && closed && !probe->live);
    ++probe->retired;
}

static void *supply(void *context) {
    PipeWaitProbe *probe = context;
    const uint8_t bytes[] = {0, 128, 255};
    const XrOsPipeRequest request = {.end=XR_OS_PIPE_WRITE, .bytes=bytes, .length=sizeof(bytes)};
    XrOsPipeOperation operation = {0};
    xr_time_sleep_ns(UINT64_C(50000000));
    /* The root only awaits the read until this supplier has joined. */
    CHECK(xr_os_io_pipe_begin(&probe->pipe, &request, NULL, &operation) == XR_OS_IO_OK);
    XrOsPipeProgress progress = {0};
    for (unsigned retry = 0; retry < 5000 && !progress.terminal; ++retry) {
        CHECK(xr_os_io_pipe_poll(&operation, &progress) == XR_OS_IO_OK);
        if (!progress.terminal) xr_time_sleep_ns(UINT64_C(1000000));
    }
    CHECK(progress.terminal && progress.status == XR_OS_IO_OK && progress.count == sizeof(bytes));
    close_operation(&operation);
    return NULL;
}

static void start_read(PipeWaitProbe *probe, XrtScheduler *scheduler) {
    const XrOsIoPolicy policy = {probe, allocate, deallocate};
    bool opened = false;
    CHECK(xr_os_io_pipe_open(&policy, NULL, &probe->pipe, &opened) == XR_OS_IO_OK && opened);
    CHECK(xrt_sched_external_arm(scheduler, revoke, retire, probe, &probe->wait) == XRT_MANAGED_OK);
    CHECK(xrt_sched_has_runnable(scheduler));
    const XrOsPipeRequest read = {.end=XR_OS_PIPE_READ, .length=8, .completion={probe, notify}};
    CHECK(xr_os_io_pipe_begin(&probe->pipe, &read, NULL, &probe->operation) == XR_OS_IO_OK);
}

static void exercise(void *context) {
    PipeWaitProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    start_read(probe, scheduler);
    if (probe->fail) {
        if (vm_death_name) xrt_fatal_typed(xrt_exec_current(), 420, 1);
        CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
        return;
    }

    bool closed = false;
    CHECK(xr_os_io_pipe_close_end(&probe->pipe, XR_OS_PIPE_READ, &closed) == XR_OS_IO_OK && !closed);
    xr_thread_t supplier = {0};
    if (probe->end_of_file) {
        CHECK(xr_os_io_pipe_close_end(&probe->pipe, XR_OS_PIPE_WRITE, &closed) == XR_OS_IO_OK && closed);
    } else {
        CHECK(xr_thread_create(&supplier, supply, probe));
    }
    XrtTaskResult unused = {0};
    CHECK(xrt_sched_await(scheduler, XRT_TASK_PARKED, &unused) == XRT_MANAGED_OK);
    if (!probe->end_of_file) CHECK(xr_thread_join(supplier, NULL) == 0);
    XrOsPipeProgress progress = {0};
    CHECK(xr_os_io_pipe_poll(&probe->operation, &progress) == XR_OS_IO_OK && progress.terminal);
    CHECK(progress.status == XR_OS_IO_OK);
    if (probe->end_of_file) {
        CHECK(!progress.count);
    } else {
        CHECK(progress.count == 3 && progress.bytes[0] == 0 && progress.bytes[1] == 128 && progress.bytes[2] == 255);
    }
    retire(probe);
    xrt_sched_external_release(&probe->wait);
    CHECK(!xrt_sched_has_runnable(scheduler));
}

static void drop_borrowed_frame(void *context) {
    (void)context;
}

static XrtTaskStep cancelled_read(void *context, XrtTaskResult wake) {
    PipeWaitProbe *probe = context;
    if (wake.kind == XRT_TASK_CANCELLED) probe->cancellation = wake;
    XrOsPipeProgress progress = {0};
    CHECK(xr_os_io_pipe_poll(&probe->operation, &progress) == XR_OS_IO_OK);
    if (!probe->cancel_started) {
        /* The writer is still open and has supplied no bytes. */
        CHECK(!progress.terminal);
        CHECK(xr_os_io_pipe_cancel(&probe->operation) == XR_OS_IO_OK);
        probe->cancel_started = true;
    }
    if (!progress.terminal || !xrt_sched_external_delivered(&probe->wait))
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD, .resume=cancelled_read, .frame=probe,
            .drop_frame=drop_borrowed_frame};
    CHECK(progress.terminal && progress.status == XR_OS_IO_CANCELLED && !progress.count);
    retire(probe);
    xrt_sched_external_release(&probe->wait);
    if (probe->cancellation.kind == XRT_TASK_CANCELLED) return (XrtTaskStep){.result=probe->cancellation};
    CHECK(xrt_native_task_checkpoint_status(1) == XRT_STATUS_CANCEL);
    return (XrtTaskStep){.failed=true};
}

static XrtTaskStep worker(void *context, uint32_t id, const int64_t *args, uint32_t count) {
    (void)id;
    (void)args;
    CHECK(!count);
    PipeWaitProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    start_read(probe, scheduler);
    CHECK(xrt_sched_resolve(scheduler, probe->started, (XrtTaskResult){0}) == XRT_MANAGED_OK);
    return (XrtTaskStep){.wait_for=XRT_TASK_PARKED, .resume=cancelled_read, .frame=probe,
        .drop_frame=drop_borrowed_frame};
}

static void cancel(void *context) {
    PipeWaitProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtTaskHandle task = 0;
    CHECK(xrt_sched_promise(scheduler, &probe->started) == XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn(scheduler, worker, probe, 0, NULL, 0, &task) == XRT_MANAGED_OK);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(scheduler, probe->started, &result) == XRT_MANAGED_OK);
    CHECK(xrt_sched_release(scheduler, probe->started) == XRT_MANAGED_OK);
    CHECK(xrt_sched_cancel(scheduler, task, 1) == XRT_MANAGED_OK);
    bool ready = true;
    CHECK(xrt_sched_poll(scheduler, task, &ready, &result) == XRT_MANAGED_OK &&
        !ready && !probe->cancel_started && !probe->retired);

    CHECK(xrt_sched_await(scheduler, task, &result) == XRT_MANAGED_OK && result.kind == XRT_TASK_CANCELLED);
    CHECK(xrt_sched_release(scheduler, task) == XRT_MANAGED_OK &&
        probe->cancel_started && probe->retired == 1 && result.source_id == 1);
}

static void withdraw(void *context) {
    PipeWaitProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    CHECK(xrt_sched_external_arm(scheduler, revoke, retire, probe, &probe->wait) == XRT_MANAGED_OK);
    CHECK(xrt_sched_has_runnable(scheduler));
    xrt_sched_external_release(&probe->wait);
    CHECK(!xrt_sched_has_runnable(scheduler));
}

/* A producer whose event wakes nobody and arrives after the entry thread
 * went to sleep until the execution is still. */
typedef enum AbandonedCase {
    /* The receiver left, and the program ends. */
    ABANDONED_AT_END,
    /* The receiver left, and the root waits for something else. */
    ABANDONED_IN_AWAIT,
    /* Another wakeup resumed the receiver, which waits for something else. */
    ABANDONED_WOKEN,
    ABANDONED_CASES
} AbandonedCase;

typedef struct AbandonedWait {
    XrtExternalWait wait;
    xr_thread_t producer;
    atomic_bool noticed;
    AbandonedCase kind;
    XrtTaskHandle never;
} AbandonedWait;

static bool revoke_abandoned(void *context) {
    (void)context;
    return false;
}

static void retire_abandoned(void *context) {
    AbandonedWait *probe = context;
    atomic_store_explicit(&probe->noticed, true, memory_order_release);
    CHECK(xr_thread_join(probe->producer, NULL) == 0);
}

static void *deliver_late(void *context) {
    AbandonedWait *probe = context;
    /* The entry thread has nothing left to do but sleep. */
    xr_time_sleep_ns(UINT64_C(50000000));
    xrt_sched_external_complete(&probe->wait);
    for (unsigned retry = 0; retry < 5000 && !atomic_load_explicit(&probe->noticed, memory_order_acquire); ++retry)
        xr_time_sleep_ns(UINT64_C(1000000));
    /* Nothing else can wake the entry now, so report the hang from here. */
    CHECK(atomic_load_explicit(&probe->noticed, memory_order_acquire));
    return NULL;
}

static XrtTaskPark arm_abandoned(AbandonedWait *probe) {
    CHECK(xrt_sched_external_arm(xrt_execution_tasks(), revoke_abandoned, retire_abandoned, probe, &probe->wait) ==
        XRT_MANAGED_OK);
    const XrtTaskPark park = probe->wait.park;
    CHECK(xr_thread_create(&probe->producer, deliver_late, probe));
    return park;
}

static XrtTaskStep finish_woken(void *context, XrtTaskResult wake) {
    (void)context;
    return (XrtTaskStep){.result=wake};
}

static XrtTaskStep await_never(void *context, XrtTaskResult wake) {
    (void)wake;
    AbandonedWait *probe = context;
    return (XrtTaskStep){.wait_for=probe->never, .resume=finish_woken, .frame=probe, .drop_frame=drop_borrowed_frame};
}

static XrtTaskStep start_woken(void *context, uint32_t id, const int64_t *args, uint32_t count) {
    (void)id;
    (void)args;
    CHECK(!count);
    AbandonedWait *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    const XrtTaskPark park = arm_abandoned(probe);
    CHECK(xrt_sched_unpark(scheduler, park) && !xrt_sched_unpark(scheduler, park));
    return (XrtTaskStep){.wait_for=XRT_TASK_PARKED, .resume=await_never, .frame=probe, .drop_frame=drop_borrowed_frame};
}

static void abandon(void *context) {
    AbandonedWait *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    CHECK(xrt_sched_promise(scheduler, &probe->never) == XRT_MANAGED_OK);
    XrtTaskHandle task = NULL;
    if (probe->kind == ABANDONED_WOKEN) {
        CHECK(xrt_sched_spawn(scheduler, start_woken, probe, 0, NULL, 0, &task) == XRT_MANAGED_OK);
    } else {
        (void)arm_abandoned(probe);
        xrt_sched_external_forget_receiver(&probe->wait);
    }
    /* Nobody has resolved the promise. The await can say so only once the
     * producer's event is in. */
    XrtTaskResult result = {0};
    if (probe->kind != ABANDONED_AT_END)
        CHECK(xrt_sched_await(scheduler, task ? task : probe->never, &result) == XRT_MANAGED_DEADLOCK);
    CHECK(xrt_sched_resolve(scheduler, probe->never, (XrtTaskResult){0}) == XRT_MANAGED_OK);
    if (task) {
        CHECK(xrt_sched_await(scheduler, task, &result) == XRT_MANAGED_OK && result.kind == XRT_TASK_VALUE);
        CHECK(xrt_sched_release(scheduler, task) == XRT_MANAGED_OK);
    }
    CHECK(xrt_sched_release(scheduler, probe->never) == XRT_MANAGED_OK);
}

static void check_abandoned(XrtLocationOwner *locations, AbandonedCase kind) {
    AbandonedWait probe = {.kind=kind};
    atomic_init(&probe.noticed, false);
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, abandon, &probe) == XRT_EXECUTION_COMPLETED);
    CHECK(atomic_load_explicit(&probe.noticed, memory_order_relaxed) && !probe.wait.scheduler);
}

int main(int argc, char **argv) {
    bool child = vm_death_child(argc, argv);
    XrtLocationOwner *locations = NULL;
    XrtSourceLocation source = {.path="pipe.xr", .path_length=7, .line=1, .column=1};
    CHECK(xrt_locations_create(&source, 1, &locations) == XRT_LOCATION_OK);
    PipeWaitProbe success = {0}, eof = {.end_of_file=true}, failed = {.fail=true}, unopened = {0}, stopped = {0};
    XrtExecutionFailure failure = {0};
    VM_FATAL(xrt_run_embedded(locations, &failure, exercise, &failed), VM_DIV_ZERO);
    if (child) return 2;
    CHECK(xrt_run_embedded(locations, &failure, exercise, &success) == XRT_EXECUTION_COMPLETED);
    CHECK(success.retired == 1 && atomic_load(&success.notifications) == 1);
    CHECK(xrt_run_embedded(locations, &failure, exercise, &eof) == XRT_EXECUTION_COMPLETED);
    CHECK(eof.retired == 1 && atomic_load(&eof.notifications) == 1);
    CHECK(xrt_run_embedded(locations, &failure, exercise, &failed) == XRT_EXECUTION_FAILURE);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id == 1);
    CHECK(failed.retired == 1 && atomic_load(&failed.notifications) == 1 && !failed.wait.scheduler);
    xrt_execution_failure_drop(&failure);
    CHECK(xrt_run_embedded(locations, &failure, withdraw, &unopened) == XRT_EXECUTION_COMPLETED);
    CHECK(!unopened.retired && !atomic_load(&unopened.notifications));
    CHECK(xrt_run_embedded(locations, &failure, cancel, &stopped) == XRT_EXECUTION_COMPLETED);
    CHECK(stopped.retired == 1 && atomic_load(&stopped.notifications) == 1 && !stopped.wait.scheduler);
    for (unsigned kind = 0; kind < ABANDONED_CASES; ++kind) check_abandoned(locations, (AbandonedCase)kind);
    xrt_locations_release(locations);
    return 0;
}
