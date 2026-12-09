/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

struct XrtUdpSend {
    XrtConnectSocket *owner;
    XrtNetPoller *poller;
    XrtDatagramWatch watch;
    XrOsUdpDestination destination;
    XrtDatagramSocket *socket;
    uint64_t deadline;
    size_t length;
    XrtManagedStatus status;
    XrtUdpSendResult result;
    bool complete, attempted;
};

XR_FUNC XrtManagedStatus xrt_udp_send_begin(XrtUdpSend **empty, XrtNetPoller *poller,
    XrtManagedHeader *header, const XrtValuePlan *plan, const XrOsUdpDestination *destination,
    size_t length, uint64_t deadline) {
    if (!empty || *empty || !connect_storage(plan) || !xrt_class_backing_matches(header, plan))
        return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = header->ops->billing;
    if (!xrt_net_poller_matches(poller, xrt_execution_tasks(), billing)) return XRT_MANAGED_ARGUMENT;
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, sizeof(XrtUdpSend), &memory);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_managed_retain(header)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtUdpSend));
        return XRT_MANAGED_REFCOUNT;
    }

    XrtConnectSocket *owner = (XrtConnectSocket *)header;
    XrtUdpSend *send = memory;
    *send = (XrtUdpSend){.owner=owner,.poller=poller,
        .deadline=deadline ? deadline : UINT64_MAX,.length=length,.result={.count=-1}};
    xr_lock_acquire(&owner->transport_lock);
    if (owner->transport == CONNECT_DATAGRAM && destination) {
        XR_CHECK(owner->descriptor != XR_INVALID_SOCKET, "a live datagram owns a descriptor");
        if (!datagram_socket_retain(owner->datagram_socket)) {
            xr_lock_release(&owner->transport_lock);
            xrt_managed_metadata_free(billing, send, sizeof(*send));
            xrt_managed_drop(header);
            return XRT_MANAGED_REFCOUNT;
        }
        send->socket = owner->datagram_socket;
        send->destination = *destination;
        send->watch.next = owner->datagrams;
        owner->datagrams = &send->watch;
    } else {
        connect_record(owner, owner->transport == CONNECT_CLOSED ? XR_NETERR_CLOSED : XR_NETERR_INVALID, 0);
        send->complete = true;
    }
    xr_lock_release(&owner->transport_lock);
    *empty = send;
    return XRT_MANAGED_OK;
}

static void udp_send_watch(XrtUdpSend *send, XrtNetReadiness *waiting) {
    XrtConnectSocket *owner = send->owner;
    xr_lock_acquire(&owner->transport_lock);
    XR_CHECK(!send->watch.waiting, "publish one datagram readiness registration");
    send->watch.waiting = waiting;
    if (owner->transport == CONNECT_CLOSED) xrt_net_ready_cancel(waiting);
    xr_lock_release(&owner->transport_lock);
}

static XrtNetReadiness *udp_send_unwatch(XrtUdpSend *send) {
    XrtConnectSocket *owner = send->owner;
    xr_lock_acquire(&owner->transport_lock);
    XrtNetReadiness *waiting = send->watch.waiting;
    send->watch.waiting = NULL;
    xr_lock_release(&owner->transport_lock);
    return waiting;
}

typedef enum UdpSendStep { UDP_SEND_DONE, UDP_SEND_INTERRUPTED, UDP_SEND_WOULD_BLOCK } UdpSendStep;

static UdpSendStep udp_send_attempt(XrtUdpSend *send, const uint8_t *bytes, XrtNetReadyStatus observed) {
    XrtConnectSocket *owner = send->owner;
    XrNetErrorKind code = XR_NETERR_IO;
    int error = 0;
    xr_lock_acquire(&owner->transport_lock);
    if (send->result.cancellation.kind == XRT_TASK_CANCELLED) code = XR_NETERR_CANCELLED;
    else if (owner->transport == CONNECT_CLOSED || observed == XRT_NET_READY_CANCELLED) code = XR_NETERR_CLOSED;
    else if (observed == XRT_NET_READY_TIMEOUT ||
        (observed == XRT_NET_READY && send->attempted && xr_time_monotonic_ms() >= send->deadline)) {
        code = XR_NETERR_TIMEOUT;
        error = XR_ETIMEDOUT;
    }
    else if (observed == XRT_NET_READY) {
        send->attempted = true;
        const ssize_t sent = xr_os_udp_send(send->socket->descriptor, &send->destination, bytes, send->length, &error);
        if (sent >= 0 && (size_t)sent == send->length) {
            send->result.count = (int64_t)sent;
            code = XR_NETERR_NONE;
        } else if (sent < 0 && (xr_socket_err_is_again(error) || error == XR_EINTR)) {
            if (xr_time_monotonic_ms() < send->deadline) {
                xr_lock_release(&owner->transport_lock);
                return error == XR_EINTR ? UDP_SEND_INTERRUPTED : UDP_SEND_WOULD_BLOCK;
            }
            code = XR_NETERR_TIMEOUT;
            error = XR_ETIMEDOUT;
        } else if (sent < 0) code = socket_write_code(error);
    }
    if (send->status == XRT_MANAGED_OK && owner->transport != CONNECT_CLOSED) connect_record(owner, code, error);
    xr_lock_release(&owner->transport_lock);
    send->complete = true;
    return UDP_SEND_DONE;
}

XR_FUNC XrtTaskHandle xrt_udp_send_step(XrtUdpSend *send, const uint8_t *bytes, size_t length,
    XrtTaskResult wake, uint32_t source) {
    XR_CHECK(send && send->length == length && (bytes || !length), "resume a datagram send with its original extent");
    XrtBillingOwner *billing = send->owner->header.ops->billing;
    XR_CHECK(xrt_net_poller_matches(send->poller, xrt_execution_tasks(), billing), "resume a datagram in its execution");
    if (send->complete) return NULL;
    if (wake.kind == XRT_TASK_CANCELLED) send->result.cancellation = wake;
    if (send->result.cancellation.kind != XRT_TASK_CANCELLED && xrt_sched_cancel_due(xrt_execution_tasks()))
        (void)xrt_native_task_take_cancel(source, &send->result.cancellation);

    XrtNetReadiness *waiting = udp_send_unwatch(send);
    XrtNetReadyStatus observed = XRT_NET_READY;
    if (waiting) {
        if (send->result.cancellation.kind == XRT_TASK_CANCELLED) xrt_net_ready_cancel(waiting);
        if (!xrt_net_ready_take(&waiting, &observed)) {
            udp_send_watch(send, waiting);
            return XRT_TASK_YIELD;
        }
    }
    switch (observed) {
    case XRT_NET_READY_OOM: send->status = XRT_MANAGED_OOM; break;
    case XRT_NET_READY_LIMIT: send->status = XRT_MANAGED_LIMIT; break;
    case XRT_NET_READY_OVERFLOW: send->status = XRT_MANAGED_OVERFLOW; break;
    default: break;
    }
    UdpSendStep step = udp_send_attempt(send, bytes, observed);
    if (step != UDP_SEND_WOULD_BLOCK) return step == UDP_SEND_INTERRUPTED ? XRT_TASK_YIELD : NULL;
    const XrtNetReadyOwner lifetime = {billing, send->socket, datagram_socket_retain, datagram_socket_drop};
    send->status = xrt_net_ready_arm(send->poller, lifetime, send->socket->descriptor, true, send->deadline, &waiting);
    if (send->status != XRT_MANAGED_OK) {
        send->complete = true;
        return NULL;
    }
    udp_send_watch(send, waiting);
    return XRT_TASK_PARKED;
}

XR_FUNC void xrt_udp_send_drop(XrtUdpSend **owned) {
    if (!owned || !*owned) return;
    XrtUdpSend *send = *owned;
    *owned = NULL;
    XrtNetReadiness *waiting = udp_send_unwatch(send);
    xrt_net_ready_abandon(&waiting);
    XrtConnectSocket *owner = send->owner;
    if (send->socket) {
        xr_lock_acquire(&owner->transport_lock);
        XrtDatagramWatch **link = &owner->datagrams;
        while (*link && *link != &send->watch) link = &(*link)->next;
        XR_CHECK(*link == &send->watch, "remove the sending task's datagram watch");
        *link = send->watch.next;
        xr_lock_release(&owner->transport_lock);
        datagram_socket_drop(send->socket);
    }
    xrt_managed_metadata_free(owner->header.ops->billing, send, sizeof(*send));
    xrt_managed_drop(&owner->header);
}

XR_FUNC XrtManagedStatus xrt_udp_send_finish(XrtUdpSend **owned, XrtUdpSendResult *result) {
    if (!owned || !*owned || !result || !(*owned)->complete) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = (*owned)->status;
    if (status == XRT_MANAGED_OK) *result = (*owned)->result;
    xrt_udp_send_drop(owned);
    return status;
}
