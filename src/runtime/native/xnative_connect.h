/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_CONNECT_H
#define XRAY_NATIVE_CONNECT_H

#include "os/os_net_connect.h"
#include "os/os_net_udp.h"
#include "shared/xnet_error.h"
#include "xnative_host_nullable.h"
#include "xnative_value_image.h"
#include "xnative_net_ready.h"
#include "xray_native_connect.h"

/* An immediate outcome fills the empty output with its connection. A pending
 * wait owns the preallocated connection instead; finish moves it into the
 * empty output and drop releases it. The provider owns the socket until
 * completion transfers it. */
XR_FUNC XrtManagedStatus xrt_native_connect_begin(const struct XrtStringBacking *, int64_t port,
    int64_t deadline_ms, XrtBoundClass, XrtConnectWait *, XrtManagedHeader **empty, XrOsConnectStatus *);
XR_FUNC XrtManagedStatus xrt_native_connect_finish(XrtConnectWait *, XrtManagedHeader **empty,
    XrOsConnectStatus *);
/* An unexposed owner is prepared before connect or accept reaches the OS. */
XR_FUNC int64_t xrt_net_actor_execution(const XrtBillingOwner *);
XR_FUNC bool xrt_net_resource_billing(const XrtManagedHeader *, int64_t execution_id, const XrtBillingOwner *);
XR_FUNC bool xrt_connect_io_billing(const XrtManagedHeader *, const XrtValuePlan *, const XrtBillingOwner *);
XR_FUNC bool xrt_connect_socket_binding_matches(XrtBoundClass);
XR_FUNC XrtManagedStatus xrt_connect_socket_prepare(XrtBoundClass, XrtManagedHeader **empty);
XR_FUNC void xrt_connect_socket_attach(XrtManagedHeader *, xr_socket_t *owned);
XR_FUNC XrtManagedStatus xrt_net_udp_bind(XrtManagedHeader **empty, XrtBoundClass,
    int64_t port, const struct XrtStringBacking *address);
XR_FUNC XrtManagedStatus xrt_net_udp_multicast_bind(XrtManagedHeader **empty, XrtBoundClass,
    const struct XrtStringBacking *group, int64_t port, int64_t ttl, bool loopback);
/* A synchronous TCP borrow requires the caller to exclude explicit close
 * and ownership transfer. Upgrading and encrypted connections have no TCP loan. */
XR_FUNC XrtManagedStatus xrt_connect_socket_fd(const XrtManagedHeader *, const XrtValuePlan *, int64_t *);
XR_FUNC XrtManagedStatus xrt_connect_socket_close(XrtManagedHeader *, const XrtValuePlan *);
XR_FUNC XrtManagedStatus xrt_connect_socket_shutdown(XrtManagedHeader *, const XrtValuePlan *,
    int64_t direction, bool *shut_down);
XR_FUNC bool xrt_connect_socket_borrow(const XrtManagedHeader *, const XrtValuePlan *, xr_socket_t *descriptor);
/* One snapshot belongs to the authenticated logical connection across TCP and TLS. */
typedef struct XrtConnectDeadlines {
    uint64_t read_ms, write_ms;
} XrtConnectDeadlines;
XR_FUNC XrtManagedStatus xrt_connect_socket_set_deadline(XrtManagedHeader *, const XrtValuePlan *,
    int64_t deadline, int64_t direction, bool *changed);
XR_FUNC XrtManagedStatus xrt_connect_socket_deadlines(const XrtManagedHeader *, const XrtValuePlan *,
    XrtConnectDeadlines *);
XR_FUNC bool xrt_connect_socket_status(const XrtManagedHeader *, const XrtValuePlan *, XrOsConnectStatus *);
XR_FUNC XrtManagedStatus xrt_connect_socket_udp_peer(const XrtManagedHeader *, const XrtValuePlan *, XrOsUdpPeer *);
XR_FUNC XrtManagedStatus xrt_connect_socket_last_code(const XrtManagedHeader *, const XrtValuePlan *, int64_t *);
XR_FUNC XrtManagedStatus xrt_connect_socket_last_errno(const XrtManagedHeader *, const XrtValuePlan *, int64_t *);
XR_FUNC XrtManagedStatus xrt_connect_socket_record_invalid(XrtManagedHeader *, const XrtValuePlan *);
XR_FUNC XrtManagedStatus xrt_connect_socket_is_tls(const XrtManagedHeader *, const XrtValuePlan *, bool *);
XR_FUNC XrtManagedStatus xrt_host_connect_bind(XrtBillingOwner *, XrtManagedLease, XrtManagedOps **);

/* During upgrade the connection itself lends no plaintext descriptor.
 * The ticket owns the original socket and its finalization charge until
 * moved into the actual TLS provider. Retain the ticket until settlement. */
typedef struct XrtConnectUpgrade {
    XrtManagedHeader *connection;
    xr_socket_t descriptor;
    bool charged;
} XrtConnectUpgrade;
XR_FUNC XrtManagedStatus xrt_connect_upgrade_begin(XrtManagedHeader *, const XrtValuePlan *,
    XrtConnectUpgrade *empty);
/* Only after the provider consumes the original descriptor. Move the existing
 * finalizer obligation to its managed encrypted owner in the same domain. */
XR_FUNC bool xrt_connect_upgrade_move_charge(XrtConnectUpgrade *, XrtBillingOwner *);
/* Successful finish moves the secure carrier into the original connection. A
 * closed race leaves it with the caller, which must retire it. */
XR_FUNC XrtManagedStatus xrt_connect_upgrade_finish(XrtConnectUpgrade *, XrtManagedHeader **secure);
XR_FUNC void xrt_connect_upgrade_watch(const XrtConnectUpgrade *, XrtNetReadiness *);
XR_FUNC bool xrt_connect_upgrade_live(const XrtConnectUpgrade *);
XR_FUNC void xrt_connect_upgrade_drop(XrtConnectUpgrade *);
XR_FUNC void xrt_connect_upgrade_fail(XrtConnectUpgrade *, XrNetErrorKind, int error);
XR_FUNC XrtManagedStatus xrt_connect_secure_acquire(XrtManagedHeader *, const XrtValuePlan *,
    XrtManagedHeader **empty);
/* A closed TLS connection returns OK with no carrier. A live acquisition
 * snapshots the relevant directional deadline with its carrier. */
XR_FUNC XrtManagedStatus xrt_connect_secure_read_acquire(XrtManagedHeader *, const XrtValuePlan *,
    XrtManagedHeader **empty, uint64_t *deadline);
XR_FUNC XrtManagedStatus xrt_connect_secure_write_acquire(XrtManagedHeader *, const XrtValuePlan *,
    XrtManagedHeader **empty, uint64_t *deadline);
/* A successful lock authorizes one nonblocking provider operation. A
 * published readiness pointer is borrowed from the task until it clears it. */
XR_FUNC bool xrt_connect_secure_io_lock(XrtManagedHeader *, const XrtManagedHeader *carrier);
XR_FUNC void xrt_connect_secure_io_unlock(XrtManagedHeader *);
XR_FUNC void xrt_connect_secure_io_watch(XrtManagedHeader *, const XrtManagedHeader *carrier, XrtNetReadiness *);
XR_FUNC void xrt_connect_secure_io_unwatch(XrtManagedHeader *, XrtNetReadiness *);
XR_FUNC void xrt_connect_secure_io_complete(XrtManagedHeader *, const XrtManagedHeader *carrier,
    const XrNetErrorKind *, bool retired);

typedef struct XrtTcpRead XrtTcpRead;
typedef enum XrtTcpReadOutcome {
    XRT_TCP_READ_BYTES, XRT_TCP_READ_EOF, XRT_TCP_READ_TIMEOUT,
    XRT_TCP_READ_CLOSED, XRT_TCP_READ_CANCELLED, XRT_TCP_READ_RESET, XRT_TCP_READ_IO,
    /* Refused: another read is under way, or the connection is being or has
     * been secured. */
    XRT_TCP_READ_INVALID
} XrtTcpReadOutcome;
typedef struct XrtTcpReadResult {
    XrtTcpReadOutcome outcome;
    size_t count;
    XrtTaskResult cancellation;
} XrtTcpReadResult;

/* This operation keeps the authentic transport until finish or drop. The
 * caller's exclusively owned scratch span is used only during one recv, and
 * no destination pointer is retained by the task or readiness owner. */
XR_FUNC XrtManagedStatus xrt_tcp_read_begin(XrtTcpRead **, XrtNetPoller *, XrtManagedHeader *,
    const XrtValuePlan *, uint64_t absolute_deadline);
XR_FUNC XrtManagedStatus xrt_tcp_read_begin_billed(XrtTcpRead **, XrtNetPoller *, XrtManagedHeader *,
    const XrtValuePlan *, uint64_t absolute_deadline, XrtBillingOwner *actor);
XR_FUNC XrtTaskHandle xrt_tcp_read_step(XrtTcpRead *, uint8_t *scratch, size_t capacity,
    XrtTaskResult wake, uint32_t source);
XR_FUNC XrtManagedStatus xrt_tcp_read_finish(XrtTcpRead **, XrtTcpReadResult *);
XR_FUNC void xrt_tcp_read_drop(XrtTcpRead **);

typedef struct XrtTcpWrite XrtTcpWrite;
typedef struct XrtTcpWriteResult {
    size_t written;
    XrNetErrorKind code;
    int error;
    XrtTaskResult cancellation;
} XrtTcpWriteResult;

/* The caller keeps the same byte contents and length live for every step.
 * The task owns the socket but keeps no caller or byte pointer when parked. */
XR_FUNC XrtManagedStatus xrt_tcp_write_begin(XrtTcpWrite **, XrtNetPoller *, XrtManagedHeader *,
    const XrtValuePlan *, size_t length, uint64_t absolute_deadline);
XR_FUNC XrtManagedStatus xrt_tcp_write_begin_billed(XrtTcpWrite **, XrtNetPoller *, XrtManagedHeader *,
    const XrtValuePlan *, size_t length, uint64_t absolute_deadline, XrtBillingOwner *actor);
XR_FUNC XrtTaskHandle xrt_tcp_write_step(XrtTcpWrite *, const uint8_t *bytes, size_t length,
    XrtTaskResult wake, uint32_t source);
XR_FUNC XrtManagedStatus xrt_tcp_write_finish(XrtTcpWrite **, XrtTcpWriteResult *);
XR_FUNC void xrt_tcp_write_drop(XrtTcpWrite **);

typedef struct XrtDatagram XrtDatagram;
typedef struct XrtDatagramResult {
    int64_t count;
    XrOsUdpPeer peer;
    XrtTaskResult cancellation;
} XrtDatagramResult;

/* The operation copies the destination and retains the connection. The caller
 * supplies the same bytes at each attempt; no byte pointer survives a wait. */
XR_FUNC XrtManagedStatus xrt_udp_send_begin(XrtDatagram **, XrtNetPoller *, XrtManagedHeader *,
    const XrtValuePlan *, const XrOsUdpDestination *, size_t length, uint64_t absolute_deadline);
XR_FUNC XrtTaskHandle xrt_udp_send_step(XrtDatagram *, const uint8_t *, size_t, XrtTaskResult wake, uint32_t source);
XR_FUNC XrtManagedStatus xrt_udp_receive_begin(XrtDatagram **, XrtNetPoller *, XrtManagedHeader *,
    const XrtValuePlan *, size_t capacity, uint64_t absolute_deadline);
XR_FUNC XrtTaskHandle xrt_udp_receive_step(XrtDatagram *, uint8_t *, size_t, XrtTaskResult wake, uint32_t source);
XR_FUNC XrtManagedStatus xrt_datagram_finish(XrtDatagram **, XrtDatagramResult *);
XR_FUNC void xrt_datagram_drop(XrtDatagram **);

XR_FUNC XrtManagedStatus xrt_net_tcp_write_begin(XrtNativeTcpWriteWait *, const XrtNativeTcpWriteCall *,
    const XrtValuePlan *, uint32_t source);
XR_FUNC XrtManagedStatus xrt_net_udp_send_begin(XrtNativeUdpSendWait *, const XrtNativeUdpSendCall *,
    const XrtValuePlan *, uint32_t source);

typedef struct XrtNetWriteInput {
    XrtBillingOwner *billing;
    XrtNetPoller *poller;
    XrtManagedHeader *bytes;
    XrtTaskResult cancellation;
} XrtNetWriteInput;

XR_FUNC XrtManagedStatus xrt_net_write_capture(XrtNetWriteInput *, XrtManagedHeader *connection,
    XrtManagedHeader *bytes, const XrtValuePlan *, uint32_t source);

#endif
