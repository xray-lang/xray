/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_OS_NET_TLS_H
#define XRAY_OS_NET_TLS_H

#include "base/xdefs.h"
#include "os/os_net.h"

typedef enum XrOsTlsStatus {
    XR_OS_TLS_PREPARED, XR_OS_TLS_WANT_READ, XR_OS_TLS_WANT_WRITE, XR_OS_TLS_CONNECTED,
    XR_OS_TLS_TIMEOUT, XR_OS_TLS_VERIFY, XR_OS_TLS_IO, XR_OS_TLS_PROTOCOL, XR_OS_TLS_CONFIG,
    XR_OS_TLS_INVALID, XR_OS_TLS_OOM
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
/* Step belongs to the single provider caller. Socket I/O is nonblocking,
 * but trust validation may consult the filesystem. The step always uses
 * the absolute deadline captured at prepare. Terminal failure closes
 * the socket and remains settled until drop. */
XR_FUNC XrOsTlsStatus xr_os_tls_client_step(XrOsTlsClient *);
XR_FUNC xr_socket_t xr_os_tls_client_socket(const XrOsTlsClient *);
/* The successfully negotiated bytes are borrowed until drop. */
XR_FUNC bool xr_os_tls_client_alpn(const XrOsTlsClient *, const uint8_t **bytes, size_t *length);
XR_FUNC void xr_os_tls_client_drop(XrOsTlsClient **owned);

#endif
