/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_OS_NET_UDP_H
#define XRAY_OS_NET_UDP_H

#include "os_net_connect.h"

/* The caller owns the nonblocking socket on success. An empty literal
 * selects the IPv4 wildcard. Every other literal must be a numeric address. */
XR_FUNC bool xr_os_udp_bind(uint16_t port, const char *literal, xr_socket_t *empty);
/* Join an IPv4 group on the system-selected interface with the supplied IP options. */
XR_FUNC bool xr_os_udp_multicast_bind(const char *group, uint16_t port, uint8_t ttl,
    bool loopback, xr_socket_t *empty);

#endif
