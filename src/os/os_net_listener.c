/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os_net_listener.h"
#include "os_exec_fd.h"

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
    xr_socket_t descriptor = xr_os_exec_stream_socket(family);
    if (descriptor == XR_INVALID_SOCKET) return descriptor;
    if (xr_socket_set_reuseaddr(descriptor, true) == 0) return descriptor;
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

static bool listener_bind_port(xr_socket_t descriptor, bool dual, uint16_t port) {
    struct sockaddr_in ipv4 = {.sin_family=AF_INET,.sin_port=htons(port)};
    struct sockaddr_in6 ipv6 = {.sin6_family=AF_INET6,.sin6_port=htons(port)};
    const struct sockaddr *address = dual ? (const struct sockaddr *)&ipv6 : (const struct sockaddr *)&ipv4;
    XrListenerAddressLength length = (XrListenerAddressLength)(dual ? sizeof(ipv6) : sizeof(ipv4));
    return bind(descriptor, address, length) == 0;
}

/* The port a bound socket holds, or 0 when the system does not name one. */
static uint16_t listener_bound_port(xr_socket_t descriptor, bool dual) {
    struct sockaddr_storage bound = {0};
    XrListenerAddressLength length = (XrListenerAddressLength)sizeof(bound);
    if (getsockname(descriptor, (struct sockaddr *)&bound, &length) != 0) return 0;
    if (dual && bound.ss_family == AF_INET6 && (size_t)length >= sizeof(struct sockaddr_in6))
        return ntohs(((const struct sockaddr_in6 *)&bound)->sin6_port);
    if (!dual && bound.ss_family == AF_INET && (size_t)length >= sizeof(struct sockaddr_in))
        return ntohs(((const struct sockaddr_in *)&bound)->sin_port);
    return 0;
}

#ifdef XR_OS_MACOS
/* macOS gives a dual-stack socket a port without looking at IPv4 listeners.
 * Another process on 127.0.0.1 or on the IPv4 wildcard can already have the
 * port, and it then takes the connections made to 127.0.0.1 while an accept
 * here waits forever. An IPv4 socket never receives such a port, so one claims
 * the port first and holds it until the dual-stack socket has it as well. */
static bool listener_bind_dual(xr_socket_t descriptor, uint16_t requested_port) {
    enum { PORT_ATTEMPTS = 1024 };
    /* A port chosen here must be free on ::1 too, which SO_REUSEADDR ignores.
     * A requested port keeps it, so a server can restart on its own port. */
    if (!requested_port && xr_socket_set_reuseaddr(descriptor, false) != 0) return false;
    for (int attempt = 0; attempt < PORT_ATTEMPTS; ++attempt) {
        xr_socket_t claim = listener_socket(AF_INET);
        if (claim == XR_INVALID_SOCKET) return false;
        const uint16_t port = listener_bind_port(claim, false, requested_port) ? listener_bound_port(claim, false) : 0;
        const bool bound = port && listener_bind_port(descriptor, true, port);
        const int error = errno;
        (void)xr_closesocket(claim);
        if (bound) return true;
        if (requested_port || !port || error != EADDRINUSE) return false;
        /* Ports go out in order, and ended IPv6 connections can keep thousands
         * in a row. An IPv6 socket receives the first one after them, so the
         * next claim starts there. */
        xr_socket_t skip = xr_os_exec_stream_socket(AF_INET6);
        if (skip == XR_INVALID_SOCKET) return false;
        (void)listener_bind_port(skip, true, 0);
        (void)xr_closesocket(skip);
    }
    return false;
}
#endif

static bool listener_bind(xr_socket_t descriptor, bool dual, uint16_t requested_port,
    int backlog, uint16_t *bound_port) {
    if (xr_socket_set_nonblocking(descriptor) != 0) return false;
#ifdef XR_OS_MACOS
    const bool bound = dual ? listener_bind_dual(descriptor, requested_port) :
        listener_bind_port(descriptor, false, requested_port);
#else
    const bool bound = listener_bind_port(descriptor, dual, requested_port);
#endif
    if (!bound || listen(descriptor, backlog) != 0) return false;
    const uint16_t port = listener_bound_port(descriptor, dual);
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
