/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

/* Each active entry owns the OS operation until its packet, including when
 * guest timeout or revocation has already closed the socket. */
static void connect_start(XrtConnectService *service, XrtConnectRequest **active, XrtConnectRequest *request) {
    xr_socket_t descriptor = XR_INVALID_SOCKET;
    XrOsConnectStatus status = XR_OS_CONNECT_IO;
    if (connect_live(service, request))
        status = xr_time_monotonic_ms() >= request->deadline ? XR_OS_CONNECT_TIMEOUT :
            xr_os_connect_open(service->port, request->literal, request->port, &request->operation, &descriptor);
    if (status != XR_OS_CONNECT_PENDING) {
        connect_complete(service, request, XRT_MANAGED_OK, status, descriptor);
        return;
    }
    request->pending_descriptor = descriptor;
    request->active_next = *active;
    request->active_link = active;
    if (*active) (*active)->active_link = &request->active_next;
    *active = request;
}

static int connect_collect(XrtConnectService *service, XrtConnectRequest *active) {
    int delay = -1;
    for (XrtConnectRequest *request = active; request; request = request->active_next) {
        if (request->pending_descriptor == XR_INVALID_SOCKET) continue;
        bool live = connect_live(service, request);
        uint64_t now = xr_time_monotonic_ms();
        if (!live || now >= request->deadline) {
            xr_os_connect_cancel(&request->pending_descriptor, &request->operation);
            connect_publish(service, request, XRT_MANAGED_OK, live ? XR_OS_CONNECT_TIMEOUT : XR_OS_CONNECT_IO,
                XR_INVALID_SOCKET);
            continue;
        }
        uint64_t remaining = request->deadline - now;
        int next = remaining > INT_MAX ? INT_MAX : (int)remaining;
        if (delay < 0 || next < delay) delay = next;
    }
    return delay;
}

static void connect_finish_packet(XrtConnectService *service, XrOsConnectOperation *operation, DWORD error) {
    XrtConnectRequest *request = (XrtConnectRequest *)((char *)operation - offsetof(XrtConnectRequest, operation));
    XR_CHECK(request->active_link && *request->active_link == request, "a connect packet owns an active request");
    *request->active_link = request->active_next;
    if (request->active_next) request->active_next->active_link = request->active_link;
    xr_socket_t descriptor = request->pending_descriptor;
    XrOsConnectStatus status = XR_OS_CONNECT_IO;
    if (descriptor != XR_INVALID_SOCKET && connect_live(service, request))
        status = xr_time_monotonic_ms() >= request->deadline ? XR_OS_CONNECT_TIMEOUT :
            xr_os_connect_settle(descriptor, error);
    connect_complete(service, request, XRT_MANAGED_OK, status, descriptor);
}

static void *connect_worker(void *context) {
    XrtConnectService *service = context;
    XrtConnectRequest *active = NULL;
    for (;;) {
        bool closing = false;
        XrtConnectRequest *requests = connect_take_requests(service, &closing);
        while (requests) {
            XrtConnectRequest *next = requests->next;
            connect_start(service, &active, requests);
            requests = next;
        }
        int timeout = connect_collect(service, active);
        if (closing && !active) break;
        XrOsConnectOperation *operation = NULL;
        DWORD error = 0;
        XR_CHECK(xr_os_connect_port_read(service->port, timeout, &operation, &error),
            "the connect port remains owned until all packets and the worker retire");
        if (operation) connect_finish_packet(service, operation, error);
    }
    return NULL;
}
