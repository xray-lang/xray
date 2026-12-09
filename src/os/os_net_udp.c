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
#include <limits.h>
#include <string.h>

#ifdef XR_OS_WINDOWS
typedef int XrUdpAddressLength;
typedef DWORD XrUdpMulticastOption;
enum { UDP_INVALID_ARGUMENT = WSAEINVAL, UDP_MESSAGE_TOO_LARGE = WSAEMSGSIZE };
#else
typedef socklen_t XrUdpAddressLength;
typedef unsigned char XrUdpMulticastOption;
enum { UDP_INVALID_ARGUMENT = EINVAL, UDP_MESSAGE_TOO_LARGE = EMSGSIZE };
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

XR_FUNC bool xr_os_udp_destination(const char *literal, uint16_t port, XrOsUdpDestination *output) {
    if (!literal || !output) return false;
    struct sockaddr_in ipv4 = {.sin_family=AF_INET,.sin_port=htons(port)};
    if (inet_pton(AF_INET, literal, &ipv4.sin_addr) == 1) {
        *output = (XrOsUdpDestination){.length=sizeof(ipv4)};
        memcpy(&output->address, &ipv4, sizeof(ipv4));
        return true;
    }
    struct sockaddr_in6 ipv6 = {.sin6_family=AF_INET6,.sin6_port=htons(port)};
    if (inet_pton(AF_INET6, literal, &ipv6.sin6_addr) != 1) return false;
    *output = (XrOsUdpDestination){.length=sizeof(ipv6)};
    memcpy(&output->address, &ipv6, sizeof(ipv6));
    return true;
}

XR_FUNC ssize_t xr_os_udp_send(xr_socket_t descriptor, const XrOsUdpDestination *destination,
    const uint8_t *bytes, size_t length, int *error) {
    if (!error) return -1;
    if (!destination || (!bytes && length) ||
        !((destination->address.ss_family == AF_INET && destination->length == sizeof(struct sockaddr_in)) ||
            (destination->address.ss_family == AF_INET6 && destination->length == sizeof(struct sockaddr_in6)))) {
        *error = UDP_INVALID_ARGUMENT;
        return -1;
    }
    if (length > INT_MAX) {
        *error = UDP_MESSAGE_TOO_LARGE;
        return -1;
    }
    const uint8_t empty = 0;
    if (!bytes) bytes = &empty;
    const struct sockaddr *address = (const struct sockaddr *)&destination->address;
    const XrUdpAddressLength address_length = (XrUdpAddressLength)destination->length;
#ifdef XR_OS_WINDOWS
    const ssize_t sent = sendto(descriptor, (const char *)bytes, (int)length, 0, address, address_length);
#else
    const ssize_t sent = sendto(descriptor, bytes, length, 0, address, address_length);
#endif
    *error = sent == XR_SOCKET_ERROR ? xr_get_socket_error() : 0;
    return sent;
}

XR_FUNC bool xr_os_udp_bind(uint16_t port, const char *literal, xr_socket_t *empty) {
    if (!literal || !empty || *empty != XR_INVALID_SOCKET || xr_winsock_init() != 0) return false;
    XrOsUdpDestination destination;
    if (!xr_os_udp_destination(*literal ? literal : "0.0.0.0", port, &destination)) {
        xr_winsock_cleanup();
        return false;
    }
    xr_socket_t descriptor = udp_socket(destination.address.ss_family);
    if (descriptor == XR_INVALID_SOCKET) return false;
    if (bind(descriptor, (const struct sockaddr *)&destination.address,
        (XrUdpAddressLength)destination.length) == 0) {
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
