/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_TLS_CLIENT_H
#define XNATIVE_TLS_CLIENT_H

#include "xnative_connect.h"
#include "os/os_net_tls.h"

typedef struct XrtTlsStream XrtTlsStream;
typedef struct XrtTlsConnect {
    XrtConnectUpgrade upgrade;
    XrtManagedHeader *stream;
    uint64_t deadline_ms;
} XrtTlsConnect;
typedef struct XrtTlsConnectInput {
    XrtManagedHeader *connection;
    const XrtValuePlan *connection_plan;
    const XrtManagedHeader *context;
    const XrtValuePlan *context_plan;
    XrOsTlsClientOptions peer;
} XrtTlsConnectInput;

/* A configured context fills the empty output. A refused configuration
 * returns OK, leaves the output empty and reports its provider status. */
XR_FUNC XrtManagedStatus xrt_tls_context_create(XrtManagedHeader **empty, XrtBoundClass,
    XrOsTlsClientContextOptions, XrOsTlsStatus *);
XR_FUNC XrtManagedStatus xrt_tls_server_context_create(XrtManagedHeader **empty, XrtBoundClass,
    XrOsTlsServerContextOptions, XrOsTlsStatus *);
/* The caller owns the provisional upgrade and serializes all steps until
 * verified publication or retirement. The original connection never lends
 * TCP during the provisional upgrade or after secure publication. */
XR_FUNC XrtManagedStatus xrt_tls_connect_begin(const XrtTlsConnectInput *, XrtTlsConnect *, XrOsTlsStatus *);
/* The server input carries only the peer deadline. Its context determines
 * certificate verification policy. A role mismatch retains the TCP loan. */
XR_FUNC XrtManagedStatus xrt_tls_accept_begin(const XrtTlsConnectInput *, XrtTlsConnect *, XrOsTlsStatus *);
XR_FUNC XrtManagedStatus xrt_tls_connect_default_begin(XrtManagedHeader *, const XrtValuePlan *,
    XrOsTlsClientOptions peer, const uint8_t *alpn, size_t alpn_length, XrtTlsConnect *, XrOsTlsStatus *);
/* The caller verifies that suspension and cancellation have settled before
 * taking the second step. Only a verified provider can be published. */
XR_FUNC XrOsTlsStatus xrt_tls_connect_advance(XrtTlsConnect *);
XR_FUNC XrtManagedStatus xrt_tls_connect_publish(XrtTlsConnect *);
XR_FUNC XrtManagedStatus xrt_tls_connect_step(XrtTlsConnect *, XrOsTlsStatus *);
XR_FUNC xr_socket_t xrt_tls_connect_poll_socket(const XrtTlsConnect *);
XR_FUNC void xrt_tls_connect_drop(XrtTlsConnect *);
XR_FUNC void xrt_tls_connect_fail(XrtTlsConnect *, XrOsTlsStatus);
XR_FUNC XrtManagedStatus xrt_tls_handshake_code(XrOsTlsStatus, XrNetErrorKind *);

/* ALPN names have a one-byte length. The query copies an immutable snapshot
 * while it owns a hold on the published TLS carrier. */
typedef struct XrtTlsProtocol {
    uint8_t bytes[UINT8_MAX], length;
} XrtTlsProtocol;
XR_FUNC XrtManagedStatus xrt_tls_negotiated_protocol(XrtManagedHeader *, const XrtValuePlan *, XrtTlsProtocol *);

/* The caller retains the managed carrier and serializes provider operations.
 * The descriptor is only a readiness identity for the encrypted transport. */
XR_FUNC XrtTlsStream *xrt_tls_stream_borrow(XrtManagedHeader *);
XR_FUNC bool xrt_tls_stream_claim(XrtTlsStream *);
XR_FUNC void xrt_tls_stream_release_claim(XrtTlsStream *);
XR_FUNC xr_socket_t xrt_tls_stream_poll_socket(const XrtTlsStream *);
XR_FUNC XrOsTlsStatus xrt_tls_stream_step(XrtTlsStream *);
XR_FUNC XrOsTlsStatus xrt_tls_stream_read(XrtTlsStream *, size_t, uint64_t deadline);
XR_FUNC XrOsTlsStatus xrt_tls_stream_write(XrtTlsStream *, const uint8_t *, size_t, uint64_t deadline);
XR_FUNC XrOsTlsStatus xrt_tls_stream_shutdown(XrtTlsStream *, uint64_t deadline);
XR_FUNC XrOsTlsStatus xrt_tls_stream_cancel(XrtTlsStream *);
XR_FUNC void xrt_tls_stream_close_transport(XrtTlsStream *);
XR_FUNC bool xrt_tls_stream_record(const XrtTlsStream *, const uint8_t **, size_t *);
#endif // XNATIVE_TLS_CLIENT_H
