/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_channel.h"
#include "runtime/native/xnative_task.h"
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
    XrtScheduler *scheduler;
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
    OK(xrt_channel_new(f->types, f->element, capacity, 0, &f->pair));
}
static void pair_drop(Fixture *f) {
    xrt_managed_drop(f->pair.sender);
    xrt_managed_drop(f->pair.receiver);
    f->pair = (XrtChannelPair){0};
}
static void wait_ready(Fixture *f, XrtTaskHandle id) {
    XrtTaskResult value = {0};
    OK(xrt_sched_await(f->scheduler, id, &value));
    CHECK(value.kind == XRT_TASK_VALUE);
}
/* The root's timed operations, through the entry points generated code
 * calls. One that parks completes through the root's held waiter; its raw
 * outcome is read there, so cancellation and clock failure show as
 * outcomes rather than as failures. */
static XrtChannelI64Result timed(Fixture *f, bool sending, int64_t value, int64_t ms, XrtChannelI64Wait *token) {
    CHECK(!token->operation && !token->ready);
    return sending ? xrt_native_channel_i64_send_timeout_begin_status(f->pair.sender, value, ms, token, 1) :
        xrt_native_channel_i64_recv_timeout_begin_status(f->pair.receiver, ms, token, 1);
}
static void parked(Fixture *f, bool sending, int64_t value, int64_t ms, XrtChannelI64Wait *token) {
    XrtChannelI64Result result = timed(f, sending, value, ms, token);
    CHECK(!result.tag && token->ready == XRT_TASK_PARKED && token->operation);
}
static void expect_outcome(Fixture *f, XrtChannelI64Wait *token, XrtChannelResult expected, int64_t value) {
    wait_ready(f, token->ready);
    int64_t received = 0;
    bool sending = false;
    XrtChannelResult outcome;
    CHECK(xrt_channel_held_take(token->operation, &received, &sending, &outcome));
    *token = (XrtChannelI64Wait){0};
    CHECK(outcome == expected && received == value);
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
    XrtChannelI64Wait w = {0};
    pair_new(f, 1);
    /* What completes or times out at once reads no clock and parks nothing. */
    XrtChannelI64Result result = timed(f, false, 0, 0, &w);
    CHECK(result.tag == 2 && !w.ready);
    result = timed(f, true, 12, 0, &w);
    CHECK(!result.tag && !w.ready);
    result = timed(f, true, 13, 0, &w);
    CHECK(result.tag == 2 && !w.ready);
    result = timed(f, false, 0, 0, &w);
    CHECK(!result.tag && result.value == 12 && !w.ready);
    CHECK(!f->reads && !f->sleeps);

    uint64_t start = f->now;
    parked(f, false, 0, 4, &w); expect_outcome(f, &w, XRT_CHANNEL_TIMED_OUT, 0);
    CHECK(f->sleeps == 1 && f->now - start == 4 * MS && !xrt_sched_timer_pending(f->scheduler));
    /* A completion leaves the deadline to the owner, which stops it as it
     * takes the outcome. */
    parked(f, false, 0, 100, &w); expect_try_send(f, 19, XRT_CHANNEL_SENT);
    expect_outcome(f, &w, XRT_CHANNEL_VALUE, 19); CHECK(!xrt_sched_timer_pending(f->scheduler));
    expect_try_send(f, 20, XRT_CHANNEL_SENT); parked(f, true, 21, 3, &w);
    expect_outcome(f, &w, XRT_CHANNEL_TIMED_OUT, 0); expect_try_recv(f, 20, XRT_CHANNEL_VALUE);
    expect_try_recv(f, 0, XRT_CHANNEL_EMPTY);

    parked(f, false, 0, 50, &w);
    CHECK(xrt_channel_wait_cancel(w.operation));
    expect_outcome(f, &w, XRT_CHANNEL_CANCELLED, 0); CHECK(!xrt_sched_timer_pending(f->scheduler));
    parked(f, false, 0, 50, &w); xrt_native_channel_i64_wait_drop(&w);
    CHECK(!w.operation && !xrt_sched_timer_pending(f->scheduler));
    parked(f, false, 0, 50, &w); OK(xrt_channel_close(f->pair.sender));
    expect_outcome(f, &w, XRT_CHANNEL_CLOSED, 0); CHECK(!xrt_sched_timer_pending(f->scheduler));
    pair_drop(f);
}

typedef struct Selection {
    XrtChannelSelection *select;
    XrtChannelDeadline *deadline;
    XrtChannelSelectWatch *watch;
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
/* The root parks on its own wakeup; it has one wait at a time. */
static void watch(Fixture *f, Selection *s) {
    OK(xrt_channel_select_park(f->scheduler, s->select, s->deadline, &s->watch));
}
static void unwatch(Selection *s) {
    xrt_channel_select_watch_drop(s->watch);
    s->watch = NULL;
}
static void release_selection(Selection *s) {
    xrt_channel_select_watch_drop(s->watch);
    xrt_channel_select_drop(s->select);
    xrt_channel_deadline_drop(s->deadline);
    *s = (Selection){0};
}
static void test_select(Fixture *f) {
    Selection s = {0};
    pair_new(f, 1);
    uint64_t start = f->now;
    select_new(f, 10, &s); expect_choice(&s, 0, XRT_CHANNEL_PENDING); watch(f, &s);
    f->now += 7 * MS; expect_try_send(f, 42, XRT_CHANNEL_SENT); wait_ready(f, XRT_TASK_PARKED);
    expect_try_recv(f, 42, XRT_CHANNEL_VALUE); /* another receiver wins before the continuation runs */
    unwatch(&s); expect_choice(&s, 0, XRT_CHANNEL_PENDING); watch(f, &s);
    unsigned sleeps = f->sleeps;
    wait_ready(f, XRT_TASK_PARKED); unwatch(&s); expect_choice(&s, 0, XRT_CHANNEL_TIMEOUT);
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
    wait_ready(f, XRT_TASK_PARKED); unwatch(&s);
    expect_choice(&s, 1, XRT_CHANNEL_SELECTED); value = 0;
    OK(xrt_channel_select_take(s.select, f->element, &value)); CHECK(value == 51);
    release_selection(&s);
    select_new(f, 2, &s); expect_choice(&s, 0, XRT_CHANNEL_PENDING); watch(f, &s);
    wait_ready(f, XRT_TASK_PARKED); expect_try_send(f, 52, XRT_CHANNEL_FULL);
    unwatch(&s); expect_choice(&s, 0, XRT_CHANNEL_TIMEOUT); release_selection(&s);
    /* A deadline crossing between poll and registration cannot miss its wake or offer a rendezvous. */
    select_new(f, 1, &s); expect_choice(&s, 0, XRT_CHANNEL_PENDING); f->now += 2 * MS;
    watch(f, &s); expect_try_send(f, 53, XRT_CHANNEL_FULL); wait_ready(f, XRT_TASK_PARKED);
    unwatch(&s); expect_choice(&s, 0, XRT_CHANNEL_TIMEOUT); release_selection(&s); pair_drop(f);
}

static void facade_channel_timeout(Fixture *f) {
    pair_new(f, 0);
    unsigned reads = f->reads;
    XrtChannelI64Wait token = {0};
    xrt_billing_owner_fail_after(f->scheduler->billing, 0);
    CHECK(xrt_native_channel_i64_send_timeout_begin_status(f->pair.sender, 41, 0, &token, 1).tag == 2);
    CHECK(xrt_native_channel_i64_recv_timeout_begin_status(f->pair.receiver, 0, &token, 1).tag == 2);
    xrt_billing_owner_fail_after(f->scheduler->billing, SIZE_MAX);
    CHECK(!token.ready && !token.operation && reads == f->reads);

    (void)xrt_native_channel_i64_recv_timeout_begin_status(f->pair.receiver, 86400000, &token, 1);
    CHECK(token.ready && token.operation);
    expect_try_send(f, -INT64_C(9000000000), XRT_CHANNEL_SENT);
    wait_ready(f, token.ready);
    XrtChannelI64Result result = xrt_native_channel_i64_timed_finish_status(&token, 1);
    CHECK(!result.tag && result.value == -INT64_C(9000000000));
    CHECK(!token.ready && !token.operation && !xrt_sched_timer_pending(f->scheduler));

    (void)xrt_native_channel_i64_send_timeout_begin_status(f->pair.sender, 42, 100, &token, 1);
    CHECK(token.ready && token.operation);
    OK(xrt_channel_close(f->pair.receiver));
    wait_ready(f, token.ready);
    result = xrt_native_channel_i64_timed_finish_status(&token, 1);
    CHECK(result.tag == 3 && !token.ready && !xrt_sched_timer_pending(f->scheduler));
    pair_drop(f);
}

static void facade_positive_wait_budget(Fixture *f) {
    pair_new(f, 1);
    XrtChannelI64Select token = {0};
    XrtChannelI64SelectArm arm = {.kind=XRT_SELECT_I64_RECEIVE, .endpoint=f->pair.receiver};
    unsigned reads = f->reads, sleeps = f->sleeps;

    expect_try_send(f, 19, XRT_CHANNEL_SENT);
    XrtChannelI64SelectResult outcome = xrt_native_channel_i64_select_begin_status(&arm, 1, XRT_SELECT_I64_AFTER, 1, &token, 1);
    CHECK(outcome.received && outcome.arm == 0 && outcome.value == 19);
    CHECK(!token.selection && !token.ready && !xrt_sched_timer_pending(f->scheduler));
    CHECK(f->reads == reads && f->sleeps == sleeps);

    /* Positive delays retain fractional start time, even near a tick. */
    f->now = (f->now / MS + 1) * MS - 1;
    uint64_t start = f->now;
    (void)xrt_native_channel_i64_select_begin_status(&arm, 1, XRT_SELECT_I64_AFTER, 1, &token, 1);
    CHECK(token.ready && xrt_sched_timer_pending(f->scheduler));
    f->now += MS - 1;
    CHECK(!xrt_sched_timer_run(f->scheduler) && xrt_sched_timer_pending(f->scheduler));
    wait_ready(f, token.ready);
    outcome = xrt_native_channel_i64_select_resume(&token, 1);
    CHECK(!outcome.received && outcome.arm == 1 && !token.ready && !xrt_sched_timer_pending(f->scheduler));
    CHECK(f->now - start == MS + 1);
    pair_drop(f);
}
static void facade_wakeup_retry(Fixture *f) {
    pair_new(f, 1);
    uint64_t start = f->now;
    XrtChannelI64Select token = {0};
    XrtChannelI64SelectArm arm = {.kind=XRT_SELECT_I64_RECEIVE, .endpoint=f->pair.receiver};
    (void)xrt_native_channel_i64_select_begin_status(&arm, 1, XRT_SELECT_I64_AFTER, 10, &token, 1);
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
    XrtChannelI64Wait w = {0};
    Selection s = {0};
    uint64_t good = f->now;
    f->now = 0;
    /* A bad clock fails only an operation that parks, and never moves its
     * message. */
    expect_try_send(f, 11, XRT_CHANNEL_SENT);
    parked(f, true, 19, 9, &w); expect_outcome(f, &w, XRT_CHANNEL_BAD_CLOCK, 0);
    expect_try_recv(f, 11, XRT_CHANNEL_VALUE); expect_try_recv(f, 0, XRT_CHANNEL_EMPTY);
    parked(f, false, 0, 9, &w); expect_outcome(f, &w, XRT_CHANNEL_BAD_CLOCK, 0);
    select_new(f, 9, &s); expect_choice(&s, 0, XRT_CHANNEL_CLOCK_FAILED);
    release_selection(&s);
    /* A clock that steps back fails what waits on it. */
    f->now = good;
    parked(f, false, 0, 9, &w);
    f->now -= MS; expect_outcome(f, &w, XRT_CHANNEL_BAD_CLOCK, 0);
    f->now = good + MS;
    select_new(f, 9, &s); expect_choice(&s, 0, XRT_CHANNEL_PENDING); watch(f, &s);
    f->now -= 2 * MS; wait_ready(f, XRT_TASK_PARKED); unwatch(&s); expect_choice(&s, 0, XRT_CHANNEL_CLOCK_FAILED);
    release_selection(&s); pair_drop(f);
}
static void check_stats(XrtBillingOwner *billing, XrtBillingStats before) {
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
}

static void raise_channel_failure(void *context) {
    xrt_native_channel_send_fail(*(const XrtChannelSendFailure *)context);
}

static void guarded_string_clock_failure(Fixture *f) {
    size_t owned = 0;
    XrtValuePlanSpec spec = {.kind=XRT_VALUE_STRING,.size=sizeof(XrtManagedHeader *),
        .alignment=_Alignof(XrtManagedHeader *),.owned_count=1,.owned_offsets=&owned};
    XrtValuePlan *element = NULL;
    XrtChannelPair pair = {0};
    OK(xrt_value_plan_new(f->types->billing, &spec, &element));
    OK(xrt_channel_new(f->types, element, 0, 1, &pair));
    xrt_value_plan_drop(element);
    uint64_t good = f->now + 10 * MS;
    for (unsigned rewind = 0; rewind < 2; ++rewind) {
        XrtChannelI64Wait wait = {0};
        XrtChannelStringResult answer;
        XrtChannelSendFailure failure;
        f->now = rewind ? good : 0;
        bool failed = xrt_native_channel_string_recv_timeout_guard(pair.receiver, 9, &wait, &answer, &failure, 1);
        if (rewind) {
            CHECK(!failed && wait.ready);
            f->now -= MS;
        }
        if (wait.ready) {
            XrtTaskResult ready = {0};
            OK(xrt_sched_await(f->scheduler, wait.ready, &ready));
            failed = xrt_native_channel_string_recv_timeout_guard_resume(&wait, ready, &answer, &failure, 1);
        }
        CHECK(failed && !answer.value && !wait.ready && !wait.operation);
        CHECK(!xrt_sched_timer_pending(f->scheduler));
        XrtExecutionFailure reported = {0};
        CHECK(!xrt_execution_task_guard(raise_channel_failure, &failure, &reported));
        CHECK(reported.kind == XRT_FAILURE_HOST_CLOCK && reported.detail.clock.source_id == 1 &&
            reported.detail.clock.kind == 3 && reported.detail.clock.reason == XRT_CLOCK_READ_FAILED);
        xrt_execution_failure_drop(&reported);
    }
    f->now = good;
    xrt_managed_drop(pair.sender);
    xrt_managed_drop(pair.receiver);
}
static void test_reuse_and_shutdown(Fixture *f) {
    pair_new(f, 0);
    f->now += 100 * MS;
    XrtChannelI64Wait w = {0};
    /* The root's held waiter comes with its first parked operation and is
     * kept: later timed waits charge neither billing owner. */
    parked(f, false, 0, 5, &w); expect_outcome(f, &w, XRT_CHANNEL_TIMED_OUT, 0);
    XrtBillingStats scheduler = xrt_billing_owner_stats(f->scheduler->billing);
    XrtBillingStats endpoint = xrt_billing_owner_stats(f->types->billing);
    for (unsigned i = 0; i < 4; ++i) {
        parked(f, false, 0, 5, &w); expect_outcome(f, &w, XRT_CHANNEL_TIMED_OUT, 0);
    }
    check_stats(f->scheduler->billing, scheduler);
    check_stats(f->types->billing, endpoint);
    /* Disposing the timers cancels what still waits on them. */
    parked(f, false, 0, 99, &w);
    xrt_sched_timer_dispose(f->scheduler);
    expect_outcome(f, &w, XRT_CHANNEL_CANCELLED, 0);
    /* The wheels come back with the next timer. */
    Selection selection = {0};
    select_new(f, 100, &selection);
    expect_choice(&selection, 0, XRT_CHANNEL_PENDING); watch(f, &selection);
    xrt_sched_timer_dispose(f->scheduler);
    wait_ready(f, XRT_TASK_PARKED); unwatch(&selection); expect_choice(&selection, 0, XRT_CHANNEL_STOPPED);
    release_selection(&selection); pair_drop(f);
}
static void virtual_cases(void *context) {
    Fixture *f = context;
    f->scheduler = xrt_execution_tasks(); f->now = 10 * MS;
    OK(xrt_sched_timer_clock(f->scheduler, (XrtTimerClock){simulated_now, simulated_sleep, f}));
    test_operations(f); facade_channel_timeout(f); test_select(f); facade_positive_wait_budget(f);
    facade_wakeup_retry(f); test_clock_failure(f); guarded_string_clock_failure(f); test_reuse_and_shutdown(f);
}
typedef struct TimedFrame {
    Fixture *fixture;
    XrtChannelI64Wait wait;
} TimedFrame;
static void timed_frame_drop(void *owned) {
    TimedFrame *frame = owned;
    xrt_native_channel_i64_wait_drop(&frame->wait);
    xrt_native_task_frame_free(frame);
}
static XrtTaskStep timed_resume(void *owned, XrtTaskResult dependency) {
    TimedFrame *frame = owned;
    CHECK(dependency.kind == XRT_TASK_VALUE);
    XrtChannelI64Result result = xrt_native_channel_i64_timed_finish_status(&frame->wait, 1);
    CHECK(result.tag == 2 && !frame->wait.operation && !frame->wait.ready);
    return (XrtTaskStep){.result={.value=27}};
}
static XrtTaskStep timed_worker(void *context, uint32_t id, const int64_t *args, uint32_t count) {
    (void)args;
    CHECK(id == 1 && !count);
    void *storage = NULL;
    CHECK(xrt_native_task_frame_allocate_checked(sizeof(TimedFrame), &storage) == XRT_MANAGED_OK);
    TimedFrame *frame = storage;
    CHECK(frame);
    frame->fixture = context;
    XrtChannelI64Result result = xrt_native_channel_i64_recv_timeout_begin_status(frame->fixture->pair.receiver, 3,
        &frame->wait, 1);
    CHECK(!result.tag && frame->wait.ready == XRT_TASK_PARKED);
    return (XrtTaskStep){.wait_for=frame->wait.ready, .frame=frame, .resume=timed_resume,
        .drop_frame=timed_frame_drop};
}
static void real_wait(void *context) {
    Fixture *f = context;
    f->scheduler = xrt_execution_tasks(); pair_new(f, 0);
    uint64_t start = xr_time_monotonic_ns();
    XrtTaskHandle task = 0;
    OK(xrt_sched_spawn(f->scheduler, timed_worker, f, 1, NULL, 0, &task));
    XrtTaskResult value = {0};
    OK(xrt_sched_await(f->scheduler, task, &value));
    CHECK(value.kind == XRT_TASK_VALUE && value.value == 27 && xrt_sched_suspensions(f->scheduler) == 1);
    CHECK(xr_time_monotonic_ns() >= start + 3 * MS);
    OK(xrt_sched_release(f->scheduler, task));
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
