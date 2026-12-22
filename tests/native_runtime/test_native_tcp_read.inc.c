/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef enum ReadCase {
    READ_DATA, READ_DEADLINE, READ_CANCEL, READ_CLOSE, READ_RESET, READ_HALF_CLOSE, READ_LOCAL_SHUT, READ_INTO
} ReadCase;
typedef struct TcpReadProbe {
    ReadCase mode;
    uint16_t port;
    uint8_t workers;
    xr_socket_t listener, peer, descriptor;
    const XrtValuePlan *plan;
    XrtManagedHeader *connection;
    XrtTcpRead *operation;
    XrtTaskHandle consumer;
    XrtTcpReadResult result;
    atomic_bool armed;
    uint8_t bytes[4];
} TcpReadProbe;

static const uint8_t read_payload[] = {255, 128, 0, 65, 66, 0};
static const uint8_t read_sentinel[] = {17, 17, 17, 17};

static void drop_tcp_read(void *context) {
    TcpReadProbe *probe = context;
    xrt_tcp_read_drop(&probe->operation);
}

static XrtTaskStep resume_tcp_read(void *context, XrtTaskResult wake) {
    TcpReadProbe *probe = context;
    XrtTaskHandle wait = xrt_tcp_read_step(probe->operation, probe->bytes, sizeof(probe->bytes), wake, 1);
    if (wait) {
        if (wait == XRT_TASK_PARKED) atomic_store_explicit(&probe->armed, true, memory_order_release);
        return (XrtTaskStep){.wait_for=wait,.resume=resume_tcp_read,.frame=probe,
            .drop_frame=drop_tcp_read,.wait_source=1};
    }
    CHECK(xrt_tcp_read_finish(&probe->operation, &probe->result) == XRT_MANAGED_OK);
    return (XrtTaskStep){.result=probe->result.cancellation};
}

static XrtTaskStep start_tcp_reader(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return resume_tcp_read(context, (XrtTaskResult){0});
}

static void drop_read_control(void *context) { (void)context; }

static XrtTaskStep resume_read_control(void *context, XrtTaskResult wake) {
    (void)wake;
    TcpReadProbe *probe = context;
    if (!atomic_load_explicit(&probe->armed, memory_order_acquire))
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD,.resume=resume_read_control,.frame=probe,
            .drop_frame=drop_read_control,.wait_source=1};
    switch (probe->mode) {
    case READ_LOCAL_SHUT: {
        bool changed = false;
        CHECK(xrt_connect_socket_shutdown(probe->connection,probe->plan,0,&changed) == XRT_MANAGED_OK && changed);
        break;
    }
    case READ_HALF_CLOSE: {
        bool shut_down = false;
        CHECK(xrt_connect_socket_shutdown(probe->connection, probe->plan, 1, &shut_down) == XRT_MANAGED_OK && shut_down);
        uint8_t byte;
        CHECK(xr_socket_recv(probe->peer, &byte, sizeof(byte)) == 0);
        CHECK(xr_socket_send(probe->peer, read_payload, sizeof(read_payload)) == sizeof(read_payload));
        CHECK(shutdown(probe->peer, XR_SHUT_WR) == 0);
        break;
    }
    case READ_DATA:
        CHECK(xr_socket_send(probe->peer, read_payload, sizeof(read_payload)) == sizeof(read_payload));
        CHECK(shutdown(probe->peer, XR_SHUT_WR) == 0);
        break;
    case READ_CANCEL:
        CHECK(xrt_sched_cancel(xrt_execution_tasks(), probe->consumer, 1) == XRT_MANAGED_OK);
        break;
    case READ_CLOSE:
        CHECK(xrt_connect_socket_close(probe->connection, probe->plan) == XRT_MANAGED_OK);
        CHECK(socket_is_open(probe->descriptor) && xrt_billing_finalizer_count(xrt_execution_tasks()->billing) == 1);
        break;
    case READ_RESET: {
        const struct linger abort_peer = {.l_onoff=1,.l_linger=0};
        CHECK(setsockopt(probe->peer, SOL_SOCKET, SO_LINGER, (const char *)&abort_peer,
            (SocketLength)sizeof(abort_peer)) == 0);
        CHECK(xr_closesocket(probe->peer) == 0);
        probe->peer = XR_INVALID_SOCKET;
        break;
    }
    case READ_DEADLINE: case READ_INTO: CHECK(false); break;
    }
    return (XrtTaskStep){0};
}

static XrtTaskStep start_read_control(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return resume_read_control(context, (XrtTaskResult){0});
}

static void publish_into_tcp_peer(void *context) {
    TcpReadProbe *probe = context;
    CHECK(xr_socket_send(probe->peer, into_payload, sizeof(into_payload)) == sizeof(into_payload));
    CHECK(shutdown(probe->peer, XR_SHUT_WR) == 0);
}

static void read_tcp_loopback(void *context) {
    TcpReadProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = probe->workers;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 2, &frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("127.0.0.1", sizeof("127.0.0.1") - 1, 1));
    XrtManagedHeader *address = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &address) == XRT_MANAGED_OK);
    const XrtNativeConnectCall connect = {.image=&socket_image,.type=2,
        .address=(const XrtStringBacking *)address,.port=probe->port,.deadline=(int64_t)xr_time_monotonic_ms()+3000};
    XrtConnectWait connection = {0};
    XrtManagedHeader *immediate = NULL;
    CHECK(xrt_native_net_connect_begin(&connection, &connect, &immediate, 1) == XRT_MANAGED_OK && !immediate);
    XrtTaskResult ready = {0};
    CHECK(xrt_sched_await(scheduler, connection.ready, &ready) == XRT_MANAGED_OK);
    CHECK(SLOT_INTO(frame, 1, xrt_native_net_connect_finish(&connection, &slot_out)) == XRT_MANAGED_OK);
    CHECK(xrt_managed_slot_borrow(frame, 1, &probe->connection) == XRT_MANAGED_OK);
    /* The SDK binds its own exact nominal plan in the execution registry. */
    const XrtValuePlan *plan = NULL;
    CHECK(xrt_native_net_conn_plan(&socket_image, 2, probe->connection, &plan) == XRT_MANAGED_OK);
    probe->plan = plan;
    CHECK(xrt_connect_socket_borrow(probe->connection, plan, &probe->descriptor));
    probe->peer = accept(probe->listener, NULL, NULL);
    CHECK(probe->peer != XR_INVALID_SOCKET);
    XrtNetPoller *poller = NULL;
    XrtBillingOwner *billing = scheduler->billing;
    CHECK(xrt_net_poller_for_execution(scheduler, billing, &poller) == XRT_MANAGED_OK);
    if (probe->mode == READ_INTO) {
        check_native_read_into(probe->connection, plan, publish_into_tcp_peer, probe);
        CHECK(xrt_connect_socket_close(probe->connection, plan) == XRT_MANAGED_OK);
        CHECK(!xrt_billing_finalizer_count(billing) && !socket_is_open(probe->descriptor));
        CHECK(xr_closesocket(probe->peer) == 0);
        CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
        return;
    }

    memcpy(probe->bytes, read_sentinel, sizeof(probe->bytes));
    const uint64_t deadline = probe->mode == READ_LOCAL_SHUT ? 0 : xr_time_monotonic_ms() + (probe->mode == READ_DEADLINE ? 70u : 3000u);
    if (probe->mode == READ_DATA) {
        /* The read allocation succeeds and the first shared descriptor allocation fails. */
        xrt_billing_owner_fail_after(billing,1);
        CHECK(xrt_tcp_read_begin(&probe->operation,poller,probe->connection,plan,deadline) == XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(billing,SIZE_MAX);
        xr_socket_t restored = XR_INVALID_SOCKET;
        CHECK(!probe->operation && xrt_connect_socket_borrow(probe->connection,plan,&restored) &&
            restored == probe->descriptor && xrt_billing_finalizer_count(billing) == 1);
        const XrtNativeTcpReadCall call = {.image=&socket_image,.connection_type=2,.connection=probe->connection,
            .maximum=4,.deadline_ms=(int64_t)deadline};
        XrtNativeTcpReadWait refused = {0};
        for (size_t allocation = 0; allocation < 2; ++allocation) {
            xrt_billing_owner_fail_after(billing, allocation);
            CHECK(xrt_native_net_tcp_read_begin(&refused, &call, 1) == XRT_MANAGED_OOM);
            xrt_billing_owner_fail_after(billing, SIZE_MAX);
            xr_socket_t live = XR_INVALID_SOCKET;
            CHECK(!refused.request && !refused.ready && xrt_connect_socket_borrow(probe->connection, plan, &live) &&
                live == probe->descriptor && xrt_billing_finalizer_count(billing) == 1);
        }
    }
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_tcp_read_begin(&probe->operation, poller, probe->connection, plan, deadline) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(!probe->operation && socket_is_open(probe->descriptor) && xrt_billing_finalizer_count(billing) == 1);
    CHECK(xrt_tcp_read_begin(&probe->operation, poller, probe->connection, plan, deadline) == XRT_MANAGED_OK);

    XrtTcpRead *conflict = NULL;
    XrtConnectUpgrade upgrade = {0};
    xr_socket_t borrowed = XR_INVALID_SOCKET;
    XrtTcpReadResult refused_read = {0};
    CHECK(xrt_tcp_read_begin(&conflict, poller, probe->connection, plan, deadline) == XRT_MANAGED_OK && conflict);
    CHECK(!xrt_tcp_read_step(conflict, probe->bytes, sizeof(probe->bytes), (XrtTaskResult){0}, 1));
    CHECK(xrt_tcp_read_finish(&conflict, &refused_read) == XRT_MANAGED_OK && !conflict);
    CHECK(refused_read.outcome == XRT_TCP_READ_INVALID && !refused_read.count &&
        !memcmp(probe->bytes, read_sentinel, sizeof(probe->bytes)));
    int64_t refused_code = -1;
    CHECK(xrt_connect_socket_last_code(probe->connection, plan, &refused_code) == XRT_MANAGED_OK &&
        refused_code == XR_NETERR_INVALID);
    CHECK(xrt_connect_upgrade_begin(probe->connection, plan, &upgrade) == XRT_MANAGED_CLOSED);
    CHECK(!xrt_connect_socket_borrow(probe->connection, plan, &borrowed));
    if (probe->mode == READ_DATA) {
        XrtTcpReadResult untouched = {.outcome=XRT_TCP_READ_CLOSED,.count=100};
        xrt_billing_owner_fail_after(billing, 0);
        CHECK(!xrt_tcp_read_step(probe->operation, probe->bytes, sizeof(probe->bytes), (XrtTaskResult){0}, 1));
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        CHECK(xrt_tcp_read_finish(&probe->operation, &untouched) == XRT_MANAGED_OOM && !probe->operation);
        CHECK(untouched.outcome == XRT_TCP_READ_CLOSED && untouched.count == 100 &&
            !memcmp(probe->bytes, read_sentinel, sizeof(probe->bytes)));
        CHECK(xrt_connect_socket_borrow(probe->connection, plan, &borrowed) && borrowed == probe->descriptor);
        CHECK(xrt_tcp_read_begin(&probe->operation, poller, probe->connection, plan, deadline) == XRT_MANAGED_OK);
    }
    CHECK(xrt_sched_spawn(scheduler, start_tcp_reader, probe, 0, NULL, 0, &probe->consumer) == XRT_MANAGED_OK);
    XrtTaskHandle controller = NULL;
    if (probe->mode != READ_DEADLINE)
        CHECK(xrt_sched_spawn(scheduler, start_read_control, probe, 0, NULL, 0, &controller) == XRT_MANAGED_OK);

    CHECK(xrt_sched_await(scheduler, probe->consumer, &ready) == XRT_MANAGED_OK && !probe->operation);
    CHECK(xrt_sched_release(scheduler, probe->consumer) == XRT_MANAGED_OK);
    if (controller) {
        XrtTaskResult peer = {0};
        CHECK(xrt_sched_await(scheduler, controller, &peer) == XRT_MANAGED_OK && peer.kind == XRT_TASK_VALUE);
        CHECK(xrt_sched_release(scheduler, controller) == XRT_MANAGED_OK);
    }

    const XrtTcpReadOutcome expected[] = {XRT_TCP_READ_BYTES, XRT_TCP_READ_TIMEOUT, XRT_TCP_READ_CANCELLED,
        XRT_TCP_READ_CLOSED, XRT_TCP_READ_RESET, XRT_TCP_READ_BYTES, XRT_TCP_READ_CLOSED};
    const int64_t expected_code[] = {0, 1, 9, 2, 3, 0, 2};
    int64_t code = -1;
    CHECK(probe->result.outcome == expected[probe->mode]);
    CHECK(xrt_connect_socket_last_code(probe->connection, plan, &code) == XRT_MANAGED_OK &&
        code == expected_code[probe->mode]);
    CHECK(ready.kind == (probe->mode == READ_CANCEL ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    if (probe->mode == READ_CANCEL) CHECK(ready.source_id == 1 && probe->result.cancellation.source_id == 1);
    if (probe->mode == READ_DEADLINE) CHECK(xr_time_monotonic_ms() >= deadline);
    if (probe->mode == READ_DATA || probe->mode == READ_HALF_CLOSE) {
        size_t total = 0;
        for (;;) {
            const size_t bytes = probe->result.count;
            CHECK(bytes <= sizeof(probe->bytes) && bytes <= sizeof(read_payload) - total);
            CHECK(!memcmp(probe->bytes, read_payload + total, bytes));
            total += bytes;
            if (probe->result.outcome == XRT_TCP_READ_EOF) break;
            CHECK(probe->result.outcome == XRT_TCP_READ_BYTES && bytes);
            CHECK(xrt_tcp_read_begin(&probe->operation, poller, probe->connection, plan, deadline) == XRT_MANAGED_OK);
            XrtTaskResult wake = {0};
            for (XrtTaskHandle wait; (wait = xrt_tcp_read_step(probe->operation, probe->bytes, sizeof(probe->bytes), wake, 1));)
                CHECK(xrt_sched_await(scheduler, wait, &wake) == XRT_MANAGED_OK);
            CHECK(xrt_tcp_read_finish(&probe->operation, &probe->result) == XRT_MANAGED_OK);
        }
        CHECK(total == sizeof(read_payload));
    } else CHECK(!probe->result.count && !memcmp(probe->bytes, read_sentinel, sizeof(probe->bytes)));

    if (probe->mode == READ_CLOSE) CHECK(!socket_is_open(probe->descriptor));
    else CHECK(xrt_connect_socket_borrow(probe->connection, plan, &borrowed) && borrowed == probe->descriptor);
    if (probe->mode == READ_DATA) {
        /* EOF has settled, but its result has not left the pending read. */
        CHECK(xrt_tcp_read_begin(&probe->operation, poller, probe->connection, plan, 0) == XRT_MANAGED_OK);
        CHECK(!xrt_tcp_read_step(probe->operation, probe->bytes, sizeof(probe->bytes), (XrtTaskResult){0}, 1));
        CHECK(xrt_connect_socket_close(probe->connection, plan) == XRT_MANAGED_OK);
        CHECK(xrt_tcp_read_finish(&probe->operation, &probe->result) == XRT_MANAGED_OK);
        CHECK(probe->result.outcome == XRT_TCP_READ_EOF && !probe->result.count);
        CHECK(xrt_connect_socket_last_code(probe->connection, plan, &code) == XRT_MANAGED_OK && code == 2);
    }
    if (probe->mode == READ_LOCAL_SHUT) {
        CHECK(xrt_tcp_read_begin(&probe->operation,poller,probe->connection,plan,0) == XRT_MANAGED_OK);
        CHECK(!xrt_tcp_read_step(probe->operation,probe->bytes,sizeof(probe->bytes),(XrtTaskResult){0},1));
        CHECK(xrt_tcp_read_finish(&probe->operation,&probe->result) == XRT_MANAGED_OK &&
            probe->result.outcome == XRT_TCP_READ_CLOSED && !probe->result.count);
        XrtTcpWrite *writer = NULL;
        XrtTcpWriteResult written = {0};
        CHECK(xrt_tcp_write_begin(&writer,poller,probe->connection,plan,1,0) == XRT_MANAGED_OK);
        CHECK(!xrt_tcp_write_step(writer,read_payload,1,(XrtTaskResult){0},1));
        CHECK(xrt_tcp_write_finish(&writer,&written) == XRT_MANAGED_OK && written.written == 1 && written.code == XR_NETERR_NONE);
        uint8_t marker;
        CHECK(xr_socket_recv(probe->peer,&marker,1) == 1 && marker == read_payload[0]);
    }
    if (probe->mode == READ_DEADLINE) {
        XrtConnectUpgrade upgrade_after_read = {0};
        CHECK(xrt_connect_upgrade_begin(probe->connection,plan,&upgrade_after_read) == XRT_MANAGED_OK);
        CHECK(upgrade_after_read.descriptor == probe->descriptor && xrt_billing_finalizer_count(billing) == 1);
        xrt_connect_upgrade_drop(&upgrade_after_read);
    }
    CHECK(xrt_connect_socket_close(probe->connection, plan) == XRT_MANAGED_OK);
    CHECK(!xrt_billing_finalizer_count(billing) && !socket_is_open(probe->descriptor));
    if (probe->peer != XR_INVALID_SOCKET) CHECK(xr_closesocket(probe->peer) == 0);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static void test_tcp_read(const XrtLocationOwner *locations) {
    const struct { ReadCase mode; uint8_t workers; } cases[] = {
        {READ_DATA,1}, {READ_DEADLINE,1}, {READ_CANCEL,1}, {READ_CLOSE,1}, {READ_RESET,1},
        {READ_DATA,4}, {READ_CANCEL,4},
        {READ_HALF_CLOSE,1}, {READ_HALF_CLOSE,4}, {READ_LOCAL_SHUT,1}, {READ_LOCAL_SHUT,4}, {READ_INTO,1}, {READ_INTO,4},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        TcpReadProbe probe = {.mode=cases[i].mode,.workers=cases[i].workers};
        probe.listener = listener(&probe.port);
        atomic_init(&probe.armed, false);
        XrtValueRoot values = {0};
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded_owned(locations, &failure, read_tcp_loopback, &probe, &values) == XRT_EXECUTION_COMPLETED);
        CHECK(xrt_value_root_empty(&values) && !probe.operation);
        CHECK(xr_closesocket(probe.listener) == 0);
    }
    puts("TCP read: binary short reads, EOF, timeout, cancellation, alias close, reset, and write half-close");
    puts("TCP read into: active-place publication, preserved capacity, COW, timeout, and clean EOF");
}
