/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_tls_native.h"
#include "xnative_tls_context_storage.h"
#include "xnative_tls_task.h"
#include "xnative_array_backing.h"
#include "xnative_net_read.h"
#include "xnative_string_backing.h"
#include "xnative_task_record.h"
#include "xnative_values.h"
#include "xray_native_values.h"
#include "base/xchecks.h"

static const char *tls_policy_path(const XrtManagedHeader *owner) {
    if (!xrt_backing_string_matches(owner)) return NULL;
    const XrtStringBacking *text = (const XrtStringBacking *)owner;
    if (text->length >= text->capacity || text->bytes[text->length] || memchr(text->bytes, 0, text->length))
        return NULL;
    return (const char *)text->bytes;
}

XR_FUNC XrtManagedStatus xrt_net_tls_server_context(const XrtNativeTlsServerContextCall *call, XrtBoundClass binding) {
    if (!call || !xrt_tls_context_ops_match(binding.ops, binding.plan) ||
        !xrt_backing_array_matches(call->alpn, XRT_BACKING_ARRAY_U8)) return XRT_MANAGED_ARGUMENT;
    const XrtArrayBacking *wire = (const XrtArrayBacking *)call->alpn;
    XrOsTlsServerContextOptions options = {.cert_file=tls_policy_path(call->cert_file),
        .key_file=tls_policy_path(call->key_file),.ca_file=tls_policy_path(call->ca_file),
        .alpn=wire->elements,.alpn_length=wire->length,.require_client_certificate=call->require_client_certificate};
    if (!options.cert_file || !options.key_file || !options.ca_file || wire->length > wire->capacity)
        return XRT_MANAGED_ARGUMENT;
    if (!options.ca_file[0]) options.ca_file = NULL;
    const XrtHostNullableSlots slots = {call->frame, call->destination, call->temporary,
        call->offset, call->temporary_owner_offset};
    XrtManagedRoot *root = NULL;
    XrtHostNullablePlaces places = {0};
    XrtManagedStatus status = xrt_native_managed_root_checked(&root);
    if (status == XRT_MANAGED_OK) status = xrt_host_nullable_prepare(&slots, root, &places);
    if (status != XRT_MANAGED_OK) return status;
    if (places.current && !xrt_tls_context_ops_match(places.current->ops, binding.plan)) return XRT_MANAGED_ARGUMENT;
    XrOsTlsStatus outcome = XR_OS_TLS_INVALID;
    XrtManagedHeader *made = NULL;
    status = xrt_tls_server_context_create(&made, binding, options, &outcome);
    if (status == XRT_MANAGED_OK && made) status = xrt_managed_slot_adopt(call->frame, call->temporary, &made);
    xrt_managed_drop(made);
    if (status != XRT_MANAGED_OK) return status;
    if (outcome == XR_OS_TLS_OOM) return XRT_MANAGED_OOM;
    if (outcome == XR_OS_TLS_LIMIT) return XRT_MANAGED_LIMIT;
    if (outcome == XR_OS_TLS_OVERFLOW) return XRT_MANAGED_OVERFLOW;
    status = xrt_host_nullable_publish(&places, outcome == XR_OS_TLS_PREPARED);
    if (status != XRT_MANAGED_OK && outcome == XR_OS_TLS_PREPARED)
        XR_CHECK(xrt_managed_slot_drop(call->frame, call->temporary) == XRT_MANAGED_OK,
            "a rejected TLS context publication releases its staged owner");
    return status;
}

XRAY_API void xrt_native_tls_server_context(const XrtNativeTlsServerContextCall *call, uint32_t source) {
    if (!call) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtBoundClass binding = xrt_native_tls_context_result_binding(call->image, call->result_type, source);
    XrtManagedStatus status = xrt_net_tls_server_context(call, binding);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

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

static XrtManagedStatus tls_wait_begin(XrtNativeTlsWait *wait, const XrtTlsConnectInput *input,
    const XrtArrayBacking *alpn, uint32_t source) {
    const XrtValuePlan *plan = input->connection_plan;
    XrtManagedHeader *connection = input->connection;
    if (!wait || wait->request || wait->ready || !connection || !xrt_class_backing_matches(connection, plan))
        return XRT_MANAGED_ARGUMENT;
    XrtValueRoot *root = xrt_value_root_active();
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(root && !root->implicit && scheduler, "a TLS handshake runs inside a bound execution");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus managed = xrt_native_values_prepare(root, &billing);
    if (managed != XRT_MANAGED_OK) return managed;
    if (!xrt_connect_io_billing(connection, plan, billing) || (alpn && alpn->length > alpn->capacity))
        return XRT_MANAGED_ARGUMENT;

    if (input->context) {
        if (!xrt_tls_context_ops_match(input->context->ops, input->context_plan) ||
                input->context->ops->billing != billing) return XRT_MANAGED_ARGUMENT;
        const XrtTlsContext *policy = (const XrtTlsContext *)input->context;
        if (!policy->retire || policy->role != TLS_SERVER_CONTEXT) return XRT_MANAGED_ARGUMENT;
    }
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
    if (managed == XRT_MANAGED_OK) {
        managed = input->context ? xrt_tls_accept_begin(input, &pending, &request->immediate) :
            xrt_tls_connect_default_begin(connection, plan, input->peer, alpn->elements, alpn->length,
                &pending, &request->immediate);
    }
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

XR_FUNC XrtManagedStatus xrt_net_tls_handshake_begin(XrtNativeTlsWait *wait, const XrtNativeTlsCall *call,
    const XrtValuePlan *plan, uint32_t source) {
    if (!call || !xrt_backing_string_matches(call->hostname) ||
            !xrt_backing_array_matches(call->alpn, XRT_BACKING_ARRAY_U8)) return XRT_MANAGED_ARGUMENT;
    const XrtStringBacking *hostname = (const XrtStringBacking *)call->hostname;
    const XrtTlsConnectInput input = {.connection=call->connection,.connection_plan=plan,
        .peer={.hostname=hostname->bytes,.hostname_length=hostname->length,
            .deadline_ms=call->deadline_ms > 0 ? (uint64_t)call->deadline_ms : 0}};
    return tls_wait_begin(wait, &input, (const XrtArrayBacking *)call->alpn, source);
}

XR_FUNC XrtManagedStatus xrt_net_tls_handshake_server_begin(XrtNativeTlsWait *wait,
    const XrtNativeTlsServerCall *call, const XrtValuePlan *connection, const XrtValuePlan *context, uint32_t source) {
    if (!call || !call->context || !context) return XRT_MANAGED_ARGUMENT;
    const XrtTlsConnectInput input = {.connection=call->connection,.connection_plan=connection,
        .context=call->context,.context_plan=context,
        .peer={.deadline_ms=call->deadline_ms > 0 ? (uint64_t)call->deadline_ms : 0}};
    return tls_wait_begin(wait, &input, NULL, source);
}

XRAY_API XrtManagedStatus xrt_native_net_tls_handshake_server_begin(XrtNativeTlsWait *wait,
    const XrtNativeTlsServerCall *call, uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *connection = NULL, *context = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &connection);
    if (status == XRT_MANAGED_OK)
        status = xrt_native_tls_context_plan(call->image, call->context_type, call->context, &context);
    return status == XRT_MANAGED_OK ? xrt_net_tls_handshake_server_begin(wait, call, connection, context, source) : status;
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
    if (managed == XRT_MANAGED_OK) {
        XrNetErrorKind code;
        managed = xrt_tls_handshake_code(outcome, &code);
        if (managed == XRT_MANAGED_OK) result.code = code;
    }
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

XR_FUNC XrtManagedStatus xrt_net_tls_protocol_publish(XrtManagedHeader *connection, const XrtValuePlan *plan,
    const XrtNativeFileResult *output, size_t temporary_owner_offset) {
    if (!output) return XRT_MANAGED_ARGUMENT;
    XrtTlsProtocol protocol = {0};
    XrtManagedStatus status = xrt_tls_negotiated_protocol(connection, plan, &protocol);
    if (status != XRT_MANAGED_OK) return status;

    const XrtHostNullableSlots slots = {output->frame, output->destination, output->temporary,
        output->offset, temporary_owner_offset};
    XrtManagedRoot *root = NULL;
    XrtHostNullablePlaces places = {0};
    status = xrt_native_managed_root_checked(&root);
    if (status == XRT_MANAGED_OK) status = xrt_host_nullable_prepare(&slots, root, &places);
    if (status == XRT_MANAGED_OK && places.current && !xrt_backing_string_matches(places.current))
        status = XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK && protocol.length) {
        const XrtBackingTypes *types = NULL;
        XrtManagedHeader *made = NULL;
        status = xrt_native_values_backings(xrt_value_root_active(), &types);
        if (status == XRT_MANAGED_OK)
            status = xrt_string_backing_create(types, (const char *)protocol.bytes, protocol.length, 0, &made);
        if (status == XRT_MANAGED_OK) status = xrt_managed_slot_adopt(places.temporary.frame, places.temporary.slot, &made);
        xrt_managed_drop(made);
    }
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_host_nullable_publish(&places, protocol.length != 0);
    if (status != XRT_MANAGED_OK)
        XR_CHECK(xrt_managed_slot_drop(places.temporary.frame, places.temporary.slot) == XRT_MANAGED_OK,
            "an unpublished ALPN result retires its staging owner");
    return status;
}

XRAY_API void xrt_native_net_tls_negotiated_protocol(const XrtValueImage *image, uint32_t type,
    XrtManagedHeader *connection, const XrtNativeFileResult *output, size_t temporary_owner_offset, uint32_t source) {
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(image, type, connection, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_net_tls_protocol_publish(connection, plan, output, temporary_owner_offset);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

typedef struct XrtNativeTlsReadRequest {
    XrtBillingOwner *billing;
    XrtScheduler *scheduler;
    XrtTlsReadTask task;
    XrtManagedHeader *array;
    XrtTaskResult cancellation;
    size_t maximum;
    uint32_t source;
} XrtNativeTlsReadRequest;

static void tls_read_request_drop(XrtNativeTlsReadRequest *request) {
    XrtBillingOwner *billing = request->billing;
    xrt_tls_read_task_drop(&request->task);
    xrt_managed_drop(request->array);
    xrt_managed_metadata_free(billing, request, sizeof(*request));
    xrt_billing_owner_drop(billing);
}

static XrtManagedStatus native_tls_read_begin_reserved(XrtNativeTlsReadWait *wait, const XrtNativeTlsReadCall *call,
    const XrtValuePlan *plan, XrtManagedHeader **provided, uint32_t source) {
    if (!wait || wait->request || wait->ready || !call || !call->connection || call->maximum <= 0 ||
        call->deadline_ms < 0 || !xrt_class_backing_matches(call->connection, plan)) return XRT_MANAGED_ARGUMENT;
    const size_t capacity = (size_t)call->maximum;
    if ((uint64_t)capacity != (uint64_t)call->maximum) return XRT_MANAGED_OVERFLOW;
    XrtValueRoot *values = xrt_value_root_active();
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(values && !values->implicit && scheduler, "a TLS read runs inside a bound execution");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_connect_io_billing(call->connection, plan, billing)) return XRT_MANAGED_ARGUMENT;

    void *memory = NULL;
    status = xrt_managed_metadata_allocate(billing, sizeof(XrtNativeTlsReadRequest), &memory);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtNativeTlsReadRequest));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtNativeTlsReadRequest *request = memory;
    *request = (XrtNativeTlsReadRequest){.billing=billing,.scheduler=scheduler,.source=source,.maximum=capacity};
    if (xrt_sched_cancel_due(scheduler) && xrt_native_task_take_cancel(source, &request->cancellation)) {
        wait->request = request;
        return XRT_MANAGED_OK;
    }

    XrtNetPoller *poller = NULL;
    status = xrt_net_read_storage(values, billing, capacity, provided, &request->array);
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

XR_FUNC XrtManagedStatus xrt_net_tls_read_begin(XrtNativeTlsReadWait *wait, const XrtNativeTlsReadCall *call,
    const XrtValuePlan *plan, uint32_t source) {
    return native_tls_read_begin_reserved(wait, call, plan, NULL, source);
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

static XrtManagedStatus tls_io_status(XrOsTlsStatus outcome) {
    switch (outcome) {
    case XR_OS_TLS_READ: case XR_OS_TLS_WRITTEN: case XR_OS_TLS_EOF:
    case XR_OS_TLS_TIMEOUT: case XR_OS_TLS_CLOSED: case XR_OS_TLS_CANCELLED:
    case XR_OS_TLS_PROTOCOL: case XR_OS_TLS_VERIFY: case XR_OS_TLS_CONFIG: case XR_OS_TLS_IO:
        return XRT_MANAGED_OK;
    case XR_OS_TLS_OOM: return XRT_MANAGED_OOM;
    case XR_OS_TLS_LIMIT: return XRT_MANAGED_LIMIT;
    case XR_OS_TLS_OVERFLOW: return XRT_MANAGED_OVERFLOW;
    default: return XRT_MANAGED_ARGUMENT;
    }
}

static void tls_io_require_outcome(XrOsTlsStatus outcome, uint32_t source) {
    XrtManagedStatus status = tls_io_status(outcome);
    if (status == XRT_MANAGED_ARGUMENT && outcome != XR_OS_TLS_INVALID) xrt_value_failure(XR_XIR_VALUE_IO, source);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

static XrtManagedStatus native_tls_read_collect(XrtNativeTlsReadWait *wait, XrtNetReadResult *result,
    XrOsTlsStatus *outcome) {
    if (!wait || !wait->request || wait->ready || !result || result->array ||
        wait->request->scheduler != xrt_execution_tasks()) return XRT_MANAGED_ARGUMENT;
    XrtNativeTlsReadRequest *request = wait->request;
    XrtTlsReadResult actual = {.cancellation=request->cancellation,.outcome=XR_OS_TLS_CANCELLED};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (actual.cancellation.kind != XRT_TASK_CANCELLED) {
        XrtArrayBacking *bytes = (XrtArrayBacking *)request->array;
        status = xrt_tls_read_task_finish(&request->task, bytes->elements, request->maximum, &actual);
    }
    if (status == XRT_MANAGED_OK) {
        int64_t count = actual.outcome == XR_OS_TLS_READ ? (int64_t)actual.count :
            actual.outcome == XR_OS_TLS_EOF ? 0 : -1;
        *result = (XrtNetReadResult){.array=request->array,.count=count,.cancellation=actual.cancellation};
        request->array = NULL;
        *outcome = actual.outcome;
    }
    xrt_native_net_tls_read_drop(wait);
    return status;
}

/* Only a closed billing owner makes the read's storage request invalid. */
static void tls_read_require_outcome(XrOsTlsStatus outcome, uint32_t source) {
    if (outcome == XR_OS_TLS_INVALID) xrt_native_managed_failure(XRT_MANAGED_CLOSED, source);
    tls_io_require_outcome(outcome, source);
}

XRAY_API XrtManagedHeader *xrt_native_net_tls_read_finish(XrtNativeTlsReadWait *wait, uint32_t source) {
    XRT_PROVEN(wait && wait->request && !wait->ready && wait->request->scheduler == xrt_execution_tasks(),
        "a TLS read finishes a woken wait of its own execution");
    XrtNetReadResult result = {0};
    XrOsTlsStatus outcome = XR_OS_TLS_INVALID;
    XrtManagedStatus status = native_tls_read_collect(wait, &result, &outcome);
    const XrtTaskResult cancellation = result.cancellation;
    const bool present = status == XRT_MANAGED_OK && result.count > 0 && cancellation.kind != XRT_TASK_CANCELLED;
    XrtManagedHeader *made = NULL;
    if (present) status = xrt_net_read_take(&result.array, (size_t)result.count, &made);
    xrt_net_read_result_drop(&result);
    if (status != XRT_MANAGED_OK || cancellation.kind == XRT_TASK_CANCELLED) {
        xrt_managed_drop(made);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
        (void)xrt_native_task_result_status(cancellation, source);
        return NULL;
    }
    /* A received Array means a successful read, which never fails here. */
    tls_read_require_outcome(outcome, source);
    return made;
}

XR_FUNC XrtManagedStatus xrt_net_stream_read_begin_reserved(XrtNativeStreamReadWait *wait,
    const XrtNativeTcpReadCall *call, const XrtValuePlan *plan, XrtManagedHeader **provided, uint32_t source) {
    if (!wait || wait->request || wait->ready || !call) return XRT_MANAGED_ARGUMENT;
    bool secure = false;
    XrtManagedStatus status = xrt_connect_socket_is_tls(call->connection, plan, &secure);
    if (status != XRT_MANAGED_OK) return status;
    /* Invalid sizes complete without entering either transport. */
    secure = secure && call->maximum > 0;
    /* The TCP acquire checks transport again under its lock. An upgrade
     * between this observation and acquire never exposes ciphertext as TCP. */
    if (secure) {
        const XrtNativeTlsReadCall tls = { .image = call->image, .connection_type = call->connection_type,
            .connection = call->connection, .maximum = call->maximum, .deadline_ms = call->deadline_ms };
        status = native_tls_read_begin_reserved(&wait->transport.tls, &tls, plan, provided, source);
        if (status == XRT_MANAGED_OK) wait->ready = wait->transport.tls.ready;
    } else {
        status = xrt_net_tcp_read_begin_reserved(&wait->transport.tcp, call, plan, provided, source);
        if (status == XRT_MANAGED_OK) wait->ready = wait->transport.tcp.ready;
    }
    if (status == XRT_MANAGED_OK) {
        wait->secure = secure;
        wait->request = true;
    }
    return status;
}

XR_FUNC XrtManagedStatus xrt_net_stream_read_begin(XrtNativeStreamReadWait *wait,
    const XrtNativeTcpReadCall *call, const XrtValuePlan *plan, uint32_t source) {
    return xrt_net_stream_read_begin_reserved(wait, call, plan, NULL, source);
}

XRAY_API XrtManagedStatus xrt_native_net_stream_read_begin(XrtNativeStreamReadWait *wait,
    const XrtNativeTcpReadCall *call, uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return status == XRT_MANAGED_OK ? xrt_net_stream_read_begin(wait, call, plan, source) : status;
}

XRAY_API XrtManagedStatus xrt_native_net_stream_read_into_begin(XrtNativeStreamReadWait *wait, XrtNetReadInto *into,
    const XrtNativeTcpReadCall *call, uint32_t source) {
    if (!call || !into || !into->prepared) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *plan = NULL;
    XrtNativeTcpReadCall input = *call;
    input.maximum = into->maximum;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return status == XRT_MANAGED_OK ? xrt_net_stream_read_begin_reserved(wait, &input, plan, &into->pending, source) : status;
}

XRAY_API int64_t xrt_native_net_stream_read_into_finish(XrtNativeStreamReadWait *wait, XrtNetReadInto *into,
    XrtPlace place, size_t temporary, uint32_t source) {
    XrtNetReadResult result = {0};
    XrtManagedStatus status = xrt_net_stream_read_collect(wait, &result);
    return xrt_net_read_into_finish(into, place, temporary, &result, status, source);
}

XRAY_API void xrt_native_net_stream_read_resume(XrtNativeStreamReadWait *wait, XrtTaskResult wake) {
    XR_CHECK(wait && wait->request && wait->ready, "resume an active stream read");
    if (wait->secure) {
        xrt_native_net_tls_read_resume(&wait->transport.tls, wake);
        wait->ready = wait->transport.tls.ready;
    } else {
        xrt_native_net_tcp_read_resume(&wait->transport.tcp, wake);
        wait->ready = wait->transport.tcp.ready;
    }
}

XRAY_API void xrt_native_net_stream_read_finish(XrtNativeStreamReadWait *wait,
    const XrtNativeFileResult *output, size_t offset, uint32_t source) {
    if (!wait || !wait->request || wait->ready || !output) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtHostNullablePlaces places = {0};
    XrtNetReadResult result = {0};
    XrtManagedStatus status = xrt_net_stream_read_collect(wait, &result);
    const XrtTaskResult cancellation = result.cancellation;
    if (status == XRT_MANAGED_OK && cancellation.kind != XRT_TASK_CANCELLED)
        status = xrt_net_read_prepare(output, offset, &places);
    const bool present = status == XRT_MANAGED_OK && result.count > 0 && cancellation.kind != XRT_TASK_CANCELLED;
    if (present) status = xrt_net_read_stage(&places, &result.array, (size_t)result.count);
    xrt_net_read_result_drop(&result);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    xrt_native_task_check_result(cancellation, source);
    xrt_net_read_publish(&places, present, source);
}

XR_FUNC XrtManagedStatus xrt_net_stream_read_collect(XrtNativeStreamReadWait *wait, XrtNetReadResult *result) {
    if (!wait || !wait->request || wait->ready || !result || result->array) return XRT_MANAGED_ARGUMENT;
    XrOsTlsStatus outcome = XR_OS_TLS_INVALID;
    XrtManagedStatus status = wait->secure ? native_tls_read_collect(&wait->transport.tls, result, &outcome) :
        xrt_net_tcp_read_collect(&wait->transport.tcp, result);
    if (status == XRT_MANAGED_OK && wait->secure) {
        status = tls_io_status(outcome);
        if (status != XRT_MANAGED_OK) xrt_net_read_result_drop(result);
    }
    xrt_native_net_stream_read_drop(wait);
    return status;
}

XRAY_API void xrt_native_net_stream_read_drop(XrtNativeStreamReadWait *wait) {
    if (!wait || !wait->request) return;
    if (wait->secure) xrt_native_net_tls_read_drop(&wait->transport.tls);
    else xrt_native_net_tcp_read_drop(&wait->transport.tcp);
    *wait = (XrtNativeStreamReadWait){0};
}

#include "xnative_tls_native_write.inc.c"
