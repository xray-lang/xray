/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os_net_udp.h"
#include "os_exec_fd.h"

#ifdef XR_OS_WINDOWS
typedef int XrUdpAddressLength;
#else
typedef socklen_t XrUdpAddressLength;
#endif

static bool udp_bind_socket(xr_socket_t descriptor, const struct sockaddr *address, XrUdpAddressLength length) {
#ifdef XR_OS_WINDOWS
    if (xr_socket_set_nonblocking(descriptor) != 0) return false;
#endif
    return bind(descriptor, address, length) == 0;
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
#ifdef XR_OS_WINDOWS
    xr_socket_t descriptor = WSASocketW(address->sa_family, SOCK_DGRAM, IPPROTO_UDP, NULL, 0,
        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
#else
    xr_socket_t descriptor = xr_os_exec_datagram_socket(address->sa_family);
#endif
    if (descriptor == XR_INVALID_SOCKET) xr_winsock_cleanup();
    else if (udp_bind_socket(descriptor, address, length)) {
        *empty = descriptor;
        return true;
    } else xr_os_connect_close(&descriptor);
    return false;
}
