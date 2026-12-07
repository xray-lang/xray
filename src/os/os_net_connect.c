/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os_net_connect.h"
#include <errno.h>

static XrOsConnectStatus connect_status(int error) {
    switch (error) {
    case 0: return XR_OS_CONNECT_OK;
    case EINPROGRESS: return XR_OS_CONNECT_PENDING;
    case ETIMEDOUT: return XR_OS_CONNECT_TIMEOUT;
    case ECONNREFUSED: return XR_OS_CONNECT_REFUSED;
    case ECONNRESET: return XR_OS_CONNECT_RESET;
    default: return XR_OS_CONNECT_IO;
    }
}

static bool configure(int descriptor) {
    return fcntl(descriptor, F_SETFD, FD_CLOEXEC) == 0 &&
        xr_socket_set_nonblocking(descriptor) == 0;
}

XR_FUNC XrOsConnectStatus xr_os_connect_open(const char *literal, uint16_t port, xr_socket_t *descriptor) {
    struct sockaddr_in address4 = {.sin_family=AF_INET,.sin_port=htons(port)};
    struct sockaddr_in6 address6 = {.sin6_family=AF_INET6,.sin6_port=htons(port)};
    const struct sockaddr *address = (const struct sockaddr *)&address4;
    socklen_t size = sizeof(address4);
    if (inet_pton(AF_INET, literal, &address4.sin_addr) != 1) {
        if (inet_pton(AF_INET6, literal, &address6.sin6_addr) != 1) return XR_OS_CONNECT_INVALID;
        address = (const struct sockaddr *)&address6;
        size = sizeof(address6);
    }
    *descriptor = socket(address->sa_family, SOCK_STREAM, IPPROTO_TCP);
    if (*descriptor == XR_INVALID_SOCKET) return XR_OS_CONNECT_IO;
    XrOsConnectStatus status = XR_OS_CONNECT_IO;
    if (configure(*descriptor))
        status = connect(*descriptor, address, size) == 0 ? XR_OS_CONNECT_OK : connect_status(errno);
    if (status != XR_OS_CONNECT_OK && status != XR_OS_CONNECT_PENDING)
        xr_os_connect_close(descriptor);
    return status;
}

XR_FUNC XrOsConnectStatus xr_os_connect_settle(xr_socket_t descriptor) {
    int error = 0;
    socklen_t size = sizeof(error);
    if (getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &error, &size) != 0)
        return XR_OS_CONNECT_IO;
    return connect_status(error);
}

XR_FUNC void xr_os_connect_close(xr_socket_t *descriptor) {
    if (*descriptor == XR_INVALID_SOCKET) return;
    xr_socket_t closing = *descriptor;
    *descriptor = XR_INVALID_SOCKET;
    (void)close(closing);
}

XR_FUNC bool xr_os_connect_interrupt_open(int ends[2]) {
    if (pipe(ends) != 0) return false;
    if (configure(ends[0]) && configure(ends[1])) return true;
    const int error = errno;
    xr_os_connect_close(&ends[0]);
    xr_os_connect_close(&ends[1]);
    errno = error;
    return false;
}

XR_FUNC bool xr_os_connect_interrupt(int descriptor) {
    char byte = 0;
    ssize_t sent;
    do { sent = write(descriptor, &byte, 1); } while (sent < 0 && errno == EINTR);
    return sent == 1 || (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
}

XR_FUNC bool xr_os_connect_drain(int descriptor) {
    char bytes[64];
    ssize_t received;
    do { received = read(descriptor, bytes, sizeof(bytes)); }
    while (received > 0 || (received < 0 && errno == EINTR));
    return received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
}

XR_FUNC int xr_os_connect_poll(struct pollfd *fds, size_t count, int timeout_ms) {
    int ready = poll(fds, (nfds_t)count, timeout_ms);
    if (ready < 0 && errno == EINTR) {
        for (size_t i = 0; i < count; ++i) fds[i].revents = 0;
        return 0;
    }
    return ready;
}
