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
typedef struct XrOsTlsClientContext XrOsTlsClientContext;
typedef struct XrOsTlsServerContext XrOsTlsServerContext;
typedef struct XrOsTlsClientContextOptions {
    const char *ca_file; /* NULL trusts SSL_CERT_FILE and SSL_CERT_DIR, without them what the system trusts. */
    const char *cert_file, *key_file;
    const uint8_t *alpn;
    size_t alpn_length;
} XrOsTlsClientContextOptions;
typedef struct XrOsTlsClientOptions {
    const char *hostname;
    size_t hostname_length;
    uint64_t deadline_ms;
} XrOsTlsClientOptions;
typedef struct XrOsTlsServerContextOptions {
    const char *cert_file, *key_file, *ca_file;
    const uint8_t *alpn;
    size_t alpn_length;
    bool require_client_certificate;
} XrOsTlsServerContextOptions;

/* Prepare verified peer policy before scheduling I/O. OpenSSL owns the
 * settings it needs after return. Sessions retain their own provider
 * reference and can outlive this immutable context owner. */
XR_FUNC XrOsTlsStatus xr_os_tls_client_context_new(XrOsTlsClientContextOptions, XrOsTlsClientContext **empty);
XR_FUNC void xr_os_tls_client_context_drop(XrOsTlsClientContext **owned);
/* DNS input uses ASCII A-labels, and numeric IP uses address SANs with no
 * SNI. On success the provider takes the connected stream and clears the
 * socket slot. On failure the caller retains the socket. */
XR_FUNC XrOsTlsStatus xr_os_tls_client_prepare(xr_socket_t *owned, const XrOsTlsClientContext *,
    XrOsTlsClientOptions, XrOsTlsClient **empty);
/* Server preference orders the ALPN offer. The configured provider owns the
 * certificate, trust and protocol bytes for all of its sessions. Accept
 * takes the connected socket only on successful preparation and returns
 * the same nonblocking record owner as the client operation. */
XR_FUNC XrOsTlsStatus xr_os_tls_server_context_new(XrOsTlsServerContextOptions, XrOsTlsServerContext **empty);
XR_FUNC void xr_os_tls_server_context_drop(XrOsTlsServerContext **owned);
XR_FUNC XrOsTlsStatus xr_os_tls_server_prepare(xr_socket_t *owned, const XrOsTlsServerContext *,
    uint64_t deadline_ms, XrOsTlsClient **empty);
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
/* Close after retiring its readiness owner. A completed record stays
 * available until its caller drops the client. */
XR_FUNC void xr_os_tls_client_close_transport(XrOsTlsClient *);
/* A successful read borrows its bytes until replacement or retirement.
 * A successful write reports only the accepted count, with no borrowed bytes. */
XR_FUNC bool xr_os_tls_client_record(const XrOsTlsClient *, const uint8_t **bytes, size_t *length);
XR_FUNC xr_socket_t xr_os_tls_client_socket(const XrOsTlsClient *);
/* The successfully negotiated bytes are borrowed until drop. */
XR_FUNC bool xr_os_tls_client_alpn(const XrOsTlsClient *, const uint8_t **bytes, size_t *length);
XR_FUNC void xr_os_tls_client_drop(XrOsTlsClient **owned);

#endif
