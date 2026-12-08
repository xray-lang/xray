/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_readiness.h"
#include "os/os_time.h"
#include <limits.h>
#include <mswsock.h>

_Static_assert(sizeof(((XrOsNetPollFd *)0)->fd) == sizeof(xr_socket_t),
    "the Winsock poll record carries the complete SOCKET");

static xr_socket_t wake_socket(void) {
    return WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}

static bool wake_bind(xr_socket_t socket, struct sockaddr_in *actual) {
    const BOOL exclusive = TRUE;
    struct sockaddr_in address = {.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
    int size = (int)sizeof(*actual);
    return setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&exclusive,
            (int)sizeof(exclusive)) == 0 &&
        bind(socket, (const struct sockaddr *)&address, (int)sizeof(address)) == 0 &&
        getsockname(socket, (struct sockaddr *)actual, &size) == 0 && size == (int)sizeof(*actual);
}

static bool wake_peer(xr_socket_t socket, const struct sockaddr_in *expected) {
    struct sockaddr_in peer;
    int size = (int)sizeof(peer);
    return getpeername(socket, (struct sockaddr *)&peer, &size) == 0 && size == (int)sizeof(peer) &&
        peer.sin_family == AF_INET && peer.sin_addr.s_addr == expected->sin_addr.s_addr &&
        peer.sin_port == expected->sin_port;
}

static DWORD wake_remaining(uint64_t deadline) {
    const uint64_t now = xr_time_monotonic_ms();
    return now < deadline ? (DWORD)(deadline - now) : 0;
}

/* AcceptEx takes an already non-inheritable handle and leaves a kernel
 * receipt even when the attempt must be cancelled. Both local ports were
 * reserved before starting and the pair is published only after matching. */
static bool wake_pair(xr_socket_t listener, xr_socket_t reader, xr_socket_t writer) {
    struct sockaddr_in listening, sending;
    if (!wake_bind(listener, &listening) || !wake_bind(writer, &sending) ||
            listen(listener, 1) != 0 || xr_socket_set_nonblocking(writer) != 0 ||
            xr_socket_set_nodelay(writer, true) != 0) return false;
    LPFN_ACCEPTEX accept_ex = NULL;
    GUID extension = WSAID_ACCEPTEX;
    DWORD copied = 0;
    if (WSAIoctl(listener, SIO_GET_EXTENSION_FUNCTION_POINTER, &extension, (DWORD)sizeof(extension),
            &accept_ex, (DWORD)sizeof(accept_ex), &copied, NULL, NULL) != 0 ||
            copied != sizeof(accept_ex) || !accept_ex) return false;
    OVERLAPPED operation = {.hEvent=WSACreateEvent()};
    if (operation.hEvent == WSA_INVALID_EVENT) return false;
    enum { endpoint_bytes = sizeof(struct sockaddr_in) + 16 };
    unsigned char addresses[2 * endpoint_bytes];
    DWORD bytes = 0, flags = 0;
    BOOL accepted = accept_ex(listener, reader, addresses, 0, endpoint_bytes, endpoint_bytes, &bytes, &operation);
    const bool pending = !accepted && WSAGetLastError() == ERROR_IO_PENDING;
    bool connected = false;
    if (accepted || pending) {
        const uint64_t deadline = xr_time_monotonic_ms() + 2000;
        connected = connect(writer, (const struct sockaddr *)&listening, (int)sizeof(listening)) == 0 ||
            xr_socket_err_is_inprogress(WSAGetLastError());
        if (pending && connected &&
                WaitForSingleObject(operation.hEvent, wake_remaining(deadline)) == WAIT_OBJECT_0)
            accepted = WSAGetOverlappedResult(listener, &operation, &bytes, FALSE, &flags);
        if (pending && !accepted) {
            (void)CancelIoEx((HANDLE)listener, &operation);
            (void)WSAGetOverlappedResult(listener, &operation, &bytes, TRUE, &flags);
        }
        if (connected && accepted) {
            XrOsNetPollFd ready = {.fd=writer,.events=XR_OS_NET_POLL_WRITE};
            connected = xr_os_net_poll(&ready, 1, (int)wake_remaining(deadline)) == 1 &&
                setsockopt(reader, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT, (const char *)&listener,
                    (int)sizeof(listener)) == 0 &&
                xr_socket_set_nonblocking(reader) == 0 &&
                wake_peer(reader, &sending) && wake_peer(writer, &listening);
        }
    }
    (void)WSACloseEvent(operation.hEvent);
    return connected && accepted;
}

XR_FUNC bool xr_os_net_wake_open(XrOsNetWake *empty) {
    if (!empty || empty->reader != XR_INVALID_SOCKET || empty->writer != XR_INVALID_SOCKET ||
            xr_winsock_init() != 0) return false;
    xr_socket_t listener = wake_socket(), reader = wake_socket(), writer = wake_socket();
    const bool opened = listener != XR_INVALID_SOCKET && reader != XR_INVALID_SOCKET &&
        writer != XR_INVALID_SOCKET && wake_pair(listener, reader, writer);
    if (listener != XR_INVALID_SOCKET) (void)xr_closesocket(listener);
    if (opened) *empty = (XrOsNetWake){.reader=reader,.writer=writer};
    else {
        if (reader != XR_INVALID_SOCKET) (void)xr_closesocket(reader);
        if (writer != XR_INVALID_SOCKET) (void)xr_closesocket(writer);
        xr_winsock_cleanup();
    }
    return opened;
}

XR_FUNC void xr_os_net_wake_close(XrOsNetWake *owned) {
    if (!owned || owned->reader == XR_INVALID_SOCKET) return;
    (void)xr_closesocket(owned->reader);
    (void)xr_closesocket(owned->writer);
    *owned = (XrOsNetWake)XR_OS_NET_WAKE_EMPTY;
    xr_winsock_cleanup();
}

XR_FUNC bool xr_os_net_wake_signal(const XrOsNetWake *wake) {
    if (!wake || wake->writer == XR_INVALID_SOCKET) return false;
    const char byte = 0;
    int sent;
    do { sent = send(wake->writer, &byte, 1, 0); }
    while (sent == SOCKET_ERROR && WSAGetLastError() == WSAEINTR);
    return sent == 1 || (sent == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK);
}

XR_FUNC bool xr_os_net_wake_drain(const XrOsNetWake *wake) {
    if (!wake || wake->reader == XR_INVALID_SOCKET) return false;
    char bytes[128];
    int received;
    do { received = recv(wake->reader, bytes, (int)sizeof(bytes), 0); }
    while (received > 0 || (received == SOCKET_ERROR && WSAGetLastError() == WSAEINTR));
    return received == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK;
}

XR_FUNC int xr_os_net_poll(XrOsNetPollFd *fds, size_t count, int timeout_ms) {
    if (!fds || !count || count > ULONG_MAX) return SOCKET_ERROR;
    int ready = WSAPoll(fds, (ULONG)count, timeout_ms);
    if (ready == SOCKET_ERROR && WSAGetLastError() == WSAEINTR) {
        for (size_t i = 0; i < count; ++i) fds[i].revents = 0;
        return 0;
    }
    return ready;
}
