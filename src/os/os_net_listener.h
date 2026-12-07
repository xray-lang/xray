/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_OS_NET_LISTENER_H
#define XRAY_OS_NET_LISTENER_H

#include "base/xdefs.h"
#include "os_net.h"
#include <stdint.h>

/* Publishes a real nonblocking, non-inheritable listener and its bound port
 * together. A false result leaves the empty socket and releases Winsock. */
XR_FUNC bool xr_os_listener_open(uint16_t port, int backlog, bool force_ipv4,
    xr_socket_t *empty, uint16_t *bound_port);

#endif // XRAY_OS_NET_LISTENER_H
