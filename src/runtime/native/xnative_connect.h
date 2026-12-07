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
/* A synchronous TCP borrow requires the caller to exclude explicit close
 * and ownership transfer. Upgrading and encrypted connections have no TCP loan. */
XR_FUNC XrtManagedStatus xrt_connect_socket_close(XrtManagedHeader *, const XrtValuePlan *);
XR_FUNC bool xrt_connect_socket_borrow(const XrtManagedHeader *, const XrtValuePlan *, xr_socket_t *descriptor);
/* One snapshot belongs to the authenticated logical connection across TCP and TLS. */
typedef struct XrtConnectDeadlines {
    uint64_t read_ms, write_ms;
} XrtConnectDeadlines;
XR_FUNC XrtManagedStatus xrt_connect_socket_set_deadline(XrtManagedHeader *, const XrtValuePlan *,
    int64_t deadline, int64_t direction, bool *changed);
XR_FUNC XrtManagedStatus xrt_connect_socket_deadlines(const XrtManagedHeader *, const XrtValuePlan *,
    XrtConnectDeadlines *);
XR_FUNC bool xrt_connect_socket_status(const XrtManagedHeader *, const XrtValuePlan *, XrOsConnectStatus *);
XR_FUNC XrtManagedStatus xrt_connect_socket_last_code(const XrtManagedHeader *, const XrtValuePlan *, int64_t *);
XR_FUNC XrtManagedStatus xrt_host_connect_bind(XrtBillingOwner *, XrtManagedLease, XrtManagedOps **);

/* During upgrade the connection itself lends no plaintext descriptor.
 * The ticket owns the original socket and its finalization charge until
 * moved into the actual TLS provider. Retain the ticket until settlement. */
typedef struct XrtConnectUpgrade {
    XrtManagedHeader *connection;
    xr_socket_t descriptor;
    bool charged;
} XrtConnectUpgrade;
XR_FUNC XrtManagedStatus xrt_connect_upgrade_begin(XrtManagedHeader *, const XrtValuePlan *,
    XrtConnectUpgrade *empty);
/* Only after the provider consumes the original descriptor. Move the existing
 * finalizer obligation to its managed encrypted owner in the same domain. */
XR_FUNC bool xrt_connect_upgrade_move_charge(XrtConnectUpgrade *, XrtBillingOwner *);
/* Successful finish moves the secure carrier into the original connection. A
 * closed race leaves it with the caller, which must retire it. */
XR_FUNC XrtManagedStatus xrt_connect_upgrade_finish(XrtConnectUpgrade *, XrtManagedHeader **secure);
XR_FUNC bool xrt_connect_upgrade_live(const XrtConnectUpgrade *);
XR_FUNC void xrt_connect_upgrade_drop(XrtConnectUpgrade *);
XR_FUNC XrtManagedStatus xrt_connect_secure_acquire(XrtManagedHeader *, const XrtValuePlan *,
    XrtManagedHeader **empty);

#endif
