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

#endif
