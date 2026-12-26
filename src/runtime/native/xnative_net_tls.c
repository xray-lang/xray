/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_net_tls.c - Streams of the net library in a product with TLS
 *
 * KEY CONCEPT:
 *   xnative_net_plain.c implements the same functions for a product without
 *   TLS. Each product contains exactly one of the two files.
 */
#include "xnative_net_transfer.h"
#include "xnative_array_backing.h"
#include "xnative_status.h"
#include "xnative_string_backing.h"
#include "xnative_task_record.h"
#include "xnative_tls_task.h"
#include "xnative_values.h"
#include "xray_native_entries.h"
#include "xray_native_values.h"
#include "base/xchecks.h"
#include <string.h>

XRAY_API bool xrt_net_has_tls(uint32_t source) {
    (void)source;
    return true;
}

XRAY_API XrtManagedHeader *xrt_net_tls_protocol(const XrtManagedHeader *connection, uint32_t source) {
    XrtTlsProtocol protocol = {0};
    xrt_net_check(xrt_tls_negotiated_protocol((XrtManagedHeader *)connection, &protocol), source);
    return protocol.length ? xrt_native_string_create((const char *)protocol.bytes, protocol.length, source) : NULL;
}

/* A path for the TLS provider, NULL when it is empty. */
static const char *tls_path(const XrtStringBacking *text, uint32_t source) {
    if (memchr(text->bytes, 0, text->length)) xrt_net_check(XRT_MANAGED_ARGUMENT, source);
    return text->length ? (const char *)text->bytes : NULL;
}

/* The context, or NULL when the provider refused the files or the protocols. */
static XrtManagedHeader *tls_context(XrtManagedStatus status, XrOsTlsStatus outcome, XrtManagedHeader *context,
    uint32_t source) {
    xrt_net_check(status, source);
    switch (outcome) {
    case XR_OS_TLS_OOM: xrt_net_check(XRT_MANAGED_OOM, source); break;
    case XR_OS_TLS_LIMIT: xrt_net_check(XRT_MANAGED_LIMIT, source); break;
    case XR_OS_TLS_OVERFLOW: xrt_net_check(XRT_MANAGED_OVERFLOW, source); break;
    default: break;
    }
    return context;
}

XRAY_API XrtManagedHeader *xrt_net_tls_client_context(XrtBoundClass made, const XrtStringBacking *ca_file,
    const XrtStringBacking *cert_file, const XrtStringBacking *key_file,
    const XrtManagedHeader *alpn, uint32_t source) {
    const XrtArrayBacking *wire = (const XrtArrayBacking *)alpn;
    const XrOsTlsClientContextOptions options = {.ca_file=tls_path(ca_file, source),
        .cert_file=tls_path(cert_file, source), .key_file=tls_path(key_file, source), .alpn=wire->elements,
        .alpn_length=wire->length};
    XrOsTlsStatus outcome = XR_OS_TLS_INVALID;
    XrtManagedHeader *context = NULL;
    const XrtManagedStatus status = xrt_tls_context_create(&context, made, options, &outcome);
    return tls_context(status, outcome, context, source);
}

XRAY_API XrtManagedHeader *xrt_net_tls_server_context(XrtBoundClass made, const XrtStringBacking *cert_file,
    const XrtStringBacking *key_file, const XrtStringBacking *ca_file, bool require_client_certificate,
    const XrtManagedHeader *alpn, uint32_t source) {
    const XrtArrayBacking *wire = (const XrtArrayBacking *)alpn;
    const XrOsTlsServerContextOptions options = {.cert_file=tls_path(cert_file, source),
        .key_file=tls_path(key_file, source), .ca_file=tls_path(ca_file, source), .alpn=wire->elements,
        .alpn_length=wire->length, .require_client_certificate=require_client_certificate};
    if (!options.cert_file || !options.key_file) xrt_net_check(XRT_MANAGED_ARGUMENT, source);
    XrOsTlsStatus outcome = XR_OS_TLS_INVALID;
    XrtManagedHeader *context = NULL;
    const XrtManagedStatus status = xrt_tls_server_context_create(&context, made, options, &outcome);
    return tls_context(status, outcome, context, source);
}

typedef struct NetHandshake {
    XrtBillingOwner *billing;
    XrtTlsHandshakeTask task;
    uint32_t source;
} NetHandshake;

static XrtTaskHandle handshake_resume(XrtNativeWait *wait, XrtTaskResult wake) {
    NetHandshake *handshake = wait->request;
    return xrt_tls_handshake_task_step(&handshake->task, wake, handshake->source);
}

static void handshake_drop(void *context) {
    NetHandshake *handshake = context;
    xrt_tls_handshake_task_drop(&handshake->task);
    xrt_net_io_free(handshake->billing, handshake, sizeof(*handshake));
}

static int64_t handshake_code(XrOsTlsStatus outcome, uint32_t source) {
    XrNetErrorKind code = XR_NETERR_NONE;
    xrt_net_check(xrt_tls_handshake_code(outcome, &code), source);
    return code;
}

static int64_t handshake_finish(XrtNativeWait *wait, uint32_t source) {
    NetHandshake *handshake = wait->request;
    XrtManagedStatus status = XRT_MANAGED_OK;
    XrOsTlsStatus outcome = XR_OS_TLS_INVALID;
    XrtTaskResult cancelled = {0};
    if (!xrt_tls_handshake_task_result(&handshake->task, &status, &outcome, &cancelled))
        XRT_PROVEN(false, "a handshake answers after it completed");
    xrt_native_wait_drop(wait);
    xrt_net_check(status, source);
    (void)xrt_native_task_result_status(cancelled, source);
    return handshake_code(outcome, source);
}

/* Only a client names the host of its peer. A client without a context uses
 * the default policy and names the protocols it offers. */
static int64_t handshake_begin(XrtNativeWait *wait, const XrtTlsConnectInput *input, const XrtArrayBacking *alpn,
    uint32_t source) {
    static const XrtNativeWaitOps operations = {handshake_resume, handshake_drop};
    XrtNetIo io;
    if (!xrt_net_io_begin(input->connection, source, &io)) return XR_NETERR_CANCELLED;
    XrtTlsConnect pending = {0};
    XrOsTlsStatus outcome = XR_OS_TLS_INVALID;
    const XrtManagedStatus status = !input->peer.hostname ? xrt_tls_accept_begin(input, &pending, &outcome) :
        input->context ? xrt_tls_connect_begin(input, &pending, &outcome) :
        xrt_tls_connect_default_begin(input->connection, input->peer, alpn->elements, alpn->length, &pending, &outcome);
    if (status == XRT_MANAGED_CLOSED) return handshake_code(XR_OS_TLS_CLOSED, source);
    xrt_net_check(status, source);
    if (outcome != XR_OS_TLS_PREPARED) {
        xrt_tls_connect_drop(&pending);
        return handshake_code(outcome, source);
    }
    NetHandshake *handshake = xrt_net_io_allocate(&io, sizeof(*handshake), source);
    *handshake = (NetHandshake){.billing=io.billing, .source=source};
    xrt_net_check(xrt_tls_handshake_task_adopt(&handshake->task, io.poller, &pending), source);
    *wait = (XrtNativeWait){.request=handshake, .operations=&operations};
    wait->ready = handshake_resume(wait, (XrtTaskResult){0});
    return wait->ready ? 0 : handshake_finish(wait, source);
}

static XrOsTlsClientOptions handshake_peer(const XrtStringBacking *hostname, int64_t deadline_ms) {
    return (XrOsTlsClientOptions){.hostname=(const char *)hostname->bytes, .hostname_length=hostname->length,
        .deadline_ms=deadline_ms > 0 ? (uint64_t)deadline_ms : 0};
}

/* The error code of the handshake, 0 when it succeeded. A failure closes the
 * connection. */
XRAY_API int64_t xrt_net_tls_connect(XrtNativeWait *wait, const XrtManagedHeader *connection,
    const XrtStringBacking *hostname, int64_t deadline_ms, const XrtManagedHeader *alpn, uint32_t source) {
    if (wait->request) return handshake_finish(wait, source);
    const XrtTlsConnectInput input = {.connection=(XrtManagedHeader *)connection,
        .peer=handshake_peer(hostname, deadline_ms)};
    return handshake_begin(wait, &input, (const XrtArrayBacking *)alpn, source);
}

XRAY_API int64_t xrt_net_tls_connect_with(XrtNativeWait *wait, const XrtManagedHeader *context,
    const XrtManagedHeader *connection, const XrtStringBacking *hostname, int64_t deadline_ms, uint32_t source) {
    if (wait->request) return handshake_finish(wait, source);
    const XrtTlsConnectInput input = {.connection=(XrtManagedHeader *)connection, .context=context,
        .peer=handshake_peer(hostname, deadline_ms)};
    return handshake_begin(wait, &input, NULL, source);
}

XRAY_API int64_t xrt_net_tls_accept(XrtNativeWait *wait, const XrtManagedHeader *context,
    const XrtManagedHeader *connection, int64_t deadline_ms, uint32_t source) {
    if (wait->request) return handshake_finish(wait, source);
    const XrtTlsConnectInput input = {.connection=(XrtManagedHeader *)connection, .context=context,
        .peer={.deadline_ms=deadline_ms > 0 ? (uint64_t)deadline_ms : 0}};
    return handshake_begin(wait, &input, NULL, source);
}

/* A socket failure is an answer, the others are failures of the runtime. */
static void tls_transfer_check(XrOsTlsStatus outcome, uint32_t source) {
    switch (outcome) {
    case XR_OS_TLS_READ: case XR_OS_TLS_WRITTEN: case XR_OS_TLS_EOF:
    case XR_OS_TLS_TIMEOUT: case XR_OS_TLS_CLOSED: case XR_OS_TLS_CANCELLED:
    case XR_OS_TLS_PROTOCOL: case XR_OS_TLS_VERIFY: case XR_OS_TLS_CONFIG: case XR_OS_TLS_IO:
        return;
    case XR_OS_TLS_OOM: xrt_net_check(XRT_MANAGED_OOM, source); return;
    case XR_OS_TLS_LIMIT: xrt_net_check(XRT_MANAGED_LIMIT, source); return;
    case XR_OS_TLS_OVERFLOW: xrt_net_check(XRT_MANAGED_OVERFLOW, source); return;
    case XR_OS_TLS_INVALID: xrt_net_check(XRT_MANAGED_ARGUMENT, source); return;
    default:
        XRT_PROVEN(false, "a TLS record delivers only a terminal I/O outcome");
        XR_UNREACHABLE();
    }
}

typedef struct NetTlsRead {
    XrtBillingOwner *billing;
    XrtTlsReadTask task;
    XrtManagedHeader *bytes;
    uint32_t source;
} NetTlsRead;

static XrtTaskHandle tls_read_resume(XrtNativeWait *wait, XrtTaskResult wake) {
    NetTlsRead *read = wait->request;
    return xrt_tls_read_task_step(&read->task, wake, read->source);
}

static void tls_read_drop(void *context) {
    NetTlsRead *read = context;
    xrt_tls_read_task_drop(&read->task);
    xrt_managed_drop(read->bytes);
    xrt_net_io_free(read->billing, read, sizeof(*read));
}

static const XrtNativeWaitOps tls_read_operations = {tls_read_resume, tls_read_drop};

/* The received bytes, none of them at the end of the stream. NULL when the
 * connection refused or failed. */
XRAY_API XrtManagedHeader *xrt_net_read(XrtNativeWait *wait, const XrtManagedHeader *connection, int64_t maximum,
    uint32_t source) {
    /* The plain read looks at the transport again under its lock, so an
     * upgrade after this look never delivers encrypted bytes. */
    if (wait->request ? wait->operations != &tls_read_operations : maximum <= 0 || !xrt_net_conn_is_tls(connection, source))
        return xrt_net_tcp_read(wait, connection, maximum, source);
    NetTlsRead *read = wait->request;
    if (!read) {
        XrtNetIo io;
        if (!xrt_net_io_begin(connection, source, &io)) return NULL;
        read = xrt_net_io_allocate(&io, sizeof(*read), source);
        *read = (NetTlsRead){.billing=io.billing, .bytes=xrt_net_receive_storage(maximum, source), .source=source};
        xrt_net_check(xrt_tls_read_task_begin(&read->task, io.poller, (XrtManagedHeader *)connection, (size_t)maximum,
            UINT64_MAX), source);
        *wait = (XrtNativeWait){.request=read, .operations=&tls_read_operations};
        wait->ready = tls_read_resume(wait, (XrtTaskResult){0});
        if (wait->ready) return NULL;
    }
    XrtArrayBacking *bytes = (XrtArrayBacking *)read->bytes;
    XrtTlsReadResult result = {0};
    xrt_net_check(xrt_tls_read_task_finish(&read->task, bytes->elements, bytes->capacity, &result), source);
    tls_transfer_check(result.outcome, source);
    const int64_t count = result.outcome == XR_OS_TLS_READ ? (int64_t)result.count :
        result.outcome == XR_OS_TLS_EOF ? 0 : -1;
    return xrt_net_received(wait, &read->bytes, count, result.cancellation, source);
}

typedef struct NetTlsWrite {
    XrtBillingOwner *billing;
    XrtTlsWriteTask task;
    XrtManagedHeader *bytes;
    uint32_t source;
} NetTlsWrite;

static XrtTaskHandle tls_write_resume(XrtNativeWait *wait, XrtTaskResult wake) {
    NetTlsWrite *write = wait->request;
    const XrtArrayBacking *bytes = (const XrtArrayBacking *)write->bytes;
    return xrt_tls_write_task_step(&write->task, bytes->elements, bytes->length, wake, write->source);
}

static void tls_write_drop(void *context) {
    NetTlsWrite *write = context;
    xrt_tls_write_task_drop(&write->task);
    xrt_managed_drop(write->bytes);
    xrt_net_io_free(write->billing, write, sizeof(*write));
}

static const XrtNativeWaitOps tls_write_operations = {tls_write_resume, tls_write_drop};

/* The number of bytes sent, fewer than all of them when the connection failed
 * in between and -1 when it sent nothing. */
XRAY_API int64_t xrt_net_write(XrtNativeWait *wait, const XrtManagedHeader *connection, const XrtManagedHeader *data,
    uint32_t source) {
    if (wait->request ? wait->operations != &tls_write_operations : !xrt_net_conn_is_tls(connection, source))
        return xrt_net_tcp_write(wait, connection, data, source);
    NetTlsWrite *write = wait->request;
    if (!write) {
        XrtNetIo io;
        if (!xrt_net_io_begin(connection, source, &io)) return -1;
        write = xrt_net_io_allocate(&io, sizeof(*write), source);
        *write = (NetTlsWrite){.billing=io.billing, .bytes=xrt_net_send_bytes(&io, data, source), .source=source};
        xrt_net_check(xrt_tls_write_task_begin(&write->task, io.poller, (XrtManagedHeader *)connection,
            ((const XrtArrayBacking *)data)->length, 0), source);
        *wait = (XrtNativeWait){.request=write, .operations=&tls_write_operations};
        wait->ready = tls_write_resume(wait, (XrtTaskResult){0});
        if (wait->ready) return -1;
    }
    XrtTlsWriteResult result = {0};
    xrt_net_check(xrt_tls_write_task_finish(&write->task, &result), source);
    xrt_native_wait_drop(wait);
    if (!xrt_native_task_result_status(result.cancellation, source)) tls_transfer_check(result.outcome, source);
    return result.count || result.outcome == XR_OS_TLS_WRITTEN ? (int64_t)result.count : -1;
}
