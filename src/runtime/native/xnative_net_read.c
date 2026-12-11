/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_net_read.h"
#include "base/xchecks.h"
#include "base/xsigned_rc.h"
#include "xnative_array_backing.h"
#include "xnative_task_record.h"

typedef struct XrtNativeTcpReadRequest {
    XrtBillingOwner *billing;
    XrtScheduler *scheduler;
    XrtTcpRead *read;
    XrtManagedHeader *array;
    XrtTaskResult cancellation;
    size_t maximum;
    uint32_t source;
} XrtNativeTcpReadRequest;

/* Reserve independently owned bytes before the provider is allowed to read.
 * A staging frame lends its single Array owner to the continuation. */
XR_FUNC XrtManagedStatus xrt_net_read_reserve(XrtValueRoot *values, size_t capacity, XrtManagedHeader **empty) {
    XrtManagedRoot *root = NULL;
    const XrtBackingTypes *types = NULL;
    XrtManagedFrame *staging = NULL;
    XrtManagedStatus status = xrt_native_managed_root_checked(&root);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(values, &types);
    if (status == XRT_MANAGED_OK) status = xrt_managed_frame_enter(root, 1, &staging);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_array_backing_u8_create(staging, 0, types, NULL, 0, capacity);
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_take(staging, 0, empty);
    XR_CHECK(xrt_managed_frame_leave(root, staging) == XRT_MANAGED_OK, "the read staging frame is complete");
    return status;
}

XR_FUNC XrtManagedStatus xrt_net_read_storage(XrtValueRoot *values, XrtBillingOwner *billing, size_t maximum,
    XrtManagedHeader **provided, XrtManagedHeader **empty) {
    if (!provided) return xrt_net_read_reserve(values, maximum, empty);
    XrtManagedHeader *owner = *provided;
    if (!empty || *empty || !xrt_backing_array_matches(owner, XRT_BACKING_ARRAY_U8) ||
        owner->ops->billing != billing) return XRT_MANAGED_ARGUMENT;
    const XrtArrayBacking *bytes = (const XrtArrayBacking *)owner;
    if (bytes->capacity < maximum || bytes->length) return XRT_MANAGED_ARGUMENT;
    if (!xr_signed_rc_unique(&owner->references)) return XRT_MANAGED_REFCOUNT;
    *empty = owner;
    *provided = NULL;
    return XRT_MANAGED_OK;
}

XR_FUNC void xrt_net_read_result_drop(XrtNetReadResult *result) {
    if (!result) return;
    xrt_managed_drop(result->array);
    *result = (XrtNetReadResult){0};
}

XR_FUNC XrtManagedStatus xrt_net_read_prepare(const XrtNativeFileResult *output, size_t temporary,
    XrtHostNullablePlaces *places) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_active());
    const XrtHostNullableSlots slots = {output->frame, output->destination, output->temporary, output->offset, temporary};
    XrtManagedStatus status = root ? xrt_host_nullable_prepare(&slots, root, places) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK && places->current && !xrt_backing_array_matches(places->current, XRT_BACKING_ARRAY_U8))
        status = XRT_MANAGED_ARGUMENT;
    return status;
}

XR_FUNC XrtManagedStatus xrt_net_read_stage(const XrtHostNullablePlaces *places, XrtManagedHeader **owned, size_t count) {
    XrtArrayBacking *array = (XrtArrayBacking *)*owned;
    if (!count || count > array->capacity) return XRT_MANAGED_BOUNDS;
    array->length = count;
    return xrt_managed_slot_adopt(places->temporary.frame, places->temporary.slot, owned);
}

XR_FUNC void xrt_net_read_publish(const XrtHostNullablePlaces *places, bool present, uint32_t source) {
    XrtManagedStatus status = xrt_host_nullable_publish(places, present);
    if (status != XRT_MANAGED_OK) {
        XR_CHECK(xrt_managed_slot_drop(places->temporary.frame, places->temporary.slot) == XRT_MANAGED_OK,
            "a rejected read publication retires its staging slot");
        xrt_native_managed_failure(status, source);
    }
}

static void tcp_read_request_drop(XrtNativeTcpReadRequest *request) {
    XrtBillingOwner *billing = request->billing;
    xrt_tcp_read_drop(&request->read);
    xrt_managed_drop(request->array);
    xrt_managed_metadata_free(billing, request, sizeof(*request));
    xrt_billing_owner_drop(billing);
}

static XrtTaskHandle tcp_read_step(XrtNativeTcpReadRequest *request, XrtTaskResult wake) {
    XrtArrayBacking *array = (XrtArrayBacking *)request->array;
    return xrt_tcp_read_step(request->read, array->elements, request->maximum, wake, request->source);
}

XR_FUNC XrtManagedStatus xrt_net_tcp_read_begin_reserved(XrtNativeTcpReadWait *wait,
    const XrtNativeTcpReadCall *call, const XrtValuePlan *plan, XrtManagedHeader **provided, uint32_t source) {
    if (!wait || wait->request || wait->ready || wait->rejected_limit || !call || !call->connection ||
        call->deadline_ms < 0 || !xrt_class_backing_matches(call->connection, plan)) return XRT_MANAGED_ARGUMENT;
    XrtValueRoot *values = xrt_value_root_active();
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!values || values->implicit || !scheduler) return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_connect_io_billing(call->connection, plan, billing)) return XRT_MANAGED_ARGUMENT;
    if (call->maximum <= 0) {
        status = xrt_connect_socket_record_invalid(call->connection, plan);
        wait->rejected_limit = status == XRT_MANAGED_OK;
        return status;
    }
    const size_t capacity = (size_t)call->maximum;
    if ((uint64_t)capacity != (uint64_t)call->maximum) return XRT_MANAGED_OVERFLOW;

    void *memory = NULL;
    status = xrt_managed_metadata_allocate(billing, sizeof(XrtNativeTcpReadRequest), &memory);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtNativeTcpReadRequest));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtNativeTcpReadRequest *request = memory;
    *request = (XrtNativeTcpReadRequest){.billing=billing,.scheduler=scheduler,.source=source,.maximum=capacity};
    if (xrt_sched_cancel_due(scheduler) && xrt_native_task_take_cancel(source, &request->cancellation)) {
        wait->request = request;
        return XRT_MANAGED_OK;
    }

    XrtNetPoller *poller = NULL;
    status = xrt_net_read_storage(values, billing, capacity, provided, &request->array);
    if (status == XRT_MANAGED_OK) status = xrt_net_poller_for_execution(scheduler, billing, &poller);
    if (status == XRT_MANAGED_OK)
        status = xrt_tcp_read_begin_billed(&request->read, poller, call->connection, plan, (uint64_t)call->deadline_ms, billing);
    if (status != XRT_MANAGED_OK) {
        tcp_read_request_drop(request);
        return status;
    }
    wait->request = request;
    wait->ready = tcp_read_step(request, (XrtTaskResult){0});
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_net_tcp_read_begin(XrtNativeTcpReadWait *wait, const XrtNativeTcpReadCall *call,
    const XrtValuePlan *plan, uint32_t source) {
    return xrt_net_tcp_read_begin_reserved(wait, call, plan, NULL, source);
}

XRAY_API XrtManagedStatus xrt_native_net_tcp_read_begin(XrtNativeTcpReadWait *wait, const XrtNativeTcpReadCall *call,
    uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return status == XRT_MANAGED_OK ? xrt_net_tcp_read_begin(wait, call, plan, source) : status;
}

XRAY_API XrtManagedStatus xrt_native_net_tcp_read_into_begin(XrtNativeTcpReadWait *wait, XrtNetReadInto *into,
    const XrtNativeTcpReadCall *call, uint32_t source) {
    if (!call || !into || !into->prepared) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *plan = NULL;
    XrtNativeTcpReadCall input = *call;
    input.maximum = into->maximum;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return status == XRT_MANAGED_OK ? xrt_net_tcp_read_begin_reserved(wait, &input, plan, &into->pending, source) : status;
}

XRAY_API int64_t xrt_native_net_tcp_read_into_finish(XrtNativeTcpReadWait *wait, XrtNetReadInto *into,
    XrtPlace place, size_t temporary, uint32_t source) {
    XrtNetReadResult result = {0};
    XrtManagedStatus status = xrt_net_tcp_read_collect(wait, &result);
    return xrt_net_read_into_finish(into, place, temporary, &result, status, source);
}

XRAY_API void xrt_native_net_tcp_read_resume(XrtNativeTcpReadWait *wait, XrtTaskResult wake) {
    XR_CHECK(wait && wait->request && wait->ready && wait->request->scheduler == xrt_execution_tasks(),
        "resume an owned native TCP read in its execution");
    wait->ready = tcp_read_step(wait->request, wake);
}

XRAY_API void xrt_native_net_tcp_read_drop(XrtNativeTcpReadWait *wait) {
    if (!wait) return;
    XrtNativeTcpReadRequest *request = wait->request;
    *wait = (XrtNativeTcpReadWait){0};
    if (request) tcp_read_request_drop(request);
}

XR_FUNC XrtManagedStatus xrt_net_tcp_read_collect(XrtNativeTcpReadWait *wait, XrtNetReadResult *result) {
    if (!wait || wait->ready || !result || result->array) return XRT_MANAGED_ARGUMENT;
    if (wait->rejected_limit && !wait->request) {
        *wait = (XrtNativeTcpReadWait){0};
        *result = (XrtNetReadResult){.count=-1};
        return XRT_MANAGED_OK;
    }
    XrtNativeTcpReadRequest *request = wait->request;
    if (!request || request->scheduler != xrt_execution_tasks()) return XRT_MANAGED_ARGUMENT;
    XrtTcpReadResult actual = {.cancellation=request->cancellation};
    XrtManagedStatus status = XRT_MANAGED_OK;
    int64_t count = -1;
    if (actual.cancellation.kind != XRT_TASK_CANCELLED) {
        status = xrt_tcp_read_finish(&request->read, &actual);
        if (status == XRT_MANAGED_OK && actual.outcome == XRT_TCP_READ_BYTES) count = (int64_t)actual.count;
        else if (status == XRT_MANAGED_OK && actual.outcome == XRT_TCP_READ_EOF) count = 0;
    }
    if (status == XRT_MANAGED_OK) {
        *result = (XrtNetReadResult){.array=request->array,.count=count,.cancellation=actual.cancellation};
        request->array = NULL;
    }
    xrt_native_net_tcp_read_drop(wait);
    return status;
}

XRAY_API void xrt_native_net_tcp_read_finish(XrtNativeTcpReadWait *wait, const XrtNativeFileResult *output,
    size_t temporary_owner_offset, uint32_t source) {
    if (!output) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtHostNullablePlaces places = {0};
    XrtNetReadResult result = {0};
    XrtManagedStatus status = xrt_net_tcp_read_collect(wait, &result);
    const XrtTaskResult cancellation = result.cancellation;
    if (status == XRT_MANAGED_OK && cancellation.kind != XRT_TASK_CANCELLED)
        status = xrt_net_read_prepare(output, temporary_owner_offset, &places);
    const bool present = status == XRT_MANAGED_OK && result.count > 0 && cancellation.kind != XRT_TASK_CANCELLED;
    if (present) status = xrt_net_read_stage(&places, &result.array, (size_t)result.count);
    xrt_net_read_result_drop(&result);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    xrt_native_task_check_result(cancellation, source);
    xrt_net_read_publish(&places, present, source);
}

static XrtTaskHandle udp_receive_step(XrtNativeUdpReceiveWait *wait, XrtTaskResult wake) {
    XrtArrayBacking *bytes = (XrtArrayBacking *)wait->scratch;
    return xrt_udp_receive_step(wait->operation, bytes->elements, wait->capacity, wake, wait->source);
}

XR_FUNC XrtManagedStatus xrt_net_udp_receive_into_begin(XrtNativeUdpReceiveWait *wait, XrtNetReadInto *into,
    const XrtNativeTcpReadCall *call, const XrtValuePlan *plan, uint32_t source) {
    if (!wait || wait->operation || wait->scratch || wait->ready || wait->rejected ||
        wait->cancellation.kind == XRT_TASK_CANCELLED || !into || !into->prepared || !call ||
        call->deadline_ms < 0 || !xrt_class_backing_matches(call->connection, plan)) return XRT_MANAGED_ARGUMENT;
    XrtValueRoot *values = xrt_value_root_active();
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!values || values->implicit || !scheduler) return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_connect_io_billing(call->connection, plan, billing)) return XRT_MANAGED_ARGUMENT;
    if (into->maximum <= 0) {
        status = xrt_connect_socket_record_invalid(call->connection, plan);
        wait->rejected = status == XRT_MANAGED_OK;
        return status;
    }
    if (xrt_sched_cancel_due(scheduler) && xrt_native_task_take_cancel(source, &wait->cancellation))
        return XRT_MANAGED_OK;
    XrtNetPoller *poller = NULL;
    const size_t capacity = (size_t)into->maximum;
    if ((uint64_t)capacity != (uint64_t)into->maximum) return XRT_MANAGED_OVERFLOW;
    status = xrt_net_poller_for_execution(scheduler, billing, &poller);
    if (status == XRT_MANAGED_OK)
        status = xrt_net_read_storage(values, billing, capacity, &into->pending, &wait->scratch);
    if (status == XRT_MANAGED_OK)
        status = xrt_udp_receive_begin(&wait->operation, poller, call->connection, plan, capacity, (uint64_t)call->deadline_ms);
    if (status != XRT_MANAGED_OK) {
        xrt_native_net_udp_receive_drop(wait);
        return status;
    }
    wait->capacity = capacity;
    wait->source = source;
    wait->ready = udp_receive_step(wait, (XrtTaskResult){0});
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_net_udp_receive_into_begin(XrtNativeUdpReceiveWait *wait, XrtNetReadInto *into,
    const XrtNativeTcpReadCall *call, uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return status == XRT_MANAGED_OK ? xrt_net_udp_receive_into_begin(wait, into, call, plan, source) : status;
}

XRAY_API void xrt_native_net_udp_receive_resume(XrtNativeUdpReceiveWait *wait, XrtTaskResult wake) {
    XR_CHECK(wait && wait->ready && wait->scratch && wait->operation, "resume a pending UDP receive");
    wait->ready = udp_receive_step(wait, wake);
}

XRAY_API void xrt_native_net_udp_receive_drop(XrtNativeUdpReceiveWait *wait) {
    if (!wait) return;
    xrt_datagram_drop(&wait->operation);
    xrt_managed_drop(wait->scratch);
    *wait = (XrtNativeUdpReceiveWait){0};
}

XRAY_API int64_t xrt_native_net_udp_receive_into_finish(XrtNativeUdpReceiveWait *wait, XrtNetReadInto *into,
    XrtPlace place, size_t temporary, uint32_t source) {
    if (!wait || wait->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtDatagramResult packet = {.count=-1,.cancellation=wait->cancellation};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (!wait->rejected && packet.cancellation.kind != XRT_TASK_CANCELLED)
        status = xrt_datagram_finish(&wait->operation, &packet);
    XrtNetReadResult result = {.count=packet.count,.array=wait->scratch,.cancellation=packet.cancellation};
    wait->scratch = NULL;
    xrt_native_net_udp_receive_drop(wait);
    return xrt_net_read_into_finish(into, place, temporary, &result, status, source);
}

#include "xnative_net_read_into.inc.c"
