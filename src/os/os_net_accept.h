/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_net_accept.h - Cancellable TCP listener operation
 *
 * The caller pins the full-width listening socket through completion. An
 * operation stays at one address until its readiness or cancellation is drained.
 */
#ifndef XRAY_OS_NET_ACCEPT_H
#define XRAY_OS_NET_ACCEPT_H

#include "base/xdefs.h"
#include "os_net.h"

typedef enum XrOsAcceptStatus {
    XR_ACCEPT_UNUSED, XR_ACCEPT_PENDING, XR_ACCEPT_OK, XR_ACCEPT_TIMEOUT,
    XR_ACCEPT_CLOSED, XR_ACCEPT_CANCELLED, XR_ACCEPT_IO
} XrOsAcceptStatus;

typedef struct XrOsAcceptResult {
    XrOsAcceptStatus status;
    int error;
} XrOsAcceptResult;

#ifdef XR_OS_WINDOWS
enum { XR_ACCEPT_ADDRESS_SIZE = sizeof(struct sockaddr_storage) + 16 };
#endif

typedef struct XrOsAcceptOperation {
#ifdef XR_OS_WINDOWS
    OVERLAPPED overlapped;
    xr_socket_t peer;
    DWORD received;
    bool pending;
    unsigned char addresses[2 * XR_ACCEPT_ADDRESS_SIZE];
#else
    int interrupt[2];
#endif
} XrOsAcceptOperation;

/* Only PENDING owns platform state. Await drains it, even on timeout.
 * Cancel may race await while the operation and descriptor remain live.
 * Dispose runs once after await and after excluding concurrent cancellation. */
XR_FUNC XrOsAcceptResult xr_os_accept_start(xr_socket_t listener, XrOsAcceptOperation *);
XR_FUNC bool xr_os_accept_cancel(xr_socket_t listener, XrOsAcceptOperation *);
XR_FUNC XrOsAcceptResult xr_os_accept_await(xr_socket_t listener, XrOsAcceptOperation *,
    uint64_t deadline_ms, xr_socket_t *empty);
XR_FUNC void xr_os_accept_dispose(XrOsAcceptOperation *);

#endif // XRAY_OS_NET_ACCEPT_H
