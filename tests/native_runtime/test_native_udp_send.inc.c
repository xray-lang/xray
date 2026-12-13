/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef struct UdpSendStorage {
    XrtManagedHeader *address;
    XrtHostNullableOwner sender;
} UdpSendStorage;

static const size_t udp_send_offsets[] = {
    offsetof(UdpSendStorage, address),
    offsetof(UdpSendStorage, sender) + offsetof(XrtHostNullableOwner, owner),
};
static const XrtManagedFrameSpec udp_send_layout = {
    .slot_count = 2, .payload_size = sizeof(UdpSendStorage),
    .payload_alignment = _Alignof(UdpSendStorage), .owned_offsets = udp_send_offsets,
};

XR_FUNC ssize_t xr_test_os_udp_send(xr_socket_t, const XrOsUdpDestination *, const uint8_t *, size_t, int *);
static atomic_bool udp_block_once;
XR_FUNC ssize_t xr_os_udp_send(xr_socket_t socket, const XrOsUdpDestination *destination,
    const uint8_t *bytes, size_t length, int *error) {
    if (atomic_exchange_explicit(&udp_block_once, false, memory_order_relaxed)) {
        *error = XR_EWOULDBLOCK;
        return -1;
    }
    return xr_test_os_udp_send(socket, destination, bytes, length, error);
}

typedef enum UdpWakeCase { UDP_SEND_NOW, UDP_WAIT_CANCEL, UDP_WAIT_ABANDON } UdpWakeCase;

typedef struct UdpSendProbe {
    XrtDatagram *operation;
    const uint8_t *bytes;
    size_t length;
    XrtDatagramResult result;
    UdpWakeCase wake_case;
    bool registered;
} UdpSendProbe;

typedef struct UdpSendCase {
    xr_socket_t receiver;
    uint16_t port;
    uint8_t workers;
} UdpSendCase;

static void drop_udp_send_test(void *context) {
    UdpSendProbe *probe = context;
    xrt_datagram_drop(&probe->operation);
}

static XrtTaskStep resume_udp_send_test(void *context, XrtTaskResult wake) {
    UdpSendProbe *probe = context;
    if (probe->registered && probe->wake_case == UDP_WAIT_CANCEL)
        wake = (XrtTaskResult){.kind=XRT_TASK_CANCELLED,.source_id=1};
    XrtTaskHandle wait = xrt_udp_send_step(probe->operation, probe->bytes, probe->length, wake, 1);
    if (wait == XRT_TASK_PARKED) {
        probe->registered = true;
        if (probe->wake_case == UDP_WAIT_ABANDON) {
            xrt_datagram_drop(&probe->operation);
            return (XrtTaskStep){0};
        }
    }
    if (wait) return (XrtTaskStep){.wait_for = wait, .resume = resume_udp_send_test,
        .frame = probe, .drop_frame = drop_udp_send_test, .wait_source = 1};
    CHECK(xrt_datagram_finish(&probe->operation, &probe->result) == XRT_MANAGED_OK);
    return (XrtTaskStep){.result = probe->result.cancellation};
}

static XrtTaskStep start_udp_send_test(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role;
    (void)args;
    CHECK(!count);
    const UdpSendProbe *probe = context;
    atomic_store_explicit(&udp_block_once, probe->wake_case != UDP_SEND_NOW, memory_order_relaxed);
    return resume_udp_send_test(context, (XrtTaskResult){0});
}

static void check_udp_send_result(XrtScheduler *scheduler, UdpSendProbe *probe, int64_t expected) {
    XrtTaskHandle task = NULL;
    XrtTaskResult ready = {0};
    CHECK(xrt_sched_spawn(scheduler, start_udp_send_test, probe, 0, NULL, 0, &task) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(scheduler, task, &ready) == XRT_MANAGED_OK);
    CHECK(xrt_sched_release(scheduler, task) == XRT_MANAGED_OK);
    const XrtTaskResultKind kind = probe->wake_case == UDP_WAIT_CANCEL ? XRT_TASK_CANCELLED : XRT_TASK_VALUE;
    CHECK(ready.kind == kind && !probe->operation && probe->result.count == expected);
    if (probe->wake_case != UDP_SEND_NOW) CHECK(probe->registered);
}

static bool udp_test_socket_is_open(xr_socket_t descriptor) {
    int kind = 0;
    SocketLength size = (SocketLength)sizeof(kind);
    return getsockopt(descriptor, SOL_SOCKET, SO_TYPE, (char *)&kind, &size) == 0 && kind == SOCK_DGRAM;
}

static void send_udp_loopback(void *context) {
    const UdpSendCase *test = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = test->workers;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    CHECK(xrt_managed_frame_enter_payload(root, &udp_send_layout, &frame, &payload) == XRT_MANAGED_OK);

    static const char loopback[] = "127.0.0.1";
    slot_keep(frame, 0, xrt_native_string_create(loopback, sizeof(loopback) - 1, 1));
    UdpSendStorage *storage = payload;
    XrtBoundClass binding = {0};
    XrtValueImagePlans *plans = socket_binding(&binding);
    XrtBillingOwner *billing = binding.ops->billing;
    const size_t before = xrt_billing_finalizer_count(billing);
    XrtManagedHeader *made = NULL;
    CHECK(xrt_net_udp_bind(&made, binding, -1, (const XrtStringBacking *)storage->address) == XRT_MANAGED_OK && !made);
    CHECK(xrt_billing_finalizer_count(billing) == before);
    CHECK(xrt_net_udp_bind(&made, binding, 0, (const XrtStringBacking *)storage->address) == XRT_MANAGED_OK);
    storage->sender.present = made != NULL;
    xrt_managed_home_replace(&storage->sender.owner, made);
    CHECK(storage->sender.present == 1 && storage->sender.owner);
    XrtManagedHeader *sender = storage->sender.owner;
    CHECK(xrt_billing_finalizer_count(billing) == before + 1);
    int64_t raw = -1;
    CHECK(xrt_connect_socket_fd(sender, binding.plan, &raw) == XRT_MANAGED_OK && raw >= 0);
    const xr_socket_t descriptor = (xr_socket_t)raw;
    CHECK(udp_test_socket_is_open(descriptor));

    XrtNetPoller *poller = NULL;
    CHECK(xrt_net_poller_for_execution(scheduler, billing, &poller) == XRT_MANAGED_OK);
    XrOsUdpDestination target = {0};
    CHECK(xr_os_udp_destination(loopback, test->port, &target));
    static const uint8_t packet[] = {0, 128, 255, 17, 0};
    uint8_t received[sizeof(packet) + 1] = {0};
    UdpSendProbe probe = {.bytes = packet, .length = sizeof(packet)};
    XrOsUdpDestination input = target;
    CHECK(xrt_udp_send_begin(&probe.operation, poller, sender, binding.plan, &input, probe.length, 0) ==
        XRT_MANAGED_OK);
    input = (XrOsUdpDestination){0}; /* Only the copied address survives begin. */
    check_udp_send_result(scheduler, &probe, (int64_t)sizeof(packet));
    CHECK(xr_recv_timeout(test->receiver, received, sizeof(received), 1500) == (ssize_t)sizeof(packet));
    CHECK(!memcmp(packet, received, sizeof(packet)));

    probe = (UdpSendProbe){0};
    CHECK(xrt_udp_send_begin(&probe.operation, poller, sender, binding.plan, &target, 0, 0) == XRT_MANAGED_OK);
    check_udp_send_result(scheduler, &probe, 0);
    CHECK(xr_recv_timeout(test->receiver, received, sizeof(received), 1500) == 0);

    /* Supply one would-block result so the real poller and scheduler own a
     * registration. Neither a cancelled send nor an abandoned one emits bytes. */
    probe = (UdpSendProbe){.bytes=packet,.length=sizeof(packet),.wake_case=UDP_WAIT_CANCEL};
    CHECK(xrt_udp_send_begin(&probe.operation, poller, sender, binding.plan, &target, probe.length, 0) ==
        XRT_MANAGED_OK);
    check_udp_send_result(scheduler, &probe, -1);
    int64_t cancelled = 0;
    CHECK(xrt_connect_socket_last_code(sender, binding.plan, &cancelled) == XRT_MANAGED_OK &&
        cancelled == XR_NETERR_CANCELLED && probe.result.cancellation.source_id == 1);
    probe = (UdpSendProbe){.bytes=packet,.length=sizeof(packet),.wake_case=UDP_WAIT_ABANDON};
    CHECK(xrt_udp_send_begin(&probe.operation, poller, sender, binding.plan, &target, probe.length, 0) ==
        XRT_MANAGED_OK);
    check_udp_send_result(scheduler, &probe, 0);
    CHECK(xr_recv_timeout(test->receiver, received, sizeof(received), 0) == -1 &&
        xr_get_socket_error() == XR_ETIMEDOUT);

    /* Two started sends hold the same descriptor. Closing the logical owner
     * must prevent both sends while allowing each to retire its own lease. */
    probe = (UdpSendProbe){.bytes = packet, .length = sizeof(packet)};
    XrtDatagram *abandoned = NULL;
    CHECK(xrt_udp_send_begin(&probe.operation, poller, sender, binding.plan, &target, probe.length, 0) ==
        XRT_MANAGED_OK);
    CHECK(xrt_udp_send_begin(&abandoned, poller, sender, binding.plan, &target, 0, 0) == XRT_MANAGED_OK);
    CHECK(xrt_connect_socket_close(sender, binding.plan) == XRT_MANAGED_OK);
    CHECK(xrt_connect_socket_fd(sender, binding.plan, &raw) == XRT_MANAGED_OK && raw == -1);
    int64_t code = -1;
    CHECK(xrt_connect_socket_last_code(sender, binding.plan, &code) == XRT_MANAGED_OK && code == XR_NETERR_CLOSED);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    CHECK(udp_test_socket_is_open(descriptor) && xrt_billing_finalizer_count(billing) == before + 1);
    check_udp_send_result(scheduler, &probe, -1);
    CHECK(udp_test_socket_is_open(descriptor) && xrt_billing_finalizer_count(billing) == before + 1);
    xrt_datagram_drop(&abandoned);
    /* A previously abandoned readiness registration can retire its native
     * lease after its task returns. Observe the finalizer's acknowledgement. */
    const uint64_t end = xr_time_monotonic_ms() + 1500;
    while (xrt_billing_finalizer_count(billing) != before && xr_time_monotonic_ms() < end)
        xr_thread_sleep_ms(1);
    CHECK(!abandoned && !udp_test_socket_is_open(descriptor) && xrt_billing_finalizer_count(billing) == before);
    CHECK(xr_recv_timeout(test->receiver, received, sizeof(received), 0) == -1 &&
        xr_get_socket_error() == XR_ETIMEDOUT);
    xrt_value_image_drop(&plans);
}

static void test_udp_send(const XrtLocationOwner *locations) {
    const uint8_t workers[] = {1, 4};
    for (size_t i = 0; i < sizeof(workers) / sizeof(*workers); ++i) {
        UdpSendCase test = {.receiver = XR_INVALID_SOCKET, .workers = workers[i]};
        CHECK(xr_os_udp_bind(0, "127.0.0.1", &test.receiver));
        struct sockaddr_in address = {0};
        SocketLength size = (SocketLength)sizeof(address);
        CHECK(getsockname(test.receiver, (struct sockaddr *)&address, &size) == 0);
        test.port = ntohs(address.sin_port);
        CHECK(test.port > 0);
        XrtValueRoot values = {0};
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded_owned(locations, &failure, send_udp_loopback, &test, &values) ==
            XRT_EXECUTION_COMPLETED);
        CHECK(xrt_value_root_empty(&values));
        xr_os_connect_close(&test.receiver);
    }
    puts("UDP send: binary and empty datagrams, logical close, and socket retirement");
}
