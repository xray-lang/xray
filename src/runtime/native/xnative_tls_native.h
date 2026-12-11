/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_TLS_NATIVE_H
#define XNATIVE_TLS_NATIVE_H

#include "xnative_value_plan.h"
#include "xnative_net_read.h"

XR_FUNC XrtManagedStatus xrt_net_tls_protocol_publish(XrtManagedHeader *, const XrtValuePlan *,
    const XrtNativeFileResult *, size_t temporary_owner_offset);
#include "xray_native_net_tls.h"

XR_FUNC XrtManagedStatus xrt_net_tls_server_context(const XrtNativeTlsServerContextCall *, XrtBoundClass);

/* The register engine already holds the exact bound connection plan. */
XR_FUNC XrtManagedStatus xrt_net_tls_handshake_begin(XrtNativeTlsWait *, const XrtNativeTlsCall *,
    const XrtValuePlan *, uint32_t source);

XR_FUNC XrtManagedStatus xrt_net_tls_handshake_server_begin(XrtNativeTlsWait *, const XrtNativeTlsServerCall *,
    const XrtValuePlan *connection, const XrtValuePlan *context, uint32_t source);
XR_FUNC XrtManagedStatus xrt_net_tls_read_begin(XrtNativeTlsReadWait *, const XrtNativeTlsReadCall *,
    const XrtValuePlan *, uint32_t source);
XR_FUNC XrtManagedStatus xrt_net_stream_read_begin(XrtNativeStreamReadWait *, const XrtNativeTcpReadCall *,
    const XrtValuePlan *, uint32_t source);
XR_FUNC XrtManagedStatus xrt_net_stream_read_begin_reserved(XrtNativeStreamReadWait *,
    const XrtNativeTcpReadCall *, const XrtValuePlan *, XrtManagedHeader **provided, uint32_t source);
XR_FUNC XrtManagedStatus xrt_net_stream_read_collect(XrtNativeStreamReadWait *, XrtNetReadResult *);
XR_FUNC XrtManagedStatus xrt_net_stream_write_begin(XrtNativeStreamWriteWait *, const XrtNativeTcpWriteCall *,
    const XrtValuePlan *, uint32_t source);

#endif
