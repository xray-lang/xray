/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_channel.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_execution.h"
#include "xray_native_channel.h"
#include "base/xsigned_rc.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)

typedef struct Exchange {
    XrtChannelPair pair;
    XrtValuePlan *element;
    unsigned stage;
    bool cancel, select, send_select;
} Exchange;
typedef struct ReceiveFrame {
    Exchange *exchange;
    XrtChannelI64Wait wait;
    XrtChannelSelection *selection;
    XrtChannelSelectWatch *watch;
} ReceiveFrame;

static void frame_drop(void *owned) {
    ReceiveFrame *frame = owned;
    xrt_channel_select_watch_drop(frame->watch);
    xrt_channel_select_drop(frame->selection);
    xrt_native_channel_i64_wait_drop(&frame->wait);
    xrt_native_task_frame_free(frame);
}
static XrtTaskStep receive_ready(void *owned, XrtTaskResult dependency) {
    ReceiveFrame *frame = owned;
    Exchange *x = frame->exchange;
    CHECK(dependency.kind == XRT_TASK_VALUE && x->stage == 2);
    int64_t value = 0;
    if (x->select) {
        XrtChannelWinner winner;
        OK(xrt_channel_select_poll(frame->selection, 0, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == (x->cancel ? 1u : 0u));
        if (!x->cancel) OK(xrt_channel_select_take(frame->selection, x->element, &value));
    } else {
        /* A receive on a closed channel reports its end, tag 3. */
        XrtChannelI64Result result = xrt_native_channel_i64_finish_status(&frame->wait, 1);
        CHECK(result.tag == (x->cancel ? 3u : 0u) && !frame->wait.operation);
        value = result.value;
    }
    CHECK(value == (x->cancel ? 0 : 173));
    x->stage = 3;
    return (XrtTaskStep){.result = {.value = value}};
}
static XrtTaskStep worker(void *context, uint32_t id, const int64_t *args, uint32_t count) {
    Exchange *x = context;
    (void)args;
    CHECK(!count);
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (id == 1) {
        CHECK(x->stage == 0);
        void *storage = NULL;
        CHECK(xrt_native_task_frame_allocate_checked(sizeof(ReceiveFrame), &storage) == XRT_MANAGED_OK);
        ReceiveFrame *frame = storage;
        frame->exchange = x;
        XrtTaskHandle ready;
        if (x->select) {
            XrtChannelArm arms[] = {{XRT_CHANNEL_ARM_RECEIVE, x->pair.receiver, x->element, NULL},
                {XRT_CHANNEL_ARM_CLOSED, x->pair.receiver, x->element, NULL}};
            OK(xrt_channel_select_new(scheduler->billing, arms, 2, XRT_CHANNEL_WAIT, &frame->selection));
            XrtChannelWinner winner;
            OK(xrt_channel_select_poll(frame->selection, 0, false, &winner));
            CHECK(winner.choice == XRT_CHANNEL_PENDING);
            OK(xrt_channel_select_park(scheduler, frame->selection, NULL, &frame->watch));
            ready = XRT_TASK_PARKED;
        } else {
            XrtChannelI64Result result = xrt_native_channel_i64_recv_begin_status(scheduler, x->pair.receiver, &frame->wait, 1);
            CHECK(!result.tag && frame->wait.ready == XRT_TASK_PARKED);
            ready = frame->wait.ready;
        }
        x->stage = 1;
        return (XrtTaskStep){.wait_for=ready, .frame=frame, .drop_frame=frame_drop, .resume=receive_ready};
    }
    CHECK(id == 2 && x->stage == 1 && xrt_sched_suspensions(scheduler) == 1);
    if (x->cancel) {
        OK(xrt_channel_close(x->pair.sender));
    } else if (x->send_select) {
        int64_t value = 173;
        XrtChannelArm arm = {XRT_CHANNEL_ARM_SEND, x->pair.sender, x->element, &value};
        XrtChannelSelection *sending = NULL;
        OK(xrt_channel_select_new(scheduler->billing, &arm, 1, XRT_CHANNEL_WAIT, &sending));
        XrtChannelWinner winner;
        OK(xrt_channel_select_poll(sending, 0, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.result == XRT_CHANNEL_SENT);
        xrt_channel_select_drop(sending);
    } else {
        /* The parked receiver takes the value at once. */
        XrtChannelI64Wait sent = {0};
        XrtChannelI64Result result = xrt_native_channel_i64_send_begin_status(scheduler, x->pair.sender, 173, &sent, 1);
        CHECK(!result.tag && !sent.operation && !sent.ready);
    }
    CHECK(x->stage == 1); /* the receiver's wakeup only queues its continuation */
    x->stage = 2;
    return (XrtTaskStep){0};
}
static void run_exchange(void *context) {
    Exchange *x = context;
    XrtTaskHandle receiver = 0, sender = 0;
    XrtScheduler *scheduler = xrt_execution_tasks();
    OK(xrt_sched_spawn(scheduler, worker, x, 1, NULL, 0, &receiver));
    OK(xrt_sched_spawn(scheduler, worker, x, 2, NULL, 0, &sender));
    XrtTaskResult value = {0};
    OK(xrt_sched_await(scheduler, receiver, &value));
    CHECK(x->stage == 3 && value.kind == XRT_TASK_VALUE && value.value == (x->cancel ? 0 : 173));
    OK(xrt_sched_release(scheduler, sender));
    OK(xrt_sched_release(scheduler, receiver));
}

typedef struct WaitedEndpoints {
    const XrtChannelTypes *types;
    XrtValuePlan *element;
    XrtChannelPair pair;
    uint8_t workers;
} WaitedEndpoints;
/* A waiter or selection that the peer completes may be released on the
 * peer's runner. With several processors its endpoint is shared before the
 * waiter holds it; with one, the endpoint keeps its local count. */
static void waited_endpoint_counts(void *context) {
    WaitedEndpoints *w = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = w->workers;
    OK(xrt_sched_init(scheduler));
    bool shared = w->workers > 1;
    CHECK(xr_signed_rc_read(&w->pair.receiver->references) > 0 && xr_signed_rc_read(&w->pair.sender->references) > 0);
    XrtChannelWait *wait = NULL;
    OK(xrt_channel_wait_recv(w->pair.receiver, w->element, (XrtChannelWake){0}, &wait));
    CHECK((xr_signed_rc_read(&w->pair.receiver->references) < 0) == shared);
    CHECK(xr_signed_rc_read(&w->pair.sender->references) > 0);
    int64_t message = 5;
    XrtChannelArm arm = {XRT_CHANNEL_ARM_SEND, w->pair.sender, w->element, &message};
    XrtChannelSelection *selection = NULL;
    OK(xrt_channel_select_new(w->types->billing, &arm, 1, XRT_CHANNEL_WAIT, &selection));
    CHECK((xr_signed_rc_read(&w->pair.sender->references) < 0) == shared);
    xrt_channel_select_drop(selection);
    OK(xrt_channel_close(w->pair.sender));
    bool ready = false;
    XrtChannelResult result;
    OK(xrt_channel_wait_take(wait, w->element, &message, &ready, &result));
    CHECK(ready && result == XRT_CHANNEL_CLOSED);
    xrt_channel_wait_drop(wait);
}

void channel_scheduler_cases(const XrtChannelTypes *types, XrtValuePlan *element) {
    XrtSourceLocation loc = {.path="wait.xr", .path_length=7, .line=1, .column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&loc, 1, &locations) == XRT_LOCATION_OK);
    for (unsigned i = 0; i < 5; ++i) {
        Exchange x = {.element=element, .cancel=(i & 1u) != 0, .select=i >= 2, .send_select=i==4};
        OK(xrt_channel_new(types, element, x.select && !x.send_select ? 1 : 0, 0, &x.pair));
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded(locations, &failure, run_exchange, &x) == XRT_EXECUTION_COMPLETED);
        xrt_managed_drop(x.pair.sender); xrt_managed_drop(x.pair.receiver);
    }
    for (uint8_t workers = 1; workers <= 2; ++workers) {
        WaitedEndpoints w = {.types=types, .element=element, .workers=workers};
        OK(xrt_channel_new(types, element, 0, 0, &w.pair));
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded(locations, &failure, waited_endpoint_counts, &w) == XRT_EXECUTION_COMPLETED);
        xrt_managed_drop(w.pair.sender); xrt_managed_drop(w.pair.receiver);
    }
    xrt_locations_release(locations);
}
