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
#include "xray_native_task.h"

struct XrtStringBacking;
/* A begin fills the output at once or leaves its request in the empty wait.
 * After the wait, finish takes the output from there and ends the wait. The
 * provider owns the socket of a connect until it completed. */
XR_FUNC XrtManagedStatus xrt_connect_begin(XrtNativeWait *, XrtBoundClass, const struct XrtStringBacking *address,
    int64_t port, int64_t deadline_ms, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_connect_finish(XrtNativeWait *, XrtManagedHeader **empty);
/* DEADLINE is on the monotonic clock in milliseconds, or 0 for none. Finish
 * leaves the output empty if it came first. */
XR_FUNC XrtManagedStatus xrt_resolve_begin(XrtNativeWait *, const struct XrtStringBacking *host,
    uint64_t deadline, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_resolve_finish(XrtNativeWait *, XrtManagedHeader **empty);
/* An unexposed owner is prepared before connect or accept reaches the OS. */
XR_FUNC int64_t xrt_net_actor_execution(const XrtBillingOwner *);
XR_FUNC bool xrt_net_resource_billing(const XrtManagedHeader *, int64_t execution_id, const XrtBillingOwner *);
XR_FUNC bool xrt_connect_io_billing(const XrtManagedHeader *, const XrtBillingOwner *);
XR_FUNC bool xrt_connect_socket_binding_matches(XrtBoundClass);
XR_FUNC XrtManagedStatus xrt_connect_socket_prepare(XrtBoundClass, XrtManagedHeader **empty);
XR_FUNC void xrt_connect_socket_attach(XrtManagedHeader *, xr_socket_t *owned);
/* A synchronous TCP borrow requires the caller to exclude explicit close
 * and ownership transfer. Upgrading and encrypted connections have no TCP loan. */
XR_FUNC bool xrt_connect_socket_borrow(const XrtManagedHeader *, xr_socket_t *descriptor);
/* One snapshot belongs to the authenticated logical connection across TCP and TLS. */
typedef struct XrtConnectDeadlines {
    uint64_t read_ms, write_ms;
} XrtConnectDeadlines;
XR_FUNC void xrt_connect_socket_record_invalid(const XrtManagedHeader *);
XR_FUNC XrtManagedStatus xrt_host_connect_bind(XrtBillingOwner *, XrtManagedLease, XrtManagedOps **);

/* What reads and writes a secured connection. The connection receives it with
 * the secure carrier, so a program that never secures one links no provider. */
typedef struct XrtSecureStream {
    XrtManagedHeader *(*read)(XrtNativeWait *, const XrtManagedHeader *connection, int64_t maximum, uint32_t source);
    int64_t (*write)(XrtNativeWait *, const XrtManagedHeader *connection, const XrtManagedHeader *data, uint32_t source);
    XrtManagedHeader *(*protocol)(const XrtManagedHeader *connection, uint32_t source);
} XrtSecureStream;
/* How the request of each wait of a secured stream begins. The call that takes
 * the answer has no connection, so it finds the stream here. */
typedef struct XrtSecureRequest {
    const XrtSecureStream *stream;
} XrtSecureRequest;
/* NULL before the connection is secured. It stays after the connection closed. */
XR_FUNC const XrtSecureStream *xrt_connect_secure_stream(const XrtManagedHeader *);

/* During upgrade the connection itself lends no plaintext descriptor.
 * The ticket owns the original socket and its finalization charge until
 * moved into the actual TLS provider. Retain the ticket until settlement. */
typedef struct XrtConnectUpgrade {
    XrtManagedHeader *connection;
    xr_socket_t descriptor;
    bool charged;
} XrtConnectUpgrade;
XR_FUNC XrtManagedStatus xrt_connect_upgrade_begin(XrtManagedHeader *, XrtConnectUpgrade *empty);
/* Only after the provider consumes the original descriptor. Move the existing
 * finalizer obligation to its managed encrypted owner in the same domain. */
XR_FUNC bool xrt_connect_upgrade_move_charge(XrtConnectUpgrade *, XrtBillingOwner *);
/* Successful finish moves the secure carrier into the original connection. A
 * closed race leaves it with the caller, which must retire it. */
XR_FUNC XrtManagedStatus xrt_connect_upgrade_finish(XrtConnectUpgrade *, XrtManagedHeader **secure,
    const XrtSecureStream *);
XR_FUNC void xrt_connect_upgrade_watch(const XrtConnectUpgrade *, XrtNetReadiness *);
XR_FUNC bool xrt_connect_upgrade_live(const XrtConnectUpgrade *);
XR_FUNC void xrt_connect_upgrade_drop(XrtConnectUpgrade *);
XR_FUNC void xrt_connect_upgrade_fail(XrtConnectUpgrade *, XrNetErrorKind, int error);
XR_FUNC XrtManagedStatus xrt_connect_secure_acquire(XrtManagedHeader *, XrtManagedHeader **empty);
/* A closed TLS connection returns OK with no carrier. A live acquisition
 * snapshots the relevant directional deadline with its carrier. */
XR_FUNC XrtManagedStatus xrt_connect_secure_read_acquire(XrtManagedHeader *,
    XrtManagedHeader **empty, uint64_t *deadline);
XR_FUNC XrtManagedStatus xrt_connect_secure_write_acquire(XrtManagedHeader *,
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

XR_FUNC XrtManagedStatus xrt_tcp_read_begin(XrtTcpRead **, XrtNetPoller *, XrtManagedHeader *, XrtBillingOwner *actor);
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

XR_FUNC XrtManagedStatus xrt_tcp_write_begin(XrtTcpWrite **, XrtNetPoller *, XrtManagedHeader *, size_t length,
    XrtBillingOwner *actor);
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
XR_FUNC XrtManagedStatus xrt_udp_send_begin(XrtDatagram **, XrtNetPoller *, XrtManagedHeader *, const XrOsUdpDestination *, size_t length, uint64_t absolute_deadline);
XR_FUNC XrtTaskHandle xrt_udp_send_step(XrtDatagram *, const uint8_t *, size_t, XrtTaskResult wake, uint32_t source);
XR_FUNC XrtManagedStatus xrt_udp_receive_begin(XrtDatagram **, XrtNetPoller *, XrtManagedHeader *, size_t capacity, uint64_t absolute_deadline);
XR_FUNC XrtTaskHandle xrt_udp_receive_step(XrtDatagram *, uint8_t *, size_t, XrtTaskResult wake, uint32_t source);
XR_FUNC XrtManagedStatus xrt_datagram_finish(XrtDatagram **, XrtDatagramResult *);
XR_FUNC void xrt_datagram_drop(XrtDatagram **);

#endif
