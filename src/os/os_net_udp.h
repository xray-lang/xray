/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_OS_NET_UDP_H
#define XRAY_OS_NET_UDP_H

#include "os_net_connect.h"

typedef struct XrOsUdpDestination {
    struct sockaddr_storage address;
    size_t length;
} XrOsUdpDestination;

/* Parse an IPv4 or IPv6 literal. The destination is unchanged on failure. */
XR_FUNC bool xr_os_udp_destination(const char *literal, uint16_t port, XrOsUdpDestination *output);
/* Attempt one send on a nonblocking socket. Zero bytes still sends a datagram.
 * On failure, error receives the raw socket error. */
XR_FUNC ssize_t xr_os_udp_send(xr_socket_t descriptor, const XrOsUdpDestination *destination,
    const uint8_t *bytes, size_t length, int *error);

typedef struct XrOsUdpPeer {
    char host[INET6_ADDRSTRLEN];
    uint16_t port;
} XrOsUdpPeer;

/* The caller owns the nonblocking socket on success. An empty literal
 * selects the IPv4 wildcard. Every other literal must be a numeric address. */
XR_FUNC bool xr_os_udp_bind(uint16_t port, const char *literal, xr_socket_t *empty);
/* Join an IPv4 group on the system-selected interface with the supplied IP options. */
XR_FUNC bool xr_os_udp_multicast_bind(const char *group, uint16_t port, uint8_t ttl,
    bool loopback, xr_socket_t *empty);

/* One nonblocking attempt consumes one datagram. Return the copied prefix
 * length, including zero for an empty datagram, and publish the numeric peer.
 * A failure returns -1 and a raw socket error, leaving the peer unchanged.
 * The caller supplies positive-capacity scratch storage. */
XR_FUNC ssize_t xr_os_udp_receive(xr_socket_t descriptor, uint8_t *bytes, size_t capacity,
    XrOsUdpPeer *peer, int *error);

#endif
