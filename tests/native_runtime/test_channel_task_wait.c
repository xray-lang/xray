/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_channel_task.h"
#include "runtime/native/xnative_execution.h"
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
    XrtChannelTaskWait wait;
    XrtChannelSelection *selection;
    XrtChannelTaskWatch watch;
} ReceiveFrame;

static void frame_drop(void *owned) {
    ReceiveFrame *frame = owned;
    xrt_channel_task_watch_drop(&frame->watch);
    xrt_channel_select_drop(frame->selection);
    xrt_channel_task_wait_drop(&frame->wait);
    xrt_native_task_frame_free(frame);
}
static XrtTaskStep receive_ready(void *owned, XrtTaskResult dependency) {
    ReceiveFrame *frame = owned;
    Exchange *x = frame->exchange;
    CHECK(dependency.kind == XRT_TASK_VALUE && x->stage == 2);
    bool ready = false;
    XrtChannelResult result;
    int64_t value = 0;
    if (x->select) {
        XrtChannelWinner winner;
        OK(xrt_channel_select_poll(frame->selection, 0, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == (x->cancel ? 1u : 0u));
        if (!x->cancel) OK(xrt_channel_select_take(frame->selection, x->element, &value));
    } else {
        OK(xrt_channel_wait_take(frame->wait.operation, x->element, &value, &ready, &result));
        CHECK(ready && result == (x->cancel ? XRT_CHANNEL_CLOSED : XRT_CHANNEL_VALUE));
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
        ReceiveFrame *frame = xrt_native_task_frame_allocate(sizeof(*frame), 1);
        frame->exchange = x;
        XrtTaskHandle ready;
        if (x->select) {
            XrtChannelArm arms[] = {{XRT_CHANNEL_ARM_RECEIVE, x->pair.receiver, x->element, NULL},
                {XRT_CHANNEL_ARM_CLOSED, x->pair.receiver, x->element, NULL}};
            OK(xrt_channel_select_new(scheduler->billing, arms, 2, XRT_CHANNEL_WAIT, &frame->selection));
            XrtChannelWinner winner;
            OK(xrt_channel_select_poll(frame->selection, 0, false, &winner));
            CHECK(winner.choice == XRT_CHANNEL_PENDING);
            OK(xrt_channel_task_watch(scheduler, frame->selection, &frame->watch));
            ready = frame->watch.ready;
        } else {
            OK(xrt_channel_task_recv(scheduler, x->pair.receiver, x->element, &frame->wait));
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
        int64_t value = 173;
        XrtChannelTaskWait sent = {0};
        OK(xrt_channel_task_send(scheduler, x->pair.sender, x->element, &value, &sent));
        XrtChannelResult result;
        bool ready = false;
        OK(xrt_channel_wait_take(sent.operation, x->element, NULL, &ready, &result));
        CHECK(ready && result == XRT_CHANNEL_SENT);
        xrt_channel_task_wait_drop(&sent);
    }
    CHECK(x->stage == 1); /* promise resolution queues the continuation */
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

void channel_scheduler_cases(const XrtChannelTypes *types, XrtValuePlan *element) {
    XrtSourceLocation loc = {.path="wait.xr", .path_length=7, .line=1, .column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&loc, 1, &locations) == XRT_LOCATION_OK);
    for (unsigned i = 0; i < 5; ++i) {
        Exchange x = {.element=element, .cancel=(i & 1u) != 0, .select=i >= 2, .send_select=i==4};
        OK(xrt_channel_new(types, element, x.select && !x.send_select ? 1 : 0, &x.pair));
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded(locations, &failure, run_exchange, &x) == XRT_EXECUTION_COMPLETED);
        xrt_managed_drop(x.pair.sender); xrt_managed_drop(x.pair.receiver);
    }
    xrt_locations_release(locations);
}
