/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os_net_listener.h"

#ifdef XR_OS_WINDOWS
typedef int XrListenerAddressLength;
#else
typedef socklen_t XrListenerAddressLength;
#endif

static xr_socket_t listener_socket(int family) {
#ifdef XR_OS_WINDOWS
    xr_socket_t descriptor = WSASocketW(family, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (descriptor == XR_INVALID_SOCKET) return descriptor;
    int exclusive = 1;
    if (setsockopt(descriptor, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&exclusive,
        (XrListenerAddressLength)sizeof(exclusive)) == 0) return descriptor;
#else
    xr_socket_t descriptor = socket(family, SOCK_STREAM, IPPROTO_TCP);
    if (descriptor == XR_INVALID_SOCKET) return descriptor;
    if (fcntl(descriptor, F_SETFD, FD_CLOEXEC) == 0 &&
        xr_socket_set_reuseaddr(descriptor, true) == 0) return descriptor;
#endif
    (void)xr_closesocket(descriptor);
    return XR_INVALID_SOCKET;
}

static xr_socket_t listener_dual_socket(void) {
    xr_socket_t descriptor = listener_socket(AF_INET6);
    if (descriptor == XR_INVALID_SOCKET) return descriptor;
    int ipv6_only = 0;
    if (setsockopt(descriptor, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&ipv6_only,
        (XrListenerAddressLength)sizeof(ipv6_only)) == 0) return descriptor;
    (void)xr_closesocket(descriptor);
    return XR_INVALID_SOCKET;
}

static bool listener_bind(xr_socket_t descriptor, bool dual, uint16_t requested_port,
    int backlog, uint16_t *bound_port) {
    struct sockaddr_in ipv4 = {.sin_family=AF_INET,.sin_port=htons(requested_port)};
    struct sockaddr_in6 ipv6 = {.sin6_family=AF_INET6,.sin6_port=htons(requested_port)};
    const struct sockaddr *address = dual ? (const struct sockaddr *)&ipv6 : (const struct sockaddr *)&ipv4;
    XrListenerAddressLength length = (XrListenerAddressLength)(dual ? sizeof(ipv6) : sizeof(ipv4));
    if (xr_socket_set_nonblocking(descriptor) != 0 ||
        bind(descriptor, address, length) != 0 || listen(descriptor, backlog) != 0) return false;
    struct sockaddr_storage bound = {0};
    length = (XrListenerAddressLength)sizeof(bound);
    if (getsockname(descriptor, (struct sockaddr *)&bound, &length) != 0) return false;
    uint16_t port;
    if (dual && bound.ss_family == AF_INET6 && (size_t)length >= sizeof(ipv6))
        port = ntohs(((const struct sockaddr_in6 *)&bound)->sin6_port);
    else if (!dual && bound.ss_family == AF_INET && (size_t)length >= sizeof(ipv4))
        port = ntohs(((const struct sockaddr_in *)&bound)->sin_port);
    else return false;
    if (!port || (requested_port && requested_port != port)) return false;
    *bound_port = port;
    return true;
}

XR_FUNC bool xr_os_listener_open(uint16_t port, int backlog, bool force_ipv4,
    xr_socket_t *empty, uint16_t *bound_port) {
    if (!empty || *empty != XR_INVALID_SOCKET || !bound_port || backlog <= 0 || xr_winsock_init() != 0)
        return false;
    xr_socket_t descriptor = force_ipv4 ? XR_INVALID_SOCKET : listener_dual_socket();
    bool dual = descriptor != XR_INVALID_SOCKET;
    if (!dual) descriptor = listener_socket(AF_INET);
    if (descriptor != XR_INVALID_SOCKET && listener_bind(descriptor, dual, port, backlog, bound_port)) {
        *empty = descriptor;
        return true;
    }
    if (descriptor != XR_INVALID_SOCKET) (void)xr_closesocket(descriptor);
    xr_winsock_cleanup();
    return false;
}
