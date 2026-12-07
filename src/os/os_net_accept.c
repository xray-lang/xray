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

XR_FUNC XrOsAcceptResult xr_os_accept_start(XrOsAcceptSource *source, XrOsAcceptOperation *operation) {
    WSAEVENT interrupt = WSACreateEvent();
    if (interrupt == WSA_INVALID_EVENT) return (XrOsAcceptResult){XR_ACCEPT_IO, WSAGetLastError()};
    if (source->ready == WSA_INVALID_EVENT) {
        WSAEVENT ready = WSACreateEvent();
        if (ready == WSA_INVALID_EVENT || WSAEventSelect(source->descriptor, ready, FD_ACCEPT) != 0) {
            const int error = WSAGetLastError();
            if (ready != WSA_INVALID_EVENT) (void)WSACloseEvent(ready);
            (void)WSACloseEvent(interrupt);
            return (XrOsAcceptResult){XR_ACCEPT_IO, error};
        }
        source->ready = ready;
    }
    operation->interrupt = interrupt;
    return (XrOsAcceptResult){XR_ACCEPT_PENDING, 0};
}

XR_FUNC bool xr_os_accept_cancel(XrOsAcceptOperation *operation) {
    return WSASetEvent(operation->interrupt) != FALSE;
}

static XrOsAcceptResult accept_try(const XrOsAcceptSource *source, xr_socket_t *empty) {
    WSANETWORKEVENTS events = {0};
    if (WSAEnumNetworkEvents(source->descriptor, source->ready, &events) != 0)
        return (XrOsAcceptResult){XR_ACCEPT_IO, WSAGetLastError()};
    const int event_error = (events.lNetworkEvents & FD_ACCEPT) ? events.iErrorCode[FD_ACCEPT_BIT] : 0;
    /* Rearm FD_ACCEPT even when readiness reported an earlier peer error. */
    xr_socket_t peer = accept(source->descriptor, NULL, NULL);
    if (peer == XR_INVALID_SOCKET) {
        const int failure = WSAGetLastError();
        const int error = failure == WSAEWOULDBLOCK && event_error ? event_error : failure;
        const bool retry = error == WSAEWOULDBLOCK || error == WSAECONNRESET || error == WSAECONNABORTED;
        return (XrOsAcceptResult){retry ? XR_ACCEPT_PENDING : XR_ACCEPT_IO, retry ? 0 : error};
    }
    /* accept inherits event selection. Detach the peer from the listener's
     * shared event before moving it to a different lifetime. */
    int error = 0;
    if (WSAEventSelect(peer, WSA_INVALID_EVENT, 0) != 0) error = WSAGetLastError();
    else if (!SetHandleInformation((HANDLE)peer, HANDLE_FLAG_INHERIT, 0)) error = (int)GetLastError();
    else error = xr_winsock_init();
    if (error) {
        (void)closesocket(peer);
        return (XrOsAcceptResult){XR_ACCEPT_IO, error};
    }
    *empty = peer;
    return (XrOsAcceptResult){XR_ACCEPT_OK, 0};
}

XR_FUNC XrOsAcceptResult xr_os_accept_await(const XrOsAcceptSource *source, xr_mutex_t *source_lock,
    XrOsAcceptOperation *operation, uint64_t deadline, xr_socket_t *empty) {
    const WSAEVENT events[] = {operation->interrupt, source->ready};
    for (;;) {
        const int delay = accept_delay(deadline);
        if (!delay) return (XrOsAcceptResult){XR_ACCEPT_TIMEOUT, 0};
        const DWORD ready = WSAWaitForMultipleEvents(2, events, FALSE, delay < 0 ? WSA_INFINITE : (DWORD)delay, FALSE);
        if (ready == WSA_WAIT_TIMEOUT) continue;
        if (ready == WSA_WAIT_EVENT_0) return (XrOsAcceptResult){XR_ACCEPT_CANCELLED, 0};
        if (ready == WSA_WAIT_FAILED) return (XrOsAcceptResult){XR_ACCEPT_IO, WSAGetLastError()};
        XR_CHECK(ready == WSA_WAIT_EVENT_0 + 1u, "the source waits only for readiness and cancellation");

        XrOsAcceptResult result = xr_os_accept_try(source, source_lock, operation, deadline, empty);
        if (result.status != XR_ACCEPT_PENDING) return result;
    }
}

XR_FUNC XrOsAcceptResult xr_os_accept_try(const XrOsAcceptSource *source, xr_mutex_t *source_lock,
    XrOsAcceptOperation *operation, uint64_t deadline, xr_socket_t *empty) {
    /* Multiple waiters may wake on the same FD_ACCEPT. Consume the
     * notification and perform the rearming accept in the same lock. */
    xr_mutex_lock(source_lock);
    const DWORD cancelled = WSAWaitForMultipleEvents(1, &operation->interrupt, FALSE, 0, FALSE);
    XrOsAcceptResult result;
    if (cancelled == WSA_WAIT_EVENT_0) result = (XrOsAcceptResult){XR_ACCEPT_CANCELLED, 0};
    else if (cancelled != WSA_WAIT_TIMEOUT) result = (XrOsAcceptResult){XR_ACCEPT_IO, WSAGetLastError()};
    else if (!accept_delay(deadline)) result = (XrOsAcceptResult){XR_ACCEPT_TIMEOUT, 0};
    else result = accept_try(source, empty);
    xr_mutex_unlock(source_lock);
    return result;
}

XR_FUNC void xr_os_accept_dispose(XrOsAcceptOperation *operation) {
    (void)WSACloseEvent(operation->interrupt);
}

XR_FUNC void xr_os_accept_source_close(XrOsAcceptSource owned) {
    if (owned.ready == WSA_INVALID_EVENT) {
        xr_os_connect_close(&owned.descriptor);
        return;
    }
    (void)closesocket(owned.descriptor);
    (void)WSACloseEvent(owned.ready);
    xr_winsock_cleanup();
}

XR_FUNC XrOsAcceptKey xr_os_accept_key(const XrOsAcceptSource *source, const XrOsAcceptOperation *operation) {
    return (XrOsAcceptKey){.ready=source->ready,.interrupt=operation->interrupt};
}

_Static_assert(1 + 2 * XR_OS_ACCEPT_BATCH <= WSA_MAXIMUM_WAIT_EVENTS,
    "an accept batch fits one Windows wait");

XR_FUNC bool xr_os_accept_poller_open(XrOsAcceptPoller *poller) {
    if (xr_winsock_init() != 0) return false;
    poller->control = WSACreateEvent();
    if (poller->control != WSA_INVALID_EVENT) return true;
    xr_winsock_cleanup();
    return false;
}

XR_FUNC void xr_os_accept_poller_close(XrOsAcceptPoller *poller) {
    (void)WSACloseEvent(poller->control);
    xr_winsock_cleanup();
}

XR_FUNC bool xr_os_accept_poller_wake(XrOsAcceptPoller *poller) {
    return WSASetEvent(poller->control) != FALSE;
}

XR_FUNC bool xr_os_accept_poller_clear(XrOsAcceptPoller *poller) {
    return WSAResetEvent(poller->control) != FALSE;
}

XR_FUNC XrOsAcceptResult xr_os_accept_poller_wait(XrOsAcceptPoller *poller, const XrOsAcceptKey *keys,
    size_t count, int delay, uint32_t *ready) {
    XR_CHECK(count <= XR_OS_ACCEPT_BATCH, "an accept batch fits the poller");
    WSAEVENT events[1 + 2 * XR_OS_ACCEPT_BATCH] = {poller->control};
    uint32_t requests[1 + 2 * XR_OS_ACCEPT_BATCH] = {0};
    size_t used = 1;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t bit = UINT32_C(1) << i;
        events[used] = keys[i].interrupt;
        requests[used++] = bit;
    }
    /* The platform wait requires unique handles. Waiters have separate
     * interrupt events, but every accept on one listener shares readiness. */
    const size_t first_source = used;
    for (size_t i = 0; i < count; ++i) {
        size_t event = first_source;
        while (event < used && events[event] != keys[i].ready) ++event;
        if (event == used) events[used++] = keys[i].ready;
        requests[event] |= UINT32_C(1) << i;
    }
    DWORD event = WSAWaitForMultipleEvents((DWORD)used, events, FALSE,
        delay < 0 ? WSA_INFINITE : (DWORD)delay, FALSE);
    *ready = 0;
    if (event == WSA_WAIT_FAILED) return (XrOsAcceptResult){XR_ACCEPT_IO, WSAGetLastError()};
    if (event != WSA_WAIT_TIMEOUT && event != WSA_WAIT_EVENT_0) {
        size_t entry = event - WSA_WAIT_EVENT_0;
        XR_CHECK(entry < used, "an accept event names an active entry");
        *ready = requests[entry];
    }
    return (XrOsAcceptResult){XR_ACCEPT_PENDING, 0};
}

#else

XR_FUNC XrOsAcceptResult xr_os_accept_start(XrOsAcceptSource *source, XrOsAcceptOperation *operation) {
    (void)source;
    if (xr_os_connect_interrupt_open(operation->interrupt)) return (XrOsAcceptResult){XR_ACCEPT_PENDING, 0};
    return (XrOsAcceptResult){XR_ACCEPT_IO, errno};
}

XR_FUNC bool xr_os_accept_cancel(XrOsAcceptOperation *operation) {
    return xr_os_connect_interrupt(operation->interrupt[1]);
}

XR_FUNC XrOsAcceptResult xr_os_accept_try(const XrOsAcceptSource *source, xr_mutex_t *source_lock,
    XrOsAcceptOperation *operation, uint64_t deadline, xr_socket_t *empty) {
    (void)source_lock;
    struct pollfd interrupt = {.fd=operation->interrupt[0],.events=POLLIN};
    if (xr_os_connect_poll(&interrupt, 1, 0) < 0) return (XrOsAcceptResult){XR_ACCEPT_IO, errno};
    if (interrupt.revents & POLLIN) return (XrOsAcceptResult){XR_ACCEPT_CANCELLED, 0};
    XR_CHECK(!interrupt.revents, "an accept interrupt stays live until drain");
    if (!accept_delay(deadline)) return (XrOsAcceptResult){XR_ACCEPT_TIMEOUT, 0};
    xr_socket_t peer = accept(source->descriptor, NULL, NULL);
    if (peer == XR_INVALID_SOCKET) {
        const int error = errno;
        if (error == EINTR || error == EAGAIN || error == EWOULDBLOCK || error == ECONNABORTED)
            return (XrOsAcceptResult){XR_ACCEPT_PENDING, 0};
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

XR_FUNC XrOsAcceptResult xr_os_accept_await(const XrOsAcceptSource *source, xr_mutex_t *source_lock,
    XrOsAcceptOperation *operation, uint64_t deadline, xr_socket_t *empty) {
    struct pollfd fds[] = {{.fd=operation->interrupt[0],.events=POLLIN}, {.fd=source->descriptor,.events=POLLIN}};
    for (;;) {
        const int delay = accept_delay(deadline);
        if (!delay) return (XrOsAcceptResult){XR_ACCEPT_TIMEOUT, 0};
        const int ready = xr_os_connect_poll(fds, 2, delay);
        if (ready < 0) return (XrOsAcceptResult){XR_ACCEPT_IO, errno};
        if (!ready) continue;
        XrOsAcceptResult result = xr_os_accept_try(source, source_lock, operation, deadline, empty);
        if (result.status != XR_ACCEPT_PENDING) return result;
    }
}

XR_FUNC void xr_os_accept_dispose(XrOsAcceptOperation *operation) {
    xr_os_connect_close(&operation->interrupt[0]);
    xr_os_connect_close(&operation->interrupt[1]);
}

XR_FUNC void xr_os_accept_source_close(XrOsAcceptSource owned) {
    xr_os_connect_close(&owned.descriptor);
}

XR_FUNC XrOsAcceptKey xr_os_accept_key(const XrOsAcceptSource *source, const XrOsAcceptOperation *operation) {
    return (XrOsAcceptKey){.ready=source->descriptor,.interrupt=operation->interrupt[0]};
}

XR_FUNC bool xr_os_accept_poller_open(XrOsAcceptPoller *poller) {
    return xr_os_connect_interrupt_open(poller->control);
}

XR_FUNC void xr_os_accept_poller_close(XrOsAcceptPoller *poller) {
    xr_os_connect_close(&poller->control[0]);
    xr_os_connect_close(&poller->control[1]);
}

XR_FUNC bool xr_os_accept_poller_wake(XrOsAcceptPoller *poller) {
    return xr_os_connect_interrupt(poller->control[1]);
}

XR_FUNC bool xr_os_accept_poller_clear(XrOsAcceptPoller *poller) {
    return xr_os_connect_drain(poller->control[0]);
}

XR_FUNC XrOsAcceptResult xr_os_accept_poller_wait(XrOsAcceptPoller *poller, const XrOsAcceptKey *keys,
    size_t count, int delay, uint32_t *ready) {
    XR_CHECK(count <= XR_OS_ACCEPT_BATCH, "an accept batch fits the poller");
    struct pollfd events[1 + 2 * XR_OS_ACCEPT_BATCH] = {{.fd=poller->control[0],.events=POLLIN}};
    for (size_t i = 0; i < count; ++i) {
        events[1 + 2 * i] = (struct pollfd){.fd=keys[i].interrupt,.events=POLLIN};
        events[2 + 2 * i] = (struct pollfd){.fd=keys[i].ready,.events=POLLIN};
    }
    *ready = 0;
    if (xr_os_connect_poll(events, 1 + 2 * count, delay) < 0) return (XrOsAcceptResult){XR_ACCEPT_IO, errno};
    for (size_t i = 0; i < count; ++i)
        if (events[1 + 2 * i].revents || events[2 + 2 * i].revents) *ready |= UINT32_C(1) << i;
    return (XrOsAcceptResult){XR_ACCEPT_PENDING, 0};
}

#endif
