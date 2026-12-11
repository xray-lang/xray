/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_NET_READ_H
#define XNATIVE_NET_READ_H

#include "xnative_connect.h"
#include "xnative_values.h"
#include "xray_native_values.h"

XR_FUNC XrtManagedStatus xrt_net_read_reserve(XrtValueRoot *, size_t capacity, XrtManagedHeader **empty);
/* Give the reserved Array its received length and move it to the output. */
XR_FUNC XrtManagedStatus xrt_net_read_take(XrtManagedHeader **owned, size_t count, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_net_tcp_read_begin(XrtNativeTcpReadWait *, const XrtNativeTcpReadCall *,
    const XrtValuePlan *, uint32_t source);

#endif
