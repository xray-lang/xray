/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_CONNECT_ENTRY_H
#define XRAY_NATIVE_CONNECT_ENTRY_H

#include "xray_native_managed_root.h"
#include "xray_native_task.h"
#include "xray_native_value_image.h"

struct XrtConnectRequest;
struct XrtStringBacking;
typedef struct XrtConnectWait {
    struct XrtConnectRequest *request;
    XrtTaskHandle ready;
    XrtManagedHeader *payload;
} XrtConnectWait;

typedef struct XrtNativeConnectCall {
    const XrtValueImage *image;
    uint32_t type;
    const struct XrtStringBacking *address;
    int64_t port, deadline;
} XrtNativeConnectCall;

/* The connection fills the empty output when begin completes immediately or
 * when finish completes a pending wait. A pending wait owns the connection
 * until finish or drop. */
XRAY_API XrtManagedStatus xrt_native_net_connect_begin(XrtConnectWait *, const XrtNativeConnectCall *,
    XrtManagedHeader **empty, uint32_t source);
XRAY_API XrtManagedStatus xrt_native_net_connect_finish(XrtConnectWait *, XrtManagedHeader **empty);
XRAY_API void xrt_native_connect_drop(XrtConnectWait *);
XRAY_API void xrt_native_net_conn_close(const XrtValueImage *, uint32_t type,
    XrtManagedHeader *, uint32_t source);
XRAY_API int64_t xrt_native_net_conn_last_code(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, uint32_t source);
XRAY_API bool xrt_native_net_conn_is_tls(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, uint32_t source);
XRAY_API bool xrt_native_net_conn_set_deadline(const XrtValueImage *, uint32_t type,
    XrtManagedHeader *, int64_t deadline, int64_t direction, uint32_t source);

struct XrtNativeTcpReadRequest;
typedef struct XrtNativeTcpReadWait {
    struct XrtNativeTcpReadRequest *request;
    XrtTaskHandle ready;
} XrtNativeTcpReadWait;
typedef struct XrtNativeTcpReadCall {
    const XrtValueImage *image;
    uint32_t connection_type;
    XrtManagedHeader *connection;
    int64_t maximum, deadline_ms;
} XrtNativeTcpReadCall;

XRAY_API XrtManagedStatus xrt_native_net_tcp_read_begin(XrtNativeTcpReadWait *, const XrtNativeTcpReadCall *, uint32_t source);
XRAY_API void xrt_native_net_tcp_read_resume(XrtNativeTcpReadWait *, XrtTaskResult);
/* The received byte Array, or NULL for None. */
XRAY_API XrtManagedHeader *xrt_native_net_tcp_read_finish(XrtNativeTcpReadWait *, uint32_t source);
XRAY_API void xrt_native_net_tcp_read_drop(XrtNativeTcpReadWait *);

typedef struct XrtNativeListenerCall {
    const XrtValueImage *image;
    uint32_t result_type;
    int64_t port, backlog;
    bool force_ipv4;
} XrtNativeListenerCall;

/* The open listener, or NULL when the address is unavailable. */
XRAY_API XrtManagedHeader *xrt_native_net_listen(const XrtNativeListenerCall *, uint32_t source);
XRAY_API int64_t xrt_native_net_listener_port(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, uint32_t source);
XRAY_API void xrt_native_net_listener_close(const XrtValueImage *, uint32_t type,
    XrtManagedHeader *, uint32_t source);
XRAY_API bool xrt_native_net_accept_deadline(const XrtValueImage *, uint32_t type,
    XrtManagedHeader *, int64_t deadline_ms, uint32_t source);

typedef struct XrtAcceptWait {
    struct XrtAcceptRequest *request;
    XrtTaskHandle ready;
} XrtAcceptWait;

typedef struct XrtNativeNetAcceptCall {
    const XrtValueImage *image;
    uint32_t listener_type, result_type;
    XrtManagedHeader *listener;
} XrtNativeNetAcceptCall;

/* A completed accept fills the empty output with the accepted connection, or
 * leaves it empty for None. A pending wait owns the result until finish or drop. */
XRAY_API XrtManagedStatus xrt_native_net_accept_begin(XrtAcceptWait *, const XrtNativeNetAcceptCall *,
    XrtManagedHeader **empty, uint32_t source);
/* The pending accept must be owned by the active frame's execution. */
XRAY_API XrtManagedStatus xrt_native_net_accept_park(const XrtAcceptWait *,
    XrtManagedRoot *, XrtManagedFrame *, XrtManagedFrame **,
    const XrtManagedFrameCapture *, size_t, const XrtTaskFrameCapture *, size_t);
XRAY_API XrtManagedStatus xrt_native_net_accept_finish(XrtAcceptWait *, XrtManagedHeader **empty);
XRAY_API void xrt_native_accept_drop(XrtAcceptWait *);

#endif
