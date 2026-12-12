/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_connect.h"
#include <mswsock.h>
#include <string.h>

_Static_assert(offsetof(XrOsConnectOperation, overlapped) == 0,
    "Completion port packets must point to the initial member of a connect operation");

static XrOsConnectStatus connect_status(DWORD error) {
    switch (error) {
    case ERROR_SUCCESS: return XR_OS_CONNECT_OK;
    case WSAETIMEDOUT: case ERROR_SEM_TIMEOUT: return XR_OS_CONNECT_TIMEOUT;
    case WSAECONNREFUSED: case ERROR_CONNECTION_REFUSED: return XR_OS_CONNECT_REFUSED;
    case WSAECONNRESET: case ERROR_NETNAME_DELETED: return XR_OS_CONNECT_RESET;
    default: return XR_OS_CONNECT_IO;
    }
}

XR_FUNC bool xr_os_connect_port_open(HANDLE *port) {
    if (xr_winsock_init() != 0) return false;
    *port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
    if (*port) return true;
    xr_winsock_cleanup();
    return false;
}

XR_FUNC void xr_os_connect_port_close(HANDLE port) {
    if (!port) return;
    (void)CloseHandle(port);
    xr_winsock_cleanup();
}

XR_FUNC bool xr_os_connect_port_wake(HANDLE port) {
    return PostQueuedCompletionStatus(port, 0, 0, NULL) != 0;
}

XR_FUNC XrOsConnectStatus xr_os_connect_open(HANDLE wait_port, const char *literal, uint16_t port,
    XrOsConnectOperation *operation, xr_socket_t *descriptor) {
    struct sockaddr_in remote4 = {.sin_family=AF_INET,.sin_port=htons(port)};
    struct sockaddr_in6 remote6 = {.sin6_family=AF_INET6,.sin6_port=htons(port)};
    const void *remote = &remote4;
    int family = AF_INET, size = (int)sizeof(remote4);
    if (inet_pton(AF_INET, literal, &remote4.sin_addr) != 1) {
        if (inet_pton(AF_INET6, literal, &remote6.sin6_addr) != 1) return XR_OS_CONNECT_INVALID;
        remote = &remote6;
        family = AF_INET6;
        size = (int)sizeof(remote6);
    }
    if (xr_winsock_init() != 0) return XR_OS_CONNECT_IO;
    *descriptor = WSASocketW(family, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (*descriptor == XR_INVALID_SOCKET) {
        xr_winsock_cleanup();
        return XR_OS_CONNECT_IO;
    }
    struct sockaddr_in local4 = {.sin_family=AF_INET};
    struct sockaddr_in6 local6 = {.sin6_family=AF_INET6};
    const struct sockaddr *local = family == AF_INET ?
        (const struct sockaddr *)&local4 : (const struct sockaddr *)&local6;
    XrOsConnectStatus status = XR_OS_CONNECT_IO;
    LPFN_CONNECTEX connect_ex = NULL;
    GUID extension = WSAID_CONNECTEX;
    DWORD copied = 0;
    if (xr_socket_set_nonblocking(*descriptor) == 0 && bind(*descriptor, local, size) == 0 &&
        WSAIoctl(*descriptor, SIO_GET_EXTENSION_FUNCTION_POINTER, &extension, (DWORD)sizeof(extension),
            &connect_ex, (DWORD)sizeof(connect_ex), &copied, NULL, NULL) == 0 && connect_ex &&
        CreateIoCompletionPort((HANDLE)*descriptor, wait_port, 0, 0)) {
        memcpy(&operation->address, remote, (size_t)size);
        BOOL connected = connect_ex(*descriptor, (const struct sockaddr *)&operation->address,
            size, NULL, 0, &operation->sent, &operation->overlapped);
        if (connected) return XR_OS_CONNECT_PENDING;
        DWORD error = (DWORD)WSAGetLastError();
        if (error == ERROR_IO_PENDING) return XR_OS_CONNECT_PENDING;
        if (error) status = connect_status(error);
    }
    xr_os_connect_close(descriptor);
    return status;
}

XR_FUNC void xr_os_connect_cancel(xr_socket_t *descriptor, XrOsConnectOperation *operation) {
    /* A racing completion can already be queued. Either way the caller
     * drains its packet before letting go of the operation. */
    (void)CancelIoEx((HANDLE)*descriptor, &operation->overlapped);
    xr_os_connect_close(descriptor);
}

XR_FUNC bool xr_os_connect_port_read(HANDLE port, int timeout_ms, XrOsConnectOperation **operation, DWORD *error) {
    OVERLAPPED *overlapped = NULL;
    ULONG_PTR key = 0;
    DWORD transferred = 0;
    BOOL ok = GetQueuedCompletionStatus(port, &transferred, &key, &overlapped,
        timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms);
    *error = ok ? ERROR_SUCCESS : GetLastError();
    *operation = (XrOsConnectOperation *)overlapped;
    return ok || overlapped || *error == WAIT_TIMEOUT;
}

XR_FUNC XrOsConnectStatus xr_os_connect_settle(xr_socket_t descriptor, DWORD error) {
    if (error != ERROR_SUCCESS) return connect_status(error);
    return setsockopt(descriptor, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, NULL, 0) == 0 ?
        XR_OS_CONNECT_OK : XR_OS_CONNECT_IO;
}

XR_FUNC void xr_os_connect_close(xr_socket_t *descriptor) {
    if (*descriptor == XR_INVALID_SOCKET) return;
    xr_socket_t closing = *descriptor;
    *descriptor = XR_INVALID_SOCKET;
    (void)closesocket(closing);
    xr_winsock_cleanup();
}
