/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_channel_task.h"
#include "runtime/native/xnative_execution.h"
#include "os/os_time.h"
#include "xray_native_channel.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "channel timeout %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)
#define MS UINT64_C(1000000)

typedef struct Fixture {
    const XrtChannelTypes *types;
    XrtValuePlan *element;
    XrtChannelPair pair;
    XrtSingleScheduler *scheduler;
    uint64_t now, slept;
    unsigned reads, sleeps;
} Fixture;

static uint64_t simulated_now(void *context) {
    Fixture *f = context;
    ++f->reads;
    return f->now;
}
static void simulated_sleep(void *context, uint64_t ns) {
    Fixture *f = context;
    CHECK(ns);
    ++f->sleeps;
    f->now += ns;
    f->slept += ns;
}
static void pair_new(Fixture *f, int64_t capacity) {
    OK(xrt_channel_new(f->types, f->element, capacity, &f->pair));
}
static void pair_drop(Fixture *f) {
    xrt_managed_drop(f->pair.sender);
    xrt_managed_drop(f->pair.receiver);
    f->pair = (XrtChannelPair){0};
}
static void wait_ready(Fixture *f, XrtTaskId id) {
    XrtTaskResult value = {0};
    OK(xrt_single_await(f->scheduler, id, &value));
    CHECK(value.kind == XRT_TASK_VALUE);
}
static void expect_result(Fixture *f, XrtChannelTaskWait *wait, XrtChannelResult expected, int64_t value) {
    wait_ready(f, wait->ready);
    int64_t received = 0;
    bool ready = false;
    XrtChannelResult outcome;
    OK(xrt_channel_wait_take(wait->operation, f->element, &received, &ready, &outcome));
    CHECK(ready && outcome == expected && received == value);
    xrt_channel_task_wait_drop(wait);
}
static void recv_for(Fixture *f, int64_t ms, XrtChannelTaskWait *wait) {
    OK(xrt_channel_task_recv_timeout(f->scheduler, f->pair.receiver, f->element, ms, wait));
}
static void send_for(Fixture *f, int64_t ms, int64_t value, XrtChannelTaskWait *wait) {
    OK(xrt_channel_task_send_timeout(f->scheduler, f->pair.sender, f->element, &value, ms, wait));
}
static void expect_try_send(Fixture *f, int64_t value, XrtChannelResult expected) {
    XrtChannelResult result;
    OK(xrt_channel_try_send(f->pair.sender, f->element, &value, &result));
    CHECK(result == expected);
}
static void expect_try_recv(Fixture *f, int64_t expected, XrtChannelResult expected_result) {
    XrtChannelResult result;
    int64_t value = 0;
    OK(xrt_channel_try_recv(f->pair.receiver, f->element, &value, &result));
    CHECK(result == expected_result && value == expected);
}
static void test_operations(Fixture *f) {
    XrtChannelTaskWait w = {0};
    int64_t message = 12;
    pair_new(f, 1);
    CHECK(xrt_channel_task_send_timeout(f->scheduler, f->pair.sender, f->element, &message, -1, &w)
        == XRT_MANAGED_BOUNDS);
    CHECK(xrt_channel_task_recv_timeout(f->scheduler, f->pair.receiver, f->element, 86400001, &w)
        == XRT_MANAGED_BOUNDS);
    recv_for(f, 0, &w); expect_result(f, &w, XRT_CHANNEL_TIMED_OUT, 0);
    send_for(f, 0, 12, &w); expect_result(f, &w, XRT_CHANNEL_SENT, 0);
    send_for(f, 0, 13, &w); expect_result(f, &w, XRT_CHANNEL_TIMED_OUT, 0);
    recv_for(f, 0, &w); expect_result(f, &w, XRT_CHANNEL_VALUE, 12);
    CHECK(!f->reads && !f->sleeps);

    uint64_t start = f->now;
    recv_for(f, 4, &w); expect_result(f, &w, XRT_CHANNEL_TIMED_OUT, 0);
    CHECK(f->sleeps == 1 && f->now - start == 4 * MS);
    recv_for(f, 100, &w); expect_try_send(f, 19, XRT_CHANNEL_SENT);
    CHECK(!xrt_single_timer_pending(f->scheduler)); expect_result(f, &w, XRT_CHANNEL_VALUE, 19);
    expect_try_send(f, 20, XRT_CHANNEL_SENT); send_for(f, 3, 21, &w);
    expect_result(f, &w, XRT_CHANNEL_TIMED_OUT, 0); expect_try_recv(f, 20, XRT_CHANNEL_VALUE);
    expect_try_recv(f, 0, XRT_CHANNEL_EMPTY);

    recv_for(f, 50, &w);
    CHECK(xrt_channel_wait_cancel(w.operation) && !xrt_single_timer_pending(f->scheduler));
    expect_result(f, &w, XRT_CHANNEL_CANCELLED, 0);
    recv_for(f, 50, &w); xrt_channel_task_wait_drop(&w);
    CHECK(!xrt_single_timer_pending(f->scheduler));
    recv_for(f, 50, &w); OK(xrt_channel_close(f->pair.sender));
    CHECK(!xrt_single_timer_pending(f->scheduler)); expect_result(f, &w, XRT_CHANNEL_CLOSED, 0);
    send_for(f, 50, 42, &w); expect_result(f, &w, XRT_CHANNEL_CLOSED, 0);
    pair_drop(f);
}

typedef struct Selection {
    XrtChannelSelection *select;
    XrtChannelDeadline *deadline;
    XrtChannelTaskWatch watch;
} Selection;
static void select_new(Fixture *f, int64_t ms, Selection *s) {
    XrtChannelArm arm = {XRT_CHANNEL_ARM_RECEIVE, f->pair.receiver, f->element, NULL};
    OK(xrt_channel_deadline_new(f->scheduler, ms, &s->deadline));
    OK(xrt_channel_select_new(f->scheduler->billing, &arm, 1, XRT_CHANNEL_AFTER, &s->select));
}
static void expect_choice(Selection *s, uint64_t entropy, XrtChannelChoice expected) {
    XrtChannelWinner winner;
    OK(xrt_channel_select_poll_until(s->select, s->deadline, entropy, &winner));
    CHECK(winner.choice == expected);
    if (expected == XRT_CHANNEL_SELECTED) CHECK(winner.arm == 0 && winner.result == XRT_CHANNEL_VALUE);
}
static void watch(Fixture *f, Selection *s) {
    OK(xrt_channel_task_watch_until(f->scheduler, s->select, s->deadline, &s->watch));
}
static void release_selection(Selection *s) {
    xrt_channel_task_watch_drop(&s->watch);
    xrt_channel_select_drop(s->select);
    xrt_channel_deadline_drop(s->deadline);
    *s = (Selection){0};
}
static void test_select(Fixture *f) {
    Selection s = {0};
    pair_new(f, 1);
    uint64_t start = f->now;
    select_new(f, 10, &s); expect_choice(&s, 0, XRT_CHANNEL_PENDING); watch(f, &s);
    f->now += 7 * MS; expect_try_send(f, 42, XRT_CHANNEL_SENT); wait_ready(f, s.watch.ready);
    expect_try_recv(f, 42, XRT_CHANNEL_VALUE); /* another receiver wins before the continuation runs */
    xrt_channel_task_watch_drop(&s.watch); expect_choice(&s, 0, XRT_CHANNEL_PENDING); watch(f, &s);
    unsigned sleeps = f->sleeps;
    wait_ready(f, s.watch.ready); expect_choice(&s, 0, XRT_CHANNEL_TIMEOUT);
    CHECK(f->sleeps == sleeps + 1 && f->now == start + 10 * MS);
    release_selection(&s);

    expect_try_send(f, 9, XRT_CHANNEL_SENT);
    select_new(f, 0, &s); expect_choice(&s, 1, XRT_CHANNEL_TIMEOUT); release_selection(&s);
    select_new(f, 0, &s); expect_choice(&s, 0, XRT_CHANNEL_SELECTED);
    int64_t value = 0;
    OK(xrt_channel_select_take(s.select, f->element, &value)); CHECK(value == 9);
    release_selection(&s); pair_drop(f);

    pair_new(f, 0);
    select_new(f, 1, &s); expect_choice(&s, 0, XRT_CHANNEL_PENDING); watch(f, &s);
    expect_try_send(f, 51, XRT_CHANNEL_SENT); f->now += 2 * MS;
    expect_choice(&s, 1, XRT_CHANNEL_SELECTED); value = 0;
    OK(xrt_channel_select_take(s.select, f->element, &value)); CHECK(value == 51);
    release_selection(&s);
    select_new(f, 2, &s); expect_choice(&s, 0, XRT_CHANNEL_PENDING); watch(f, &s);
    wait_ready(f, s.watch.ready); expect_try_send(f, 52, XRT_CHANNEL_FULL);
    expect_choice(&s, 0, XRT_CHANNEL_TIMEOUT); release_selection(&s);
    /* A deadline crossing between poll and registration cannot miss its wake or offer a rendezvous. */
    select_new(f, 1, &s); expect_choice(&s, 0, XRT_CHANNEL_PENDING); f->now += 2 * MS;
    watch(f, &s); expect_try_send(f, 53, XRT_CHANNEL_FULL); wait_ready(f, s.watch.ready);
    expect_choice(&s, 0, XRT_CHANNEL_TIMEOUT); release_selection(&s); pair_drop(f);
}

static void facade_channel_timeout(Fixture *f) {
    pair_new(f, 0);
    unsigned reads = f->reads;
    XrtChannelI64Wait token = {0};
    xrt_billing_owner_fail_after(f->scheduler->billing, 0);
    CHECK(xrt_native_channel_i64_send_timeout_begin(f->pair.sender, 41, 0, &token, 1).tag == 2);
    CHECK(xrt_native_channel_i64_recv_timeout_begin(f->pair.receiver, 0, &token, 1).tag == 2);
    xrt_billing_owner_fail_after(f->scheduler->billing, SIZE_MAX);
    CHECK(!token.ready && !token.operation && reads == f->reads);

    (void)xrt_native_channel_i64_recv_timeout_begin(f->pair.receiver, 86400000, &token, 1);
    CHECK(token.ready && token.operation);
    expect_try_send(f, -INT64_C(9000000000), XRT_CHANNEL_SENT);
    wait_ready(f, token.ready);
    XrtChannelI64Result result = xrt_native_channel_i64_timed_finish(&token, 1);
    CHECK(!result.tag && result.value == -INT64_C(9000000000));
    CHECK(!token.ready && !token.operation && !xrt_single_timer_pending(f->scheduler));

    (void)xrt_native_channel_i64_send_timeout_begin(f->pair.sender, 42, 100, &token, 1);
    CHECK(token.ready && token.operation);
    OK(xrt_channel_close(f->pair.receiver));
    wait_ready(f, token.ready);
    result = xrt_native_channel_i64_timed_finish(&token, 1);
    CHECK(result.tag == 3 && !token.ready && !xrt_single_timer_pending(f->scheduler));
    pair_drop(f);
}

static void facade_wakeup_retry(Fixture *f) {
    pair_new(f, 1);
    uint64_t start = f->now;
    XrtChannelI64Select token = {0};
    XrtChannelI64SelectArm arm = {.kind=XRT_SELECT_I64_RECEIVE, .endpoint=f->pair.receiver};
    (void)xrt_native_channel_i64_select_begin(&arm, 1, XRT_SELECT_I64_AFTER, 10, &token, 1);
    CHECK(token.ready);
    f->now += 7 * MS;
    expect_try_send(f, 42, XRT_CHANNEL_SENT);
    wait_ready(f, token.ready);
    expect_try_recv(f, 42, XRT_CHANNEL_VALUE);
    (void)xrt_native_channel_i64_select_resume(&token, 1);
    CHECK(token.ready);
    wait_ready(f, token.ready);
    XrtChannelI64SelectResult outcome = xrt_native_channel_i64_select_resume(&token, 1);
    CHECK(!token.selection && !token.ready && !outcome.received && outcome.arm == 1);
    CHECK(f->now == start + 10 * MS);
    pair_drop(f);
}
static void test_clock_failure(Fixture *f) {
    pair_new(f, 1);
    XrtChannelTaskWait w = {0};
    Selection s = {0};
    uint64_t good = f->now;
    f->now = 0;
    send_for(f, 9, 19, &w); expect_result(f, &w, XRT_CHANNEL_BAD_CLOCK, 0);
    expect_try_recv(f, 0, XRT_CHANNEL_EMPTY); expect_try_send(f, 11, XRT_CHANNEL_SENT);
    recv_for(f, 9, &w); expect_result(f, &w, XRT_CHANNEL_BAD_CLOCK, 0);
    select_new(f, 9, &s); expect_choice(&s, 0, XRT_CHANNEL_CLOCK_FAILED);
    release_selection(&s); expect_try_recv(f, 11, XRT_CHANNEL_VALUE);
    f->now = good;
    recv_for(f, 9, &w);
    select_new(f, 9, &s); expect_choice(&s, 0, XRT_CHANNEL_PENDING); watch(f, &s);
    f->now -= MS; expect_result(f, &w, XRT_CHANNEL_BAD_CLOCK, 0);
    wait_ready(f, s.watch.ready); expect_choice(&s, 0, XRT_CHANNEL_CLOCK_FAILED);
    release_selection(&s); pair_drop(f);
}
static void check_stats(XrtBillingOwner *billing, XrtBillingStats before) {
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
}
static void test_rollback_and_shutdown(Fixture *f) {
    pair_new(f, 0);
    /* Both billing domains may reject construction: promise and deadline belong
     * to the scheduler, waiter and message storage belong to the endpoint. */
    XrtBillingOwner *owners[] = {f->scheduler->billing, f->types->billing};
    f->now += 100 * MS;
    for (unsigned i = 0; i < 2; ++i) {
        bool succeeded = false;
        XrtBillingStats before = xrt_billing_owner_stats(owners[i]);
        for (size_t n = 0; n < 12; ++n) {
            XrtChannelTaskWait wait = {0};
            xrt_billing_owner_fail_after(owners[i], n);
            XrtManagedStatus status = xrt_channel_task_recv_timeout(f->scheduler, f->pair.receiver,
                f->element, 50, &wait);
            xrt_billing_owner_fail_after(owners[i], SIZE_MAX);
            if (status == XRT_MANAGED_OK) {
                CHECK(n != 0); xrt_channel_task_wait_drop(&wait); succeeded = true;
            } else CHECK(status == XRT_MANAGED_OOM && !wait.operation && !wait.ready);
            check_stats(owners[i], before);
            CHECK(!xrt_single_timer_pending(f->scheduler));
            expect_try_send(f, 77, XRT_CHANNEL_FULL);
            if (succeeded) break;
        }
        CHECK(succeeded);
    }
    Selection selection = {0};
    XrtChannelTaskWait wait = {0};
    recv_for(f, 99, &wait);
    select_new(f, 100, &selection);
    expect_choice(&selection, 0, XRT_CHANNEL_PENDING); watch(f, &selection);
    xrt_single_timer_dispose(f->scheduler);
    expect_result(f, &wait, XRT_CHANNEL_CANCELLED, 0);
    wait_ready(f, selection.watch.ready); expect_choice(&selection, 0, XRT_CHANNEL_STOPPED);
    release_selection(&selection); pair_drop(f);
}
static void virtual_cases(void *context) {
    Fixture *f = context;
    f->scheduler = xrt_execution_tasks(); f->now = 10 * MS;
    OK(xrt_single_timer_clock(f->scheduler, (XrtTimerClock){simulated_now, simulated_sleep, f}));
    test_operations(f); facade_channel_timeout(f); test_select(f); facade_wakeup_retry(f); test_clock_failure(f); test_rollback_and_shutdown(f);
}
typedef struct TimedFrame {
    Fixture *fixture;
    XrtChannelTaskWait wait;
} TimedFrame;
static void timed_frame_drop(void *owned) {
    TimedFrame *frame = owned;
    xrt_channel_task_wait_drop(&frame->wait);
    xrt_native_task_frame_free(frame);
}
static XrtTaskStep timed_resume(void *owned, XrtTaskResult dependency) {
    TimedFrame *frame = owned;
    bool ready = false;
    int64_t value = 0;
    XrtChannelResult result;
    CHECK(dependency.kind == XRT_TASK_VALUE);
    OK(xrt_channel_wait_take(frame->wait.operation, frame->fixture->element, &value, &ready, &result));
    CHECK(ready && result == XRT_CHANNEL_TIMED_OUT && !value);
    return (XrtTaskStep){.result={.value=27}};
}
static XrtTaskStep timed_worker(void *context, uint32_t id, const int64_t *args, uint32_t count) {
    (void)args;
    CHECK(id == 1 && !count);
    TimedFrame *frame = xrt_native_task_frame_allocate(sizeof(*frame), 1);
    CHECK(frame);
    frame->fixture = context;
    recv_for(frame->fixture, 3, &frame->wait);
    return (XrtTaskStep){.wait_for=frame->wait.ready, .frame=frame, .resume=timed_resume,
        .drop_frame=timed_frame_drop};
}
static void real_wait(void *context) {
    Fixture *f = context;
    f->scheduler = xrt_execution_tasks(); pair_new(f, 0);
    uint64_t start = xr_time_monotonic_ns();
    XrtTaskId task = 0;
    OK(xrt_single_spawn(f->scheduler, timed_worker, f, 1, NULL, 0, &task));
    XrtTaskResult value = {0};
    OK(xrt_single_await(f->scheduler, task, &value));
    CHECK(value.kind == XRT_TASK_VALUE && value.value == 27 && f->scheduler->suspensions == 1);
    CHECK(xr_time_monotonic_ns() >= start + 3 * MS);
    OK(xrt_single_release(f->scheduler, task));
    pair_drop(f);
}
void channel_timeout_cases(const XrtChannelTypes *types, XrtValuePlan *element) {
    Fixture fixture = {.types=types, .element=element};
    XrtSourceLocation location = {.path="timer.xr", .path_length=8, .line=1, .column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&location, 1, &locations) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, virtual_cases, &fixture) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, real_wait, &fixture) == XRT_EXECUTION_COMPLETED);
    xrt_locations_release(locations);
}
