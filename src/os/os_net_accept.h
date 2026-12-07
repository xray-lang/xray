/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_net_accept.h - Cancellable TCP listener operation
 *
 * The caller pins the full-width listening socket through completion. An
 * operation stays at one address until its readiness or cancellation is drained.
 */
#ifndef XRAY_OS_NET_ACCEPT_H
#define XRAY_OS_NET_ACCEPT_H

#include "base/xdefs.h"
#include "os_net.h"
#include "os_thread.h"

typedef enum XrOsAcceptStatus {
    XR_ACCEPT_UNUSED, XR_ACCEPT_PENDING, XR_ACCEPT_OK, XR_ACCEPT_TIMEOUT,
    XR_ACCEPT_CLOSED, XR_ACCEPT_CANCELLED, XR_ACCEPT_IO
} XrOsAcceptStatus;

typedef struct XrOsAcceptResult {
    XrOsAcceptStatus status;
    int error;
} XrOsAcceptResult;

typedef struct XrOsAcceptSource {
    xr_socket_t descriptor;
#ifdef XR_OS_WINDOWS
    WSAEVENT ready;
#endif
} XrOsAcceptSource;

typedef struct XrOsAcceptOperation {
#ifdef XR_OS_WINDOWS
    WSAEVENT interrupt;
#else
    int interrupt[2];
#endif
} XrOsAcceptOperation;

/* Each wait uses one control event and two entries per request. */
enum { XR_OS_ACCEPT_BATCH = 31 };
typedef struct XrOsAcceptKey {
#ifdef XR_OS_WINDOWS
    WSAEVENT ready, interrupt;
#else
    int ready, interrupt;
#endif
} XrOsAcceptKey;
typedef struct XrOsAcceptPoller {
#ifdef XR_OS_WINDOWS
    WSAEVENT control;
#else
    int control[2];
#endif
} XrOsAcceptPoller;

/* Only PENDING owns operation state. The source stays pinned until every
 * operation retires. Start runs under the same listener lock that await
 * briefly uses to serialize Windows readiness consumption. Cancel may race
 * await. Dispose runs once after await and after excluding cancellation. */
XR_FUNC XrOsAcceptResult xr_os_accept_start(XrOsAcceptSource *, XrOsAcceptOperation *);
XR_FUNC bool xr_os_accept_cancel(XrOsAcceptOperation *);
XR_FUNC XrOsAcceptResult xr_os_accept_try(const XrOsAcceptSource *, xr_mutex_t *source_lock,
    XrOsAcceptOperation *, uint64_t deadline_ms, xr_socket_t *empty);
XR_FUNC XrOsAcceptResult xr_os_accept_await(const XrOsAcceptSource *, xr_mutex_t *source_lock,
    XrOsAcceptOperation *, uint64_t deadline_ms, xr_socket_t *empty);
XR_FUNC void xr_os_accept_dispose(XrOsAcceptOperation *);
XR_FUNC void xr_os_accept_source_close(XrOsAcceptSource owned);
XR_FUNC XrOsAcceptKey xr_os_accept_key(const XrOsAcceptSource *, const XrOsAcceptOperation *);

/* Wake and clear are serialized by the owner's scheduler lock. A set bit
 * identifies a request that can try or retire without blocking. */
XR_FUNC bool xr_os_accept_poller_open(XrOsAcceptPoller *);
XR_FUNC void xr_os_accept_poller_close(XrOsAcceptPoller *);
XR_FUNC bool xr_os_accept_poller_wake(XrOsAcceptPoller *);
XR_FUNC bool xr_os_accept_poller_clear(XrOsAcceptPoller *);
XR_FUNC XrOsAcceptResult xr_os_accept_poller_wait(XrOsAcceptPoller *, const XrOsAcceptKey *,
    size_t count, int delay_ms, uint32_t *ready);

#endif // XRAY_OS_NET_ACCEPT_H
