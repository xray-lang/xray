/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * sched_record_cases.h - Wakeups across reuse of a task record, and threads
 * that cannot start or that end beside the main thread
 */
#ifndef XRAY_TESTS_SCHED_RECORD_CASES_H
#define XRAY_TESTS_SCHED_RECORD_CASES_H

/* The scheduler links this in place of the host's thread start. */
XR_FUNC bool xr_test_thread_create_ex(xr_thread_t *, xr_thread_fn, void *, size_t);
static atomic_bool deny_threads;
bool xr_thread_create_ex(xr_thread_t *thread, xr_thread_fn run, void *context, size_t stack) {
    return !atomic_load(&deny_threads) && xr_test_thread_create_ex(thread, run, context, stack);
}

static void run_ready_tasks(XrtScheduler *s) {
    OrdinaryAllocationProbe barrier = {0};
    XrtTaskHandle last = 0;
    CHECK(xrt_sched_spawn(s, ordinary_allocation_task, &barrier, 0, NULL, 0, &last) == XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(last, 1).value == 42 && barrier.ran);
    xrt_native_task_release(last, 1);
}

/* The event of a finished task delivers its wakeup late, once more, when the
 * record already serves another parked task. */
static void late_wakeup_of_reused_record(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK && s->core);
    OrdinaryAllocationProbe first = {0}, second = {0};
    XrtTaskHandle task = 0, reused = 0;
    XrtTaskResult result = {0};
    CHECK(xrt_sched_spawn(s, blocking_peer_park, &first, 0, NULL, 0, &task) == XRT_MANAGED_OK);
    run_ready_tasks(s);
    XrtTaskPark late = first.sleeper.park;
    CHECK(late.task == record_of(task) && xrt_sched_unpark(s, late) && !xrt_sched_unpark(s, late));
    CHECK(xrt_sched_await(s, task, &result) == XRT_MANAGED_OK && first.ran);
    xrt_native_task_release(task, 1);

    CHECK(xrt_sched_spawn(s, blocking_peer_park, &second, 0, NULL, 0, &reused) == XRT_MANAGED_OK);
    CHECK(record_of(reused) == late.task);
    run_ready_tasks(s);
    CHECK(xrt_park_phase(atomic_load(&record_of(reused)->park)) == XRT_PARK_PARKED);
    CHECK(!xrt_sched_unpark(s, late));
    CHECK(xrt_park_phase(atomic_load(&record_of(reused)->park)) == XRT_PARK_PARKED && !second.ran);
    CHECK(xrt_sched_unpark(s, second.sleeper.park));
    CHECK(xrt_sched_await(s, reused, &result) == XRT_MANAGED_OK && second.ran);
    xrt_native_task_release(reused, 1);
}

static XrtTaskResult thread_body(const int64_t *arguments, uint32_t count) {
    (void)arguments;
    return (XrtTaskResult){.value=count};
}

/* A thread started from a pinned thread is launched by the monitor, after
 * the spawn returned; the joiner is then the only one to tell. */
static XrtTaskResult thread_without_host_thread(const int64_t *arguments, uint32_t count) {
    (void)arguments; (void)count;
    atomic_store(&deny_threads, true);
    XrtTaskHandle inner = xrt_native_task_spawn_status(thread_body, NULL, 0,
        1u | XRT_TASK_SITE_PINNED | XRT_TASK_SITE_THREAD, NULL, 0);
    CHECK(inner);
    (void)xrt_native_thread_join(inner, 1);
    CHECK(false);
    return (XrtTaskResult){0};
}

static void join_thread_that_cannot_start(void *context) {
    (void)context;
    XrtTaskHandle outer = xrt_native_task_spawn_status(thread_without_host_thread, NULL, 0,
        1u | XRT_TASK_SITE_PINNED | XRT_TASK_SITE_THREAD, NULL, 0);
    CHECK(outer);
    (void)xrt_native_thread_join(outer, 1);
    CHECK(false);
}

typedef struct SharedResultCase {
    XrtManagedHeader *text;
    void **elements;
} SharedResultCase;
enum { SHARED_RESULT_ELEMENTS = 20000 };

static XrtTaskStep shared_result_task(void *context) {
    const SharedResultCase *test = context;
    XrtArrayInput input = {XRT_BACKING_ARRAY_STRING, test->elements, SHARED_RESULT_ELEMENTS};
    XrtTaskResult result = {.kind=XRT_TASK_ARRAY,.managed=xrt_native_array_create(&input, 1)};
    CHECK(result.managed);
    return (XrtTaskStep){.result=result};
}
static void shared_result_drop(void *context) { (void)context; }

/* The thread of a pinned task holds the last reference to the task as it
 * ends here. The result it then drops counts a String that the main thread
 * counts at the same time, also with one worker: a result is shared before
 * its task is done. */
static void pinned_result_beside_main(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK && s->core);
    SharedResultCase test = {.text=xrt_native_string_create("shared", 6, 1),
        .elements=malloc(SHARED_RESULT_ELEMENTS * sizeof(void *))};
    CHECK(test.text && test.elements);
    for (unsigned i = 0; i < SHARED_RESULT_ELEMENTS; ++i) test.elements[i] = test.text;
    for (unsigned round = 0; round < 60; ++round) {
        XrtTaskHandle task = 0;
        CHECK(xrt_sched_spawn_owned(xrt_execution_tasks(), shared_result_task, &test, shared_result_drop, 0,
            1u | XRT_TASK_SITE_PINNED, NULL, 0, NULL, &task) == XRT_MANAGED_OK);
        XrtBlockingCall call = {.policy=XRT_BLOCKING_EAGER,.operation="wait",.source_id=1};
        xrt_blocking_enter(&call);
        while (atomic_load_explicit(&record_of(task)->state, memory_order_acquire) != TASK_DONE) {}
        xrt_sched_lock(s);
        xrt_native_task_release(task, 1);
        xrt_sched_unlock(s);
        xrt_blocking_leave(&call);
        for (unsigned i = 0; i < SHARED_RESULT_ELEMENTS; ++i) {
            CHECK(xrt_managed_retain(test.text));
            xrt_managed_drop(test.text);
        }
        uint64_t start = xr_time_monotonic_ns();
        while (xr_signed_rc_read(&test.text->references) != -1) {
            CHECK(xr_time_monotonic_ns() - start < UINT64_C(60000000000));
            xrt_blocking_enter(&call);
            xr_thread_sleep_ms(1);
            xrt_blocking_leave(&call);
        }
    }
    free(test.elements);
    xrt_managed_drop(test.text);
}
#endif
