/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef enum UdpReadMode { UDP_DATA, UDP_TIMEOUT, UDP_CANCEL, UDP_CLOSE } UdpReadMode;
typedef struct UdpReadProbe {
    const char *literal;
    UdpReadMode mode;
    uint8_t workers;
    XrtManagedHeader *connection;
    const XrtValuePlan *plan;
    XrtDatagram *read;
    XrtTaskHandle consumer;
    XrtDatagramResult result;
    xr_socket_t peer, other_peer;
    struct sockaddr_storage destination;
    SocketLength destination_length;
    atomic_bool parked;
    uint8_t bytes[4];
} UdpReadProbe;

static const uint8_t udp_bytes[] = {0, 255, 64, 0};
static const uint8_t udp_overflow[] = {1, 0, 128, 255, 2};

static SocketLength udp_socket_address(xr_socket_t socket, struct sockaddr_storage *address) {
    SocketLength length = sizeof(*address);
    CHECK(getsockname(socket, (struct sockaddr *)address, &length) == 0);
    return length;
}

static uint16_t udp_socket_port(xr_socket_t socket) {
    struct sockaddr_storage address = {0};
    udp_socket_address(socket, &address);
    if (address.ss_family == AF_INET6) return ntohs(((const struct sockaddr_in6 *)&address)->sin6_port);
    CHECK(address.ss_family == AF_INET);
    return ntohs(((const struct sockaddr_in *)&address)->sin_port);
}

static void udp_send(const UdpReadProbe *probe, xr_socket_t peer, const uint8_t *bytes, int count) {
    CHECK(sendto(peer, (const char *)bytes, count, 0, (const struct sockaddr *)&probe->destination,
        probe->destination_length) == count);
}

static void drop_udp_receive(void *context) {
    UdpReadProbe *probe = context;
    xrt_datagram_drop(&probe->read);
}

static XrtTaskStep resume_udp_receive(void *context, XrtTaskResult wake) {
    UdpReadProbe *probe = context;
    XrtTaskHandle wait = xrt_udp_receive_step(probe->read, probe->bytes, sizeof(probe->bytes), wake, 1);
    if (wait) {
        if (wait == XRT_TASK_PARKED) atomic_store_explicit(&probe->parked, true, memory_order_release);
        return (XrtTaskStep){.wait_for=wait,.resume=resume_udp_receive,.frame=probe,
            .drop_frame=drop_udp_receive,.wait_source=1};
    }
    CHECK(xrt_datagram_finish(&probe->read, &probe->result) == XRT_MANAGED_OK);
    return (XrtTaskStep){.result=probe->result.cancellation};
}

static XrtTaskStep start_udp_receive(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return resume_udp_receive(context, (XrtTaskResult){0});
}

static XrtTaskStep resume_udp_control(void *context, XrtTaskResult wake) {
    (void)wake;
    UdpReadProbe *probe = context;
    if (!atomic_load_explicit(&probe->parked, memory_order_acquire))
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD,.resume=resume_udp_control,.frame=probe,
            .drop_frame=drop_read_control,.wait_source=1};
    switch (probe->mode) {
    case UDP_DATA: udp_send(probe, probe->peer, udp_bytes, sizeof(udp_bytes)); break;
    case UDP_CANCEL: CHECK(xrt_sched_cancel(xrt_execution_tasks(), probe->consumer, 1) == XRT_MANAGED_OK); break;
    case UDP_CLOSE: CHECK(xrt_connect_socket_close(probe->connection, probe->plan) == XRT_MANAGED_OK); break;
    case UDP_TIMEOUT: CHECK(false); break;
    }
    return (XrtTaskStep){0};
}

static XrtTaskStep start_udp_control(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return resume_udp_control(context, (XrtTaskResult){0});
}

static void udp_receive_again(UdpReadProbe *probe, XrtNetPoller *poller) {
    const uint64_t deadline = xr_time_monotonic_ms() + 3000;
    CHECK(xrt_udp_receive_begin(&probe->read, poller, probe->connection, probe->plan, sizeof(probe->bytes), deadline) == XRT_MANAGED_OK);
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtTaskResult wake = {0};
    XrtTaskHandle consumer = NULL;
    CHECK(xrt_sched_spawn(scheduler, start_udp_receive, probe, 0, NULL, 0, &consumer) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(scheduler, consumer, &wake) == XRT_MANAGED_OK && wake.kind == XRT_TASK_VALUE);
    CHECK(xrt_sched_release(scheduler, consumer) == XRT_MANAGED_OK);
}

static void udp_check_peer(const UdpReadProbe *probe, xr_socket_t peer) {
    CHECK(probe->result.count >= 0);
    CHECK(!strcmp(probe->result.peer.host, probe->literal));
    CHECK(probe->result.peer.port == udp_socket_port(peer));
}

static void reject_empty_udp_read(UdpReadProbe *probe, XrtNetPoller *poller) {
    XrtDatagram *empty = NULL;
    XrtDatagramResult invalid = {0};
    CHECK(xrt_udp_receive_begin(&empty, poller, probe->connection, probe->plan, 0, 0) == XRT_MANAGED_OK);
    CHECK(!xrt_udp_receive_step(empty, NULL, 0, (XrtTaskResult){0}, 1));
    CHECK(xrt_datagram_finish(&empty, &invalid) == XRT_MANAGED_OK && invalid.count == -1 &&
        !invalid.peer.host[0] && !invalid.peer.port);
    int64_t code = 0;
    CHECK(xrt_connect_socket_last_code(probe->connection, probe->plan, &code) == XRT_MANAGED_OK &&
        code == XR_NETERR_INVALID);
}

static void udp_read_loopback(void *context) {
    UdpReadProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = probe->workers;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtBoundClass binding = {0};
    XrtValueImagePlans *plans = socket_binding(&binding);
    const size_t offsets[] = {offsetof(XrtHostNullableOwner, owner), sizeof(XrtHostNullableOwner),
        sizeof(XrtHostNullableOwner) + sizeof(void *)};
    const XrtManagedFrameSpec layout = {.slot_count=3,.payload_size=offsets[2]+sizeof(void *),
        .payload_alignment=_Alignof(XrtHostNullableOwner),.owned_offsets=offsets};
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter_layout(root, &layout, &frame) == XRT_MANAGED_OK);
    slot_keep(frame, 2, xrt_native_string_create(probe->literal, strlen(probe->literal), 1));
    XrtManagedHeader *address = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 2, &address) == XRT_MANAGED_OK);
    const XrtHostNullableSlots slots = {frame, 0, 1, 0, offsets[1]};
    CHECK(xrt_net_udp_bind(&slots, binding, 0, (const XrtStringBacking *)address) == XRT_MANAGED_OK);
    CHECK(xrt_managed_slot_borrow(frame, 0, &probe->connection) == XRT_MANAGED_OK && probe->connection);
    probe->plan = binding.plan;
    int64_t fd = -1;
    CHECK(xrt_connect_socket_fd(probe->connection, probe->plan, &fd) == XRT_MANAGED_OK && fd != -1);
    xr_socket_t socket = (xr_socket_t)fd;
    probe->destination_length = udp_socket_address(socket, &probe->destination);

    XrtNetPoller *poller = NULL;
    XrtBillingOwner *foreign = NULL;
    CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &foreign) == XRT_MANAGED_OK);
    XrtNetPoller *foreign_poller = NULL;
    CHECK(xrt_net_poller_for_execution(scheduler, foreign, &foreign_poller) == XRT_MANAGED_ARGUMENT && !foreign_poller);
    CHECK(xrt_net_poller_for_execution(scheduler, binding.ops->billing, &poller) == XRT_MANAGED_OK);
    CHECK(!xrt_net_poller_matches(poller, scheduler, foreign));
    xrt_billing_owner_drop(foreign);
    XrtTcpRead *wrong_kind = NULL;
    CHECK(xrt_tcp_read_begin(&wrong_kind, poller, probe->connection, probe->plan, 0) == XRT_MANAGED_CLOSED && !wrong_kind);
    xrt_billing_owner_fail_after(binding.ops->billing, 0);
    CHECK(xrt_udp_receive_begin(&probe->read, poller, probe->connection, probe->plan, sizeof(probe->bytes), 0) == XRT_MANAGED_OOM && !probe->read);
    xrt_billing_owner_fail_after(binding.ops->billing, SIZE_MAX);
    const uint64_t deadline = xr_time_monotonic_ms() + (probe->mode == UDP_TIMEOUT ? 50u : 3000u);
    if (probe->mode == UDP_TIMEOUT) {
        bool changed = false;
        CHECK(xrt_connect_socket_set_deadline(probe->connection, probe->plan, (int64_t)deadline, 0, &changed) == XRT_MANAGED_OK);
        CHECK(changed);
    }
    CHECK(xrt_udp_receive_begin(&probe->read, poller, probe->connection, probe->plan, sizeof(probe->bytes),
        probe->mode == UDP_TIMEOUT ? 0 : deadline) == XRT_MANAGED_OK);
    XrtDatagram *conflict = NULL;
    XrtDatagramResult rejected = {0};
    CHECK(xrt_udp_receive_begin(&conflict, poller, probe->connection, probe->plan, sizeof(probe->bytes), 0) == XRT_MANAGED_OK);
    CHECK(xrt_datagram_finish(&conflict, &rejected) == XRT_MANAGED_OK && rejected.count == -1);
    CHECK(!conflict && !rejected.peer.host[0]);
    CHECK(xrt_sched_spawn(scheduler, start_udp_receive, probe, 0, NULL, 0, &probe->consumer) == XRT_MANAGED_OK);
    XrtTaskHandle controller = NULL;
    if (probe->mode != UDP_TIMEOUT)
        CHECK(xrt_sched_spawn(scheduler, start_udp_control, probe, 0, NULL, 0, &controller) == XRT_MANAGED_OK);
    XrtTaskResult task = {0};
    CHECK(xrt_sched_await(scheduler, probe->consumer, &task) == XRT_MANAGED_OK);
    CHECK((task.kind == XRT_TASK_CANCELLED) == (probe->mode == UDP_CANCEL));
    CHECK(xrt_sched_release(scheduler, probe->consumer) == XRT_MANAGED_OK);
    if (controller) {
        CHECK(xrt_sched_await(scheduler, controller, &task) == XRT_MANAGED_OK);
        CHECK(xrt_sched_release(scheduler, controller) == XRT_MANAGED_OK);
    }

    if (probe->mode == UDP_DATA) {
        udp_check_peer(probe, probe->peer);
        CHECK(probe->result.count == sizeof(udp_bytes) && !memcmp(probe->bytes, udp_bytes, sizeof(udp_bytes)));
        CHECK(udp_socket_port(probe->peer) != udp_socket_port(probe->other_peer));
        udp_send(probe, probe->peer, udp_overflow, sizeof(udp_overflow));
        reject_empty_udp_read(probe, poller);
        udp_send(probe, probe->peer, udp_bytes, sizeof(udp_bytes));
        udp_receive_again(probe, poller);
        udp_check_peer(probe, probe->peer);
        CHECK(probe->result.count == sizeof(probe->bytes) && !memcmp(probe->bytes, udp_overflow, sizeof(probe->bytes)));
        udp_receive_again(probe, poller);
        udp_check_peer(probe, probe->peer);
        CHECK(probe->result.count == sizeof(udp_bytes) && !memcmp(probe->bytes, udp_bytes, sizeof(udp_bytes)));
        udp_send(probe, probe->other_peer, udp_bytes, 0);
        udp_receive_again(probe, poller);
        udp_check_peer(probe, probe->other_peer);
        CHECK(!probe->result.count);
    } else {
        const int64_t errors[] = {XR_NETERR_NONE, XR_NETERR_TIMEOUT, XR_NETERR_CANCELLED, XR_NETERR_CLOSED};
        CHECK(probe->result.count == -1);
        CHECK(!probe->result.peer.host[0] && !probe->result.peer.port);
        int64_t error = -1;
        CHECK(xrt_connect_socket_last_code(probe->connection, probe->plan, &error) == XRT_MANAGED_OK);
        CHECK(error == errors[probe->mode]);
        if (probe->mode == UDP_TIMEOUT) CHECK(xr_time_monotonic_ms() >= deadline);
        if (probe->mode == UDP_CLOSE) CHECK(!udp_test_socket_is_open(socket));
        else {
            bool changed = false;
            CHECK(xrt_connect_socket_set_deadline(probe->connection, probe->plan, 0, 0, &changed) == XRT_MANAGED_OK && changed);
            udp_send(probe, probe->peer, udp_bytes, sizeof(udp_bytes));
            udp_receive_again(probe, poller);
            udp_check_peer(probe, probe->peer);
        }
    }
    CHECK(xrt_connect_socket_close(probe->connection, probe->plan) == XRT_MANAGED_OK);
    CHECK(!xrt_billing_finalizer_count(binding.ops->billing) && !udp_test_socket_is_open(socket));
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    xrt_value_image_drop(&plans);
}

static int test_udp_read(const XrtLocationOwner *locations, bool ipv6) {
    const char *literal = ipv6 ? "::1" : "127.0.0.1";
    xr_socket_t available = XR_INVALID_SOCKET;
    if (!xr_os_udp_bind(0, literal, &available)) {
        CHECK(ipv6);
        return 77;
    }
    xr_os_connect_close(&available);
    for (uint8_t workers = 1; workers <= 4; workers *= 4) {
        for (UdpReadMode mode = UDP_DATA; mode <= UDP_CLOSE; ++mode) {
            UdpReadProbe probe = {.literal=literal,.mode=mode,.workers=workers,
                .peer=XR_INVALID_SOCKET,.other_peer=XR_INVALID_SOCKET};
            CHECK(xr_os_udp_bind(0, probe.literal, &probe.peer));
            CHECK(xr_os_udp_bind(0, probe.literal, &probe.other_peer));
            XrtValueRoot values = {0};
            XrtExecutionFailure failure = {0};
            CHECK(xrt_run_embedded_owned(locations, &failure, udp_read_loopback, &probe, &values) == XRT_EXECUTION_COMPLETED);
            CHECK(xrt_value_root_empty(&values) && !probe.read);
            xr_os_connect_close(&probe.other_peer);
            xr_os_connect_close(&probe.peer);
        }
    }
    printf("UDP receive %s: binary, truncated and empty packets, peer, deadline, cancellation and close\n", literal);
    return 0;
}
