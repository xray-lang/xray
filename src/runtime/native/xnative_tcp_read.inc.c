/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

static void tcp_read_release(XrtTcpRead *read) {
    XrtBillingOwner *billing = read->billing;
    net_descriptor_drop(read->socket);
    xrt_managed_metadata_free(billing,read,sizeof(*read));
    xrt_billing_owner_drop(billing);
}

XR_FUNC XrtManagedStatus xrt_tcp_read_begin_billed(XrtTcpRead **empty, XrtNetPoller *poller, XrtManagedHeader *header,
    const XrtValuePlan *plan, uint64_t deadline, XrtBillingOwner *billing) {
    XRT_PROVEN(empty && !*empty && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a TCP read starts with an empty output and a verified socket");
    if (!xrt_connect_io_billing(header, plan, billing)) return XRT_MANAGED_ARGUMENT;
    if (!xrt_net_poller_matches(poller, xrt_execution_tasks(), billing)) return XRT_MANAGED_ARGUMENT;
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, sizeof(XrtTcpRead), &memory);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtTcpRead));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtTcpRead *read = memory;
    *read = (XrtTcpRead){.billing=billing,.poller=poller,
        .deadline=deadline ? deadline : UINT64_MAX};
    if (!xrt_managed_retain(header)) {
        tcp_read_release(read);
        return XRT_MANAGED_REFCOUNT;
    }
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    if (owner->transport == CONNECT_TCP && !owner->reader && !owner->read_shutdown) {
        XR_CHECK(!owner->reader && owner->descriptor != XR_INVALID_SOCKET, "a usable TCP connection owns one socket");
        /* Connect and accept hand over native-width sockets. Set nonblocking
         * explicitly before a worker can invoke recv on either provenance. */
        read->connection = header;
        status = XRT_MANAGED_OK;
        if (xr_socket_set_nonblocking(owner->descriptor) == 0) {
            if (owner->deadlines.read_ms && owner->deadlines.read_ms < read->deadline)
                read->deadline = owner->deadlines.read_ms;
            status = connect_hold_descriptor(owner,&read->socket);
            if (status == XRT_MANAGED_OK) owner->reader = read;
        } else {
            /* The host refused the socket mode: the read fails like any
             * other socket error and the connection keeps its socket. */
            read->result.outcome = XRT_TCP_READ_IO;
            read->complete = true;
            connect_record(owner, XR_NETERR_IO, 0);
        }
    } else {
        const bool closed = owner->transport == CONNECT_CLOSED || owner->read_shutdown;
        read->connection = header;
        read->result.outcome = closed ? XRT_TCP_READ_CLOSED : XRT_TCP_READ_INVALID;
        read->complete = true;
        connect_record(owner, closed ? XR_NETERR_CLOSED : XR_NETERR_INVALID, 0);
    }
    xr_lock_release(&owner->transport_lock);
    if (status == XRT_MANAGED_OK) *empty = read;
    else {
        xrt_managed_drop(header);
        tcp_read_release(read);
    }
    return status;
}

XR_FUNC XrtManagedStatus xrt_tcp_read_begin(XrtTcpRead **empty, XrtNetPoller *poller, XrtManagedHeader *header,
    const XrtValuePlan *plan, uint64_t deadline) {
    return xrt_tcp_read_begin_billed(empty, poller, header, plan, deadline,
        header ? header->ops->billing : NULL);
}

static void tcp_read_set_wait(XrtConnectSocket *owner, XrtTcpRead *read, XrtNetReadiness *waiting) {
    xr_lock_acquire(&owner->transport_lock);
    XR_CHECK(owner->reader == read && !read->waiting, "publish only the current TCP read's registration");
    read->waiting = waiting;
    if (owner->transport == CONNECT_CLOSED || owner->read_shutdown) xrt_net_ready_cancel(waiting);
    xr_lock_release(&owner->transport_lock);
}

static XrNetErrorKind tcp_read_last_code(XrtTcpReadOutcome outcome) {
    switch (outcome) {
    case XRT_TCP_READ_BYTES: case XRT_TCP_READ_EOF: return XR_NETERR_NONE;
    case XRT_TCP_READ_TIMEOUT: return XR_NETERR_TIMEOUT;
    case XRT_TCP_READ_CLOSED: return XR_NETERR_CLOSED;
    case XRT_TCP_READ_CANCELLED: return XR_NETERR_CANCELLED;
    case XRT_TCP_READ_RESET: return XR_NETERR_RESET;
    case XRT_TCP_READ_IO: return XR_NETERR_IO;
    case XRT_TCP_READ_INVALID: return XR_NETERR_INVALID;
    default:
        XRT_PROVEN(false, "a TCP read reports a known outcome");
        XR_UNREACHABLE();
    }
}

/* The logical close and the single nonblocking syscall are ordered by the
 * same lock. A readiness record keeps its own reference until the poller retires it. */
static bool tcp_read_attempt(XrtConnectSocket *owner, XrtTcpRead *read, uint8_t *bytes, size_t capacity,
    XrtNetReadyStatus observed) {
    XrtTcpReadOutcome outcome;
    int error = 0;
    xr_lock_acquire(&owner->transport_lock);
    XR_CHECK(owner->reader == read, "only the reserved reader may touch the TCP descriptor");
    if (read->result.cancellation.kind == XRT_TASK_CANCELLED) outcome = XRT_TCP_READ_CANCELLED;
    else if (owner->transport == CONNECT_CLOSED || owner->read_shutdown || observed == XRT_NET_READY_CANCELLED) outcome = XRT_TCP_READ_CLOSED;
    else if (observed == XRT_NET_READY_TIMEOUT || xr_time_monotonic_ms() >= read->deadline) outcome = XRT_TCP_READ_TIMEOUT;
    else if (observed != XRT_NET_READY) outcome = XRT_TCP_READ_IO;
    else {
        const size_t extent = capacity > (size_t)INT_MAX ? (size_t)INT_MAX : capacity;
        const ssize_t received = xr_socket_recv(read->socket->descriptor, bytes, extent);
        if (received > 0) {
            read->result.count = (size_t)received;
            outcome = XRT_TCP_READ_BYTES;
        } else if (!received) outcome = XRT_TCP_READ_EOF;
        else {
            error = xr_get_socket_error();
            if (xr_socket_err_is_again(error) || error == XR_EINTR) {
                xr_lock_release(&owner->transport_lock);
                return false;
            }
            switch (error) {
            case XR_ECONNRESET: outcome = XRT_TCP_READ_RESET; break;
            case XR_ETIMEDOUT: outcome = XRT_TCP_READ_TIMEOUT; break;
            case XR_ENOTCONN: case XR_EPIPE: outcome = XRT_TCP_READ_CLOSED; break;
            default: outcome = XRT_TCP_READ_IO; break;
            }
        }
    }
    if (read->status == XRT_MANAGED_OK && owner->transport != CONNECT_CLOSED)
        connect_record(owner, tcp_read_last_code(outcome), error);
    xr_lock_release(&owner->transport_lock);
    read->result.outcome = outcome;
    read->complete = true;
    return true;
}

XR_FUNC XrtTaskHandle xrt_tcp_read_step(XrtTcpRead *read, uint8_t *bytes, size_t capacity,
    XrtTaskResult wake, uint32_t source) {
    XR_CHECK(read && read->connection && bytes && capacity &&
        xrt_net_poller_matches(read->poller, xrt_execution_tasks(), read->billing),
        "resume a TCP read with an exclusively owned result span");
    if (read->complete) return NULL;
    if (wake.kind == XRT_TASK_CANCELLED) read->result.cancellation = wake;
    if (read->result.cancellation.kind != XRT_TASK_CANCELLED && xrt_sched_cancel_due(xrt_execution_tasks()))
        (void)xrt_native_task_take_cancel(source, &read->result.cancellation);

    XrtConnectSocket *owner = (XrtConnectSocket *)read->connection;
    xr_lock_acquire(&owner->transport_lock);
    XrtNetReadiness *waiting = read->waiting;
    read->waiting = NULL;
    xr_lock_release(&owner->transport_lock);
    XrtNetReadyStatus observed = XRT_NET_READY;
    if (waiting) {
        if (read->result.cancellation.kind == XRT_TASK_CANCELLED) xrt_net_ready_cancel(waiting);
        if (!xrt_net_ready_take(&waiting, &observed)) {
            tcp_read_set_wait(owner, read, waiting);
            return XRT_TASK_YIELD;
        }
    }
    read->status = connect_ready_status(observed);
    if (tcp_read_attempt(owner, read, bytes, capacity, observed)) return NULL;

    const XrtNetReadyOwner lifetime = {read->billing, read->socket, net_descriptor_retain, net_descriptor_drop};
    read->status = xrt_net_ready_arm(read->poller, lifetime, read->socket->descriptor, false, read->deadline, &waiting);
    if (read->status != XRT_MANAGED_OK) {
        read->complete = true;
        return NULL;
    }
    tcp_read_set_wait(owner, read, waiting);
    return XRT_TASK_PARKED;
}

XR_FUNC void xrt_tcp_read_drop(XrtTcpRead **owned) {
    if (!owned || !*owned) return;
    XrtTcpRead *read = *owned;
    *owned = NULL;
    XrtConnectSocket *owner = (XrtConnectSocket *)read->connection;
    if (read->socket) {
        xr_lock_acquire(&owner->transport_lock);
        XR_CHECK(owner->reader == read, "retire the transport's one registered read");
        XrtNetReadiness *waiting = read->waiting;
        read->waiting = NULL;
        owner->reader = NULL;
        if (waiting) {
            connect_record(owner, XR_NETERR_CLOSED, 0);
            owner->transport = CONNECT_CLOSED;
        }
        xr_lock_release(&owner->transport_lock);
        if (waiting) connect_socket_close(owner);
        xrt_net_ready_abandon(&waiting);
    }
    xrt_managed_drop(read->connection);
    tcp_read_release(read);
}

XR_FUNC XrtManagedStatus xrt_tcp_read_finish(XrtTcpRead **owned, XrtTcpReadResult *out) {
    XRT_PROVEN(owned && *owned && out && (*owned)->complete, "a TCP read is finished once after it completed");
    XrtTcpRead *read = *owned;
    XrtManagedStatus status = read->status;
    if (status == XRT_MANAGED_OK) *out = read->result;
    xrt_tcp_read_drop(owned);
    return status;
}
