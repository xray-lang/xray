/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

struct XrtDatagram {
    XrtBillingOwner *billing; /* Task budget for request metadata and readiness. */
    XrtConnectSocket *owner;
    XrtNetPoller *poller;
    XrtDatagramWatch watch;
    XrOsUdpDestination destination;
    XrtNetDescriptor *socket;
    uint64_t deadline;
    size_t length;
    XrtManagedStatus status;
    XrtDatagramResult result;
    bool receive, complete;
    bool attempted; /* The deadline applies to the next attempt. */
};

static XrtManagedStatus datagram_begin(XrtDatagram **empty, XrtNetPoller *poller,
    XrtManagedHeader *header, const XrtValuePlan *plan, const XrOsUdpDestination *destination,
    size_t length, uint64_t deadline, bool receive) {
    XRT_PROVEN(empty && !*empty && connect_storage(plan) && xrt_class_backing_matches(header, plan),
        "a datagram starts with an empty output and a verified socket");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(xrt_value_root_active(), &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_connect_io_billing(header, plan, billing) ||
        !xrt_net_poller_matches(poller, xrt_execution_tasks(), billing)) return XRT_MANAGED_ARGUMENT;
    void *memory = NULL;
    status = xrt_managed_metadata_allocate(billing, sizeof(XrtDatagram), &memory);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtDatagram));
        return XRT_MANAGED_REFCOUNT;
    }
    if (!xrt_managed_retain(header)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtDatagram));
        xrt_billing_owner_drop(billing);
        return XRT_MANAGED_REFCOUNT;
    }

    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    XrtDatagram *io = memory;
    *io = (XrtDatagram){.owner=owner,.poller=poller,.billing=billing,
        .receive=receive,.deadline=deadline ? deadline : UINT64_MAX,.length=length,.result={.count=-1}};
    xr_lock_acquire(&owner->transport_lock);
    if (owner->transport == CONNECT_DATAGRAM && (receive ? length && !owner->datagram_reader : destination != NULL)) {
        XR_CHECK(owner->descriptor != XR_INVALID_SOCKET, "a live datagram owns a descriptor");
        if (!net_descriptor_retain(owner->shared_descriptor)) {
            xr_lock_release(&owner->transport_lock);
            xrt_datagram_drop(&io);
            return XRT_MANAGED_REFCOUNT;
        }
        io->socket = owner->shared_descriptor;
        if (receive) {
            owner->datagram_reader = &io->watch;
        } else {
            io->destination = *destination;
        }
        /* The call's own timeout allows one attempt. A deadline set on the
         * socket does not: once it has passed, nothing is transferred. */
        const uint64_t bound = receive ? owner->deadlines.read_ms : owner->deadlines.write_ms;
        if (bound && bound < io->deadline) {
            io->deadline = bound;
            io->attempted = true;
        }
        io->watch.next = owner->datagrams;
        owner->datagrams = &io->watch;
    } else {
        connect_record(owner, owner->transport == CONNECT_CLOSED ? XR_NETERR_CLOSED : XR_NETERR_INVALID, 0);
        io->complete = true;
    }
    xr_lock_release(&owner->transport_lock);
    *empty = io;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_udp_send_begin(XrtDatagram **empty, XrtNetPoller *poller,
    XrtManagedHeader *header, const XrtValuePlan *plan, const XrOsUdpDestination *destination,
    size_t length, uint64_t deadline) {
    return datagram_begin(empty, poller, header, plan, destination, length, deadline, false);
}

XR_FUNC XrtManagedStatus xrt_udp_receive_begin(XrtDatagram **empty, XrtNetPoller *poller,
    XrtManagedHeader *header, const XrtValuePlan *plan, size_t capacity, uint64_t deadline) {
    return datagram_begin(empty, poller, header, plan, NULL, capacity, deadline, true);
}

static void datagram_watch(XrtDatagram *io, XrtNetReadiness *waiting) {
    XrtConnectSocket *owner = io->owner;
    xr_lock_acquire(&owner->transport_lock);
    XR_CHECK(!io->watch.waiting, "publish one datagram readiness registration");
    io->watch.waiting = waiting;
    if (owner->transport == CONNECT_CLOSED) xrt_net_ready_cancel(waiting);
    xr_lock_release(&owner->transport_lock);
}

static XrtNetReadiness *datagram_unwatch(XrtDatagram *io) {
    XrtConnectSocket *owner = io->owner;
    xr_lock_acquire(&owner->transport_lock);
    XrtNetReadiness *waiting = io->watch.waiting;
    io->watch.waiting = NULL;
    xr_lock_release(&owner->transport_lock);
    return waiting;
}

typedef enum DatagramStep { DATAGRAM_DONE, DATAGRAM_INTERRUPTED, DATAGRAM_WOULD_BLOCK } DatagramStep;

static DatagramStep datagram_attempt(XrtDatagram *io, const uint8_t *payload, uint8_t *buffer,
    XrtNetReadyStatus observed) {
    XrtConnectSocket *owner = io->owner;
    XrNetErrorKind code = XR_NETERR_IO;
    int error = 0;
    xr_lock_acquire(&owner->transport_lock);
    if (io->result.cancellation.kind == XRT_TASK_CANCELLED) code = XR_NETERR_CANCELLED;
    else if (owner->transport == CONNECT_CLOSED || observed == XRT_NET_READY_CANCELLED) code = XR_NETERR_CLOSED;
    else if (observed == XRT_NET_READY_TIMEOUT ||
        (observed == XRT_NET_READY && io->attempted && xr_time_monotonic_ms() >= io->deadline)) {
        code = XR_NETERR_TIMEOUT;
        error = XR_ETIMEDOUT;
    } else if (observed == XRT_NET_READY) {
        io->attempted = true;
        const ssize_t count = io->receive ?
            xr_os_udp_receive(io->socket->descriptor, buffer, io->length, &io->result.peer, &error) :
            xr_os_udp_send(io->socket->descriptor, &io->destination, payload, io->length, &error);
        if (count >= 0 && (io->receive || (size_t)count == io->length)) {
            io->result.count = (int64_t)count;
            if (io->receive) owner->last_peer = io->result.peer;
            code = XR_NETERR_NONE;
        } else if (count < 0 && (xr_socket_err_is_again(error) || error == XR_EINTR)) {
            if (xr_time_monotonic_ms() < io->deadline) {
                xr_lock_release(&owner->transport_lock);
                return error == XR_EINTR ? DATAGRAM_INTERRUPTED : DATAGRAM_WOULD_BLOCK;
            }
            code = XR_NETERR_TIMEOUT;
            error = XR_ETIMEDOUT;
        } else if (count < 0) code = socket_write_code(error);
    }
    if (io->status == XRT_MANAGED_OK && owner->transport != CONNECT_CLOSED) connect_record(owner, code, error);
    xr_lock_release(&owner->transport_lock);
    io->complete = true;
    return DATAGRAM_DONE;
}

static XrtTaskHandle datagram_step(XrtDatagram *io, const uint8_t *payload, uint8_t *buffer, size_t length,
    XrtTaskResult wake, uint32_t source) {
    XR_CHECK(io && io->length == length, "resume a datagram with its original extent");
    XrtBillingOwner *billing = io->billing;
    XR_CHECK(xrt_net_poller_matches(io->poller, xrt_execution_tasks(), billing), "resume a datagram in its execution");
    if (io->complete) return NULL;
    XR_CHECK(io->receive ? buffer != NULL : payload || !length, "a live datagram has its transfer buffer");
    if (wake.kind == XRT_TASK_CANCELLED) io->result.cancellation = wake;
    if (io->result.cancellation.kind != XRT_TASK_CANCELLED && xrt_sched_cancel_due(xrt_execution_tasks()))
        (void)xrt_native_task_take_cancel(source, &io->result.cancellation);

    XrtNetReadiness *waiting = datagram_unwatch(io);
    XrtNetReadyStatus observed = XRT_NET_READY;
    if (waiting) {
        if (io->result.cancellation.kind == XRT_TASK_CANCELLED) xrt_net_ready_cancel(waiting);
        if (!xrt_net_ready_take(&waiting, &observed)) {
            datagram_watch(io, waiting);
            return XRT_TASK_YIELD;
        }
    }
    io->status = connect_ready_status(observed);
    DatagramStep step = datagram_attempt(io, payload, buffer, observed);
    if (step != DATAGRAM_WOULD_BLOCK) return step == DATAGRAM_INTERRUPTED ? XRT_TASK_YIELD : NULL;
    const XrtNetReadyOwner lifetime = {billing, io->socket, net_descriptor_retain, net_descriptor_drop};
    io->status = xrt_net_ready_arm(io->poller, lifetime, io->socket->descriptor, !io->receive, io->deadline, &waiting);
    if (io->status != XRT_MANAGED_OK) {
        io->complete = true;
        return NULL;
    }
    datagram_watch(io, waiting);
    return XRT_TASK_PARKED;
}

XR_FUNC XrtTaskHandle xrt_udp_send_step(XrtDatagram *io, const uint8_t *bytes, size_t length,
    XrtTaskResult wake, uint32_t source) {
    XR_CHECK(io && !io->receive, "resume the sending side of a datagram");
    return datagram_step(io, bytes, NULL, length, wake, source);
}

XR_FUNC XrtTaskHandle xrt_udp_receive_step(XrtDatagram *io, uint8_t *buffer, size_t capacity,
    XrtTaskResult wake, uint32_t source) {
    XR_CHECK(io && io->receive, "resume the receiving side of a datagram");
    return datagram_step(io, NULL, buffer, capacity, wake, source);
}

XR_FUNC void xrt_datagram_drop(XrtDatagram **owned) {
    if (!owned || !*owned) return;
    XrtDatagram *io = *owned;
    *owned = NULL;
    XrtNetReadiness *waiting = datagram_unwatch(io);
    xrt_net_ready_abandon(&waiting);
    XrtConnectSocket *owner = io->owner;
    if (io->socket) {
        xr_lock_acquire(&owner->transport_lock);
        XrtDatagramWatch **link = &owner->datagrams;
        while (*link && *link != &io->watch) link = &(*link)->next;
        XR_CHECK(*link == &io->watch, "remove the task's datagram watch");
        *link = io->watch.next;
        if (io->receive) owner->datagram_reader = NULL;
        xr_lock_release(&owner->transport_lock);
        net_descriptor_drop(io->socket);
    }
    XrtBillingOwner *billing = io->billing;
    xrt_managed_metadata_free(billing, io, sizeof(*io));
    xrt_billing_owner_drop(billing);
    xrt_managed_drop(&owner->header);
}

XR_FUNC XrtManagedStatus xrt_datagram_finish(XrtDatagram **owned, XrtDatagramResult *result) {
    XRT_PROVEN(owned && *owned && result && (*owned)->complete, "a datagram is finished once after it completed");
    XrtManagedStatus status = (*owned)->status;
    if (status == XRT_MANAGED_OK) *result = (*owned)->result;
    xrt_datagram_drop(owned);
    return status;
}
