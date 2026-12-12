/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_tls_native.h"
#include "xnative_tls_task.h"
#include "xnative_array_backing.h"
#include "xnative_net_read.h"
#include "xnative_string_backing.h"
#include "xnative_task_record.h"
#include "xnative_values.h"
#include "xray_native_values.h"
#include "base/xchecks.h"

typedef struct XrtNativeTlsRequest {
    XrtBillingOwner *billing;
    XrtScheduler *scheduler;
    XrtTlsHandshakeTask task;
    XrOsTlsStatus immediate;
    XrtTaskResult cancellation;
    uint32_t source;
} XrtNativeTlsRequest;

static void tls_request_drop(XrtNativeTlsRequest *request) {
    XrtBillingOwner *billing = request->billing;
    xrt_tls_handshake_task_drop(&request->task);
    xrt_managed_metadata_free(billing, request, sizeof(*request));
    xrt_billing_owner_drop(billing);
}

XR_FUNC XrtManagedStatus xrt_net_tls_handshake_begin(XrtNativeTlsWait *wait, const XrtNativeTlsCall *call,
    const XrtValuePlan *plan, uint32_t source) {
    XRT_PROVEN(wait && !wait->request && !wait->ready && call && call->connection &&
        xrt_class_backing_matches(call->connection, plan) && xrt_backing_string_matches(call->hostname) &&
        xrt_backing_array_matches(call->alpn, XRT_BACKING_ARRAY_U8),
        "a TLS handshake starts from an empty wait with a connection, a hostname and ALPN bytes");
    XrtValueRoot *root = xrt_value_root_active();
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(root && !root->implicit && scheduler, "a TLS handshake runs inside a bound execution");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus managed = xrt_native_values_prepare(root, &billing);
    if (managed != XRT_MANAGED_OK) return managed;
    const XrtManagedHeader *connection = call->connection;
    const XrtStringBacking *hostname = (const XrtStringBacking *)call->hostname;
    const XrtArrayBacking *alpn = (const XrtArrayBacking *)call->alpn;
    XRT_PROVEN(connection->ops->billing == billing && alpn->length <= alpn->capacity,
        "a TLS handshake uses a connection and ALPN bytes of its own execution");

    void *memory = NULL;
    managed = xrt_managed_metadata_allocate(billing, sizeof(XrtNativeTlsRequest), &memory);
    if (managed != XRT_MANAGED_OK) return managed;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtNativeTlsRequest));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtNativeTlsRequest *request = memory;
    *request = (XrtNativeTlsRequest){.billing=billing,.scheduler=scheduler,.source=source};
    if (xrt_sched_cancel_due(scheduler) && xrt_native_task_take_cancel(source, &request->cancellation)) {
        request->immediate = XR_OS_TLS_CANCELLED;
        wait->request = request;
        return XRT_MANAGED_OK;
    }
    XrtNetPoller *poller = NULL;
    managed = xrt_net_poller_for_execution(scheduler, billing, &poller);
    XrtTlsConnect pending = {0};
    XrOsTlsClientOptions peer = {.hostname=hostname->bytes,.hostname_length=hostname->length,
        .deadline_ms=call->deadline_ms > 0 ? (uint64_t)call->deadline_ms : 0};
    if (managed == XRT_MANAGED_OK) managed = xrt_tls_connect_default_begin(call->connection, plan,
        peer, alpn->elements, alpn->length, &pending, &request->immediate);
    if (managed == XRT_MANAGED_CLOSED) {
        request->immediate = XR_OS_TLS_CLOSED;
        managed = XRT_MANAGED_OK;
    }
    if (managed == XRT_MANAGED_OK && request->immediate == XR_OS_TLS_PREPARED)
        managed = xrt_tls_handshake_task_adopt(&request->task, poller, &pending, plan);
    xrt_tls_connect_drop(&pending);
    if (managed != XRT_MANAGED_OK) {
        tls_request_drop(request);
        return managed;
    }
    wait->request = request;
    if (request->task.poller)
        wait->ready = xrt_tls_handshake_task_step(&request->task, (XrtTaskResult){0}, request->source);
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_net_tls_handshake_begin(XrtNativeTlsWait *wait, const XrtNativeTlsCall *call,
    uint32_t source) {
    XRT_PROVEN(call, "a TLS handshake names its call");
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus managed = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return managed == XRT_MANAGED_OK ? xrt_net_tls_handshake_begin(wait, call, plan, source) : managed;
}

XRAY_API void xrt_native_net_tls_handshake_resume(XrtNativeTlsWait *wait, XrtTaskResult wake) {
    XR_CHECK(wait && wait->request && wait->ready && wait->request->scheduler == xrt_execution_tasks(),
        "resume an owned native TLS wait in its execution");
    XrtNativeTlsRequest *request = wait->request;
    wait->ready = xrt_tls_handshake_task_step(&request->task, wake, request->source);
}

/* These scalar codes are the portable std.net classification contract. */
static XrtManagedStatus tls_native_outcome(XrOsTlsStatus outcome, int64_t *code) {
    switch (outcome) {
    case XR_OS_TLS_CONNECTED: *code = 0; return XRT_MANAGED_OK;
    case XR_OS_TLS_TIMEOUT: *code = 1; return XRT_MANAGED_OK;
    case XR_OS_TLS_CLOSED: case XR_OS_TLS_EOF: *code = 2; return XRT_MANAGED_OK;
    case XR_OS_TLS_VERIFY: case XR_OS_TLS_PROTOCOL: case XR_OS_TLS_CONFIG: *code = 6; return XRT_MANAGED_OK;
    case XR_OS_TLS_IO: *code = 7; return XRT_MANAGED_OK;
    case XR_OS_TLS_INVALID: *code = 8; return XRT_MANAGED_OK;
    case XR_OS_TLS_CANCELLED: *code = 9; return XRT_MANAGED_OK;
    case XR_OS_TLS_OOM: return XRT_MANAGED_OOM;
    case XR_OS_TLS_LIMIT: return XRT_MANAGED_LIMIT;
    case XR_OS_TLS_OVERFLOW: return XRT_MANAGED_OVERFLOW;
    default: XRT_PROVEN(false, "a finished handshake reports a handshake outcome"); XR_UNREACHABLE();
    }
}

XRAY_API XrtManagedStatus xrt_native_net_tls_handshake_finish(XrtNativeTlsWait *wait, XrtNativeTlsResult *out) {
    XRT_PROVEN(wait && wait->request && !wait->ready && out && wait->request->scheduler == xrt_execution_tasks(),
        "a TLS handshake finishes a woken wait of its own execution");
    XrtNativeTlsRequest *request = wait->request;
    XrtNativeTlsResult result = {.cancellation=request->cancellation};
    XrOsTlsStatus outcome = request->immediate;
    XrtManagedStatus managed = XRT_MANAGED_OK;
    const bool completed = !request->task.poller ||
        xrt_tls_handshake_task_result(&request->task, &managed, &outcome, &result.cancellation);
    XRT_PROVEN(completed, "a woken TLS handshake has completed");
    if (managed == XRT_MANAGED_OK) managed = tls_native_outcome(outcome, &result.code);
    xrt_native_net_tls_handshake_drop(wait);
    if (managed == XRT_MANAGED_OK) *out = result;
    return managed;
}

XRAY_API void xrt_native_net_tls_handshake_drop(XrtNativeTlsWait *wait) {
    if (!wait) return;
    XrtNativeTlsRequest *request = wait->request;
    *wait = (XrtNativeTlsWait){0};
    if (request) tls_request_drop(request);
}

typedef struct XrtNativeTlsReadRequest {
    XrtBillingOwner *billing;
    XrtScheduler *scheduler;
    XrtTlsReadTask task;
    XrtManagedHeader *array;
    XrtTaskResult cancellation;
    uint32_t source;
} XrtNativeTlsReadRequest;

static void tls_read_request_drop(XrtNativeTlsReadRequest *request) {
    XrtBillingOwner *billing = request->billing;
    xrt_tls_read_task_drop(&request->task);
    xrt_managed_drop(request->array);
    xrt_managed_metadata_free(billing, request, sizeof(*request));
    xrt_billing_owner_drop(billing);
}

XR_FUNC XrtManagedStatus xrt_net_tls_read_begin(XrtNativeTlsReadWait *wait, const XrtNativeTlsReadCall *call,
    const XrtValuePlan *plan, uint32_t source) {
    XRT_PROVEN(wait && !wait->request && !wait->ready && call && call->connection &&
        xrt_class_backing_matches(call->connection, plan), "a TLS read starts from an empty wait with a connection");
    XRT_PROVEN(call->maximum > 0 && call->deadline_ms >= 0,
        "a governed TLS read passes a positive maximum and a non-negative deadline");
    const size_t capacity = (size_t)call->maximum;
    if ((uint64_t)capacity != (uint64_t)call->maximum) return XRT_MANAGED_OVERFLOW;
    XrtValueRoot *values = xrt_value_root_active();
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(values && !values->implicit && scheduler, "a TLS read runs inside a bound execution");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(call->connection->ops->billing == billing, "a TLS read uses a connection of its own execution");

    void *memory = NULL;
    status = xrt_managed_metadata_allocate(billing, sizeof(XrtNativeTlsReadRequest), &memory);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtNativeTlsReadRequest));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtNativeTlsReadRequest *request = memory;
    *request = (XrtNativeTlsReadRequest){.billing=billing,.scheduler=scheduler,.source=source};
    if (xrt_sched_cancel_due(scheduler) && xrt_native_task_take_cancel(source, &request->cancellation)) {
        wait->request = request;
        return XRT_MANAGED_OK;
    }

    XrtNetPoller *poller = NULL;
    status = xrt_net_read_reserve(values, capacity, &request->array);
    if (status == XRT_MANAGED_OK) status = xrt_net_poller_for_execution(scheduler, billing, &poller);
    const uint64_t deadline = call->deadline_ms ? (uint64_t)call->deadline_ms : UINT64_MAX;
    if (status == XRT_MANAGED_OK) status = xrt_tls_read_task_begin(&request->task, poller, call->connection,
        plan, capacity, deadline);
    if (status != XRT_MANAGED_OK) {
        tls_read_request_drop(request);
        return status;
    }
    wait->request = request;
    wait->ready = xrt_tls_read_task_step(&request->task, (XrtTaskResult){0}, source);
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_net_tls_read_begin(XrtNativeTlsReadWait *wait, const XrtNativeTlsReadCall *call,
    uint32_t source) {
    XRT_PROVEN(call, "a TLS read names its call");
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return status == XRT_MANAGED_OK ? xrt_net_tls_read_begin(wait, call, plan, source) : status;
}

XRAY_API void xrt_native_net_tls_read_resume(XrtNativeTlsReadWait *wait, XrtTaskResult wake) {
    XR_CHECK(wait && wait->request && wait->ready && wait->request->scheduler == xrt_execution_tasks(),
        "resume an owned native TLS read in its execution");
    wait->ready = xrt_tls_read_task_step(&wait->request->task, wake, wait->request->source);
}

XRAY_API void xrt_native_net_tls_read_drop(XrtNativeTlsReadWait *wait) {
    if (!wait) return;
    XrtNativeTlsReadRequest *request = wait->request;
    *wait = (XrtNativeTlsReadWait){0};
    if (request) tls_read_request_drop(request);
}

static void tls_read_require_outcome(XrOsTlsStatus outcome, uint32_t source) {
    switch (outcome) {
    case XR_OS_TLS_READ: case XR_OS_TLS_EOF:
    case XR_OS_TLS_TIMEOUT: case XR_OS_TLS_CLOSED: case XR_OS_TLS_CANCELLED:
    case XR_OS_TLS_PROTOCOL: case XR_OS_TLS_VERIFY: case XR_OS_TLS_CONFIG: case XR_OS_TLS_IO: return;
    case XR_OS_TLS_OOM: xrt_native_managed_failure(XRT_MANAGED_OOM, source);
    case XR_OS_TLS_LIMIT: xrt_native_managed_failure(XRT_MANAGED_LIMIT, source);
    case XR_OS_TLS_OVERFLOW: xrt_native_managed_failure(XRT_MANAGED_OVERFLOW, source);
    /* Only a closed billing owner makes the read's storage request invalid. */
    case XR_OS_TLS_INVALID: xrt_native_managed_failure(XRT_MANAGED_CLOSED, source);
    default: xrt_value_failure(XR_XIR_VALUE_IO, source);
    }
}

XRAY_API XrtManagedHeader *xrt_native_net_tls_read_finish(XrtNativeTlsReadWait *wait, uint32_t source) {
    XRT_PROVEN(wait && wait->request && !wait->ready && wait->request->scheduler == xrt_execution_tasks(),
        "a TLS read finishes a woken wait of its own execution");
    XrtNativeTlsReadRequest *request = wait->request;
    XrtTlsReadResult result = {.cancellation=request->cancellation};
    if (result.cancellation.kind == XRT_TASK_CANCELLED) {
        xrt_native_net_tls_read_drop(wait);
        (void)xrt_native_task_result_status(result.cancellation, source);
        return NULL;
    }
    XrtArrayBacking *array = (XrtArrayBacking *)request->array;
    XrtManagedStatus status = xrt_tls_read_task_finish(&request->task, array->elements, array->capacity, &result);
    const bool present = status == XRT_MANAGED_OK && result.outcome == XR_OS_TLS_READ;
    XrtManagedHeader *made = NULL;
    if (present) status = xrt_net_read_take(&request->array, result.count, &made);
    xrt_native_net_tls_read_drop(wait);
    if (status != XRT_MANAGED_OK || result.cancellation.kind == XRT_TASK_CANCELLED) {
        xrt_managed_drop(made);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
        (void)xrt_native_task_result_status(result.cancellation, source);
        return NULL;
    }
    /* A received Array means a successful read, which never fails here. */
    tls_read_require_outcome(result.outcome, source);
    return made;
}
