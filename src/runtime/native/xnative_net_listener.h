/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_NET_LISTENER_H
#define XRAY_NATIVE_NET_LISTENER_H

#include "xnative_value_image.h"
#include "xray_native_connect.h"
#include "os/os_net_accept.h"

typedef struct XrtListenerOptions {
    int64_t port, backlog;
    bool force_ipv4;
} XrtListenerOptions;

typedef struct XrtListenerAccept {
    struct XrtListener *listener;
    struct XrtListenerAccept *next, **link;
    XrtManagedRoot *root;
    XrtManagedHeader *connection;
    XrOsAcceptOperation operation;
    XrOsAcceptResult result;
    XrOsAcceptStatus interrupted;
    uint64_t deadline_ms;
} XrtListenerAccept;

typedef struct XrtNativeAcceptCall {
    XrtManagedHeader *listener;
    const XrtValuePlan *listener_plan;
    XrtBoundClass connection;
    uint64_t deadline_ms;
} XrtNativeAcceptCall;

XR_FUNC XrtManagedStatus xrt_listener_bind(XrtBillingOwner *, XrtManagedLease, XrtManagedOps **);
/* An opened listener lands in the true-empty output; a refused open leaves it
 * empty for None. */
XR_FUNC XrtManagedStatus xrt_listener_open(XrtBoundClass, XrtListenerOptions, uint32_t source,
    XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_listener_close(XrtManagedHeader *, const XrtValuePlan *);
XR_FUNC XrtManagedStatus xrt_listener_fd(const XrtManagedHeader *, const XrtValuePlan *, int64_t *);
XR_FUNC XrtManagedStatus xrt_listener_port(const XrtManagedHeader *, const XrtValuePlan *, int64_t *);
/* The most recent terminal accept decision. Opening, closing and admitting a
 * pending request do not replace it. Before the first decision it is UNUSED. */
XR_FUNC XrtManagedStatus xrt_listener_last_result(const XrtManagedHeader *, const XrtValuePlan *,
    XrOsAcceptResult *);
XR_FUNC XrtManagedStatus xrt_listener_last_code(const XrtManagedHeader *, const XrtValuePlan *, int64_t *);
XR_FUNC XrtManagedStatus xrt_listener_last_errno(const XrtManagedHeader *, const XrtValuePlan *, int64_t *);
XR_FUNC bool xrt_listener_accept_billing(const XrtManagedHeader *, const XrtValuePlan *, const XrtBillingOwner *);
XR_FUNC bool xrt_listener_matches(const XrtManagedHeader *, const XrtValuePlan *);
XR_FUNC XrtManagedStatus xrt_listener_deadline(XrtManagedHeader *, const XrtValuePlan *, uint64_t *);
XR_FUNC XrtManagedStatus xrt_listener_set_deadline(XrtManagedHeader *, const XrtValuePlan *, int64_t, bool *);

/* Start and take run in the same live value root. An admitted request owns
 * its listener and result storage until take or drop. The request can't
 * move while a provider worker or concurrent cancel can access it. Await
 * runs on the provider. Its caller joins the worker and withdraws every
 * concurrent cancel callback before take or drop. Drop may synchronously
 * withdraw an unstarted wait. The request retires before the value root.
 * Zero deadline means unlimited. */
XR_FUNC XrtManagedStatus xrt_listener_accept_start(XrtManagedHeader *, const XrtValuePlan *, XrtBoundClass,
    uint64_t deadline_ms, XrtListenerAccept *empty);
XR_FUNC void xrt_listener_accept_cancel(XrtListenerAccept *);
XR_FUNC void xrt_listener_accept_await(XrtListenerAccept *);
XR_FUNC void xrt_listener_accept_step(XrtListenerAccept *, XrOsAcceptResult readiness);
XR_FUNC XrOsAcceptKey xrt_listener_accept_key(const XrtListenerAccept *);
XR_FUNC XrtManagedStatus xrt_listener_accept_take(XrtListenerAccept *, XrOsAcceptResult *, XrtManagedHeader **empty);
XR_FUNC void xrt_listener_accept_drop(XrtListenerAccept *);

/* The scheduler wrapper's provider record owns the listener and result
 * independently of the activation. A completed accept fills the empty output
 * with the accepted connection, or leaves it empty for None. */
XR_FUNC XrtManagedStatus xrt_native_accept_begin(const XrtNativeAcceptCall *, XrtAcceptWait *, XrOsAcceptResult *,
    XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_native_accept_finish(XrtAcceptWait *, XrOsAcceptResult *, XrtManagedHeader **empty);

#endif // XRAY_NATIVE_NET_LISTENER_H
