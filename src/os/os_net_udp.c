/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "os_net_udp.h"
#include "os_exec_fd.h"

#ifdef XR_OS_WINDOWS
typedef int XrUdpAddressLength;
typedef DWORD XrUdpMulticastOption;
#else
typedef socklen_t XrUdpAddressLength;
typedef unsigned char XrUdpMulticastOption;
#endif

/* The successful descriptor carries one Winsock startup reference to its owner. */
static xr_socket_t udp_socket(int family) {
#ifdef XR_OS_WINDOWS
    xr_socket_t descriptor = WSASocketW(family, SOCK_DGRAM, IPPROTO_UDP, NULL, 0,
        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (descriptor != XR_INVALID_SOCKET && xr_socket_set_nonblocking(descriptor) != 0) {
        xr_os_connect_close(&descriptor);
        return XR_INVALID_SOCKET;
    }
#else
    xr_socket_t descriptor = xr_os_exec_datagram_socket(family);
#endif
    if (descriptor == XR_INVALID_SOCKET) xr_winsock_cleanup();
    return descriptor;
}

XR_FUNC bool xr_os_udp_bind(uint16_t port, const char *literal, xr_socket_t *empty) {
    if (!literal || !empty || *empty != XR_INVALID_SOCKET || xr_winsock_init() != 0) return false;
    struct sockaddr_in ipv4 = {.sin_family=AF_INET,.sin_port=htons(port)};
    struct sockaddr_in6 ipv6 = {.sin6_family=AF_INET6,.sin6_port=htons(port)};
    const struct sockaddr *address;
    XrUdpAddressLength length;
    if (!*literal || inet_pton(AF_INET, literal, &ipv4.sin_addr) == 1) {
        address = (const struct sockaddr *)&ipv4;
        length = (XrUdpAddressLength)sizeof(ipv4);
    } else if (inet_pton(AF_INET6, literal, &ipv6.sin6_addr) == 1) {
        address = (const struct sockaddr *)&ipv6;
        length = (XrUdpAddressLength)sizeof(ipv6);
    } else {
        xr_winsock_cleanup();
        return false;
    }
    xr_socket_t descriptor = udp_socket(address->sa_family);
    if (descriptor == XR_INVALID_SOCKET) return false;
    if (bind(descriptor, address, length) == 0) {
        *empty = descriptor;
        return true;
    }
    xr_os_connect_close(&descriptor);
    return false;
}

XR_FUNC bool xr_os_udp_multicast_bind(const char *group, uint16_t port, uint8_t ttl,
    bool loopback, xr_socket_t *empty) {
    if (!group || !port || !empty || *empty != XR_INVALID_SOCKET || xr_winsock_init() != 0) return false;
    struct ip_mreq membership = {0};
    if (inet_pton(AF_INET, group, &membership.imr_multiaddr) != 1 ||
        (ntohl(membership.imr_multiaddr.s_addr) >> 28) != 14u) {
        xr_winsock_cleanup();
        return false;
    }
    xr_socket_t descriptor = udp_socket(AF_INET);
    if (descriptor == XR_INVALID_SOCKET) return false;
    struct sockaddr_in address = {.sin_family=AF_INET,.sin_port=htons(port)};
    const XrUdpMulticastOption hops = ttl, loop = loopback ? 1u : 0u;
    if (xr_socket_set_reuseaddr(descriptor, true) == 0 && xr_socket_set_reuseport(descriptor, true) == 0 &&
        bind(descriptor, (const struct sockaddr *)&address, (XrUdpAddressLength)sizeof(address)) == 0 &&
        setsockopt(descriptor, IPPROTO_IP, IP_MULTICAST_TTL, (const char *)&hops,
            (XrUdpAddressLength)sizeof(hops)) == 0 &&
        setsockopt(descriptor, IPPROTO_IP, IP_MULTICAST_LOOP, (const char *)&loop,
            (XrUdpAddressLength)sizeof(loop)) == 0 &&
        setsockopt(descriptor, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char *)&membership,
            (XrUdpAddressLength)sizeof(membership)) == 0) {
        *empty = descriptor;
        return true;
    }
    xr_os_connect_close(&descriptor);
    return false;
}
