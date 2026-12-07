/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_OS_NET_TLS_H
#define XRAY_OS_NET_TLS_H

#include "base/xdefs.h"
#include "base/xio_policy.h"
#include "os/os_net.h"

typedef enum XrOsTlsStatus {
    XR_OS_TLS_PREPARED, XR_OS_TLS_WANT_READ, XR_OS_TLS_WANT_WRITE, XR_OS_TLS_CONNECTED,
    XR_OS_TLS_TIMEOUT, XR_OS_TLS_VERIFY, XR_OS_TLS_IO, XR_OS_TLS_PROTOCOL, XR_OS_TLS_CONFIG,
    XR_OS_TLS_INVALID, XR_OS_TLS_OOM, XR_OS_TLS_LIMIT, XR_OS_TLS_OVERFLOW, XR_OS_TLS_CANCELLED,
    XR_OS_TLS_READ, XR_OS_TLS_WRITTEN, XR_OS_TLS_EOF, XR_OS_TLS_CLOSED
} XrOsTlsStatus;

typedef struct XrOsTlsClient XrOsTlsClient;
typedef struct XrOsTlsClientOptions {
    const char *hostname;
    size_t hostname_length;
    const uint8_t *alpn;
    size_t alpn_length;
    const char *ca_file; /* NULL uses OpenSSL's default paths on POSIX. Windows requires explicit trust. */
    uint64_t deadline_ms;
} XrOsTlsClientOptions;

/* Prepare trust before scheduling I/O. DNS input uses ASCII A-labels, and
 * numeric IP uses address SANs with no SNI. The caller supplies an owned
 * connected stream from the OS transport. On success the caller's slot
 * is cleared. On failure the caller keeps the socket. */
XR_FUNC XrOsTlsStatus xr_os_tls_client_prepare(xr_socket_t *owned, XrOsTlsClientOptions,
    XrOsTlsClient **empty);
/* Each operation is serialized by the single provider caller. A successful
 * begin owns its buffer and absolute deadline through every retry. The
 * storage policy must remain valid through result retirement or drop.
 * A failed record begin preserves the prior result and connected stream. */
XR_FUNC XrOsTlsStatus xr_os_tls_client_read_begin(XrOsTlsClient *, const XrOsIoPolicy *,
    size_t maximum, uint64_t deadline_ms);
XR_FUNC XrOsTlsStatus xr_os_tls_client_write_begin(XrOsTlsClient *, const XrOsIoPolicy *,
    const uint8_t *bytes, size_t length, uint64_t deadline_ms);
/* Dispose unread application data before shutdown. Success requires both
 * alerts. A timed out shutdown still retires the socket. */
XR_FUNC XrOsTlsStatus xr_os_tls_client_shutdown_begin(XrOsTlsClient *, uint64_t deadline_ms);
/* Socket I/O is nonblocking, but trust validation may consult the filesystem.
 * Step uses the active operation deadline and closes the socket on a terminal
 * failure. EOF requires an authenticated peer close alert. */
XR_FUNC XrOsTlsStatus xr_os_tls_client_step(XrOsTlsClient *);
/* Cancelling a pending operation aborts the transport before returning.
 * A completed operation keeps its published result. */
XR_FUNC XrOsTlsStatus xr_os_tls_client_cancel(XrOsTlsClient *);
/* A successful read borrows its bytes until replacement or retirement.
 * A successful write reports only the accepted count, with no borrowed bytes. */
XR_FUNC bool xr_os_tls_client_record(const XrOsTlsClient *, const uint8_t **bytes, size_t *length);
XR_FUNC xr_socket_t xr_os_tls_client_socket(const XrOsTlsClient *);
/* The successfully negotiated bytes are borrowed until drop. */
XR_FUNC bool xr_os_tls_client_alpn(const XrOsTlsClient *, const uint8_t **bytes, size_t *length);
XR_FUNC void xr_os_tls_client_drop(XrOsTlsClient **owned);

#endif
