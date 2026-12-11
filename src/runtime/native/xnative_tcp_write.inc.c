/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

static bool tcp_write_poll_retain(void *context) {
    XrtTcpWrite *write = context;
    unsigned sole = 1;
    return atomic_compare_exchange_strong_explicit(&write->references, &sole, 2u,
        memory_order_relaxed, memory_order_relaxed);
}

static void tcp_write_release(void *context) {
    XrtTcpWrite *write = context;
    if (atomic_fetch_sub_explicit(&write->references, 1u, memory_order_acq_rel) != 1u) return;
    XrtBillingOwner *billing = write->billing;
    if (write->descriptor != XR_INVALID_SOCKET) {
        xr_os_connect_close(&write->descriptor);
        xrt_billing_finalizer_unregister(write->descriptor_billing);
    }
    xrt_billing_owner_drop(write->descriptor_billing);
    xrt_managed_metadata_free(billing, write, sizeof(*write));
    xrt_billing_owner_drop(billing);
}

XR_FUNC XrtManagedStatus xrt_tcp_write_begin_billed(XrtTcpWrite **empty, XrtNetPoller *poller,
    XrtManagedHeader *header, const XrtValuePlan *plan, size_t length, uint64_t deadline, XrtBillingOwner *billing) {
    if (!empty || *empty || !connect_storage(plan) || !xrt_class_backing_matches(header, plan))
        return XRT_MANAGED_ARGUMENT;
    if (!xrt_connect_io_billing(header, plan, billing)) return XRT_MANAGED_ARGUMENT;
    if (!xrt_net_poller_matches(poller, xrt_execution_tasks(), billing)) return XRT_MANAGED_ARGUMENT;
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, sizeof(XrtTcpWrite), &memory);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtTcpWrite));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtTcpWrite *write = memory;
    *write = (XrtTcpWrite){.billing = billing, .poller = poller, .connection = header,
        .descriptor = XR_INVALID_SOCKET, .deadline = deadline ? deadline : UINT64_MAX, .length = length};
    atomic_init(&write->references, 1u);
    if (!xrt_billing_owner_retain(header->ops->billing)) {
        tcp_write_release(write);
        return XRT_MANAGED_REFCOUNT;
    }
    write->descriptor_billing = header->ops->billing;
    if (!xrt_managed_retain(header)) {
        tcp_write_release(write);
        return XRT_MANAGED_REFCOUNT;
    }

    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    xr_lock_acquire(&owner->transport_lock);
    status = XRT_MANAGED_CLOSED;
    if (owner->transport == CONNECT_TCP) {
        XR_CHECK(!owner->writer && owner->descriptor != XR_INVALID_SOCKET, "a TCP connection owns one socket");
        status = XRT_MANAGED_OK;
        if (!length) {
            connect_record(owner, XR_NETERR_NONE, 0);
            write->complete = true;
        } else if (xr_socket_prepare_stream_write(owner->descriptor) == 0) {
            if (owner->deadlines.write_ms && owner->deadlines.write_ms < write->deadline)
                write->deadline = owner->deadlines.write_ms;
            write->descriptor = owner->descriptor;
            owner->descriptor = XR_INVALID_SOCKET;
            owner->writer = write;
            owner->transport = CONNECT_WRITING;
        } else status = XRT_MANAGED_ARGUMENT;
    } else if (owner->transport == CONNECT_CLOSED) {
        write->result.code = XR_NETERR_CLOSED;
        write->complete = true;
        connect_record(owner, XR_NETERR_CLOSED, 0);
        status = XRT_MANAGED_OK;
    }
    xr_lock_release(&owner->transport_lock);

    if (status == XRT_MANAGED_OK) *empty = write;
    else {
        xrt_managed_drop(header);
        tcp_write_release(write);
    }
    return status;
}

XR_FUNC XrtManagedStatus xrt_tcp_write_begin(XrtTcpWrite **empty, XrtNetPoller *poller,
    XrtManagedHeader *header, const XrtValuePlan *plan, size_t length, uint64_t deadline) {
    return xrt_tcp_write_begin_billed(empty, poller, header, plan, length, deadline,
        header ? header->ops->billing : NULL);
}

static void tcp_write_watch(XrtConnectSocket *owner, XrtTcpWrite *write, XrtNetReadiness *waiting) {
    xr_lock_acquire(&owner->transport_lock);
    XR_CHECK(owner->writer == write && !write->waiting, "publish the current writer's readiness");
    write->waiting = waiting;
    if (owner->transport == CONNECT_CLOSED) xrt_net_ready_cancel(waiting);
    xr_lock_release(&owner->transport_lock);
}

static XrNetErrorKind socket_write_code(int error) {
    if (error == XR_ETIMEDOUT) return XR_NETERR_TIMEOUT;
    if (error == XR_ECONNRESET || error == XR_EPIPE) return XR_NETERR_RESET;
    if (error == XR_ECONNREFUSED) return XR_NETERR_REFUSED;
    if (error == XR_EBADF || error == XR_ENOTCONN) return XR_NETERR_CLOSED;
    return XR_NETERR_IO;
}

typedef enum TcpWriteStep { TCP_WRITE_DONE, TCP_WRITE_PROGRESS, TCP_WRITE_WOULD_BLOCK } TcpWriteStep;

static TcpWriteStep tcp_write_attempt(XrtConnectSocket *owner, XrtTcpWrite *write,
    const uint8_t *bytes, XrtNetReadyStatus observed) {
    XrNetErrorKind code = XR_NETERR_NONE;
    int error = 0;
    xr_lock_acquire(&owner->transport_lock);
    XR_CHECK(owner->writer == write && write->result.written < write->length,
        "only the reserved TCP writer sends the unsent suffix");
    if (write->result.cancellation.kind == XRT_TASK_CANCELLED) code = XR_NETERR_CANCELLED;
    else if (owner->transport == CONNECT_CLOSED || observed == XRT_NET_READY_CANCELLED) code = XR_NETERR_CLOSED;
    else if (observed == XRT_NET_READY_TIMEOUT || xr_time_monotonic_ms() >= write->deadline) code = XR_NETERR_TIMEOUT;
    else if (observed != XRT_NET_READY) code = XR_NETERR_IO;
    else {
        /* Bound one nonblocking syscall to give other tasks a cancellation or
         * close point even while the peer continually drains the stream. */
        const size_t turn_bytes = 256 * 1024;
        size_t remaining = write->length - write->result.written;
        size_t request = remaining < turn_bytes ? remaining : turn_bytes;
        ssize_t sent = xr_socket_send_stream(write->descriptor, bytes + write->result.written, request);
        if (sent > 0) {
            write->result.written += (size_t)sent;
            if (write->result.written < write->length) {
                xr_lock_release(&owner->transport_lock);
                return TCP_WRITE_PROGRESS;
            }
        } else if (sent == 0) code = XR_NETERR_IO;
        else {
            error = xr_get_socket_error();
            if (xr_socket_err_is_again(error) || error == XR_EINTR) {
                xr_lock_release(&owner->transport_lock);
                return error == XR_EINTR ? TCP_WRITE_PROGRESS : TCP_WRITE_WOULD_BLOCK;
            }
            code = socket_write_code(error);
        }
    }
    if (write->status == XRT_MANAGED_OK && owner->transport != CONNECT_CLOSED) connect_record(owner, code, error);
    xr_lock_release(&owner->transport_lock);
    write->result.code = code;
    write->result.error = code == XR_NETERR_TIMEOUT ? XR_ETIMEDOUT : error;
    write->complete = true;
    return TCP_WRITE_DONE;
}

XR_FUNC XrtTaskHandle xrt_tcp_write_step(XrtTcpWrite *write, const uint8_t *bytes, size_t length,
    XrtTaskResult wake, uint32_t source) {
    XR_CHECK(write && write->connection && length == write->length && (bytes || !length) &&
        xrt_net_poller_matches(write->poller, xrt_execution_tasks(), write->billing),
        "resume a TCP writer with its original input extent in the owning execution");
    if (write->complete) return NULL;
    if (wake.kind == XRT_TASK_CANCELLED) write->result.cancellation = wake;
    if (write->result.cancellation.kind != XRT_TASK_CANCELLED && xrt_sched_cancel_due(xrt_execution_tasks()))
        (void)xrt_native_task_take_cancel(source, &write->result.cancellation);

    XrtConnectSocket *owner = (XrtConnectSocket *)write->connection;
    xr_lock_acquire(&owner->transport_lock);
    XrtNetReadiness *waiting = write->waiting;
    write->waiting = NULL;
    xr_lock_release(&owner->transport_lock);
    XrtNetReadyStatus observed = XRT_NET_READY;
    if (waiting) {
        if (write->result.cancellation.kind == XRT_TASK_CANCELLED) xrt_net_ready_cancel(waiting);
        if (!xrt_net_ready_take(&waiting, &observed)) {
            tcp_write_watch(owner, write, waiting);
            return XRT_TASK_YIELD;
        }
    }
    switch (observed) {
    case XRT_NET_READY_OOM: write->status = XRT_MANAGED_OOM; break;
    case XRT_NET_READY_LIMIT: write->status = XRT_MANAGED_LIMIT; break;
    case XRT_NET_READY_OVERFLOW: write->status = XRT_MANAGED_OVERFLOW; break;
    default: break;
    }
    TcpWriteStep step = tcp_write_attempt(owner, write, bytes, observed);
    if (step != TCP_WRITE_WOULD_BLOCK) return step == TCP_WRITE_PROGRESS ? XRT_TASK_YIELD : NULL;
    const XrtNetReadyOwner lifetime = {write->billing, write, tcp_write_poll_retain, tcp_write_release};
    write->status = xrt_net_ready_arm(write->poller, lifetime, write->descriptor, true, write->deadline, &waiting);
    if (write->status != XRT_MANAGED_OK) {
        write->complete = true;
        return NULL;
    }
    tcp_write_watch(owner, write, waiting);
    return XRT_TASK_PARKED;
}

XR_FUNC void xrt_tcp_write_drop(XrtTcpWrite **owned) {
    if (!owned || !*owned) return;
    XrtTcpWrite *write = *owned;
    *owned = NULL;
    XrtConnectSocket *owner = (XrtConnectSocket *)write->connection;
    if (write->descriptor != XR_INVALID_SOCKET) {
        xr_lock_acquire(&owner->transport_lock);
        XR_CHECK(owner->writer == write, "retire only the current TCP writer");
        XrtNetReadiness *waiting = write->waiting;
        write->waiting = NULL;
        owner->writer = NULL;
        if (waiting) {
            connect_record(owner, XR_NETERR_CLOSED, 0);
            owner->transport = CONNECT_CLOSED;
        } else if (owner->transport == CONNECT_WRITING) {
            owner->descriptor = write->descriptor;
            write->descriptor = XR_INVALID_SOCKET;
            owner->transport = CONNECT_TCP;
        }
        xr_lock_release(&owner->transport_lock);
        xrt_net_ready_abandon(&waiting);
    }
    xrt_managed_drop(write->connection);
    tcp_write_release(write);
}

XR_FUNC XrtManagedStatus xrt_tcp_write_finish(XrtTcpWrite **owned, XrtTcpWriteResult *output) {
    if (!owned || !*owned || !output || !(*owned)->complete) return XRT_MANAGED_ARGUMENT;
    XrtTcpWrite *write = *owned;
    XrtManagedStatus status = write->status;
    if (status == XRT_MANAGED_OK) *output = write->result;
    xrt_tcp_write_drop(owned);
    return status;
}
