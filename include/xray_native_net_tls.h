/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_NET_TLS_H
#define XRAY_NATIVE_NET_TLS_H

#include "xray_native_connect.h"
#include "xray_native_task.h"
#include "xray_native_value_image.h"

struct XrtNativeTlsRequest;
typedef struct XrtNativeTlsWait {
    struct XrtNativeTlsRequest *request;
    XrtTaskHandle ready;
} XrtNativeTlsWait;

typedef struct XrtNativeTlsCall {
    const XrtValueImage *image;
    uint32_t connection_type;
    XrtManagedHeader *connection;
    const XrtManagedHeader *hostname, *alpn;
    int64_t deadline_ms;
} XrtNativeTlsCall;

typedef struct XrtNativeTlsServerContextCall {
    const XrtValueImage *image;
    uint32_t result_type;
    XrtManagedFrame *frame;
    size_t destination, temporary, offset, temporary_owner_offset;
    const XrtManagedHeader *cert_file, *key_file, *ca_file, *alpn;
    bool require_client_certificate;
} XrtNativeTlsServerContextCall;

XRAY_API void xrt_native_tls_server_context(const XrtNativeTlsServerContextCall *, uint32_t source);

typedef struct XrtNativeTlsServerCall {
    const XrtValueImage *image;
    uint32_t connection_type, context_type;
    XrtManagedHeader *connection;
    const XrtManagedHeader *context;
    int64_t deadline_ms;
} XrtNativeTlsServerCall;

typedef struct XrtNativeTlsResult {
    int64_t code;
    XrtTaskResult cancellation;
} XrtNativeTlsResult;

/* Begin and resume run on the owning Task or root continuation. The caller
 * keeps the wait in its resumable activation until finish or unwind. */
XRAY_API XrtManagedStatus xrt_native_net_tls_handshake_begin(XrtNativeTlsWait *, const XrtNativeTlsCall *,
    uint32_t source);
XRAY_API XrtManagedStatus xrt_native_net_tls_handshake_server_begin(XrtNativeTlsWait *,
    const XrtNativeTlsServerCall *, uint32_t source);
XRAY_API void xrt_native_net_tls_handshake_resume(XrtNativeTlsWait *, XrtTaskResult wake);
XRAY_API XrtManagedStatus xrt_native_net_tls_handshake_finish(XrtNativeTlsWait *, XrtNativeTlsResult *);
XRAY_API void xrt_native_net_tls_handshake_drop(XrtNativeTlsWait *);

struct XrtNativeTlsReadRequest;
struct XrtNativeFileResult;
XRAY_API void xrt_native_net_tls_negotiated_protocol(const XrtValueImage *, uint32_t type,
    XrtManagedHeader *, const struct XrtNativeFileResult *, size_t temporary_owner_offset, uint32_t source);

typedef struct XrtNativeTlsReadWait {
    struct XrtNativeTlsReadRequest *request;
    XrtTaskHandle ready;
} XrtNativeTlsReadWait;
typedef struct XrtNativeTlsReadCall {
    const XrtValueImage *image;
    uint32_t connection_type;
    XrtManagedHeader *connection;
    int64_t maximum, deadline_ms;
} XrtNativeTlsReadCall;

/* Reserve an independent Array before provider work. The parked continuation
 * owns it until finish publishes the actual byte count, or a clean EOF. */
XRAY_API XrtManagedStatus xrt_native_net_tls_read_begin(XrtNativeTlsReadWait *, const XrtNativeTlsReadCall *,
    uint32_t source);
XRAY_API void xrt_native_net_tls_read_resume(XrtNativeTlsReadWait *, XrtTaskResult wake);
XRAY_API void xrt_native_net_tls_read_finish(XrtNativeTlsReadWait *, const struct XrtNativeFileResult *,
    size_t temporary_owner_offset, uint32_t source);
XRAY_API void xrt_native_net_tls_read_drop(XrtNativeTlsReadWait *);

/* A TLS-enabled SDK uses the established transport without exposing it in the caller. */
typedef struct XrtNativeStreamReadWait {
    union {
        XrtNativeTcpReadWait tcp;
        XrtNativeTlsReadWait tls;
    } transport;
    XrtTaskHandle ready;
    bool request, secure;
} XrtNativeStreamReadWait;

XRAY_API XrtManagedStatus xrt_native_net_stream_read_begin(XrtNativeStreamReadWait *,
    const XrtNativeTcpReadCall *, uint32_t source);
XRAY_API void xrt_native_net_stream_read_resume(XrtNativeStreamReadWait *, XrtTaskResult wake);
XRAY_API void xrt_native_net_stream_read_finish(XrtNativeStreamReadWait *, const struct XrtNativeFileResult *,
    size_t temporary_owner_offset, uint32_t source);
XRAY_API void xrt_native_net_stream_read_drop(XrtNativeStreamReadWait *);
XRAY_API XrtManagedStatus xrt_native_net_stream_read_into_begin(XrtNativeStreamReadWait *, XrtNetReadInto *,
    const XrtNativeTcpReadCall *, uint32_t source);
XRAY_API int64_t xrt_native_net_stream_read_into_finish(XrtNativeStreamReadWait *, XrtNetReadInto *,
    XrtPlace, size_t temporary, uint32_t source);

struct XrtNativeTlsWriteRequest;
typedef struct XrtNativeStreamWriteWait {
    union {
        XrtNativeTcpWriteWait tcp;
        struct XrtNativeTlsWriteRequest *tls;
    } transport;
    XrtTaskHandle ready;
    XrtTaskResult cancellation;
    bool request, secure;
} XrtNativeStreamWriteWait;

XRAY_API XrtManagedStatus xrt_native_net_stream_write_begin(XrtNativeStreamWriteWait *,
    const XrtNativeTcpWriteCall *, uint32_t source);
XRAY_API void xrt_native_net_stream_write_resume(XrtNativeStreamWriteWait *, XrtTaskResult wake);
XRAY_API int64_t xrt_native_net_stream_write_finish(XrtNativeStreamWriteWait *, uint32_t source);
XRAY_API void xrt_native_net_stream_write_drop(XrtNativeStreamWriteWait *);

#endif
