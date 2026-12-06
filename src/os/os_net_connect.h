/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_OS_NET_CONNECT_H
#define XRAY_OS_NET_CONNECT_H

#include "base/xdefs.h"
#include "os/os_net.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum XrOsConnectStatus {
    XR_OS_CONNECT_OK, XR_OS_CONNECT_PENDING, XR_OS_CONNECT_INVALID,
    XR_OS_CONNECT_TIMEOUT, XR_OS_CONNECT_REFUSED, XR_OS_CONNECT_RESET, XR_OS_CONNECT_IO
} XrOsConnectStatus;

XR_FUNC void xr_os_connect_close(xr_socket_t *descriptor);

#ifdef XR_OS_WINDOWS
typedef struct XrOsConnectOperation {
    OVERLAPPED overlapped;
    struct sockaddr_storage address;
    DWORD sent;
} XrOsConnectOperation;

XR_FUNC bool xr_os_connect_port_open(HANDLE *port);
XR_FUNC void xr_os_connect_port_close(HANDLE port);
XR_FUNC bool xr_os_connect_port_wake(HANDLE port);
/* A submitted operation has exactly one packet even if ConnectEx returns
 * success immediately. The caller keeps it through that packet. */
XR_FUNC XrOsConnectStatus xr_os_connect_open(HANDLE port, const char *literal, uint16_t socket_port,
    XrOsConnectOperation *, xr_socket_t *descriptor);
XR_FUNC void xr_os_connect_cancel(xr_socket_t *descriptor, XrOsConnectOperation *);
XR_FUNC bool xr_os_connect_port_read(HANDLE port, int timeout_ms, XrOsConnectOperation **operation, DWORD *error);
XR_FUNC XrOsConnectStatus xr_os_connect_settle(xr_socket_t descriptor, DWORD error);
#else
#include <poll.h>

/* The attempt owns its descriptor until the caller consumes it or closes it.
 * Open never waits for DNS or I/O. Settle is called only after readiness. */
XR_FUNC XrOsConnectStatus xr_os_connect_open(const char *, uint16_t, xr_socket_t *descriptor);
XR_FUNC XrOsConnectStatus xr_os_connect_settle(xr_socket_t descriptor);

XR_FUNC bool xr_os_connect_interrupt_open(int ends[2]);
XR_FUNC bool xr_os_connect_interrupt(int descriptor);
XR_FUNC bool xr_os_connect_drain(int descriptor);
XR_FUNC int xr_os_connect_poll(struct pollfd *, size_t count, int timeout_ms);
#endif

#endif
