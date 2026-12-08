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
    XrtManagedFrame *frame;
    size_t slot;
    XrtManagedHeader *payload;
} XrtConnectWait;

typedef struct XrtNativeConnectCall {
    const XrtValueImage *image;
    uint32_t type;
    XrtManagedFrame *frame;
    size_t slot;
    const struct XrtStringBacking *address;
    int64_t port, deadline;
} XrtNativeConnectCall;

XRAY_API XrtManagedStatus xrt_native_net_connect_begin(XrtConnectWait *, const XrtNativeConnectCall *, uint32_t source);
XRAY_API XrtManagedStatus xrt_native_net_connect_finish(XrtConnectWait *);
XRAY_API void xrt_native_connect_drop(XrtConnectWait *);
XRAY_API void xrt_native_net_conn_close(const XrtValueImage *, uint32_t type,
    XrtManagedHeader *, uint32_t source);
XRAY_API int64_t xrt_native_net_conn_last_code(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, uint32_t source);

typedef struct XrtNativeListenerCall {
    const XrtValueImage *image;
    uint32_t result_type;
    XrtManagedFrame *frame;
    size_t destination, temporary, offset, temporary_owner_offset;
    int64_t port, backlog;
    bool force_ipv4;
} XrtNativeListenerCall;

XRAY_API void xrt_native_net_listen(const XrtNativeListenerCall *, uint32_t source);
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
    XrtManagedFrame *frame;
    size_t destination, temporary, offset, temporary_owner_offset;
} XrtNativeNetAcceptCall;

XRAY_API XrtManagedStatus xrt_native_net_accept_begin(XrtAcceptWait *, const XrtNativeNetAcceptCall *, uint32_t source);
typedef struct XrtAcceptTaskCapture {
    XrtTaskHandle held, borrowed;
} XrtAcceptTaskCapture;
/* The continuation's managed and Task captures acquire together before its
 * active frame detaches. A failure leaves the original owners in place. */
XRAY_API XrtManagedStatus xrt_native_net_accept_park(const XrtAcceptWait *,
    XrtManagedRoot *, XrtManagedFrame *, XrtManagedFrame **,
    const XrtManagedFrameCapture *, size_t, const XrtAcceptTaskCapture *, size_t);
XRAY_API XrtManagedStatus xrt_native_net_accept_finish(XrtAcceptWait *);
XRAY_API void xrt_native_accept_drop(XrtAcceptWait *);

#endif
