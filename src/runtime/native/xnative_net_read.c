/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_net_read.h"
#include "base/xchecks.h"
#include "xnative_array_backing.h"
#include "xnative_task_record.h"

typedef struct XrtNativeTcpReadRequest {
    XrtBillingOwner *billing;
    XrtScheduler *scheduler;
    XrtTcpRead *read;
    XrtManagedHeader *array;
    XrtTaskResult cancellation;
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
    return xrt_tcp_read_step(request->read, array->elements, array->capacity, wake, request->source);
}

XR_FUNC XrtManagedStatus xrt_net_tcp_read_begin(XrtNativeTcpReadWait *wait, const XrtNativeTcpReadCall *call,
    const XrtValuePlan *plan, uint32_t source) {
    if (!wait || wait->request || wait->ready || wait->rejected_limit || !call || !call->connection ||
        call->deadline_ms < 0 || !xrt_class_backing_matches(call->connection, plan)) return XRT_MANAGED_ARGUMENT;
    XrtValueRoot *values = xrt_value_root_active();
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!values || values->implicit || !scheduler) return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (call->connection->ops->billing != billing) return XRT_MANAGED_ARGUMENT;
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
    *request = (XrtNativeTcpReadRequest){.billing=billing,.scheduler=scheduler,.source=source};
    if (xrt_sched_cancel_due(scheduler) && xrt_native_task_take_cancel(source, &request->cancellation)) {
        wait->request = request;
        return XRT_MANAGED_OK;
    }

    XrtNetPoller *poller = NULL;
    status = xrt_net_read_reserve(values, capacity, &request->array);
    if (status == XRT_MANAGED_OK) status = xrt_net_poller_for_execution(scheduler, billing, &poller);
    if (status == XRT_MANAGED_OK)
        status = xrt_tcp_read_begin(&request->read, poller, call->connection, plan, (uint64_t)call->deadline_ms);
    if (status != XRT_MANAGED_OK) {
        tcp_read_request_drop(request);
        return status;
    }
    wait->request = request;
    wait->ready = tcp_read_step(request, (XrtTaskResult){0});
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_net_tcp_read_begin(XrtNativeTcpReadWait *wait, const XrtNativeTcpReadCall *call,
    uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return status == XRT_MANAGED_OK ? xrt_net_tcp_read_begin(wait, call, plan, source) : status;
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

XRAY_API void xrt_native_net_tcp_read_finish(XrtNativeTcpReadWait *wait, const XrtNativeFileResult *output,
    size_t temporary_owner_offset, uint32_t source) {
    if (wait && wait->rejected_limit && !wait->request && !wait->ready && output) {
        *wait = (XrtNativeTcpReadWait){0};
        XrtHostNullablePlaces places = {0};
        XrtManagedStatus status = xrt_net_read_prepare(output, temporary_owner_offset, &places);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
        xrt_net_read_publish(&places, false, source);
        return;
    }
    if (!wait || !wait->request || wait->ready || !output || wait->request->scheduler != xrt_execution_tasks())
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtNativeTcpReadRequest *request = wait->request;
    XrtTcpReadResult result = {.cancellation=request->cancellation};
    if (result.cancellation.kind == XRT_TASK_CANCELLED) {
        xrt_native_net_tcp_read_drop(wait);
        xrt_native_task_check_result(result.cancellation, source);
        return;
    }
    XrtHostNullablePlaces places = {0};
    XrtManagedStatus status = xrt_net_read_prepare(output, temporary_owner_offset, &places);
    if (status == XRT_MANAGED_OK) status = xrt_tcp_read_finish(&request->read, &result);
    const bool present = status == XRT_MANAGED_OK && result.outcome == XRT_TCP_READ_BYTES;
    if (present) status = xrt_net_read_stage(&places, &request->array, result.count);
    xrt_native_net_tcp_read_drop(wait);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    xrt_native_task_check_result(result.cancellation, source);
    xrt_net_read_publish(&places, present, source);
}
