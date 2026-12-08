/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_NET_READY_H
#define XNATIVE_NET_READY_H

#include "os/os_net.h"
#include "xnative_task.h"

typedef struct XrtNetPoller XrtNetPoller;
typedef struct XrtNetReadiness XrtNetReadiness;

typedef enum XrtNetReadyStatus {
    XRT_NET_READY, XRT_NET_READY_TIMEOUT, XRT_NET_READY_CANCELLED, XRT_NET_READY_IO,
    XRT_NET_READY_OOM, XRT_NET_READY_LIMIT, XRT_NET_READY_OVERFLOW
} XrtNetReadyStatus;

/* The watched descriptor lives until the poller leaves its watched set.
 * Acquire on the caller and retire on any thread, without guest storage. */
typedef struct XrtNetReadyOwner {
    XrtBillingOwner *billing;
    void *context;
    bool (*retain)(void *);
    void (*drop)(void *);
} XrtNetReadyOwner;

/* An execution owns one poller. Keep it alive until the execution retires
 * all registered external waits. Only the poller thread waits on sockets. */
XR_FUNC XrtManagedStatus xrt_net_poller_new(XrtScheduler *, XrtBillingOwner *, XrtNetPoller **);
XR_FUNC void xrt_net_poller_drop(XrtNetPoller **);
XR_FUNC bool xrt_net_poller_matches(const XrtNetPoller *, XrtScheduler *, XrtBillingOwner *);
XR_FUNC XrtManagedStatus xrt_net_poller_for_execution(XrtScheduler *, XrtBillingOwner *, XrtNetPoller **);

XR_FUNC XrtManagedStatus xrt_net_ready_arm(XrtNetPoller *, XrtNetReadyOwner, xr_socket_t, bool write,
    uint64_t deadline, XrtNetReadiness **);
XR_FUNC void xrt_net_ready_cancel(XrtNetReadiness *);
/* A returned observation also acknowledges retirement of the poller owner. */
XR_FUNC bool xrt_net_ready_take(XrtNetReadiness **, XrtNetReadyStatus *);
/* Abandoning a frame transfers retirement to the stable scheduler wait. */
XR_FUNC void xrt_net_ready_abandon(XrtNetReadiness **);

#endif
