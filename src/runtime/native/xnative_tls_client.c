/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_tls_client.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_managed.h"
#include "xnative_values.h"
#include "base/xchecks.h"
#ifdef XR_OS_WINDOWS
#include "os/os_proc.h"
#endif
#include <string.h>

typedef enum TlsContextRole { TLS_CLIENT_CONTEXT, TLS_SERVER_CONTEXT } TlsContextRole;

typedef struct XrtTlsContext {
    XrtManagedHeader header;
    TlsContextRole role;
    union {
        XrOsTlsClientContext *client;
        XrOsTlsServerContext *server;
    } policy;
} XrtTlsContext;

typedef union TlsContextOptions {
    XrOsTlsClientContextOptions client;
    XrOsTlsServerContextOptions server;
} TlsContextOptions;

struct XrtTlsStream {
    XrtManagedHeader header;
    XrOsTlsClient *client;
    atomic_bool task_active;
    bool charged, verified_handshake;
    XrtTlsProtocol protocol;
};

static void tls_context_drop(XrtManagedHeader *header, void *unused) {
    (void)unused;
    XrtTlsContext *context = (XrtTlsContext *)header;
    if (context->role == TLS_SERVER_CONTEXT) {
        if (!context->policy.server) return;
        xr_os_tls_server_context_drop(&context->policy.server);
    } else {
        if (!context->policy.client) return;
        xr_os_tls_client_context_drop(&context->policy.client);
    }
    xrt_billing_finalizer_unregister(header->ops->billing);
}

static void tls_stream_discharge(XrtTlsStream *stream) {
    if (!stream->charged) return;
    stream->charged = false;
    xrt_billing_finalizer_unregister(stream->header.ops->billing);
}

static void tls_stream_drop(XrtManagedHeader *header, void *unused) {
    (void)unused;
    XrtTlsStream *stream = (XrtTlsStream *)header;
    xr_os_tls_client_drop(&stream->client);
    tls_stream_discharge(stream);
}

static const XrtRuntimeTypeSpec tls_stream_type = {
    .fixed_size=sizeof(XrtTlsStream), .alignment=_Alignof(XrtTlsStream),
    .capacity_offset=SIZE_MAX, .drop_payload=tls_stream_drop
};

static XrtManagedStatus tls_bind(XrtBillingOwner *billing, const XrtRuntimeTypeSpec *spec, XrtManagedOps **empty) {
    XrtRuntimeTypePlan *type = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new(billing, spec, &type);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, type, empty);
    xrt_runtime_type_plan_drop(type);
    return status;
}

XR_FUNC XrtManagedStatus xrt_tls_context_bind(XrtBillingOwner *billing, const XrtValuePlan *plan,
    XrtManagedOps **empty) {
    XrtManagedLease identity = xrt_tls_context_storage_lease(plan);
    if (!identity.context) return XRT_MANAGED_ARGUMENT;
    const XrtRuntimeTypeSpec schema = {.fixed_size=sizeof(XrtTlsContext), .alignment=_Alignof(XrtTlsContext),
        .capacity_offset=SIZE_MAX, .drop_payload=tls_context_drop, .code=identity};
    return tls_bind(billing, &schema, empty);
}

static bool tls_context_ops(const XrtManagedOps *ops, const XrtValuePlan *plan) {
    XrtManagedLease identity = xrt_tls_context_storage_lease(plan);
    const XrtRuntimeTypeSpec *schema = NULL;
    return identity.context &&
        xrt_managed_ops_producer_borrow(ops, identity.retain, identity.drop, &schema) == XRT_MANAGED_OK &&
        schema->code.context == plan && schema->fixed_size == sizeof(XrtTlsContext) &&
        schema->drop_payload == tls_context_drop;
}

static XrtManagedStatus tls_current_billing(XrtBillingOwner **empty) {
    XrtValueRoot *root = xrt_value_root_active();
    return root ? xrt_native_values_prepare(root, empty) : XRT_MANAGED_ARGUMENT;
}

static XrtManagedStatus tls_context_create(XrtManagedFrame *frame, size_t slot, XrtBoundClass binding,
    TlsContextRole role, TlsContextOptions options, XrOsTlsStatus *outcome) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_active());
    if (!root || !frame || xrt_managed_frame_root(frame) != root || !outcome ||
            !tls_context_ops(binding.ops, binding.plan)) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *current = NULL;
    XrtManagedStatus status = xrt_managed_slot_borrow(frame, slot, &current);
    if (status != XRT_MANAGED_OK || current) return status == XRT_MANAGED_OK ? XRT_MANAGED_ARGUMENT : status;
    XrtBillingOwner *billing = NULL;
    status = tls_current_billing(&billing);
    if (status != XRT_MANAGED_OK) return status;
    if (billing != binding.ops->billing) return XRT_MANAGED_ARGUMENT;

    XrtManagedPending pending = {0};
    status = xrt_managed_prepare(binding.ops, sizeof(XrtTlsContext), &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtTlsContext *context = (XrtTlsContext *)pending.value;
    context->role = role;
    XrOsTlsStatus configured = role == TLS_SERVER_CONTEXT ?
        xr_os_tls_server_context_new(options.server, &context->policy.server) :
        xr_os_tls_client_context_new(options.client, &context->policy.client);
    XrtManagedHeader *owner = NULL;
    if (configured == XR_OS_TLS_PREPARED) {
        xrt_billing_finalizer_register(billing);
        status = xrt_managed_commit(&pending, &owner);
        if (status == XRT_MANAGED_OK) status = xrt_managed_slot_adopt(frame, slot, &owner);
    }
    xrt_managed_abort(&pending);
    xrt_managed_drop(owner);
    if (status == XRT_MANAGED_OK) *outcome = configured;
    return status;
}

XR_FUNC XrtManagedStatus xrt_tls_context_create(XrtManagedFrame *frame, size_t slot, XrtBoundClass binding,
    XrOsTlsClientContextOptions options, XrOsTlsStatus *outcome) {
    return tls_context_create(frame, slot, binding, TLS_CLIENT_CONTEXT, (TlsContextOptions){.client=options}, outcome);
}

XR_FUNC XrtManagedStatus xrt_tls_server_context_create(XrtManagedFrame *frame, size_t slot, XrtBoundClass binding,
    XrOsTlsServerContextOptions options, XrOsTlsStatus *outcome) {
    return tls_context_create(frame, slot, binding, TLS_SERVER_CONTEXT, (TlsContextOptions){.server=options}, outcome);
}

static XrtManagedStatus tls_prepare_stream(XrtBillingOwner *billing, XrtManagedHeader **empty) {
    XrtManagedOps *ops = NULL;
    XrtManagedStatus status = tls_bind(billing, &tls_stream_type, &ops);
    XrtManagedPending pending = {0};
    if (status == XRT_MANAGED_OK) status = xrt_managed_prepare(ops, sizeof(XrtTlsStream), &pending);
    if (status == XRT_MANAGED_OK) {
        atomic_init(&((XrtTlsStream *)pending.value)->task_active, false);
        status = xrt_managed_commit(&pending, empty);
    }
    xrt_managed_abort(&pending);
    xrt_managed_ops_drop(ops);
    return status;
}

XR_FUNC void xrt_tls_connect_drop(XrtTlsConnect *pending) {
    if (!pending) return;
    xrt_managed_drop(pending->stream);
    xrt_connect_upgrade_drop(&pending->upgrade);
    *pending = (XrtTlsConnect){0};
}

XR_FUNC XrtManagedStatus xrt_tls_handshake_code(XrOsTlsStatus outcome, XrNetErrorKind *code) {
    switch (outcome) {
    case XR_OS_TLS_CONNECTED: *code = XR_NETERR_NONE; return XRT_MANAGED_OK;
    case XR_OS_TLS_TIMEOUT: *code = XR_NETERR_TIMEOUT; return XRT_MANAGED_OK;
    case XR_OS_TLS_CLOSED: case XR_OS_TLS_EOF: *code = XR_NETERR_CLOSED; return XRT_MANAGED_OK;
    case XR_OS_TLS_VERIFY: case XR_OS_TLS_PROTOCOL: case XR_OS_TLS_CONFIG:
        *code = XR_NETERR_TLS;
        return XRT_MANAGED_OK;
    case XR_OS_TLS_IO: *code = XR_NETERR_IO; return XRT_MANAGED_OK;
    case XR_OS_TLS_INVALID: *code = XR_NETERR_INVALID; return XRT_MANAGED_OK;
    case XR_OS_TLS_CANCELLED: *code = XR_NETERR_CANCELLED; return XRT_MANAGED_OK;
    case XR_OS_TLS_OOM: return XRT_MANAGED_OOM;
    case XR_OS_TLS_LIMIT: return XRT_MANAGED_LIMIT;
    case XR_OS_TLS_OVERFLOW: return XRT_MANAGED_OVERFLOW;
    default: return XRT_MANAGED_ARGUMENT;
    }
}

XR_FUNC void xrt_tls_connect_fail(XrtTlsConnect *pending, XrOsTlsStatus outcome) {
    XrNetErrorKind code;
    if (pending && xrt_tls_handshake_code(outcome, &code) == XRT_MANAGED_OK && code != XR_NETERR_NONE)
        /* A handshake timeout historically exposes ETIMEDOUT. TLS records
         * have no raw OS errno when their provider returns a typed status. */
        xrt_connect_upgrade_fail(&pending->upgrade, code, code == XR_NETERR_TIMEOUT ? XR_ETIMEDOUT : 0);
    xrt_tls_connect_drop(pending);
}

static XrtManagedStatus tls_prepare_upgrade(XrtManagedHeader *owner, const XrtValuePlan *plan,
    XrtTlsConnect *pending, XrtBillingOwner *billing) {
    XrtManagedStatus status = tls_prepare_stream(billing, &pending->stream);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_connect_upgrade_begin(owner, plan, &pending->upgrade);
    if (status != XRT_MANAGED_OK) xrt_tls_connect_drop(pending);
    return status;
}

static void tls_settle_preparation(XrtTlsConnect *pending, XrtBillingOwner *billing,
    XrOsTlsStatus outcome, uint64_t deadline) {
    if (outcome != XR_OS_TLS_PREPARED) {
        xrt_tls_connect_fail(pending, outcome);
        return;
    }
    XrtTlsStream *stream = (XrtTlsStream *)pending->stream;
    stream->charged = xrt_connect_upgrade_move_charge(&pending->upgrade, billing);
    XR_CHECK(stream->charged, "a TLS session receives exactly its existing socket retirement charge");
    pending->deadline_ms = deadline;
}

static XrtManagedStatus tls_connect_begin(const XrtTlsConnectInput *input,
    TlsContextRole role, XrtTlsConnect *pending, XrOsTlsStatus *outcome) {
    if (!input || !input->connection || !input->context || !pending || pending->stream ||
            pending->upgrade.connection || pending->deadline_ms || !outcome ||
            !tls_context_ops(input->context->ops, input->context_plan)) return XRT_MANAGED_ARGUMENT;
    const XrtTlsContext *context = (const XrtTlsContext *)input->context;
    if (context->role != role || (role == TLS_SERVER_CONTEXT &&
            (input->peer.hostname || input->peer.hostname_length))) return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = tls_current_billing(&billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!input->connection->ops || input->connection->ops->billing != billing ||
            input->context->ops->billing != billing) return XRT_MANAGED_ARGUMENT;
    status = tls_prepare_upgrade(input->connection, input->connection_plan, pending, billing);
    if (status != XRT_MANAGED_OK) return status;
    XrtTlsStream *stream = (XrtTlsStream *)pending->stream;
    *outcome = role == TLS_SERVER_CONTEXT ?
        xr_os_tls_server_prepare(&pending->upgrade.descriptor, context->policy.server, input->peer.deadline_ms,
            &stream->client) :
        xr_os_tls_client_prepare(&pending->upgrade.descriptor, context->policy.client, input->peer, &stream->client);
    tls_settle_preparation(pending, billing, *outcome, input->peer.deadline_ms);
    return XRT_MANAGED_OK;
}

static XrOsTlsStatus tls_default_client_policy(XrtBillingOwner *billing,
    XrOsTlsClientContextOptions options, XrOsTlsClientContext **policy) {
#ifdef XR_OS_WINDOWS
    /* The Windows OpenSSL provider requires an explicit trust source. Use
     * the same operator-provided CA-file setting as OpenSSL on POSIX. */
    XrOsIoPolicy memory = xrt_host_io_policy(billing);
    char *ca_file = NULL;
    const XrOsIoStatus read = xr_os_io_environment_get(&memory, "SSL_CERT_FILE", &ca_file);
    if (read == XR_OS_IO_OUT_OF_MEMORY) return XR_OS_TLS_OOM;
    if (read == XR_OS_IO_MEMORY_LIMIT) return XR_OS_TLS_LIMIT;
    if (read == XR_OS_IO_CANCELLED) return XR_OS_TLS_CANCELLED;
    if (read != XR_OS_IO_OK && read != XR_OS_IO_NOT_FOUND) return XR_OS_TLS_CONFIG;
    options.ca_file = ca_file;
    XrOsTlsStatus status = xr_os_tls_client_context_new(options, policy);
    if (ca_file) memory.free(memory.context, ca_file);
    return status;
#else
    (void)billing;
    return xr_os_tls_client_context_new(options, policy);
#endif
}

XR_FUNC XrtManagedStatus xrt_tls_connect_default_begin(XrtManagedHeader *owner, const XrtValuePlan *plan,
    XrOsTlsClientOptions peer, const uint8_t *alpn, size_t alpn_length, XrtTlsConnect *pending,
    XrOsTlsStatus *outcome) {
    if (!owner || !pending || pending->stream || pending->upgrade.connection || pending->deadline_ms || !outcome)
        return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = tls_current_billing(&billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!owner->ops || owner->ops->billing != billing) return XRT_MANAGED_ARGUMENT;
    status = tls_prepare_upgrade(owner, plan, pending, billing);
    if (status != XRT_MANAGED_OK) return status;
    XrOsTlsClientContext *policy = NULL;
    XrOsTlsClientContextOptions options = {.alpn=alpn,.alpn_length=alpn_length};
    *outcome = tls_default_client_policy(billing, options, &policy);
    if (*outcome == XR_OS_TLS_PREPARED) {
        XrtTlsStream *stream = (XrtTlsStream *)pending->stream;
        *outcome = xr_os_tls_client_prepare(&pending->upgrade.descriptor, policy, peer, &stream->client);
    }
    xr_os_tls_client_context_drop(&policy);
    tls_settle_preparation(pending, billing, *outcome, peer.deadline_ms);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_tls_connect_begin(const XrtTlsConnectInput *input,
    XrtTlsConnect *pending, XrOsTlsStatus *outcome) {
    return tls_connect_begin(input, TLS_CLIENT_CONTEXT, pending, outcome);
}

XR_FUNC XrtManagedStatus xrt_tls_accept_begin(const XrtTlsConnectInput *input,
    XrtTlsConnect *pending, XrOsTlsStatus *outcome) {
    return tls_connect_begin(input, TLS_SERVER_CONTEXT, pending, outcome);
}

XR_FUNC XrOsTlsStatus xrt_tls_connect_advance(XrtTlsConnect *pending) {
    if (!pending || !pending->upgrade.connection) return XR_OS_TLS_INVALID;
    XrtTlsStream *stream = xrt_tls_stream_borrow(pending->stream);
    if (!stream) return XR_OS_TLS_INVALID;
    if (!xrt_connect_upgrade_live(&pending->upgrade)) return XR_OS_TLS_CANCELLED;
    XrOsTlsStatus outcome = xrt_tls_stream_step(stream);
    stream->verified_handshake = outcome == XR_OS_TLS_CONNECTED;
    return outcome;
}

XR_FUNC XrtManagedStatus xrt_tls_connect_publish(XrtTlsConnect *pending) {
    XrtTlsStream *stream = pending ? xrt_tls_stream_borrow(pending->stream) : NULL;
    if (!stream || !stream->verified_handshake) return XRT_MANAGED_ARGUMENT;
    const uint8_t *bytes = NULL;
    size_t length = 0;
    if (!xr_os_tls_client_alpn(stream->client, &bytes, &length) || length > sizeof(stream->protocol.bytes) ||
        (length && !bytes)) return XRT_MANAGED_ARGUMENT;
    /* Read OpenSSL only under provisional handshake ownership. Later I/O
     * may retire its SSL object while an ALPN query still holds this carrier. */
    if (length) memcpy(stream->protocol.bytes, bytes, length);
    stream->protocol.length = (uint8_t)length;
    XrtManagedStatus status = xrt_connect_upgrade_finish(&pending->upgrade, &pending->stream);
    if (status == XRT_MANAGED_OK) *pending = (XrtTlsConnect){0};
    return status;
}

XR_FUNC XrtManagedStatus xrt_tls_negotiated_protocol(XrtManagedHeader *connection, const XrtValuePlan *plan,
    XrtTlsProtocol *protocol) {
    if (!protocol) return XRT_MANAGED_ARGUMENT;
    *protocol = (XrtTlsProtocol){0};
    XrtManagedHeader *carrier = NULL;
    XrtManagedStatus status = xrt_connect_secure_acquire(connection, plan, &carrier);
    if (status == XRT_MANAGED_CLOSED) return XRT_MANAGED_OK;
    if (status != XRT_MANAGED_OK) return status;
    const XrtTlsStream *stream = xrt_tls_stream_borrow(carrier);
    if (stream && stream->verified_handshake) *protocol = stream->protocol;
    else status = XRT_MANAGED_ARGUMENT;
    xrt_managed_drop(carrier);
    return status;
}

XR_FUNC XrtManagedStatus xrt_tls_connect_step(XrtTlsConnect *pending, XrOsTlsStatus *outcome) {
    if (!pending || !pending->stream || !pending->upgrade.connection || !outcome)
        return XRT_MANAGED_ARGUMENT;
    *outcome = xrt_tls_connect_advance(pending);
    if (*outcome == XR_OS_TLS_WANT_READ || *outcome == XR_OS_TLS_WANT_WRITE) return XRT_MANAGED_OK;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (*outcome == XR_OS_TLS_CONNECTED) {
        status = xrt_tls_connect_publish(pending);
        if (status == XRT_MANAGED_CLOSED) {
            *outcome = XR_OS_TLS_CANCELLED;
            status = XRT_MANAGED_OK;
        }
    }
    xrt_tls_connect_fail(pending, *outcome);
    return status;
}

XR_FUNC xr_socket_t xrt_tls_connect_poll_socket(const XrtTlsConnect *pending) {
    return pending ? xrt_tls_stream_poll_socket((const XrtTlsStream *)pending->stream) : XR_INVALID_SOCKET;
}

XR_FUNC XrtTlsStream *xrt_tls_stream_borrow(XrtManagedHeader *header) {
    return xrt_managed_layout_matches_static(header, &tls_stream_type) ? (XrtTlsStream *)header : NULL;
}

XR_FUNC bool xrt_tls_stream_claim(XrtTlsStream *stream) {
    bool idle = false;
    return stream && atomic_compare_exchange_strong_explicit(&stream->task_active, &idle, true,
        memory_order_acq_rel, memory_order_acquire);
}

XR_FUNC void xrt_tls_stream_release_claim(XrtTlsStream *stream) {
    XR_CHECK(atomic_exchange_explicit(&stream->task_active, false, memory_order_release),
        "only the serialized operation owner releases the TLS stream");
}

XR_FUNC xr_socket_t xrt_tls_stream_poll_socket(const XrtTlsStream *stream) {
    return stream ? xr_os_tls_client_socket(stream->client) : XR_INVALID_SOCKET;
}

static XrOsTlsStatus tls_stream_settle(XrtTlsStream *stream, XrOsTlsStatus status) {
    if (xrt_tls_stream_poll_socket(stream) == XR_INVALID_SOCKET) tls_stream_discharge(stream);
    return status;
}

XR_FUNC XrOsTlsStatus xrt_tls_stream_step(XrtTlsStream *stream) {
    return stream ? tls_stream_settle(stream, xr_os_tls_client_step(stream->client)) : XR_OS_TLS_INVALID;
}

XR_FUNC XrOsTlsStatus xrt_tls_stream_read(XrtTlsStream *stream, size_t maximum, uint64_t deadline) {
    if (!stream) return XR_OS_TLS_INVALID;
    XrOsIoPolicy policy = xrt_host_io_policy(stream->header.ops->billing);
    return xr_os_tls_client_read_begin(stream->client, &policy, maximum, deadline);
}

XR_FUNC XrOsTlsStatus xrt_tls_stream_write(XrtTlsStream *stream, const uint8_t *bytes, size_t length, uint64_t deadline) {
    if (!stream) return XR_OS_TLS_INVALID;
    XrOsIoPolicy policy = xrt_host_io_policy(stream->header.ops->billing);
    return xr_os_tls_client_write_begin(stream->client, &policy, bytes, length, deadline);
}

XR_FUNC XrOsTlsStatus xrt_tls_stream_shutdown(XrtTlsStream *stream, uint64_t deadline) {
    return stream ? tls_stream_settle(stream, xr_os_tls_client_shutdown_begin(stream->client, deadline)) : XR_OS_TLS_INVALID;
}

XR_FUNC XrOsTlsStatus xrt_tls_stream_cancel(XrtTlsStream *stream) {
    return stream ? tls_stream_settle(stream, xr_os_tls_client_cancel(stream->client)) : XR_OS_TLS_INVALID;
}

XR_FUNC void xrt_tls_stream_close_transport(XrtTlsStream *stream) {
    if (!stream) return;
    xr_os_tls_client_close_transport(stream->client);
    tls_stream_discharge(stream);
}

XR_FUNC bool xrt_tls_stream_record(const XrtTlsStream *stream, const uint8_t **bytes, size_t *length) {
    return stream && xr_os_tls_client_record(stream->client, bytes, length);
}
