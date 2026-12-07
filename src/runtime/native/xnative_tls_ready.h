/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_TLS_READY_H
#define XNATIVE_TLS_READY_H

#include "os/os_net_tls.h"
#include "xnative_task.h"

typedef struct XrtTlsPoller XrtTlsPoller;
typedef struct XrtTlsReadiness XrtTlsReadiness;

static inline XrOsTlsStatus xrt_tls_ready_failure(XrtManagedStatus status) {
    switch (status) {
    case XRT_MANAGED_OOM: return XR_OS_TLS_OOM;
    case XRT_MANAGED_LIMIT: return XR_OS_TLS_LIMIT;
    case XRT_MANAGED_OVERFLOW: return XR_OS_TLS_OVERFLOW;
    default: return XR_OS_TLS_IO;
    }
}

/* An execution owns one poller. Keep it alive until the execution retires
 * all registered external waits. Only the poller thread waits on sockets. */
XR_FUNC XrtManagedStatus xrt_tls_poller_new(XrtScheduler *, XrtBillingOwner *, XrtTlsPoller **);
XR_FUNC void xrt_tls_poller_drop(XrtTlsPoller **);
XR_FUNC bool xrt_tls_poller_matches(const XrtTlsPoller *, XrtScheduler *, XrtBillingOwner *);
XR_FUNC XrtManagedStatus xrt_tls_poller_for_execution(XrtScheduler *, XrtBillingOwner *, XrtTlsPoller **);

/* Register the next real WANT_READ or WANT_WRITE from an exclusively owned
 * TLS operation. The guard is its TLS stream, with no managed child owners.
 * The poller pins its descriptor even if the receiver unwinds. */
XR_FUNC XrtManagedStatus xrt_tls_ready_arm(XrtTlsPoller *, XrtManagedHeader *guard, xr_socket_t, XrOsTlsStatus want,
    uint64_t deadline, XrtTlsReadiness **);
XR_FUNC void xrt_tls_ready_cancel(XrtTlsReadiness *);
/* PREPARED reports actual descriptor readiness. Other outcomes describe
 * poll termination. The caller remains responsible for settling TLS. */
XR_FUNC bool xrt_tls_ready_take(XrtTlsReadiness **, XrOsTlsStatus *);
/* Abandoning a frame transfers retirement to the stable scheduler wait. */
XR_FUNC void xrt_tls_ready_abandon(XrtTlsReadiness **);

#endif
