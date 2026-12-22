/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_net_read.h"

static const uint8_t into_payload[] = {255, 128, 0, 65, 66, 0};

typedef struct IntoProbe {
    const XrtValuePlan *plan;
    XrtNativeTcpReadCall call;
    XrtNativeTcpReadWait tcp;
#ifdef XR_TEST_NET_READ_INTO_TLS
    XrtNativeStreamReadWait stream;
#endif
    XrtNetReadInto *into;
    XrtNetReadResult result;
    void (*armed)(void *);
    void *peer;
    bool parked;
} IntoProbe;

static void drop_into_probe(void *data) {
    IntoProbe *probe = data;
#ifdef XR_TEST_NET_READ_INTO_TLS
    xrt_native_net_stream_read_drop(&probe->stream);
#else
    xrt_native_net_tcp_read_drop(&probe->tcp);
#endif
}

static XrtTaskStep settle_into_probe(IntoProbe *probe);

static XrtTaskStep resume_into_probe(void *data, XrtTaskResult wake) {
    IntoProbe *probe = data;
#ifdef XR_TEST_NET_READ_INTO_TLS
    xrt_native_net_stream_read_resume(&probe->stream, wake);
#else
    xrt_native_net_tcp_read_resume(&probe->tcp, wake);
#endif
    return settle_into_probe(probe);
}

static XrtTaskStep settle_into_probe(IntoProbe *probe) {
#ifdef XR_TEST_NET_READ_INTO_TLS
    XrtTaskHandle ready = probe->stream.ready;
#else
    XrtTaskHandle ready = probe->tcp.ready;
#endif
    if (ready) {
        if (ready == XRT_TASK_PARKED && !probe->parked) {
            probe->parked = true;
            if (probe->armed) probe->armed(probe->peer);
        }
        return (XrtTaskStep){.wait_for=ready,.resume=resume_into_probe,.frame=probe,
            .drop_frame=drop_into_probe,.wait_source=1};
    }
#ifdef XR_TEST_NET_READ_INTO_TLS
    CHECK(xrt_net_stream_read_collect(&probe->stream, &probe->result) == XRT_MANAGED_OK);
#else
    CHECK(xrt_net_tcp_read_collect(&probe->tcp, &probe->result) == XRT_MANAGED_OK);
#endif
    return (XrtTaskStep){.result=probe->result.cancellation};
}

static XrtTaskStep start_into_probe(void *data, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    IntoProbe *probe = data;
#ifdef XR_TEST_NET_READ_INTO_TLS
    CHECK(xrt_net_stream_read_begin_reserved(&probe->stream, &probe->call,
        probe->plan, &probe->into->pending, 1) == XRT_MANAGED_OK);
#else
    CHECK(xrt_net_tcp_read_begin_reserved(&probe->tcp, &probe->call,
        probe->plan, &probe->into->pending, 1) == XRT_MANAGED_OK);
#endif
    return settle_into_probe(probe);
}

/* A callee that was lent the binding publishes while its caller is still
 * parked; a reader of its own binding publishes after it resumed. */
static int64_t receive_into_probe(XrtManagedRoot *root, XrtManagedFrame **frame, XrtManagedHeader *owner,
    const XrtValuePlan *plan, int64_t maximum, bool lent, void (*armed)(void *), void *peer) {
    XrtNetReadInto into = {0};
    XrtPlace place = {.frame=*frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    CHECK(xrt_net_read_into_prepare(&into, place, maximum) == XRT_MANAGED_OK);
    IntoProbe probe = {.plan=plan,.call={.connection=owner,.maximum=into.maximum},
        .into=&into,.armed=armed,.peer=peer};
    XrtManagedFrame *detached = NULL;
    CHECK(xrt_managed_frame_park(root, *frame, &detached) == XRT_MANAGED_OK);
    *frame = NULL;
    XrtTaskHandle task = NULL;
    XrtTaskResult completion = {0};
    XrtScheduler *scheduler = xrt_execution_tasks();
    CHECK(xrt_sched_spawn(scheduler, start_into_probe, &probe, 0, NULL, 0, &task) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(scheduler, task, &completion) == XRT_MANAGED_OK && completion.kind == XRT_TASK_VALUE);
    CHECK(xrt_sched_release(scheduler, task) == XRT_MANAGED_OK);
    if (armed) CHECK(probe.parked);
    CHECK(xrt_net_read_into_publish(&into, (XrtPlace){.frame=place.frame,.slot=0,.nulls=XRT_PLACE_NULLABLE},
        &probe.result) == XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(scheduler->billing, 0);
    if (lent) CHECK(xrt_net_read_into_publish(&into, place, &probe.result) == XRT_MANAGED_OK);
    XrtManagedFrameLocations resumed = {0};
    xrt_managed_frame_resume(root, &detached, &resumed);
    CHECK(!detached);
    place.frame = *frame = resumed.frame;
    if (!lent) CHECK(xrt_net_read_into_publish(&into, place, &probe.result) == XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(scheduler->billing, SIZE_MAX);
    const int64_t actual = probe.result.count;
    xrt_net_read_result_drop(&probe.result);
    xrt_net_read_into_drop(&into);
    return actual;
}

static const XrtArrayBacking *read_into_bytes(XrtManagedFrame *frame) {
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &owner) == XRT_MANAGED_OK);
    CHECK(xrt_backing_array_matches(owner, XRT_BACKING_ARRAY_U8));
    return (const XrtArrayBacking *)owner;
}

static void check_native_read_into(XrtManagedHeader *owner, const XrtValuePlan *plan,
    void (*armed)(void *), void *peer) {
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    const XrtBackingTypes *types = NULL;
    CHECK(xrt_native_values_backings(xrt_value_root_active(), &types) == XRT_MANAGED_OK);
    const uint8_t before[] = {9, 8, 7, 6, 5, 4, 3, 2};
    CHECK(SLOT_INTO(frame, 0, xrt_array_backing_u8_create(types, before, sizeof(before), sizeof(before), &slot_out)) == XRT_MANAGED_OK);
    const XrtArrayBacking *initial = read_into_bytes(frame);
    XrtManagedHeader *alias = (XrtManagedHeader *)initial;
    CHECK(xrt_managed_retain(alias));

    XrtBillingOwner *billing = xrt_execution_tasks()->billing;
    XrtNetReadInto refused = {0};
    const XrtPlace place = {.frame=frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_net_read_into_prepare(&refused, place, 3) == XRT_MANAGED_OOM && !refused.prepared &&
        !refused.original && !refused.pending);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(receive_into_probe(root, &frame, owner, plan, 0, false, NULL, NULL) == -1);
    int64_t code = 0;
    CHECK(xrt_connect_socket_last_code(owner, plan, &code) == XRT_MANAGED_OK && code == XR_NETERR_INVALID);
    bool set = false;
    CHECK(xrt_connect_socket_set_deadline(owner, plan, (int64_t)xr_time_monotonic_ms(), 0, &set) ==
        XRT_MANAGED_OK && set);
    CHECK(receive_into_probe(root, &frame, owner, plan, 3, true, NULL, NULL) == -1);
    CHECK(xrt_connect_socket_last_code(owner, plan, &code) == XRT_MANAGED_OK && code == XR_NETERR_TIMEOUT);
    CHECK(read_into_bytes(frame) == initial && initial->length == sizeof(before) &&
        !memcmp(initial->elements, before, sizeof(before)));
    CHECK(xrt_connect_socket_set_deadline(owner, plan, 0, 0, &set) == XRT_MANAGED_OK && set);

    size_t total = 0;
    unsigned turn = 0;
    const XrtArrayBacking *reused = NULL;
    while (total < sizeof(into_payload)) {
        int64_t count = receive_into_probe(root, &frame, owner, plan, 3, turn++ < 2, total ? NULL : armed, peer);
        const XrtArrayBacking *current = read_into_bytes(frame);
        CHECK(count > 0 && count <= 3 && (uint64_t)count <= sizeof(into_payload) - total);
        CHECK(current != initial && current->capacity == sizeof(before) && current->length == (size_t)count &&
            !memcmp(current->elements, into_payload + total, (size_t)count));
        if (total) CHECK(reused == current);
        reused = current;
        total += (size_t)count;
    }
    CHECK(initial->length == sizeof(before) && !memcmp(initial->elements, before, sizeof(before)));
    xrt_managed_drop(alias);
    CHECK(receive_into_probe(root, &frame, owner, plan, 3, true, NULL, NULL) == 0);
    CHECK(read_into_bytes(frame) == reused && reused->capacity == sizeof(before) && !reused->length);
    CHECK(xrt_connect_socket_last_code(owner, plan, &code) == XRT_MANAGED_OK && code == XR_NETERR_NONE);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}
