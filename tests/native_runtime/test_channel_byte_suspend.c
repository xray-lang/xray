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

static void check_value(const ByteReceiveProbe *probe, XrtManagedHeader *owned) {
    CHECK(owned == probe->message && xrt_backing_array_matches(owned, XRT_BACKING_ARRAY_U8));
    const XrtArrayBacking *array = (const XrtArrayBacking *)owned;
    CHECK(array->length == sizeof(bytes) && memcmp(xrt_array_elements(array), bytes, sizeof(bytes)) == 0);
    CHECK(xr_signed_rc_read(&owned->references) == -2);
    xrt_managed_drop(owned);
    CHECK(xr_signed_rc_read(&probe->message->references) == -1);
}

static void make_endpoints(XrtManagedFrame *frame, int64_t capacity, ByteReceiveProbe *empty) {
    OK(xrt_native_channel_new_checked(frame, 0, capacity, XRT_VALUE_ARRAY_U8, 1));
    OK(xrt_managed_slot_take(frame, 0, &empty->endpoints.sender));
    OK(xrt_managed_slot_take(frame, 1, &empty->endpoints.receiver));
}

static void retire_endpoints(ByteReceiveProbe *probe) {
    xrt_managed_drop(probe->endpoints.sender);
    xrt_managed_drop(probe->endpoints.receiver);
    probe->endpoints = (XrtChannelPair){0};
}

static void immediate_and_rollback(XrtScheduler *scheduler, XrtManagedFrame *frame,
    XrtManagedHeader *message, XrtManagedHeader *foreign) {
    ByteReceiveProbe probe = {.message=message};
    make_endpoints(frame, 1, &probe);
    XrtManagedHeader *value = NULL;
    XrtChannelResult result;
    CHECK(xrt_channel_array_u8_recv_begin(scheduler, foreign, &probe.wait,
        &value, &result) == XRT_MANAGED_ARGUMENT && !probe.wait.operation && !value);
    CHECK(xrt_channel_array_u8_recv_begin(scheduler, probe.endpoints.sender, &probe.wait,
        &value, &result) == XRT_MANAGED_ARGUMENT && !probe.wait.operation && !value);
    CHECK(xrt_native_channel_array_u8_try_send(probe.endpoints.sender, message, 1) == 0);
    OK(xrt_channel_close(probe.endpoints.sender));
    xrt_billing_owner_fail_after(scheduler->billing, 0);
    OK(xrt_channel_array_u8_recv_begin(scheduler, probe.endpoints.receiver, &probe.wait, &value, &result));
    CHECK(!probe.wait.operation && !probe.wait.ready && result == XRT_CHANNEL_VALUE);
    check_value(&probe, value);
    value = NULL;
    OK(xrt_channel_array_u8_recv_begin(scheduler, probe.endpoints.receiver, &probe.wait, &value, &result));
    CHECK(!probe.wait.operation && !probe.wait.ready && result == XRT_CHANNEL_CLOSED && !value);
    xrt_billing_owner_fail_after(scheduler->billing, SIZE_MAX);
    retire_endpoints(&probe);

    make_endpoints(frame, 0, &probe);
    XrtBillingStats before = xrt_billing_owner_stats(scheduler->billing);
    xrt_billing_owner_fail_after(scheduler->billing, 0);
    CHECK(xrt_channel_array_u8_recv_begin(scheduler, probe.endpoints.receiver, &probe.wait,
        &value, &result) == XRT_MANAGED_OOM && !probe.wait.operation && !probe.wait.ready && !value);
    xrt_billing_owner_fail_after(scheduler->billing, SIZE_MAX);
    CHECK(xrt_native_channel_array_u8_try_send(probe.endpoints.sender, message, 1) == 1);
    OK(xrt_channel_array_u8_recv_begin(scheduler, probe.endpoints.receiver, &probe.wait, &value, &result));
    CHECK(probe.wait.operation && probe.wait.ready == XRT_TASK_PARKED && !value);
    CHECK(xrt_channel_wait_cancel(probe.wait.operation));
    CHECK(!xrt_channel_wait_cancel(probe.wait.operation));
    OK(xrt_channel_array_u8_recv_finish(&probe.wait, &value, &result));
    CHECK(!probe.wait.operation && !probe.wait.ready && !value && result == XRT_CHANNEL_CANCELLED);
    OK(xrt_channel_array_u8_recv_begin(scheduler, probe.endpoints.receiver, &probe.wait, &value, &result));
    CHECK(probe.wait.ready == XRT_TASK_PARKED && probe.wait.operation);
    xrt_native_channel_i64_wait_drop(&probe.wait);
    CHECK(!probe.wait.operation && !probe.wait.ready);
    CHECK(xrt_native_channel_array_u8_try_send(probe.endpoints.sender, message, 1) == 1);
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
    XrtManagedHeader *value = NULL;
    XrtChannelResult result;
    CHECK(dependency.kind == (probe->mode == BYTE_CANCEL ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    if (probe->mode == BYTE_DROP) {
        CHECK(xr_signed_rc_read(&probe->message->references) == -2);
    } else {
        XrtManagedHeader *occupied = probe->message;
        CHECK(xrt_channel_array_u8_recv_finish(&probe->wait, &occupied, &result) == XRT_MANAGED_ARGUMENT &&
            occupied == probe->message && probe->wait.operation);
        OK(xrt_channel_array_u8_recv_finish(&probe->wait, &value, &result));
        CHECK(!probe->wait.operation && !probe->wait.ready);
        if (probe->mode == BYTE_DELIVER || probe->mode == BYTE_EARLY) {
            CHECK(result == XRT_CHANNEL_VALUE);
            check_value(probe, value);
            value = NULL;
        } else {
            CHECK(!value && result == (probe->mode == BYTE_CLOSE ? XRT_CHANNEL_CLOSED : XRT_CHANNEL_CANCELLED));
        }
        CHECK(xrt_channel_array_u8_recv_finish(&probe->wait, &value, &result) == XRT_MANAGED_ARGUMENT);
    }
    probe->stage = 3;
    return (XrtTaskStep){.result=dependency};
}

static XrtTaskStep run_task(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)args;
    ByteReceiveProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtManagedHeader *value = NULL;
    XrtChannelResult result;
    CHECK(!count);
    if (role == 1) {
        CHECK(!probe->stage);
        OK(xrt_channel_array_u8_recv_begin(scheduler, probe->endpoints.receiver, &probe->wait, &value, &result));
        CHECK(probe->wait.operation && probe->wait.ready == XRT_TASK_PARKED && !value);
        CHECK(xrt_channel_array_u8_recv_finish(&probe->wait, &value, &result) == XRT_MANAGED_ARGUMENT);
        probe->stage = 1;
        if (probe->mode == BYTE_EARLY) {
            CHECK(xrt_park_phase(atomic_load_explicit(&probe->task->park, memory_order_acquire)) == XRT_PARK_ARMED);
            CHECK(xrt_native_channel_array_u8_try_send(probe->endpoints.sender, probe->message, 1) == 0);
            CHECK(xrt_park_phase(atomic_load_explicit(&probe->task->park, memory_order_acquire)) == XRT_PARK_WOKEN);
            probe->stage = 2;
        }
        return (XrtTaskStep){.wait_for=probe->wait.ready, .resume=continue_receive,
            .frame=probe, .drop_frame=drop_frame, .wait_source=1};
    }
    CHECK(role == 2 && probe->stage == 1);
    CHECK(xrt_park_phase(atomic_load_explicit(&probe->task->park, memory_order_acquire)) == XRT_PARK_PARKED);
    if (probe->mode == BYTE_CANCEL) {
        OK(xrt_sched_cancel(scheduler, probe->task, 1));
    } else if (probe->mode == BYTE_CLOSE) {
        OK(xrt_channel_close(probe->endpoints.sender));
    } else {
        CHECK(xrt_native_channel_array_u8_try_send(probe->endpoints.sender, probe->message, 1) == 0);
    }
    CHECK(xrt_channel_array_u8_recv_finish(&probe->wait, &value, &result) == XRT_MANAGED_ARGUMENT && !value);
    CHECK(probe->stage == 1);
    probe->stage = 2;
    return (XrtTaskStep){0};
}

static void run_probes(void *context) {
    XrtManagedHeader *foreign = context;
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
    OK(xrt_managed_frame_enter(root, 3, &frame));
    OK(xrt_array_backing_u8_create(frame, 2, &types, bytes, sizeof(bytes), sizeof(bytes)));
    OK(xrt_managed_slot_take(frame, 2, &message));
    immediate_and_rollback(scheduler, frame, message, foreign);
    for (ByteWakeMode mode = BYTE_DELIVER; mode <= BYTE_EARLY; ++mode) {
        ByteReceiveProbe probe = {.message=message, .mode=mode};
        make_endpoints(frame, 0, &probe);
        uint64_t prior = xrt_sched_suspensions(scheduler);
        XrtTaskHandle provider = 0;
        OK(xrt_sched_spawn(scheduler, run_task, &probe, 1, NULL, 0, &probe.task));
        if (mode != BYTE_EARLY) OK(xrt_sched_spawn(scheduler, run_task, &probe, 2, NULL, 0, &provider));
        XrtTaskResult task_result;
        OK(xrt_sched_await(scheduler, probe.task, &task_result));
        CHECK(task_result.kind == (mode == BYTE_CANCEL ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
        CHECK(probe.stage == 3 && probe.frames_dropped == 1 && !probe.wait.operation);
        CHECK(xrt_sched_suspensions(scheduler) == prior + 1);
        CHECK(xr_signed_rc_read(&message->references) == -1);
        if (mode == BYTE_CANCEL)
            CHECK(xrt_native_channel_array_u8_try_send(probe.endpoints.sender, message, 1) == 1);
        if (provider) OK(xrt_sched_release(scheduler, provider));
        OK(xrt_sched_release(scheduler, probe.task));
        retire_endpoints(&probe);
    }
    xrt_managed_drop(message);
    OK(xrt_managed_frame_leave(root, frame));
    OK(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&types);
}

void channel_byte_suspend_cases(const XrtChannelTypes *foreign_types) {
    XrtChannelPair foreign = {0};
    XrtValuePlan *plan = NULL;
    const size_t offset = 0;
    const XrtValuePlanSpec spec = {.kind=XRT_VALUE_ARRAY_U8, .size=sizeof(void *), .alignment=_Alignof(void *),
        .owned_offsets=&offset, .owned_count=1};
    OK(xrt_value_plan_new(foreign_types->billing, &spec, &plan));
    OK(xrt_channel_new(foreign_types, plan, 0, 1, &foreign));
    const XrtSourceLocation source = {.path="byte_receive.xr", .path_length=15, .line=1, .column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&source, 1, &locations) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    XrtValueRoot owner = {0};
    CHECK(xrt_run_embedded_owned(locations, &failure, run_probes, foreign.receiver, &owner) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&owner));
    xrt_locations_release(locations);
    xrt_managed_drop(foreign.sender);
    xrt_managed_drop(foreign.receiver);
    xrt_value_plan_drop(plan);
}
