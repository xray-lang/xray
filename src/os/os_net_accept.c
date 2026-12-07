/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_net_accept.c - Owns a platform accept until the result or cancel drains
 */
#include "os_net_accept.h"
#include "base/xchecks.h"
#include "os_net_connect.h"
#include "os_time.h"
#include <limits.h>

static int accept_delay(uint64_t deadline_ms) {
    if (!deadline_ms) return -1;
    uint64_t now = xr_time_monotonic_ms();
    if (now >= deadline_ms) return 0;
    uint64_t remaining = deadline_ms - now;
    return remaining > (uint64_t)INT_MAX ? INT_MAX : (int)remaining;
}

#ifdef XR_OS_WINDOWS
#include <mswsock.h>

XR_FUNC void xr_os_accept_dispose(XrOsAcceptOperation *operation) {
    xr_os_connect_close(&operation->peer);
    (void)CloseHandle(operation->overlapped.hEvent);
}

XR_FUNC XrOsAcceptResult xr_os_accept_start(xr_socket_t listener, XrOsAcceptOperation *operation) {
    struct sockaddr_storage local = {0};
    int bytes = (int)sizeof(local);
    if (getsockname(listener, (struct sockaddr *)&local, &bytes) != 0)
        return (XrOsAcceptResult){XR_ACCEPT_IO, WSAGetLastError()};
    LPFN_ACCEPTEX accept_ex = NULL;
    GUID extension = WSAID_ACCEPTEX;
    DWORD copied = 0;
    if (WSAIoctl(listener, SIO_GET_EXTENSION_FUNCTION_POINTER, &extension, (DWORD)sizeof(extension),
        &accept_ex, (DWORD)sizeof(accept_ex), &copied, NULL, NULL) != 0)
        return (XrOsAcceptResult){XR_ACCEPT_IO, WSAGetLastError()};
    if (!accept_ex) return (XrOsAcceptResult){XR_ACCEPT_IO, WSAEOPNOTSUPP};
    *operation = (XrOsAcceptOperation){.peer=XR_INVALID_SOCKET};
    HANDLE event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!event) return (XrOsAcceptResult){XR_ACCEPT_IO, (int)GetLastError()};
    operation->overlapped.hEvent = event;
    int error = xr_winsock_init();
    if (!error) {
        operation->peer = WSASocketW(local.ss_family, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
            WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
        if (operation->peer == XR_INVALID_SOCKET) {
            error = WSAGetLastError();
            xr_winsock_cleanup();
        }
    }
    if (!error) {
        if (accept_ex(listener, operation->peer, operation->addresses, 0, XR_ACCEPT_ADDRESS_SIZE,
            XR_ACCEPT_ADDRESS_SIZE, &operation->received, &operation->overlapped))
            return (XrOsAcceptResult){XR_ACCEPT_PENDING, 0};
        error = WSAGetLastError();
        operation->pending = error == ERROR_IO_PENDING;
        if (operation->pending) return (XrOsAcceptResult){XR_ACCEPT_PENDING, 0};
    }
    xr_os_accept_dispose(operation);
    return (XrOsAcceptResult){XR_ACCEPT_IO, error};
}

XR_FUNC bool xr_os_accept_cancel(xr_socket_t listener, XrOsAcceptOperation *operation) {
    return !operation->pending || CancelIoEx((HANDLE)listener, &operation->overlapped) ||
        GetLastError() == ERROR_NOT_FOUND;
}

static XrOsAcceptResult accept_completion(xr_socket_t listener, XrOsAcceptOperation *operation, uint64_t deadline) {
    if (!operation->pending) return (XrOsAcceptResult){XR_ACCEPT_OK, 0};
    DWORD ready;
    int delay;
    do {
        delay = accept_delay(deadline);
        ready = WaitForSingleObject(operation->overlapped.hEvent, delay < 0 ? INFINITE : (DWORD)delay);
    } while (ready == WAIT_TIMEOUT && accept_delay(deadline) != 0);
    DWORD flags = 0;
    if (ready == WAIT_OBJECT_0) {
        if (WSAGetOverlappedResult(listener, &operation->overlapped, &operation->received, FALSE, &flags))
            return (XrOsAcceptResult){XR_ACCEPT_OK, 0};
        const int error = WSAGetLastError();
        XR_CHECK(error != WSA_IO_INCOMPLETE, "a signaled accept event carries completion");
        return (XrOsAcceptResult){error == WSA_OPERATION_ABORTED ? XR_ACCEPT_CANCELLED : XR_ACCEPT_IO, error};
    }
    const int failure = ready == WAIT_TIMEOUT ? 0 : (int)GetLastError();
    XR_CHECK(xr_os_accept_cancel(listener, operation), "a pinned accept can be cancelled");
    (void)WSAGetOverlappedResult(listener, &operation->overlapped, &operation->received, TRUE, &flags);
    return (XrOsAcceptResult){ready == WAIT_TIMEOUT ? XR_ACCEPT_TIMEOUT : XR_ACCEPT_IO, failure};
}

XR_FUNC XrOsAcceptResult xr_os_accept_await(xr_socket_t listener, XrOsAcceptOperation *operation,
    uint64_t deadline, xr_socket_t *empty) {
    XrOsAcceptResult result = accept_completion(listener, operation, deadline);
    if (result.status != XR_ACCEPT_OK) return result;
    if (setsockopt(operation->peer, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT, (const char *)&listener,
        (int)sizeof(listener)) != 0 || xr_socket_set_nonblocking(operation->peer) != 0)
        return (XrOsAcceptResult){XR_ACCEPT_IO, WSAGetLastError()};
    *empty = operation->peer;
    operation->peer = XR_INVALID_SOCKET;
    return result;
}

#else

XR_FUNC XrOsAcceptResult xr_os_accept_start(xr_socket_t listener, XrOsAcceptOperation *operation) {
    (void)listener;
    if (xr_os_connect_interrupt_open(operation->interrupt)) return (XrOsAcceptResult){XR_ACCEPT_PENDING, 0};
    return (XrOsAcceptResult){XR_ACCEPT_IO, errno};
}

XR_FUNC bool xr_os_accept_cancel(xr_socket_t listener, XrOsAcceptOperation *operation) {
    (void)listener;
    return xr_os_connect_interrupt(operation->interrupt[1]);
}

XR_FUNC XrOsAcceptResult xr_os_accept_await(xr_socket_t listener, XrOsAcceptOperation *operation,
    uint64_t deadline, xr_socket_t *empty) {
    struct pollfd fds[] = {{.fd=operation->interrupt[0],.events=POLLIN}, {.fd=listener,.events=POLLIN}};
    for (;;) {
        const int delay = accept_delay(deadline);
        if (!delay) return (XrOsAcceptResult){XR_ACCEPT_TIMEOUT, 0};
        const int ready = xr_os_connect_poll(fds, 2, delay);
        if (ready < 0) return (XrOsAcceptResult){XR_ACCEPT_IO, errno};
        if (!ready) continue;
        if (fds[0].revents & POLLIN) return (XrOsAcceptResult){XR_ACCEPT_CANCELLED, 0};
        XR_CHECK(!fds[0].revents, "an accept interrupt stays live until drain");
        xr_socket_t peer = accept(listener, NULL, NULL);
        if (peer == XR_INVALID_SOCKET) {
            const int error = errno;
            if (error == EINTR || error == EAGAIN || error == EWOULDBLOCK || error == ECONNABORTED) continue;
            return (XrOsAcceptResult){XR_ACCEPT_IO, error};
        }
        if (fcntl(peer, F_SETFD, FD_CLOEXEC) == 0 && xr_socket_set_nonblocking(peer) == 0) {
            *empty = peer;
            return (XrOsAcceptResult){XR_ACCEPT_OK, 0};
        }
        const int error = errno;
        xr_os_connect_close(&peer);
        return (XrOsAcceptResult){XR_ACCEPT_IO, error};
    }
}

XR_FUNC void xr_os_accept_dispose(XrOsAcceptOperation *operation) {
    xr_os_connect_close(&operation->interrupt[0]);
    xr_os_connect_close(&operation->interrupt[1]);
}

#endif
