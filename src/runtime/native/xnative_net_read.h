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

/* A receive owns its candidate independently of the caller's active Frame.
 * A negative count is the terminal transport error, zero is clean EOF. */
typedef struct XrtNetReadResult {
    XrtManagedHeader *array;
    XrtTaskResult cancellation;
    int64_t count;
} XrtNetReadResult;

XR_FUNC XrtManagedStatus xrt_net_read_into_publish(XrtNetReadInto *, XrtPlace, size_t temporary,
    XrtNetReadResult *);
XR_FUNC int64_t xrt_net_read_into_finish(XrtNetReadInto *, XrtPlace, size_t temporary,
    XrtNetReadResult *, XrtManagedStatus, uint32_t source);
XR_FUNC void xrt_net_read_result_drop(XrtNetReadResult *);

XR_FUNC XrtManagedStatus xrt_net_read_reserve(XrtValueRoot *, size_t capacity, XrtManagedHeader **empty);
/* Give the reserved Array its received length and move it to the output. */
XR_FUNC XrtManagedStatus xrt_net_read_take(XrtManagedHeader **owned, size_t count, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_net_read_storage(XrtValueRoot *, XrtBillingOwner *, size_t maximum,
    XrtManagedHeader **provided, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_net_read_prepare(const XrtNativeFileResult *, size_t temporary, XrtHostNullablePlaces *);
XR_FUNC XrtManagedStatus xrt_net_read_stage(const XrtHostNullablePlaces *, XrtManagedHeader **owned, size_t count);
XR_FUNC void xrt_net_read_publish(const XrtHostNullablePlaces *, bool present, uint32_t source);
XR_FUNC XrtManagedStatus xrt_net_tcp_read_begin(XrtNativeTcpReadWait *, const XrtNativeTcpReadCall *,
    const XrtValuePlan *, uint32_t source);
XR_FUNC XrtManagedStatus xrt_net_tcp_read_begin_reserved(XrtNativeTcpReadWait *, const XrtNativeTcpReadCall *,
    const XrtValuePlan *, XrtManagedHeader **provided, uint32_t source);
XR_FUNC XrtManagedStatus xrt_net_udp_receive_into_begin(XrtNativeUdpReceiveWait *, XrtNetReadInto *,
    const XrtNativeTcpReadCall *, const XrtValuePlan *, uint32_t source);
XR_FUNC XrtManagedStatus xrt_net_tcp_read_collect(XrtNativeTcpReadWait *, XrtNetReadResult *);

#endif
