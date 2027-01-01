/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_channel.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task_record.h"
#include "runtime/native/xnative_values.h"
#include "base/xsigned_rc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "slot_support.h"
#include "runtime_entries.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "byte receive %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)

typedef enum ByteWakeMode { BYTE_DELIVER, BYTE_CLOSE, BYTE_CANCEL, BYTE_DROP, BYTE_EARLY } ByteWakeMode;
typedef struct ByteReceiveProbe {
    XrtChannelPair endpoints;
    XrtManagedHeader *message;
    XrtChannelI64Wait wait;
    XrtTaskHandle task;
    ByteWakeMode mode;
    unsigned stage, frames_dropped;
} ByteReceiveProbe;

static const uint8_t bytes[] = {0, 255, 128, 37};
static XrtValuePlan *byte_plan;

/* A send empties the place of a reference only when it takes it, so each one
 * gets its own and what is left ends here. */
static uint32_t try_send(XrtManagedHeader *sender, XrtManagedHeader *message) {
    CHECK(xrt_managed_retain(message));
    XrtManagedHeader *held = message;
    uint32_t answer = xrt_native_channel_owner_try_send(sender, &held, 1);
    CHECK(held == (answer == XRT_SEND_SENT ? NULL : message));
    if (held) xrt_managed_drop(held);
    return answer;
}
static XrtChannelOwnerResult begin_receive(XrtScheduler *scheduler, ByteReceiveProbe *probe) {
    return xrt_channel_owner_begin(xrt_exec_current(), scheduler, probe->endpoints.receiver, false, NULL, &probe->wait, 1);
}
/* The outcome of a completed waiter, before it becomes a status. */
static void take_outcome(XrtChannelI64Wait *wait, XrtChannelResult expected) {
    int64_t word = 0;
    bool sending = true;
    XrtChannelResult result = XRT_CHANNEL_VALUE;
    CHECK(xrt_channel_held_take(wait->operation, &word, &sending, &result));
    CHECK(!word && !sending && result == expected);
    *wait = (XrtChannelI64Wait){0};
}

static void check_value(const ByteReceiveProbe *probe, XrtManagedHeader *owned) {
    CHECK(owned == probe->message && xrt_backing_array_matches(owned, XRT_BACKING_ARRAY_U8));
    const XrtArrayBacking *array = (const XrtArrayBacking *)owned;
    CHECK(array->length == sizeof(bytes) && memcmp(xrt_array_elements(array), bytes, sizeof(bytes)) == 0);
    CHECK(xr_signed_rc_read(&owned->references) == -2);
    xrt_managed_drop(owned);
    CHECK(xr_signed_rc_read(&probe->message->references) == -1);
}

static void make_endpoints(XrtManagedFrame *frame, int64_t capacity, ByteReceiveProbe *empty) {
    (void)frame;
    xrt_channel_owner_new(capacity, byte_plan, &empty->endpoints.sender, &empty->endpoints.receiver, 1);
    CHECK(empty->endpoints.sender && empty->endpoints.receiver);
}

static void retire_endpoints(ByteReceiveProbe *probe) {
    xrt_managed_drop(probe->endpoints.sender);
    xrt_managed_drop(probe->endpoints.receiver);
    probe->endpoints = (XrtChannelPair){0};
}

static void immediate_and_rollback(XrtScheduler *scheduler, XrtManagedFrame *frame,
    XrtManagedHeader *message) {
    ByteReceiveProbe probe = {.message=message};
    make_endpoints(frame, 1, &probe);
    CHECK(try_send(probe.endpoints.sender, message) == XRT_SEND_SENT);
    /* A full channel keeps nothing of the message that it refused. */
    CHECK(try_send(probe.endpoints.sender, message) == XRT_SEND_FULL && xr_signed_rc_read(&message->references) == -2);
    OK(xrt_channel_close(probe.endpoints.sender));
    xrt_billing_owner_fail_after(scheduler->billing, 0);
    XrtChannelOwnerResult answer = begin_receive(scheduler, &probe);
    CHECK(!probe.wait.operation && !probe.wait.ready && !answer.tag);
    check_value(&probe, answer.value);
    answer = begin_receive(scheduler, &probe);
    CHECK(!probe.wait.operation && !probe.wait.ready && answer.tag == XRT_RECV_CLOSED && !answer.value);
    xrt_billing_owner_fail_after(scheduler->billing, SIZE_MAX);
    retire_endpoints(&probe);

    make_endpoints(frame, 0, &probe);
    CHECK(try_send(probe.endpoints.sender, message) == XRT_SEND_FULL && xr_signed_rc_read(&message->references) == -1);
    /* The root keeps the waiter of its first parked operation. */
    CHECK(!begin_receive(scheduler, &probe).value && probe.wait.operation && probe.wait.ready == XRT_TASK_PARKED);
    CHECK(xrt_channel_wait_cancel(probe.wait.operation));
    take_outcome(&probe.wait, XRT_CHANNEL_CANCELLED);
    XrtBillingStats before = xrt_billing_owner_stats(scheduler->billing);
    CHECK(!begin_receive(scheduler, &probe).value && probe.wait.operation && probe.wait.ready == XRT_TASK_PARKED);
    CHECK(xrt_channel_wait_cancel(probe.wait.operation));
    CHECK(!xrt_channel_wait_cancel(probe.wait.operation));
    take_outcome(&probe.wait, XRT_CHANNEL_CANCELLED);
    CHECK(!begin_receive(scheduler, &probe).value);
    CHECK(probe.wait.ready == XRT_TASK_PARKED && probe.wait.operation);
    xrt_native_channel_i64_wait_drop(&probe.wait);
    CHECK(!probe.wait.operation && !probe.wait.ready);
    CHECK(try_send(probe.endpoints.sender, message) == XRT_SEND_FULL);
    XrtBillingStats after = xrt_billing_owner_stats(scheduler->billing);
    CHECK(before.blocks == after.blocks && before.bytes == after.bytes);
    retire_endpoints(&probe);
}

static void drop_frame(void *context) {
    ByteReceiveProbe *probe = context;
    xrt_native_channel_i64_wait_drop(&probe->wait);
    ++probe->frames_dropped;
}

static XrtTaskStep continue_receive(void *context, XrtTaskResult dependency) {
    ByteReceiveProbe *probe = context;
    CHECK(probe->stage == 2);
    CHECK(dependency.kind == (probe->mode == BYTE_CANCEL ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    if (probe->mode == BYTE_DROP) {
        CHECK(xr_signed_rc_read(&probe->message->references) == -2);
    } else if (probe->mode == BYTE_CANCEL) take_outcome(&probe->wait, XRT_CHANNEL_CANCELLED);
    else {
        XrtChannelOwnerResult answer = xrt_native_channel_owner_finish_status(&probe->wait, 1);
        CHECK(!probe->wait.operation && !probe->wait.ready);
        if (probe->mode == BYTE_CLOSE) CHECK(!answer.value && answer.tag == XRT_RECV_CLOSED);
        else {
            CHECK(!answer.tag);
            check_value(probe, answer.value);
        }
    }
    probe->stage = 3;
    return (XrtTaskStep){.result=dependency};
}

static XrtTaskStep run_task(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)args;
    ByteReceiveProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    CHECK(!count);
    if (role == 1) {
        CHECK(!probe->stage);
        CHECK(!begin_receive(scheduler, probe).value && probe->wait.operation && probe->wait.ready == XRT_TASK_PARKED);
        probe->stage = 1;
        if (probe->mode == BYTE_EARLY) {
            CHECK(xrt_park_phase(atomic_load_explicit(&((const XrtTask *)probe->task)->park, memory_order_acquire)) == XRT_PARK_ARMED);
            CHECK(try_send(probe->endpoints.sender, probe->message) == XRT_SEND_SENT);
            CHECK(xrt_park_phase(atomic_load_explicit(&((const XrtTask *)probe->task)->park, memory_order_acquire)) == XRT_PARK_WOKEN);
            probe->stage = 2;
        }
        return (XrtTaskStep){.wait_for=probe->wait.ready, .resume=continue_receive,
            .frame=probe, .drop_frame=drop_frame, .wait_source=1};
    }
    CHECK(role == 2 && probe->stage == 1);
    CHECK(xrt_park_phase(atomic_load_explicit(&((const XrtTask *)probe->task)->park, memory_order_acquire)) == XRT_PARK_PARKED);
    if (probe->mode == BYTE_CANCEL) {
        OK(xrt_sched_cancel(scheduler, probe->task, 1));
    } else if (probe->mode == BYTE_CLOSE) {
        OK(xrt_channel_close(probe->endpoints.sender));
    } else {
        CHECK(try_send(probe->endpoints.sender, probe->message) == XRT_SEND_SENT);
    }
    CHECK(probe->stage == 1);
    probe->stage = 2;
    return (XrtTaskStep){0};
}

static void run_probes(void *context) {
    (void)context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 1;
    OK(xrt_sched_init(scheduler));
    if (!scheduler->billing) OK(xrt_native_values_prepare(scheduler->values, &scheduler->billing));

    XrtBackingTypes types = {0};
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtManagedHeader *message = NULL;
    OK(xrt_backing_types_init(scheduler->billing, &types));
    OK(xrt_managed_root_new(scheduler->billing, &root));
    OK(frame_enter(root, 3, &frame));
    OK(SLOT_INTO(frame, 2, xrt_array_backing_u8_create(&types, bytes, sizeof(bytes), sizeof(bytes), &slot_out)));
    OK(xrt_managed_slot_take(frame, 2, &message));
    const size_t owned = 0;
    const XrtValuePlanSpec spec = {.kind=XRT_VALUE_ARRAY_U8, .size=sizeof(void *), .alignment=_Alignof(void *),
        .owned_offsets=&owned, .owned_count=1};
    OK(xrt_value_plan_new(scheduler->billing, &spec, &byte_plan));
    immediate_and_rollback(scheduler, frame, message);
    for (ByteWakeMode mode = BYTE_DELIVER; mode <= BYTE_EARLY; ++mode) {
        ByteReceiveProbe probe = {.message=message, .mode=mode};
        make_endpoints(frame, 0, &probe);
        uint64_t prior = xrt_sched_suspensions(scheduler);
        XrtTaskHandle provider = 0;
        OK(sched_spawn(scheduler, run_task, &probe, 1, NULL, 0, &probe.task));
        if (mode != BYTE_EARLY) OK(sched_spawn(scheduler, run_task, &probe, 2, NULL, 0, &provider));
        XrtTaskResult task_result;
        OK(xrt_sched_await(scheduler, probe.task, &task_result));
        CHECK(task_result.kind == (mode == BYTE_CANCEL ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
        CHECK(probe.stage == 3 && probe.frames_dropped == 1 && !probe.wait.operation);
        CHECK(xrt_sched_suspensions(scheduler) == prior + 1);
        CHECK(xr_signed_rc_read(&message->references) == -1);
        if (mode == BYTE_CANCEL)
            CHECK(try_send(probe.endpoints.sender, message) == XRT_SEND_FULL);
        if (provider) OK(xrt_sched_release(scheduler, provider));
        OK(xrt_sched_release(scheduler, probe.task));
        retire_endpoints(&probe);
    }
    xrt_managed_drop(message);
    xrt_value_plan_drop(byte_plan);
    OK(xrt_managed_frame_leave(root, frame));
    OK(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&types);
}

void channel_byte_suspend_cases(void) {
    const XrtSourceLocation source = {.path="byte_receive.xr", .path_length=15, .line=1, .column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&source, 1, &locations) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    XrtValueRoot owner = {0};
    CHECK(run_embedded_with(locations, &failure, run_probes, NULL, &owner) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&owner));
    xrt_locations_release(locations);
}
