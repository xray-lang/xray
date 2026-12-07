/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_OS_NET_READINESS_H
#define XRAY_OS_NET_READINESS_H

#include "base/xdefs.h"
#include "os/os_net.h"

#ifdef XR_OS_WINDOWS
typedef WSAPOLLFD XrOsNetPollFd;
enum { XR_OS_NET_POLL_READ = POLLRDNORM, XR_OS_NET_POLL_WRITE = POLLWRNORM };
#else
#include <poll.h>
typedef struct pollfd XrOsNetPollFd;
enum { XR_OS_NET_POLL_READ = POLLIN, XR_OS_NET_POLL_WRITE = POLLOUT };
#endif

typedef struct XrOsNetWake {
    xr_socket_t reader, writer;
} XrOsNetWake;
#define XR_OS_NET_WAKE_EMPTY { XR_INVALID_SOCKET, XR_INVALID_SOCKET }

/* A wake owner holds both endpoints. Close only after the waiting thread
 * and all possible signalers have left. Pending signals can coalesce. */
XR_FUNC bool xr_os_net_wake_open(XrOsNetWake *empty);
XR_FUNC void xr_os_net_wake_close(XrOsNetWake *owned);
XR_FUNC bool xr_os_net_wake_signal(const XrOsNetWake *);
XR_FUNC bool xr_os_net_wake_drain(const XrOsNetWake *);
/* Returns the number of entries with events, zero on timeout/interruption,
 * or a negative value on failure. The array carries native socket width. */
XR_FUNC int xr_os_net_poll(XrOsNetPollFd *, size_t count, int timeout_ms);

#endif
