/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef enum WriteCase { WRITE_DRAIN, WRITE_EXPIRE, WRITE_CLOSE, WRITE_CANCEL, WRITE_RESET, WRITE_SHUT, WRITE_SHUT_BOTH } WriteCase;

typedef struct TcpWriteProbe {
    WriteCase mode;
    uint8_t workers;
    uint16_t port;
    xr_socket_t listener, peer, descriptor;
    XrtManagedHeader *connection;
    const XrtValuePlan *plan;
    XrtTcpWrite *operation;
    XrtTaskHandle task;
    XrtTcpWriteResult result;
    uint8_t *bytes;
    size_t length, received;
    atomic_bool parked;
    TcpReadProbe *read_side;
} TcpWriteProbe;

static void drop_tcp_write(void *context) {
    TcpWriteProbe *probe = context;
    xrt_tcp_write_drop(&probe->operation);
}

static XrtTaskStep resume_tcp_write(void *context, XrtTaskResult wake) {
    TcpWriteProbe *probe = context;
    XrtTaskHandle wait = xrt_tcp_write_step(probe->operation, probe->bytes, probe->length, wake, 1);
    if (wait) {
        if (wait == XRT_TASK_PARKED) atomic_store_explicit(&probe->parked, true, memory_order_release);
        return (XrtTaskStep){.wait_for = wait, .resume = resume_tcp_write, .frame = probe,
            .drop_frame = drop_tcp_write, .wait_source = 1};
    }
    CHECK(xrt_tcp_write_finish(&probe->operation, &probe->result) == XRT_MANAGED_OK);
    return (XrtTaskStep){.result = probe->result.cancellation};
}

static XrtTaskStep start_tcp_write(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role;
    (void)args;
    CHECK(!count);
    return resume_tcp_write(context, (XrtTaskResult){0});
}

static bool tcp_write_peer_read(TcpWriteProbe *probe, int wait_ms) {
    uint8_t data[8192];
    ssize_t size = wait_ms ? xr_recv_timeout(probe->peer, data, sizeof(data), wait_ms) :
        xr_socket_recv(probe->peer, data, sizeof(data));
    if (size < 0) {
        const int error = xr_get_socket_error();
        CHECK(xr_socket_err_is_again(error) || error == XR_EINTR);
        return false;
    }
    if (!size) return true;
    CHECK((size_t)size <= probe->length - probe->received &&
        !memcmp(probe->bytes + probe->received, data, (size_t)size));
    probe->received += (size_t)size;
    return false;
}

static void check_write_prefix(TcpWriteProbe *probe) {
    const uint64_t end = xr_time_monotonic_ms() + 5000;
    for (;;) {
        const uint64_t now = xr_time_monotonic_ms();
        CHECK(now < end);
        if (tcp_write_peer_read(probe, (int)(end - now))) break;
    }
    CHECK(probe->received == probe->result.written);
}

static void drop_write_peer(void *context) { (void)context; }

static XrtTaskStep resume_write_peer(void *context, XrtTaskResult wake) {
    (void)wake;
    TcpWriteProbe *probe = context;
    const XrtTaskStep pending = {.wait_for = XRT_TASK_YIELD, .resume = resume_write_peer, .frame = probe,
        .drop_frame = drop_write_peer, .wait_source = 1};
    if (probe->mode == WRITE_DRAIN) {
        CHECK(!tcp_write_peer_read(probe, 0));
        return probe->received == probe->length ? (XrtTaskStep){0} : pending;
    }
    if (!atomic_load_explicit(&probe->parked, memory_order_acquire) ||
        (probe->read_side && !atomic_load_explicit(&probe->read_side->armed,memory_order_acquire))) return pending;
    if (probe->mode == WRITE_SHUT || probe->mode == WRITE_SHUT_BOTH) {
        bool changed = false;
        CHECK(xrt_connect_socket_shutdown(probe->connection,probe->plan,probe->mode == WRITE_SHUT ? 1 : 2,&changed) ==
            XRT_MANAGED_OK && changed);
    } else if (probe->mode == WRITE_CLOSE) {
        CHECK(xrt_connect_socket_close(probe->connection, probe->plan) == XRT_MANAGED_OK);
    } else if (probe->mode == WRITE_CANCEL) {
        CHECK(xrt_sched_cancel(xrt_execution_tasks(), probe->task, 1) == XRT_MANAGED_OK);
    } else {
        CHECK(probe->mode == WRITE_RESET);
        const struct linger abort_peer = {.l_onoff = 1, .l_linger = 0};
        CHECK(setsockopt(probe->peer, SOL_SOCKET, SO_LINGER, (const char *)&abort_peer,
            (SocketLength)sizeof(abort_peer)) == 0);
        CHECK(xr_closesocket(probe->peer) == 0);
        probe->peer = XR_INVALID_SOCKET;
    }
    return (XrtTaskStep){0};
}

static XrtTaskStep start_write_peer(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role;
    (void)args;
    CHECK(!count);
    return resume_write_peer(context, (XrtTaskResult){0});
}

static void check_empty_tcp_write(TcpWriteProbe *probe, XrtNetPoller *poller, XrNetErrorKind code) {
    XrtTcpWriteResult result = {.written = SIZE_MAX};
    CHECK(xrt_tcp_write_begin(&probe->operation, poller, probe->connection, probe->plan, 0, 0) == XRT_MANAGED_OK);
    CHECK(!xrt_tcp_write_step(probe->operation, NULL, 0, (XrtTaskResult){0}, 1));
    CHECK(xrt_tcp_write_finish(&probe->operation, &result) == XRT_MANAGED_OK &&
        !result.written && result.code == code && !result.error);
}

static void write_tcp_loopback(void *context) {
    TcpWriteProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = probe->workers;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 2, &frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("127.0.0.1", sizeof("127.0.0.1") - 1, 1));
    XrtManagedHeader *address = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &address) == XRT_MANAGED_OK);
    const XrtNativeConnectCall call = {.image = &socket_image, .type = 2,
        .address = (const XrtStringBacking *)address, .port = probe->port,
        .deadline = (int64_t)xr_time_monotonic_ms() + 5000};
    XrtConnectWait connect = {0};
    XrtManagedHeader *immediate = NULL;
    XrtTaskResult ready = {0};
    CHECK(xrt_native_net_connect_begin(&connect, &call, &immediate, 1) == XRT_MANAGED_OK && !immediate);
    CHECK(xrt_sched_await(scheduler, connect.ready, &ready) == XRT_MANAGED_OK);
    CHECK(SLOT_INTO(frame, 1, xrt_native_net_connect_finish(&connect, &slot_out)) == XRT_MANAGED_OK);
    CHECK(xrt_managed_slot_borrow(frame, 1, &probe->connection) == XRT_MANAGED_OK);
    CHECK(xrt_native_net_conn_plan(&socket_image, 2, probe->connection, &probe->plan) == XRT_MANAGED_OK);
    CHECK(xrt_connect_socket_borrow(probe->connection, probe->plan, &probe->descriptor));
    probe->peer = accept(probe->listener, NULL, NULL);
    CHECK(probe->peer != XR_INVALID_SOCKET && xr_socket_set_nonblocking(probe->peer) == 0);

    if (probe->mode != WRITE_DRAIN) {
        const int buffer = 4096;
        CHECK(setsockopt(probe->descriptor, SOL_SOCKET, SO_SNDBUF, (const char *)&buffer,
            (SocketLength)sizeof(buffer)) == 0);
    }
    XrtNetPoller *poller = NULL;
    CHECK(xrt_net_poller_for_execution(scheduler, scheduler->billing, &poller) == XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(scheduler->billing, 0);
    CHECK(xrt_tcp_write_begin(&probe->operation, poller, probe->connection, probe->plan, probe->length, 0) ==
        XRT_MANAGED_OOM && !probe->operation);
    xrt_billing_owner_fail_after(scheduler->billing, SIZE_MAX);
    xr_socket_t live = XR_INVALID_SOCKET;
    CHECK(xrt_connect_socket_borrow(probe->connection, probe->plan, &live) && live == probe->descriptor);
    check_empty_tcp_write(probe, poller, XR_NETERR_NONE);
    const bool shutdown_test = probe->mode == WRITE_SHUT || probe->mode == WRITE_SHUT_BOTH;
    const uint64_t now = xr_time_monotonic_ms(), due = shutdown_test ? 0 : now + (probe->mode == WRITE_EXPIRE ? 500 : 5000);
    bool changed = false;
    CHECK(xrt_connect_socket_set_deadline(probe->connection, probe->plan, (int64_t)due, 1, &changed) ==
        XRT_MANAGED_OK && changed);
    CHECK(xrt_tcp_write_begin(&probe->operation, poller, probe->connection, probe->plan, probe->length,
        shutdown_test ? 0 : now + 8000) == XRT_MANAGED_OK);
    XrtTcpWrite *other = NULL;
    XrtConnectUpgrade upgrade = {0};
    XrtTcpWriteResult refused = {.written = SIZE_MAX};
    CHECK(xrt_tcp_write_begin(&other, poller, probe->connection, probe->plan, probe->length, 0) ==
        XRT_MANAGED_OK && other);
    CHECK(xrt_tcp_write_finish(&other, &refused) == XRT_MANAGED_OK && !other &&
        !refused.written && refused.code == XR_NETERR_INVALID);
    CHECK(xrt_connect_upgrade_begin(probe->connection, probe->plan, &upgrade) == XRT_MANAGED_CLOSED);

    TcpReadProbe reverse = {0};
    if (probe->mode == WRITE_CLOSE || probe->mode == WRITE_CANCEL || probe->mode == WRITE_EXPIRE ||
        probe->mode == WRITE_SHUT || probe->mode == WRITE_SHUT_BOTH) {
        probe->read_side = &reverse;
        atomic_init(&reverse.armed,false);
        CHECK(xrt_tcp_read_begin(&reverse.operation,poller,probe->connection,probe->plan,shutdown_test ? 0 : now+8000) == XRT_MANAGED_OK);
        CHECK(xrt_sched_spawn(scheduler,start_tcp_reader,&reverse,0,NULL,0,&reverse.consumer) == XRT_MANAGED_OK);
    }
    CHECK(xrt_sched_spawn(scheduler, start_tcp_write, probe, 0, NULL, 0, &probe->task) == XRT_MANAGED_OK);
    XrtTaskHandle peer_task = NULL;
    if (probe->mode != WRITE_EXPIRE)
        CHECK(xrt_sched_spawn(scheduler, start_write_peer, probe, 0, NULL, 0, &peer_task) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(scheduler, probe->task, &ready) == XRT_MANAGED_OK && !probe->operation);
    CHECK(xrt_sched_release(scheduler, probe->task) == XRT_MANAGED_OK);
    if (peer_task) {
        XrtTaskResult peer = {0};
        CHECK(xrt_sched_await(scheduler, peer_task, &peer) == XRT_MANAGED_OK && peer.kind == XRT_TASK_VALUE);
        CHECK(xrt_sched_release(scheduler, peer_task) == XRT_MANAGED_OK);
    }
    const XrNetErrorKind expected[] = {XR_NETERR_NONE, XR_NETERR_TIMEOUT, XR_NETERR_CLOSED,
        XR_NETERR_CANCELLED, XR_NETERR_RESET, XR_NETERR_CLOSED, XR_NETERR_CLOSED};
    int64_t code = -1;
    CHECK(probe->result.code == expected[probe->mode]);
    CHECK(xrt_connect_socket_last_code(probe->connection, probe->plan, &code) == XRT_MANAGED_OK &&
        code == expected[probe->mode]);
    int64_t raw = -1;
    CHECK(xrt_connect_socket_last_errno(probe->connection, probe->plan, &raw) == XRT_MANAGED_OK);
    CHECK(probe->mode == WRITE_RESET ? raw != 0 && raw == probe->result.error : raw == 0);
    CHECK(ready.kind == (probe->mode == WRITE_CANCEL ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    if (probe->mode == WRITE_DRAIN) {
        CHECK(probe->result.written == probe->length && probe->received == probe->length && !probe->result.error);
    } else {
        CHECK(atomic_load_explicit(&probe->parked, memory_order_acquire));
        CHECK(probe->result.written > 0 && probe->result.written < probe->length);
    }
    if (probe->mode == WRITE_EXPIRE) CHECK(xr_time_monotonic_ms() >= due && probe->result.error == XR_ETIMEDOUT);
    if (probe->mode == WRITE_CANCEL) CHECK(probe->result.cancellation.source_id == 1);
    if (probe->read_side) {
        CHECK(atomic_load_explicit(&reverse.armed,memory_order_acquire));
        bool read_closed = probe->mode == WRITE_CLOSE || probe->mode == WRITE_SHUT_BOTH;
        if (!read_closed) {
            const uint8_t marker = 0x53;
            CHECK(xr_socket_send(probe->peer,&marker,1) == 1);
            CHECK(xrt_billing_finalizer_count(scheduler->billing) == 1);
        }
        XrtTaskResult read_result = {0};
        CHECK(xrt_sched_await(scheduler,reverse.consumer,&read_result) == XRT_MANAGED_OK &&
            read_result.kind == XRT_TASK_VALUE);
        CHECK(xrt_sched_release(scheduler,reverse.consumer) == XRT_MANAGED_OK);
        if (read_closed) CHECK(reverse.result.outcome == XRT_TCP_READ_CLOSED && !reverse.result.count);
        else CHECK(reverse.result.outcome == XRT_TCP_READ_BYTES && reverse.result.count == 1 && reverse.bytes[0] == 0x53);
        probe->read_side = NULL;
    }
    if (probe->mode == WRITE_EXPIRE || probe->mode == WRITE_CANCEL) {
        CHECK(xrt_connect_socket_borrow(probe->connection, probe->plan, &live) && live == probe->descriptor);
        CHECK(shutdown(live, XR_SHUT_WR) == 0);
        check_write_prefix(probe);
    }
    if (shutdown_test) {
        CHECK(socket_is_open(probe->descriptor) && xrt_billing_finalizer_count(scheduler->billing) == 1);
        check_empty_tcp_write(probe,poller,XR_NETERR_CLOSED);
        check_write_prefix(probe);
    }
    if (probe->mode == WRITE_CLOSE) {
        CHECK(!socket_is_open(probe->descriptor));
        check_write_prefix(probe);
        check_empty_tcp_write(probe, poller, XR_NETERR_CLOSED);
    }
    if (probe->mode == WRITE_DRAIN) {
        XrtTcpWriteResult settled = {0};
        CHECK(xrt_tcp_write_begin(&probe->operation, poller, probe->connection, probe->plan, 1, 0) == XRT_MANAGED_OK);
        CHECK(!xrt_tcp_write_step(probe->operation, probe->bytes, 1, (XrtTaskResult){0}, 1));
        CHECK(xrt_connect_socket_close(probe->connection, probe->plan) == XRT_MANAGED_OK);
        CHECK(xrt_tcp_write_finish(&probe->operation, &settled) == XRT_MANAGED_OK &&
            settled.written == 1 && settled.code == XR_NETERR_NONE);
        CHECK(xrt_connect_socket_last_code(probe->connection, probe->plan, &code) == XRT_MANAGED_OK &&
            code == XR_NETERR_CLOSED);
    }
    if (probe->mode == WRITE_RESET) {
        /* Exercise a second send after the reset is consumed. POSIX can now
         * report EPIPE; the embedding process keeps its default signal policy. */
        XrtTcpWriteResult broken = {0};
        CHECK(xrt_tcp_write_begin(&probe->operation, poller, probe->connection, probe->plan, 1, 0) == XRT_MANAGED_OK);
        CHECK(!xrt_tcp_write_step(probe->operation, probe->bytes, 1, (XrtTaskResult){0}, 1));
        CHECK(xrt_tcp_write_finish(&probe->operation, &broken) == XRT_MANAGED_OK &&
            !broken.written && broken.code != XR_NETERR_NONE);
        CHECK(xrt_connect_socket_last_errno(probe->connection, probe->plan, &raw) == XRT_MANAGED_OK &&
            raw != 0 && raw == broken.error);
    }
    CHECK(xrt_connect_socket_close(probe->connection, probe->plan) == XRT_MANAGED_OK);
    CHECK(!socket_is_open(probe->descriptor) && !xrt_billing_finalizer_count(scheduler->billing));
    if (probe->peer != XR_INVALID_SOCKET) CHECK(xr_closesocket(probe->peer) == 0);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static void test_tcp_write(const XrtLocationOwner *locations) {
    const struct { WriteCase mode; uint8_t workers; } cases[] = {
        {WRITE_DRAIN, 1}, {WRITE_EXPIRE, 1}, {WRITE_CLOSE, 4}, {WRITE_CANCEL, 4}, {WRITE_RESET, 1},
        {WRITE_SHUT,1}, {WRITE_SHUT_BOTH,4},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        TcpWriteProbe probe = {.mode = cases[i].mode, .workers = cases[i].workers,
            .length = cases[i].mode == WRITE_DRAIN ? 1024 * 1024 : 8 * 1024 * 1024};
        probe.bytes = xr_malloc(probe.length);
        CHECK(probe.bytes);
        for (size_t byte = 0; byte < probe.length; ++byte)
            probe.bytes[byte] = (uint8_t)(byte * 131u + byte / 128u);
        probe.listener = listener(&probe.port);
        atomic_init(&probe.parked, false);
        XrtValueRoot values = {0};
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded_owned(locations, &failure, write_tcp_loopback, &probe, &values) == XRT_EXECUTION_COMPLETED);
        CHECK(xrt_value_root_empty(&values) && !probe.operation);
        CHECK(xr_closesocket(probe.listener) == 0);
        xr_free(probe.bytes);
    }
    puts("TCP write: bytes, timeout and partial count, alias close, cancellation, and peer reset");
}
