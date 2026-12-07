/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_NET_LISTENER_H
#define XRAY_NATIVE_NET_LISTENER_H

#include "xnative_host_nullable.h"
#include "xnative_value_image.h"

typedef struct XrtListenerOptions {
    int64_t port, backlog;
    bool force_ipv4;
} XrtListenerOptions;

XR_FUNC XrtManagedStatus xrt_listener_bind(XrtBillingOwner *, XrtManagedLease, XrtManagedOps **);
XR_FUNC XrtManagedStatus xrt_listener_open(const XrtHostNullableSlots *, XrtBoundClass,
    XrtListenerOptions, uint32_t source);
XR_FUNC XrtManagedStatus xrt_listener_close(XrtManagedHeader *, const XrtValuePlan *);
XR_FUNC XrtManagedStatus xrt_listener_port(const XrtManagedHeader *, const XrtValuePlan *, int64_t *);

#endif // XRAY_NATIVE_NET_LISTENER_H
