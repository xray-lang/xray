/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

static bool tcp_read_poll_retain(void *context) {
    XrtTcpRead *read = context;
    unsigned exclusive = 1;
    return atomic_compare_exchange_strong_explicit(&read->references, &exclusive, 2u,
        memory_order_relaxed, memory_order_relaxed);
}

static void tcp_read_release(void *context) {
    XrtTcpRead *read = context;
    if (atomic_fetch_sub_explicit(&read->references, 1u, memory_order_acq_rel) != 1u) return;
    XrtBillingOwner *billing = read->billing;
    if (read->descriptor != XR_INVALID_SOCKET) {
        xr_os_connect_close(&read->descriptor);
        xrt_billing_finalizer_unregister(read->descriptor_billing);
    }
    xrt_billing_owner_drop(read->descriptor_billing);
    xrt_managed_metadata_free(billing, read, sizeof(*read));
    xrt_billing_owner_drop(billing);
}

XR_FUNC XrtManagedStatus xrt_tcp_read_begin_billed(XrtTcpRead **empty, XrtNetPoller *poller, XrtManagedHeader *header,
    const XrtValuePlan *plan, uint64_t deadline, XrtBillingOwner *billing) {
    if (!empty || *empty || !connect_storage(plan) || !xrt_class_backing_matches(header, plan))
        return XRT_MANAGED_ARGUMENT;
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
        .deadline=deadline ? deadline : UINT64_MAX,.descriptor=XR_INVALID_SOCKET};
    atomic_init(&read->references, 1u);
    if (!xrt_billing_owner_retain(header->ops->billing)) {
        tcp_read_release(read);
        return XRT_MANAGED_REFCOUNT;
    }
    read->descriptor_billing = header->ops->billing;
    if (!xrt_managed_retain(header)) {
        tcp_read_release(read);
        return XRT_MANAGED_REFCOUNT;
    }
    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    status = XRT_MANAGED_CLOSED;
    if (owner->transport == CONNECT_TCP) {
        XR_CHECK(!owner->reader && owner->descriptor != XR_INVALID_SOCKET, "a usable TCP connection owns one socket");
        /* Connect and accept hand over native-width sockets. Set nonblocking
         * explicitly before a worker can invoke recv on either provenance. */
        status = XRT_MANAGED_ARGUMENT;
        if (xr_socket_set_nonblocking(owner->descriptor) == 0) {
            if (owner->deadlines.read_ms && owner->deadlines.read_ms < read->deadline)
                read->deadline = owner->deadlines.read_ms;
            read->connection = header;
            read->descriptor = owner->descriptor;
            owner->descriptor = XR_INVALID_SOCKET;
            owner->reader = read;
            owner->transport = CONNECT_READING;
            status = XRT_MANAGED_OK;
        }
    } else if (owner->transport == CONNECT_CLOSED) {
        read->connection = header;
        read->result.outcome = XRT_TCP_READ_CLOSED;
        read->complete = true;
        connect_record(owner, XR_NETERR_CLOSED, 0);
        status = XRT_MANAGED_OK;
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
    if (owner->transport == CONNECT_CLOSED) xrt_net_ready_cancel(waiting);
    xr_lock_release(&owner->transport_lock);
}

static XrNetErrorKind tcp_read_last_code(XrtTcpReadOutcome outcome) {
    switch (outcome) {
    case XRT_TCP_READ_BYTES: case XRT_TCP_READ_EOF: return XR_NETERR_NONE;
    case XRT_TCP_READ_TIMEOUT: return XR_NETERR_TIMEOUT;
    case XRT_TCP_READ_CLOSED: return XR_NETERR_CLOSED;
    case XRT_TCP_READ_CANCELLED: return XR_NETERR_CANCELLED;
    case XRT_TCP_READ_RESET: return XR_NETERR_RESET;
    default: return XR_NETERR_IO;
    }
}

/* The logical close and the single nonblocking syscall are ordered by the
 * same lock. Ownership never passes back until the readiness record retires. */
static bool tcp_read_attempt(XrtConnectSocket *owner, XrtTcpRead *read, uint8_t *bytes, size_t capacity,
    XrtNetReadyStatus observed) {
    XrtTcpReadOutcome outcome;
    int error = 0;
    xr_lock_acquire(&owner->transport_lock);
    XR_CHECK(owner->reader == read, "only the reserved reader may touch the TCP descriptor");
    if (read->result.cancellation.kind == XRT_TASK_CANCELLED) outcome = XRT_TCP_READ_CANCELLED;
    else if (owner->transport == CONNECT_CLOSED || observed == XRT_NET_READY_CANCELLED) outcome = XRT_TCP_READ_CLOSED;
    else if (observed == XRT_NET_READY_TIMEOUT || xr_time_monotonic_ms() >= read->deadline) outcome = XRT_TCP_READ_TIMEOUT;
    else if (observed != XRT_NET_READY) outcome = XRT_TCP_READ_IO;
    else {
        const size_t extent = capacity > (size_t)INT_MAX ? (size_t)INT_MAX : capacity;
        const ssize_t received = xr_socket_recv(read->descriptor, bytes, extent);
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
    switch (observed) {
    case XRT_NET_READY_OOM: read->status = XRT_MANAGED_OOM; break;
    case XRT_NET_READY_LIMIT: read->status = XRT_MANAGED_LIMIT; break;
    case XRT_NET_READY_OVERFLOW: read->status = XRT_MANAGED_OVERFLOW; break;
    default: break;
    }
    if (tcp_read_attempt(owner, read, bytes, capacity, observed)) return NULL;

    const XrtNetReadyOwner lifetime = {read->billing, read, tcp_read_poll_retain, tcp_read_release};
    read->status = xrt_net_ready_arm(read->poller, lifetime, read->descriptor, false, read->deadline, &waiting);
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
    if (read->descriptor != XR_INVALID_SOCKET) {
        xr_lock_acquire(&owner->transport_lock);
        XR_CHECK(owner->reader == read, "retire the transport's one registered read");
        XrtNetReadiness *waiting = read->waiting;
        read->waiting = NULL;
        owner->reader = NULL;
        if (waiting) {
            connect_record(owner, XR_NETERR_CLOSED, 0);
            owner->transport = CONNECT_CLOSED;
        } else if (owner->transport == CONNECT_READING) {
            owner->descriptor = read->descriptor;
            read->descriptor = XR_INVALID_SOCKET;
            owner->transport = CONNECT_TCP;
        }
        xr_lock_release(&owner->transport_lock);
        xrt_net_ready_abandon(&waiting);
    }
    xrt_managed_drop(read->connection);
    tcp_read_release(read);
}

XR_FUNC XrtManagedStatus xrt_tcp_read_finish(XrtTcpRead **owned, XrtTcpReadResult *out) {
    if (!owned || !*owned || !out || !(*owned)->complete) return XRT_MANAGED_ARGUMENT;
    XrtTcpRead *read = *owned;
    XrtManagedStatus status = read->status;
    if (status == XRT_MANAGED_OK) *out = read->result;
    xrt_tcp_read_drop(owned);
    return status;
}
