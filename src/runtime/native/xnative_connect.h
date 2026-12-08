/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_CONNECT_H
#define XRAY_NATIVE_CONNECT_H

#include "os/os_net_connect.h"
#include "xnative_value_image.h"
#include "xray_native_connect.h"

/* A pending wait owns the preallocated result independently of its frame.
 * Finish publishes into the active receiver. Drop releases the unused result.
 * The provider owns the socket until completion transfers it. */
XR_FUNC XrtManagedStatus xrt_native_connect_begin(const struct XrtStringBacking *, int64_t port,
    int64_t deadline_ms, XrtBoundClass, XrtConnectWait *, XrtManagedFrame *, size_t slot, XrOsConnectStatus *);
XR_FUNC XrtManagedStatus xrt_native_connect_finish(XrtConnectWait *, XrOsConnectStatus *);
/* An unexposed owner is prepared before connect or accept reaches the OS. */
XR_FUNC bool xrt_connect_socket_binding_matches(XrtBoundClass);
XR_FUNC XrtManagedStatus xrt_connect_socket_prepare(XrtBoundClass, XrtManagedHeader **empty);
XR_FUNC void xrt_connect_socket_attach(XrtManagedHeader *, xr_socket_t *owned);
/* A synchronous borrow requires the caller to exclude an explicit close. */
XR_FUNC XrtManagedStatus xrt_connect_socket_close(XrtManagedHeader *, const XrtValuePlan *);
XR_FUNC bool xrt_connect_socket_borrow(const XrtManagedHeader *, const XrtValuePlan *, xr_socket_t *descriptor);
XR_FUNC bool xrt_connect_socket_status(const XrtManagedHeader *, const XrtValuePlan *, XrOsConnectStatus *);
XR_FUNC XrtManagedStatus xrt_connect_socket_last_code(const XrtManagedHeader *, const XrtValuePlan *, int64_t *);
XR_FUNC XrtManagedStatus xrt_host_connect_bind(XrtBillingOwner *, XrtManagedLease, XrtManagedOps **);

#endif
