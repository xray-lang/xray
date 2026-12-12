/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_net_read.h"
#include "base/xchecks.h"
#include "xnative_array_backing.h"
#include "xnative_task_record.h"
#include "xnative_status.h"

typedef struct XrtNativeTcpReadRequest {
    XrtBillingOwner *billing;
    XrtScheduler *scheduler;
    XrtTcpRead *read;
    XrtManagedHeader *array;
    XrtTaskResult cancellation;
    uint32_t source;
} XrtNativeTcpReadRequest;

/* Reserve independently owned bytes before the provider is allowed to read. */
XR_FUNC XrtManagedStatus xrt_net_read_reserve(XrtValueRoot *values, size_t capacity, XrtManagedHeader **empty) {
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(values, &types);
    return status == XRT_MANAGED_OK ? xrt_array_backing_u8_create(types, NULL, 0, capacity, empty) : status;
}

XR_FUNC XrtManagedStatus xrt_net_read_take(XrtManagedHeader **owned, size_t count, XrtManagedHeader **empty) {
    XRT_PROVEN(owned && *owned && empty && !*empty, "a received Array moves into an empty output");
    XrtArrayBacking *array = (XrtArrayBacking *)*owned;
    if (!count || count > array->capacity) return XRT_MANAGED_BOUNDS;
    array->length = count;
    *empty = *owned;
    *owned = NULL;
    return XRT_MANAGED_OK;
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
    XRT_PROVEN(wait && !wait->request && !wait->ready && call && call->connection &&
        xrt_class_backing_matches(call->connection, plan), "a TCP read starts from an empty wait with a connection");
    XRT_PROVEN(call->maximum > 0 && call->deadline_ms >= 0,
        "a governed TCP read passes a positive maximum and a non-negative deadline");
    const size_t capacity = (size_t)call->maximum;
    if ((uint64_t)capacity != (uint64_t)call->maximum) return XRT_MANAGED_OVERFLOW;
    XrtValueRoot *values = xrt_value_root_active();
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(values && !values->implicit && scheduler, "a TCP read runs inside a bound execution");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(call->connection->ops->billing == billing, "a TCP read uses a connection of its own execution");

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
    XRT_PROVEN(call, "a TCP read names its call");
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

XRAY_API XrtManagedHeader *xrt_native_net_tcp_read_finish(XrtNativeTcpReadWait *wait, uint32_t source) {
    XRT_PROVEN(wait && wait->request && !wait->ready && wait->request->scheduler == xrt_execution_tasks(),
        "a TCP read finishes a woken wait of its own execution");
    XrtNativeTcpReadRequest *request = wait->request;
    XrtTcpReadResult result = {.cancellation=request->cancellation};
    if (result.cancellation.kind == XRT_TASK_CANCELLED) {
        xrt_native_net_tcp_read_drop(wait);
        (void)xrt_native_task_result_status(result.cancellation, source);
        return NULL;
    }
    XrtManagedStatus status = xrt_tcp_read_finish(&request->read, &result);
    const bool present = status == XRT_MANAGED_OK && result.outcome == XRT_TCP_READ_BYTES;
    XrtManagedHeader *made = NULL;
    if (present) status = xrt_net_read_take(&request->array, result.count, &made);
    xrt_native_net_tcp_read_drop(wait);
    if (status != XRT_MANAGED_OK || result.cancellation.kind == XRT_TASK_CANCELLED) {
        xrt_managed_drop(made);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
        (void)xrt_native_task_result_status(result.cancellation, source);
        return NULL;
    }
    return made;
}
