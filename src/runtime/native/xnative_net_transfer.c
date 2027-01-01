/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_net_transfer.c - Plain stream and datagram transfers of a task
 */
#include "xnative_net_transfer.h"
#include "base/xchecks.h"
#include "xnative_array_backing.h"
#include "xnative_status.h"
#include "xnative_string_backing.h"
#include "xnative_task_record.h"
#include "xnative_values.h"
#include "xray_native_entries.h"
#include "xray_native_values.h"
#include <string.h>

XR_FUNC void xrt_net_check(XrtManagedStatus status, uint32_t source) {
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
}

XR_FUNC bool xrt_net_io_begin(const XrtManagedHeader *connection, uint32_t source, XrtNetIo *io) {
    XrtValueRoot *values = xrt_value_root_active();
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(values && !values->implicit && scheduler, "a socket operation runs inside a bound execution");
    XrtBillingOwner *billing = NULL;
    xrt_net_check(xrt_native_values_prepare(values, &billing), source);
    if (!xrt_connect_io_billing(connection, billing)) xrt_net_check(XRT_MANAGED_ARGUMENT, source);
    XrtTaskResult cancelled = {0};
    if (xrt_sched_cancel_due(scheduler) && xrt_native_task_take_cancel(source, &cancelled)) {
        (void)xrt_native_task_result_status(cancelled, source);
        return false;
    }
    XrtNetPoller *poller = NULL;
    xrt_net_check(xrt_net_poller_for_execution(scheduler, billing, &poller), source);
    *io = (XrtNetIo){billing, poller};
    return true;
}

XR_FUNC void *xrt_net_io_allocate(const XrtNetIo *io, size_t size, uint32_t source) {
    void *memory = NULL;
    xrt_net_check(xrt_managed_metadata_allocate(io->billing, size, &memory), source);
    if (!xrt_billing_owner_retain(io->billing)) xrt_net_check(XRT_MANAGED_REFCOUNT, source);
    return memory;
}

XR_FUNC void xrt_net_io_free(XrtBillingOwner *billing, void *operation, size_t size) {
    xrt_managed_metadata_free(billing, operation, size);
    xrt_billing_owner_drop(billing);
}

XR_FUNC XrtManagedHeader *xrt_net_receive_storage(int64_t maximum, uint32_t source) {
    const size_t capacity = (size_t)maximum;
    if ((uint64_t)capacity != (uint64_t)maximum) xrt_net_check(XRT_MANAGED_OVERFLOW, source);
    const XrtBackingTypes *types = NULL;
    XrtManagedHeader *storage = NULL;
    xrt_net_check(xrt_native_values_backings(xrt_value_root_active(), &types), source);
    xrt_net_check(xrt_array_backing_u8_create(types, NULL, 0, capacity, &storage), source);
    return storage;
}

/* The caller can change or drop its Array while the task waits. Both leave a
 * backing with a second owner alone. */
XR_FUNC XrtManagedHeader *xrt_net_send_bytes(const XrtNetIo *io, const XrtManagedHeader *data, uint32_t source) {
    XRT_PROVEN(xrt_backing_array_matches(data, XRT_BACKING_ARRAY_U8), "a socket sends a byte Array");
    XrtManagedHeader *bytes = (XrtManagedHeader *)data;
    if (((const XrtArrayBacking *)data)->length > INT64_MAX) xrt_net_check(XRT_MANAGED_OVERFLOW, source);
    if (bytes->ops->billing != io->billing) xrt_net_check(XRT_MANAGED_ARGUMENT, source);
    if (!xrt_managed_retain(bytes)) xrt_net_check(XRT_MANAGED_REFCOUNT, source);
    return bytes;
}

XR_FUNC XrtManagedHeader *xrt_net_received(XrtNativeWait *wait, XrtManagedHeader **storage, int64_t count,
    XrtTaskResult cancelled, uint32_t source) {
    XrtManagedHeader *made = NULL;
    if (count >= 0 && cancelled.kind != XRT_TASK_CANCELLED) {
        XrtArrayBacking *bytes = (XrtArrayBacking *)*storage;
        if ((uint64_t)count > bytes->capacity) xrt_net_check(XRT_MANAGED_BOUNDS, source);
        bytes->length = (size_t)count;
        made = *storage;
        *storage = NULL;
    }
    xrt_native_wait_drop(wait);
    (void)xrt_native_task_result_status(cancelled, source);
    return made;
}

typedef enum NetTransferKind { NET_TCP_READ, NET_TCP_WRITE, NET_UDP_RECEIVE, NET_UDP_SEND } NetTransferKind;

/* It owns the bytes, which a receive fills and a send reads. */
typedef struct NetTransfer {
    XrtBillingOwner *billing;
    XrtManagedHeader *bytes;
    union {
        XrtTcpRead *read;
        XrtTcpWrite *write;
        XrtDatagram *datagram;
    } io;
    uint32_t source;
    NetTransferKind kind;
} NetTransfer;

static XrtTaskHandle transfer_resume(XrtNativeWait *wait, XrtTaskResult wake) {
    NetTransfer *transfer = wait->request;
    XrtArrayBacking *bytes = (XrtArrayBacking *)transfer->bytes;
    switch (transfer->kind) {
    case NET_TCP_READ:
        return xrt_tcp_read_step(transfer->io.read, bytes->elements, bytes->capacity, wake, transfer->source);
    case NET_TCP_WRITE:
        return xrt_tcp_write_step(transfer->io.write, bytes->elements, bytes->length, wake, transfer->source);
    case NET_UDP_RECEIVE:
        return xrt_udp_receive_step(transfer->io.datagram, bytes->elements, bytes->capacity, wake, transfer->source);
    case NET_UDP_SEND:
        return xrt_udp_send_step(transfer->io.datagram, bytes->elements, bytes->length, wake, transfer->source);
    }
    XR_UNREACHABLE();
}

static void transfer_drop(void *context) {
    NetTransfer *transfer = context;
    switch (transfer->kind) {
    case NET_TCP_READ: xrt_tcp_read_drop(&transfer->io.read); break;
    case NET_TCP_WRITE: xrt_tcp_write_drop(&transfer->io.write); break;
    case NET_UDP_RECEIVE: case NET_UDP_SEND: xrt_datagram_drop(&transfer->io.datagram); break;
    }
    xrt_managed_drop(transfer->bytes);
    xrt_net_io_free(transfer->billing, transfer, sizeof(*transfer));
}

/* The transfer takes the bytes over. */
static NetTransfer *transfer_create(const XrtNetIo *io, NetTransferKind kind, XrtManagedHeader *bytes, uint32_t source) {
    NetTransfer *transfer = xrt_net_io_allocate(io, sizeof(*transfer), source);
    *transfer = (NetTransfer){.billing=io->billing, .bytes=bytes, .source=source, .kind=kind};
    return transfer;
}

static const XrtNativeWaitOps transfer_operations = {transfer_resume, transfer_drop};

/* True when the answer is there already. */
static bool transfer_start(XrtNativeWait *wait, NetTransfer *transfer, XrtManagedStatus started) {
    xrt_net_check(started, transfer->source);
    *wait = (XrtNativeWait){.request=transfer, .operations=&transfer_operations};
    wait->ready = transfer_resume(wait, (XrtTaskResult){0});
    return !wait->ready;
}

static XrtManagedHeader *tcp_read(XrtNativeWait *wait, const XrtManagedHeader *connection, int64_t maximum,
    uint32_t source) {
    NetTransfer *transfer = wait->request;
    if (!transfer) {
        if (maximum <= 0) {
            xrt_connect_socket_record_invalid(connection);
            return NULL;
        }
        XrtNetIo io;
        if (!xrt_net_io_begin(connection, source, &io)) return NULL;
        transfer = transfer_create(&io, NET_TCP_READ, xrt_net_receive_storage(maximum, source), source);
        if (!transfer_start(wait, transfer, xrt_tcp_read_begin(&transfer->io.read, io.poller,
                (XrtManagedHeader *)connection, io.billing))) return NULL;
    }
    XrtTcpReadResult result = {0};
    xrt_net_check(xrt_tcp_read_finish(&transfer->io.read, &result), source);
    const int64_t count = result.outcome == XRT_TCP_READ_BYTES ? (int64_t)result.count :
        result.outcome == XRT_TCP_READ_EOF ? 0 : -1;
    return xrt_net_received(wait, &transfer->bytes, count, result.cancellation, source);
}

static int64_t tcp_write(XrtNativeWait *wait, const XrtManagedHeader *connection, const XrtManagedHeader *data,
    uint32_t source) {
    NetTransfer *transfer = wait->request;
    if (!transfer) {
        XrtNetIo io;
        if (!xrt_net_io_begin(connection, source, &io)) return -1;
        transfer = transfer_create(&io, NET_TCP_WRITE, xrt_net_send_bytes(&io, data, source), source);
        if (!transfer_start(wait, transfer, xrt_tcp_write_begin(&transfer->io.write, io.poller,
                (XrtManagedHeader *)connection, ((const XrtArrayBacking *)data)->length, io.billing))) return -1;
    }
    XrtTcpWriteResult result = {0};
    xrt_net_check(xrt_tcp_write_finish(&transfer->io.write, &result), source);
    xrt_native_wait_drop(wait);
    (void)xrt_native_task_result_status(result.cancellation, source);
    return result.written || result.code == XR_NETERR_NONE ? (int64_t)result.written : -1;
}

/* A wait belongs to the stream that began it. The call that takes its answer
 * passes the wait and no other argument. */
static const XrtSecureStream *secure_stream(const XrtNativeWait *wait, const XrtManagedHeader *connection) {
    if (!wait->request) return xrt_connect_secure_stream(connection);
    return wait->operations == &transfer_operations ? NULL : ((const XrtSecureRequest *)wait->request)->stream;
}

/* The received bytes, none of them at the end of the stream. NULL when the
 * connection refused or failed. The plain read refuses an empty buffer, and it
 * looks at the transport again under its lock, so a connection that is secured
 * after this look never delivers encrypted bytes. */
XRAY_API XrtManagedHeader *xrt_net_read(XrtNativeWait *wait, const XrtManagedHeader *connection, int64_t maximum,
    uint32_t source) {
    const XrtSecureStream *secure = secure_stream(wait, connection);
    return secure && (wait->request || maximum > 0) ? secure->read(wait, connection, maximum, source) :
        tcp_read(wait, connection, maximum, source);
}

/* The number of bytes sent, fewer than all of them when the connection failed
 * in between and -1 when it sent nothing. */
XRAY_API int64_t xrt_net_write(XrtNativeWait *wait, const XrtManagedHeader *connection, const XrtManagedHeader *data,
    uint32_t source) {
    const XrtSecureStream *secure = secure_stream(wait, connection);
    return secure ? secure->write(wait, connection, data, source) : tcp_write(wait, connection, data, source);
}

XRAY_API XrtManagedHeader *xrt_net_tls_protocol(const XrtManagedHeader *connection, uint32_t source) {
    const XrtSecureStream *secure = xrt_connect_secure_stream(connection);
    return secure ? secure->protocol(connection, source) : NULL;
}

/* Takes the result of a datagram out of its transfer. */
static XrtDatagramResult datagram_result(NetTransfer *transfer, uint32_t source) {
    XrtDatagramResult result = {.count=-1};
    xrt_net_check(xrt_datagram_finish(&transfer->io.datagram, &result), source);
    return result;
}

/* The datagram, shortened to the maximum. NULL when the socket refused or
 * failed, or when the deadline passed. */
XRAY_API XrtManagedHeader *xrt_net_udp_receive(XrtNativeWait *wait, const XrtManagedHeader *connection, int64_t maximum,
    int64_t deadline_ms, uint32_t source) {
    NetTransfer *transfer = wait->request;
    if (!transfer) {
        if (deadline_ms < 0) xrt_net_check(XRT_MANAGED_ARGUMENT, source);
        if (maximum <= 0) {
            xrt_connect_socket_record_invalid(connection);
            return NULL;
        }
        XrtNetIo io;
        if (!xrt_net_io_begin(connection, source, &io)) return NULL;
        transfer = transfer_create(&io, NET_UDP_RECEIVE, xrt_net_receive_storage(maximum, source), source);
        if (!transfer_start(wait, transfer, xrt_udp_receive_begin(&transfer->io.datagram, io.poller,
                (XrtManagedHeader *)connection, (size_t)maximum, (uint64_t)deadline_ms))) return NULL;
    }
    const XrtDatagramResult result = datagram_result(transfer, source);
    return xrt_net_received(wait, &transfer->bytes, result.count, result.cancellation, source);
}

/* The number of bytes sent, or -1 when the socket refused or failed. */
XRAY_API int64_t xrt_net_udp_send(XrtNativeWait *wait, const XrtManagedHeader *connection, const XrtManagedHeader *data,
    const XrtStringBacking *address, int64_t port, int64_t deadline_ms, uint32_t source) {
    NetTransfer *transfer = wait->request;
    if (!transfer) {
        XrtNetIo io;
        if (!xrt_net_io_begin(connection, source, &io)) return -1;
        XrOsUdpDestination destination;
        const bool valid = port >= 0 && port <= UINT16_MAX && deadline_ms >= 0 && address->length < INET6_ADDRSTRLEN &&
            !memchr(address->bytes, 0, address->length) &&
            xr_os_udp_destination(address->bytes, (uint16_t)port, &destination);
        transfer = transfer_create(&io, NET_UDP_SEND, xrt_net_send_bytes(&io, data, source), source);
        if (!transfer_start(wait, transfer, xrt_udp_send_begin(&transfer->io.datagram, io.poller,
                (XrtManagedHeader *)connection, valid ? &destination : NULL, ((const XrtArrayBacking *)data)->length,
                valid ? (uint64_t)deadline_ms : 0))) return -1;
    }
    const XrtDatagramResult result = datagram_result(transfer, source);
    xrt_native_wait_drop(wait);
    (void)xrt_native_task_result_status(result.cancellation, source);
    return result.count;
}
