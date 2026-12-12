/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xray_native_channel.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_task_record.h"
#include "shared/xerror_codes.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"i64 suspend %d: %s\n",__LINE__,#c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)

typedef struct Fixture {
    const XrtChannelTypes *types;
    XrtValuePlan *element;
    XrtScheduler *scheduler;
    XrtChannelPair pair;
    bool park_send;
    unsigned stage;
} Fixture;
typedef struct Frame {
    Fixture *fixture;
    XrtChannelI64Wait wait;
} Frame;

static void new_pair(Fixture *f, int64_t capacity) {
    OK(xrt_channel_new(f->types, f->element, capacity, 0, &f->pair));
}
static void drop_pair(Fixture *f) {
    xrt_managed_drop(f->pair.sender);
    xrt_managed_drop(f->pair.receiver);
    f->pair = (XrtChannelPair){0};
}
static void frame_drop(void *context) {
    Frame *frame = context;
    xrt_native_channel_i64_wait_drop(&frame->wait);
    xrt_native_task_frame_free(frame);
}
static XrtTaskStep continue_exchange(void *context, XrtTaskResult dependency) {
    Frame *frame = context;
    Fixture *f = frame->fixture;
    CHECK(dependency.kind == XRT_TASK_VALUE && f->stage == 2);
    XrtChannelI64Result outcome = xrt_native_channel_i64_finish(&frame->wait, 1);
    CHECK(!frame->wait.ready && !frame->wait.operation && !outcome.tag);
    CHECK(outcome.value == (f->park_send ? 0 : INT64_MIN));
    f->stage = 3;
    return (XrtTaskStep){.result={.value=77}};
}
static XrtTaskStep exchange_worker(void *context, uint32_t id, const int64_t *args, uint32_t count) {
    (void)args;
    Fixture *f = context;
    CHECK(!count);
    XrtScheduler *tasks = xrt_native_task_scheduler();
    XrtChannelI64Wait wait = {0};
    if (id == 1) {
        CHECK(!f->stage);
        if (f->park_send) (void)xrt_native_channel_i64_send_begin(tasks, f->pair.sender, INT64_MAX, &wait, 1);
        else (void)xrt_native_channel_i64_recv_begin(tasks, f->pair.receiver, &wait, 1);
        CHECK(wait.ready && wait.operation);
        Frame *frame = xrt_native_channel_i64_spill(sizeof(*frame), &wait, 1);
        frame->fixture = f; frame->wait = wait;
        f->stage = 1;
        return (XrtTaskStep){.wait_for=wait.ready, .resume=continue_exchange, .frame=frame, .drop_frame=frame_drop};
    }
    CHECK(id == 2 && f->stage == 1);
    XrtChannelI64Result outcome = f->park_send ? xrt_native_channel_i64_recv_begin(tasks, f->pair.receiver, &wait, 1) :
        xrt_native_channel_i64_send_begin(tasks, f->pair.sender, INT64_MIN, &wait, 1);
    CHECK(!outcome.tag && outcome.value == (f->park_send ? INT64_MAX : 0) && !wait.ready && !wait.operation);
    /* The ready promise enqueues the other task. It cannot run recursively. */
    CHECK(f->stage == 1);
    f->stage = 2;
    return (XrtTaskStep){0};
}
static void rendezvous(Fixture *f, bool park_send) {
    new_pair(f, 0);
    f->park_send = park_send; f->stage = 0;
    uint64_t before = xrt_sched_suspensions(f->scheduler);
    XrtTaskHandle first = 0, second = 0;
    OK(xrt_sched_spawn(f->scheduler, exchange_worker, f, 1, NULL, 0, &first));
    OK(xrt_sched_spawn(f->scheduler, exchange_worker, f, 2, NULL, 0, &second));
    XrtTaskResult value = {0};
    OK(xrt_sched_await(f->scheduler, first, &value));
    CHECK(value.kind == XRT_TASK_VALUE && value.value == 77 && f->stage == 3);
    CHECK(xrt_sched_suspensions(f->scheduler) == before + 1);
    OK(xrt_sched_release(f->scheduler, first)); OK(xrt_sched_release(f->scheduler, second));
    drop_pair(f);
}
typedef struct Attempt {
    Fixture *fixture;
    XrtChannelI64Wait wait;
} Attempt;
static void start_send(void *context) {
    Attempt *a = context;
    (void)xrt_native_channel_i64_send_begin(xrt_native_task_scheduler(), a->fixture->pair.sender, 17, &a->wait, 1);
}
static void finish_wait(void *context) {
    Attempt *a = context;
    (void)xrt_native_channel_i64_finish(&a->wait, 1);
}
static void allocate_frame(void *context) {
    Attempt *a = context;
    (void)xrt_native_channel_i64_spill(sizeof(Frame), &a->wait, 1);
}
static void expect_failure(XrtSynchronousRoot run, Attempt *a, bool panic, XrXirValueStatus status) {
    XrtExecutionFailure failure = {0};
    CHECK(!xrt_execution_task_guard(run, a, &failure));
    if (panic) {
        CHECK(failure.kind == XRT_FAILURE_TYPED_PANIC && failure.detail.panic.code == XR_ERR_CORO_CHANNEL_CLOSED);
        CHECK(failure.detail.panic.source_id == 1);
    } else {
        CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == status);
        CHECK(failure.detail.value.source_id == 1);
    }
    CHECK(!a->wait.ready && !a->wait.operation);
    xrt_execution_failure_drop(&failure);
}
static void terminal_cases(Fixture *f) {
    Attempt a = {.fixture=f};
    XrtScheduler *tasks = xrt_native_task_scheduler();
    new_pair(f, 1);
    /* Both the scheduler and endpoint allocator refuse. Ready operations
     * must still transfer the full scalar without drawing a waiter. */
    xrt_billing_owner_fail_after(f->scheduler->billing, 0);
    xrt_billing_owner_fail_after(f->types->billing, 0);
    XrtChannelI64Result r = xrt_native_channel_i64_send_begin(tasks, f->pair.sender, INT64_MIN, &a.wait, 1);
    CHECK(!r.tag && !a.wait.ready);
    r = xrt_native_channel_i64_recv_begin(tasks, f->pair.receiver, &a.wait, 1);
    CHECK(!r.tag && r.value == INT64_MIN && !a.wait.ready);
    xrt_billing_owner_fail_after(f->scheduler->billing, SIZE_MAX);
    xrt_billing_owner_fail_after(f->types->billing, SIZE_MAX);
    (void)xrt_native_channel_i64_recv_begin(tasks, f->pair.receiver, &a.wait, 1);
    CHECK(a.wait.ready);
    OK(xrt_channel_close(f->pair.sender));
    r = xrt_native_channel_i64_finish(&a.wait, 1); CHECK(r.tag == 3 && !r.value);
    r = xrt_native_channel_i64_recv_begin(tasks, f->pair.receiver, &a.wait, 1); CHECK(r.tag == 3 && !a.wait.ready);
    expect_failure(start_send, &a, true, XR_XIR_VALUE_OK);
    drop_pair(f);
    /* Beginning another send may not consume or replace a live registration. */
    new_pair(f, 0);
    start_send(&a);
    XrtChannelI64Wait original = a.wait;
    CHECK(original.operation && original.ready);
    XrtExecutionFailure misuse = {0};
    CHECK(!xrt_execution_task_guard(start_send, &a, &misuse));
    CHECK(misuse.kind == XRT_FAILURE_VALUE &&
        misuse.detail.value.status == XR_XIR_VALUE_BAD_ARGUMENT &&
        misuse.detail.value.source_id == 1);
    CHECK(a.wait.operation == original.operation && a.wait.ready == original.ready);
    xrt_execution_failure_drop(&misuse);
    XrtChannelI64Wait receive = {0};
    r = xrt_native_channel_i64_recv_begin(tasks, f->pair.receiver, &receive, 1);
    CHECK(!r.tag && r.value == 17 && !receive.ready);
    finish_wait(&a);
    drop_pair(f);
    new_pair(f, 0); start_send(&a); CHECK(a.wait.ready);
    OK(xrt_channel_close(f->pair.sender));
    expect_failure(finish_wait, &a, true, XR_XIR_VALUE_OK);
    drop_pair(f);
    new_pair(f, 0); start_send(&a); CHECK(a.wait.ready);
    xrt_managed_drop(f->pair.receiver); f->pair.receiver = NULL;
    expect_failure(finish_wait, &a, false, XR_XIR_VALUE_CANCELLED);
    expect_failure(start_send, &a, false, XR_XIR_VALUE_CANCELLED);
    drop_pair(f);
    new_pair(f, 0);
    (void)xrt_native_channel_i64_recv_begin(tasks, f->pair.receiver, &a.wait, 1);
    CHECK(a.wait.ready && xrt_channel_wait_cancel(a.wait.operation));
    CHECK(!xrt_channel_wait_cancel(a.wait.operation));
    expect_failure(finish_wait, &a, false, XR_XIR_VALUE_CANCELLED);
    CHECK(xrt_native_channel_i64_try_send(f->pair.sender, 9, 1) == 1);
    drop_pair(f);
}
static void check_usage(XrtBillingOwner *owner, XrtBillingStats before) {
    XrtBillingStats after = xrt_billing_owner_stats(owner);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
}
/* A blocking operation parks on its parker's own held waiter, here the
 * root's. Only making it bills, and only the scheduler. Once made, blocking
 * neither allocates nor fails, and dropping the wait keeps the waiter for
 * the next operation. */
static void dropped_and_rollback(Fixture *f) {
    Attempt a = {.fixture=f};
    new_pair(f, 0);
    XrtScheduler *s = f->scheduler;
    XrtBillingOwner *owner = s->billing, *endpoints = f->types->billing;
    void *kept = s->root_held;
    s->root_held = NULL;
    XrtBillingStats before = xrt_billing_owner_stats(owner);
    XrtExecutionFailure failure = {0};
    xrt_billing_owner_fail_after(owner, 0);
    CHECK(!xrt_execution_task_guard(start_send, &a, &failure));
    xrt_billing_owner_fail_after(owner, SIZE_MAX);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_OOM);
    xrt_execution_failure_drop(&failure);
    CHECK(!a.wait.ready && !a.wait.operation && !s->root_held);
    check_usage(owner, before);
    int64_t number = 0;
    CHECK(xrt_native_channel_i64_try_recv(f->pair.receiver, &number, 1) == 1);
    xrt_billing_owner_fail_after(owner, 1);
    xrt_billing_owner_fail_after(endpoints, 0);
    start_send(&a);
    void *held = s->root_held;
    CHECK(a.wait.ready && held && (void *)a.wait.operation == held);
    xrt_native_channel_i64_wait_drop(&a.wait); /* pending, never awaited */
    CHECK(!a.wait.ready && !a.wait.operation && s->root_held == held);
    CHECK(xrt_native_channel_i64_try_recv(f->pair.receiver, &number, 1) == 1);
    before = xrt_billing_owner_stats(owner);
    XrtBillingStats endpoint_usage = xrt_billing_owner_stats(endpoints);
    xrt_billing_owner_fail_after(owner, 0);
    for (unsigned i = 0; i < 3; ++i) {
        start_send(&a);
        CHECK(a.wait.ready && (void *)a.wait.operation == held);
        xrt_native_channel_i64_wait_drop(&a.wait);
        CHECK(s->root_held == held);
    }
    xrt_billing_owner_fail_after(owner, SIZE_MAX);
    xrt_billing_owner_fail_after(endpoints, SIZE_MAX);
    check_usage(owner, before);
    check_usage(endpoints, endpoint_usage);
    xrt_channel_held_free(s, held);
    s->root_held = kept;
    before = xrt_billing_owner_stats(owner);
    start_send(&a); CHECK(a.wait.ready);
    xrt_billing_owner_fail_after(owner, 0);
    expect_failure(allocate_frame, &a, false, XR_XIR_VALUE_OOM);
    xrt_billing_owner_fail_after(owner, SIZE_MAX);
    check_usage(owner, before);
    CHECK(xrt_native_channel_i64_try_recv(f->pair.receiver, &number, 1) == 1);
    drop_pair(f);
}
typedef struct SelectAttempt {
    XrtChannelI64Select token;
    XrtChannelI64SelectArm arms[9];
    uint32_t count;
    XrtChannelI64Fallback fallback;
    int64_t delay;
} SelectAttempt;

static void start_select(void *context) {
    SelectAttempt *a = context;
    (void)xrt_native_channel_i64_select_begin(a->arms, a->count, a->fallback, a->delay, &a->token, 1);
}
static void spill_select(void *context) {
    SelectAttempt *a = context;
    (void)xrt_native_channel_i64_select_spill(sizeof(Frame), &a->token, 1);
}
static void facade_select_cases(Fixture *f) {
    new_pair(f, 0);
    SelectAttempt a = {.count=1, .fallback=XRT_SELECT_I64_DEFAULT};
    a.arms[0] = (XrtChannelI64SelectArm){.kind=XRT_SELECT_I64_RECEIVE, .endpoint=f->pair.receiver};
    XrtChannelI64SelectResult r = xrt_native_channel_i64_select_begin(a.arms, 1, a.fallback, 0, &a.token, 1);
    CHECK(r.arm == 1 && !r.received && !a.token.selection);
    a.fallback = XRT_SELECT_I64_AFTER;
    r = xrt_native_channel_i64_select_begin(a.arms, 1, a.fallback, 0, &a.token, 1);
    CHECK(r.arm == 1 && !r.received && !a.token.ready && !xrt_sched_timer_pending(f->scheduler));
    a.delay = 60000;
    start_select(&a);
    CHECK(a.token.ready && a.token.deadline);
    XrtChannelI64SelectArm send = {.kind=XRT_SELECT_I64_SEND, .endpoint=f->pair.sender, .value=INT64_MIN};
    XrtChannelI64Select other = {0};
    r = xrt_native_channel_i64_select_begin(&send, 1, XRT_SELECT_I64_WAIT, 0, &other, 1);
    CHECK(!r.arm && !r.received && !other.ready);
    r = xrt_native_channel_i64_select_resume(&a.token, 1);
    CHECK(!r.arm && r.received && r.value == INT64_MIN && !a.token.ready);
    CHECK(!xrt_sched_timer_pending(f->scheduler));

    /* Nine identical arms force dynamic scratch; fail every allocation of a
     * timed, pending selection and ensure that no registration survives. */
    a.count = 9;
    for (uint32_t i = 1; i < a.count; ++i) a.arms[i] = a.arms[0];
    XrtBillingOwner *owner = f->scheduler->billing;
    XrtBillingStats before = xrt_billing_owner_stats(owner);
    bool succeeded = false;
    for (size_t n = 0; n < 128 && !succeeded; ++n) {
        XrtExecutionFailure failure = {0};
        xrt_billing_owner_fail_after(owner, n);
        succeeded = xrt_execution_task_guard(start_select, &a, &failure);
        xrt_billing_owner_fail_after(owner, SIZE_MAX);
        if (succeeded) {
            CHECK(a.token.ready && a.token.deadline);
            xrt_billing_owner_fail_after(owner, 0);
            CHECK(!xrt_execution_task_guard(spill_select, &a, &failure));
            xrt_billing_owner_fail_after(owner, SIZE_MAX);
        }
        CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_OOM);
        xrt_execution_failure_drop(&failure);
        CHECK(!a.token.selection && !a.token.ready && !xrt_sched_timer_pending(f->scheduler));
        CHECK(xrt_native_channel_i64_try_send(f->pair.sender, 1, 1) == 1);
        check_usage(owner, before);
    }
    CHECK(succeeded);
    OK(xrt_channel_close(f->pair.sender));
    a.count = 1;
    a.fallback = XRT_SELECT_I64_WAIT;
    XrtExecutionFailure failure = {0};
    CHECK(!xrt_execution_task_guard(start_select, &a, &failure));
    CHECK(failure.kind == XRT_FAILURE_TYPED_PANIC && failure.detail.panic.code == XR_ERR_CORO_DEADLOCK);
    xrt_execution_failure_drop(&failure);
    a.arms[0].kind = XRT_SELECT_I64_CLOSED;
    r = xrt_native_channel_i64_select_begin(a.arms, 1, a.fallback, 0, &a.token, 1);
    CHECK(!r.arm && !r.received && !a.token.selection);
    drop_pair(f);
}
typedef struct PairSpawn {
    XrtTaskEndpointI64Args borrowed;
    XrtTaskHandle child;
} PairSpawn;
static XrtTaskStep send_pair_value(void *context) {
    const XrtTaskEndpointI64Args *pair = context;
    CHECK(xrt_native_channel_i64_try_send(pair->endpoint, pair->scalar, 1) == 0);
    return (XrtTaskStep){.result={.value=pair->scalar}};
}
static void spawn_pair(void *context) {
    PairSpawn *attempt = context;
    attempt->child = xrt_native_task_spawn_endpoint_i64(send_pair_value, &attempt->borrowed, 1);
}
static void worker_argument_cases(Fixture *f) {
    new_pair(f, 1);
    XrtBillingOwner *owner = f->scheduler->billing;
    XrtBillingStats before = xrt_billing_owner_stats(owner);
    PairSpawn attempt = {.borrowed={.endpoint=f->pair.sender, .scalar=INT64_MIN}};
    for (size_t n = 0; n < 8 && !attempt.child; ++n) {
        XrtExecutionFailure failure = {0};
        xrt_billing_owner_fail_after(owner, n);
        bool submitted = xrt_execution_task_guard(spawn_pair, &attempt, &failure);
        xrt_billing_owner_fail_after(owner, SIZE_MAX);
        if (!submitted) {
            CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_OOM);
            xrt_execution_failure_drop(&failure);
            check_usage(owner, before);
        }
    }
    CHECK(attempt.child);
    attempt.borrowed = (XrtTaskEndpointI64Args){0};
    xrt_managed_drop(f->pair.sender);
    f->pair.sender = NULL;
    XrtTaskResult outcome = {0};
    OK(xrt_sched_await(f->scheduler, attempt.child, &outcome));
    CHECK(outcome.kind == XRT_TASK_VALUE && outcome.value == INT64_MIN);
    OK(xrt_sched_release(f->scheduler, attempt.child));
    int64_t result = 0;
    CHECK(xrt_native_channel_i64_try_recv(f->pair.receiver, &result, 1) == 0 && result == INT64_MIN);
    CHECK(xrt_native_channel_i64_try_recv(f->pair.receiver, &result, 1) == 3);
    check_usage(owner, before);
    drop_pair(f);
}
typedef struct MixedSpawn {
    XrtTaskArgument arguments[5];
    XrtTaskHandle child;
} MixedSpawn;
static XrtTaskStep run_mixed(void *context) {
    const XrtTaskArgument *a = context;
    CHECK(a[0].as.endpoint == a[2].as.endpoint && a[1].as.scalar == INT64_MIN && a[4].as.scalar == INT64_MAX);
    CHECK(xrt_native_channel_i64_try_send(a[0].as.endpoint,a[1].as.scalar,1) == 0);
    CHECK(xrt_native_channel_i64_try_send(a[2].as.endpoint,a[4].as.scalar,1) == 0);
    int64_t value = 0;
    CHECK(xrt_native_channel_i64_try_recv(a[3].as.endpoint,&value,1) == 0 && value == INT64_MIN);
    CHECK(xrt_native_channel_i64_try_recv(a[3].as.endpoint,&value,1) == 0 && value == INT64_MAX);
    return (XrtTaskStep){.result={.value=value}};
}
static void spawn_mixed(void *context) {
    MixedSpawn *attempt = context;
    attempt->child = xrt_native_task_spawn_arguments(run_mixed,attempt->arguments,5,1,NULL,0);
}
static void mixed_worker_arguments(Fixture *f) {
    new_pair(f,2);
    MixedSpawn attempt = {.arguments={
        {.kind=XRT_TASK_ARGUMENT_SENDER_I64,.as.endpoint=f->pair.sender},
        {.kind=XRT_TASK_ARGUMENT_I64,.as.scalar=INT64_MIN},
        {.kind=XRT_TASK_ARGUMENT_SENDER_I64,.as.endpoint=f->pair.sender},
        {.kind=XRT_TASK_ARGUMENT_RECEIVER_I64,.as.endpoint=f->pair.receiver},
        {.kind=XRT_TASK_ARGUMENT_I64,.as.scalar=INT64_MAX}}};
    XrtBillingOwner *billing = f->scheduler->billing;
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    /* Three preceding slots have already been copied or retained; a wrong
     * direction in the fourth rolls back both references to the same sender. */
    attempt.arguments[3].kind = XRT_TASK_ARGUMENT_SENDER_I64;
    XrtExecutionFailure failure = {0};
    CHECK(!xrt_execution_task_guard(spawn_mixed,&attempt,&failure) && !attempt.child);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.source_id == 1);
    xrt_execution_failure_drop(&failure);
    CHECK(xr_signed_rc_read(&f->pair.sender->references) == 1);
    CHECK(xr_signed_rc_read(&f->pair.receiver->references) == 1);
    check_usage(billing,before);
    attempt.arguments[3].kind = XRT_TASK_ARGUMENT_RECEIVER_I64;
    const int64_t invalid_bools[] = {-1, 2};
    for (size_t i = 0; i < sizeof(invalid_bools) / sizeof(*invalid_bools); ++i) {
        attempt.arguments[4] = (XrtTaskArgument){.kind=XRT_TASK_ARGUMENT_BOOL,.as.scalar=invalid_bools[i]};
        CHECK(!xrt_execution_task_guard(spawn_mixed,&attempt,&failure) && !attempt.child);
        CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.source_id == 1);
        xrt_execution_failure_drop(&failure);
        CHECK(xr_signed_rc_read(&f->pair.sender->references) == 1);
        CHECK(xr_signed_rc_read(&f->pair.receiver->references) == 1);
        check_usage(billing,before);
    }
    attempt.arguments[4] = (XrtTaskArgument){.kind=XRT_TASK_ARGUMENT_I64,.as.scalar=INT64_MAX};
    for (size_t n = 0; n < 8 && !attempt.child; ++n) {
        xrt_billing_owner_fail_after(billing,n);
        bool accepted = xrt_execution_task_guard(spawn_mixed,&attempt,&failure);
        xrt_billing_owner_fail_after(billing,SIZE_MAX);
        if (!accepted) {
            CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_OOM);
            xrt_execution_failure_drop(&failure);
            CHECK(xr_signed_rc_read(&f->pair.sender->references) == 1);
            CHECK(xr_signed_rc_read(&f->pair.receiver->references) == 1);
            check_usage(billing,before);
        }
    }
    CHECK(attempt.child && xr_signed_rc_read(&f->pair.sender->references) == 3);
    CHECK(xr_signed_rc_read(&f->pair.receiver->references) == 2);
    for (unsigned i = 0; i < 5; ++i) attempt.arguments[i] = (XrtTaskArgument){0};
    drop_pair(f);
    XrtTaskResult result = {0};
    OK(xrt_sched_await(f->scheduler,attempt.child,&result));
    CHECK(result.kind == XRT_TASK_VALUE && result.value == INT64_MAX);
    OK(xrt_sched_release(f->scheduler,attempt.child));
    check_usage(billing,before);
}

static void execution_cases(void *context) {
    Fixture *f = context;
    f->scheduler = xrt_execution_tasks();
    rendezvous(f, false); rendezvous(f, true);
    terminal_cases(f); dropped_and_rollback(f); facade_select_cases(f); worker_argument_cases(f); mixed_worker_arguments(f);
}
void channel_i64_suspend_cases(const XrtChannelTypes *types, XrtValuePlan *element) {
    Fixture fixture = {.types=types, .element=element};
    XrtSourceLocation loc = {.path="wait.xr", .path_length=7, .line=1, .column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&loc, 1, &locations) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, execution_cases, &fixture) == XRT_EXECUTION_COMPLETED);
    xrt_locations_release(locations);
}
