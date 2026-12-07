/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_net_listener.h"
#include "xnative_execution.h"
#include "xnative_managed.h"
#include "xnative_task_record.h"
#include "xnative_values.h"
#include "os/os_net_connect.h"
#include "os/os_net_listener.h"
#include "shared/xnative_declaration.h"
#include <limits.h>

typedef struct XrtListener {
    XrtManagedHeader header;
    _Atomic(xr_socket_t) descriptor;
    uint16_t port;
} XrtListener;

static void listener_drop(XrtManagedHeader *header, void *context) {
    (void)context;
    XrtListener *owner = (XrtListener *)header;
    xr_socket_t socket = atomic_exchange_explicit(&owner->descriptor, XR_INVALID_SOCKET, memory_order_acq_rel);
    if (socket == XR_INVALID_SOCKET) return;
    xr_os_connect_close(&socket);
    xrt_billing_finalizer_unregister(header->ops->billing);
}

XR_FUNC XrtManagedStatus xrt_listener_bind(XrtBillingOwner *billing, XrtManagedLease identity,
    XrtManagedOps **empty) {
    XrtRuntimeTypePlan *plan = NULL;
    XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(XrtListener),.alignment=_Alignof(XrtListener),
        .capacity_offset=SIZE_MAX,.drop_payload=listener_drop,.code=identity};
    XrtManagedStatus status = xrt_runtime_type_plan_new(billing, &spec, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, plan, empty);
    xrt_runtime_type_plan_drop(plan);
    return status;
}

static bool listener_storage(const XrtValuePlan *plan) {
    XrtValuePlanSpec spec;
    return xrt_value_plan_view(plan, &spec) == XRT_MANAGED_OK && spec.kind == XRT_VALUE_CLASS &&
        spec.class_storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE;
}

XR_FUNC XrtManagedStatus xrt_listener_close(XrtManagedHeader *owner, const XrtValuePlan *plan) {
    if (!listener_storage(plan) || !xrt_class_backing_matches(owner, plan)) return XRT_MANAGED_ARGUMENT;
    listener_drop(owner, NULL);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_listener_port(const XrtManagedHeader *owner, const XrtValuePlan *plan, int64_t *port) {
    if (!port || !listener_storage(plan) || !xrt_class_backing_matches(owner, plan)) return XRT_MANAGED_ARGUMENT;
    *port = ((const XrtListener *)owner)->port;
    return XRT_MANAGED_OK;
}

/* Observe cancellation without overriding a lexical cleanup mask. The
 * caller retires any unpublished owner before raising the captured cause. */
static bool listener_cancelled(uint32_t source, XrtTaskResult *task) {
    const XrtHostExecutionControl *host = xrt_execution_host_control();
    return (xrt_sched_cancel_due(xrt_execution_tasks()) && xrt_native_task_take_cancel(source, task)) ||
        (host && !host->current(host->context));
}

static XrtManagedStatus listener_prepare(XrtBoundClass binding, XrtManagedHeader **owner) {
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(binding.ops, sizeof(XrtListener), &pending);
    if (status == XRT_MANAGED_OK) {
        XrtListener *listener = (XrtListener *)pending.value;
        atomic_init(&listener->descriptor, XR_INVALID_SOCKET);
        status = xrt_managed_commit(&pending, owner);
    }
    xrt_managed_abort(&pending);
    return status;
}

static bool listener_open_socket(XrtManagedHeader *owner, XrtListenerOptions options) {
    xr_socket_t socket = XR_INVALID_SOCKET;
    XrtListener *listener = (XrtListener *)owner;
    const int backlog = options.backlog > INT_MAX ? INT_MAX : (int)options.backlog;
    if (!xr_os_listener_open((uint16_t)options.port, backlog, options.force_ipv4, &socket, &listener->port))
        return false;
    xrt_billing_finalizer_register(owner->ops->billing);
    atomic_store_explicit(&listener->descriptor, socket, memory_order_release);
    return true;
}

XR_FUNC XrtManagedStatus xrt_listener_open(const XrtHostNullableSlots *output, XrtBoundClass binding,
    XrtListenerOptions options, uint32_t source) {
    XrtValueRoot *values = xrt_value_root_active();
    XrtManagedRoot *root = values ? xrt_native_values_existing_root(values) : NULL;
    XrtHostNullablePlaces places;
    if (!root || !listener_storage(binding.plan) || !xrt_class_ops_match(binding.ops, binding.plan))
        return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (billing != binding.ops->billing) return XRT_MANAGED_ARGUMENT;
    status = xrt_host_nullable_prepare(output, root, &places);
    if (status != XRT_MANAGED_OK) return status;
    if (places.current && !xrt_class_backing_matches(places.current, binding.plan)) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *owner = NULL;
    XrtTaskResult cancellation = {0};
    bool cancelled = listener_cancelled(source, &cancellation);
    bool opened = false;
    if (!cancelled && options.port >= 0 && options.port <= UINT16_MAX && options.backlog > 0) {
        status = listener_prepare(binding, &owner);
        if (status == XRT_MANAGED_OK && !(cancelled = listener_cancelled(source, &cancellation))) {
            opened = listener_open_socket(owner, options);
            cancelled = listener_cancelled(source, &cancellation);
        }
    }
    if (status == XRT_MANAGED_OK && !cancelled) {
        if (opened) status = xrt_managed_slot_adopt(output->frame, output->temporary, &owner);
        if (status == XRT_MANAGED_OK) {
            status = xrt_host_nullable_publish(&places, opened);
            if (status != XRT_MANAGED_OK && opened)
                (void)xrt_managed_slot_drop(output->frame, output->temporary);
        }
    }
    xrt_managed_drop(owner);
    if (cancelled) {
        if (cancellation.kind == XRT_TASK_CANCELLED) xrt_native_task_check_result(cancellation, source);
        xrt_value_failure(XR_XIR_VALUE_CANCELLED, source);
    }
    return status;
}
