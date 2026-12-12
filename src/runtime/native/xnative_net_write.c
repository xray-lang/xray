/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_connect.h"
#include "base/xchecks.h"
#include "xnative_array_backing.h"
#include "xnative_task_record.h"
#include "xnative_values.h"
#include "xray_native_string_value.h"
#include "xray_native_values.h"
#include <string.h>

static XrtTaskHandle native_tcp_write_step(XrtNativeTcpWriteWait *wait, XrtTaskResult wake) {
    const XrtArrayBacking *array = (const XrtArrayBacking *)wait->bytes;
    return xrt_tcp_write_step(wait->operation, array->elements, array->length, wake, wait->source);
}

XR_FUNC XrtManagedStatus xrt_net_write_capture(XrtNetWriteInput *input, XrtManagedHeader *connection,
    XrtManagedHeader *bytes, const XrtValuePlan *plan, uint32_t source) {
    if (!xrt_class_backing_matches(connection, plan) ||
        !xrt_backing_array_matches(bytes, XRT_BACKING_ARRAY_U8)) return XRT_MANAGED_ARGUMENT;
    const XrtArrayBacking *array = (const XrtArrayBacking *)bytes;
    if (array->length > (uint64_t)INT64_MAX) return XRT_MANAGED_OVERFLOW;
    XrtValueRoot *values = xrt_value_root_active();
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!values || values->implicit || !scheduler) return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_connect_io_billing(connection, plan, billing) || bytes->ops->billing != billing)
        return XRT_MANAGED_ARGUMENT;
    if (xrt_sched_cancel_due(scheduler) && xrt_native_task_take_cancel(source, &input->cancellation))
        return XRT_MANAGED_OK;
    XrtNetPoller *poller = NULL;
    status = xrt_net_poller_for_execution(scheduler, billing, &poller);
    if (status != XRT_MANAGED_OK) return status;
    /* Retain the exact backing before any socket transfer. The Array's COW
     * mutations in the caller or an alias release or replace their own owner. */
    if (!xrt_managed_retain(bytes)) return XRT_MANAGED_REFCOUNT;
    *input = (XrtNetWriteInput){.billing=billing,.poller=poller,.bytes=bytes};
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_net_tcp_write_begin(XrtNativeTcpWriteWait *wait, const XrtNativeTcpWriteCall *call,
    const XrtValuePlan *plan, uint32_t source) {
    if (!call || !wait || wait->operation || wait->bytes || wait->ready || wait->cancellation.kind == XRT_TASK_CANCELLED)
        return XRT_MANAGED_ARGUMENT;
    XrtNetWriteInput input = {0};
    XrtManagedStatus status = xrt_net_write_capture(&input, call->connection, call->bytes, plan, source);
    if (status != XRT_MANAGED_OK) return status;
    if (input.cancellation.kind == XRT_TASK_CANCELLED) {
        wait->cancellation = input.cancellation;
        return XRT_MANAGED_OK;
    }
    const XrtArrayBacking *array = (const XrtArrayBacking *)input.bytes;
    status = xrt_tcp_write_begin_billed(&wait->operation, input.poller, call->connection, plan, array->length, 0, input.billing);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(input.bytes);
        return status;
    }
    wait->bytes = input.bytes;
    wait->source = source;
    wait->ready = native_tcp_write_step(wait, (XrtTaskResult){0});
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_net_tcp_write_begin(XrtNativeTcpWriteWait *wait,
    const XrtNativeTcpWriteCall *call, uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return status == XRT_MANAGED_OK ? xrt_net_tcp_write_begin(wait, call, plan, source) : status;
}

XRAY_API void xrt_native_net_tcp_write_resume(XrtNativeTcpWriteWait *wait, XrtTaskResult wake) {
    XR_CHECK(wait && wait->operation && wait->bytes && wait->ready, "resume a pending native TCP write");
    wait->ready = native_tcp_write_step(wait, wake);
}

XRAY_API void xrt_native_net_tcp_write_drop(XrtNativeTcpWriteWait *wait) {
    if (!wait) return;
    xrt_tcp_write_drop(&wait->operation);
    xrt_managed_drop(wait->bytes);
    *wait = (XrtNativeTcpWriteWait){0};
}

XRAY_API int64_t xrt_native_net_tcp_write_finish(XrtNativeTcpWriteWait *wait, uint32_t source) {
    if (!wait || wait->ready) {
        xrt_native_net_tcp_write_drop(wait);
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source);
        return -1;
    }
    XrtTcpWriteResult result = {.cancellation = wait->cancellation};
    XrtManagedStatus status = result.cancellation.kind == XRT_TASK_CANCELLED ? XRT_MANAGED_OK :
        xrt_tcp_write_finish(&wait->operation, &result);
    xrt_native_net_tcp_write_drop(wait);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    else (void)xrt_native_task_result_status(result.cancellation, source);
    return result.written || result.code == XR_NETERR_NONE ? (int64_t)result.written : -1;
}

static XrtTaskHandle native_udp_send_step(XrtNativeUdpSendWait *wait, XrtTaskResult wake) {
    const XrtArrayBacking *array = (const XrtArrayBacking *)wait->bytes;
    return xrt_udp_send_step(wait->operation, array->elements, array->length, wake, wait->source);
}

XR_FUNC XrtManagedStatus xrt_net_udp_send_begin(XrtNativeUdpSendWait *wait, const XrtNativeUdpSendCall *call,
    const XrtValuePlan *plan, uint32_t source) {
    if (!call || !wait || wait->operation || wait->bytes || wait->ready || wait->cancellation.kind == XRT_TASK_CANCELLED ||
        !xrt_backing_string_matches((const XrtManagedHeader *)call->address)) return XRT_MANAGED_ARGUMENT;
    XrtNetWriteInput input = {0};
    XrtManagedStatus status = xrt_net_write_capture(&input, call->connection, call->bytes, plan, source);
    if (status != XRT_MANAGED_OK) return status;
    if (input.cancellation.kind == XRT_TASK_CANCELLED) {
        wait->cancellation = input.cancellation;
        return XRT_MANAGED_OK;
    }
    const XrtStringBacking *address = call->address;
    XrOsUdpDestination destination;
    const XrtArrayBacking *array = (const XrtArrayBacking *)input.bytes;
    if (address->managed.ops->billing != input.billing) status = XRT_MANAGED_ARGUMENT;
    else {
        const bool valid = call->port >= 0 && call->port <= UINT16_MAX && call->deadline_ms >= 0 &&
            address->length < INET6_ADDRSTRLEN && !memchr(address->bytes, 0, address->length) &&
            xr_os_udp_destination(address->bytes, (uint16_t)call->port, &destination);
        status = xrt_udp_send_begin(&wait->operation, input.poller, call->connection, plan,
            valid ? &destination : NULL, array->length, valid ? (uint64_t)call->deadline_ms : 0);
    }
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(input.bytes);
        return status;
    }
    wait->bytes = input.bytes;
    wait->source = source;
    wait->ready = native_udp_send_step(wait, (XrtTaskResult){0});
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_net_udp_send_begin(XrtNativeUdpSendWait *wait,
    const XrtNativeUdpSendCall *call, uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return status == XRT_MANAGED_OK ? xrt_net_udp_send_begin(wait, call, plan, source) : status;
}

XRAY_API void xrt_native_net_udp_send_resume(XrtNativeUdpSendWait *wait, XrtTaskResult wake) {
    XR_CHECK(wait && wait->operation && wait->bytes && wait->ready, "resume a pending native datagram send");
    wait->ready = native_udp_send_step(wait, wake);
}

XRAY_API void xrt_native_net_udp_send_drop(XrtNativeUdpSendWait *wait) {
    if (!wait) return;
    xrt_datagram_drop(&wait->operation);
    xrt_managed_drop(wait->bytes);
    *wait = (XrtNativeUdpSendWait){0};
}

XRAY_API int64_t xrt_native_net_udp_send_finish(XrtNativeUdpSendWait *wait, uint32_t source) {
    if (!wait || wait->ready) {
        xrt_native_net_udp_send_drop(wait);
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source);
        return -1;
    }
    XrtDatagramResult result = {.count=-1,.cancellation=wait->cancellation};
    XrtManagedStatus status = result.cancellation.kind == XRT_TASK_CANCELLED ? XRT_MANAGED_OK :
        xrt_datagram_finish(&wait->operation, &result);
    xrt_native_net_udp_send_drop(wait);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    else (void)xrt_native_task_result_status(result.cancellation, source);
    return result.count;
}
