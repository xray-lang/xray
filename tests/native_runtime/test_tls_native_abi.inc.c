/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

static const size_t tls_abi_owner = 0;
static const XrtValueImageType tls_abi_types[] = {
    {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
    {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=1,
        .class_storage=XR_NATIVE_DECLARATION_NET_CONN_STORAGE},
};
static const XrtValueImage tls_abi_image = {.types=tls_abi_types,.type_count=2,.owned_count=1,
    .owned_offsets=&tls_abi_owner};
static const XrtValueImage tls_abi_foreign_image = {.types=tls_abi_types,.type_count=2,.owned_count=1,
    .owned_offsets=&tls_abi_owner};

typedef struct TlsAbiProbe {
    XrtNativeTlsWait wait;
    XrtNativeTlsCall call;
    const XrtValuePlan *plan;
    XrtTaskHandle task;
    const char *mode;
    bool register_plan;
    atomic_bool armed;
} TlsAbiProbe;

static void drop_tls_abi(void *context) {
    TlsAbiProbe *probe = context;
    xrt_native_net_tls_handshake_drop(&probe->wait);
}

static XrtTaskStep resume_tls_abi(void *context, XrtTaskResult wake) {
    TlsAbiProbe *probe = context;
    if (probe->wait.ready) xrt_native_net_tls_handshake_resume(&probe->wait, wake);
    if (probe->wait.ready)
        return (XrtTaskStep){.wait_for=probe->wait.ready,.resume=resume_tls_abi,.frame=probe,
            .drop_frame=drop_tls_abi,.wait_source=1};
    XrtNativeTlsResult out;
    CHECK(xrt_native_net_tls_handshake_finish(&probe->wait, &out) == XRT_MANAGED_OK);
    if (out.cancellation.kind == XRT_TASK_CANCELLED) {
        CHECK(out.code == 9 && out.cancellation.source_id == 2);
        return (XrtTaskStep){.result=out.cancellation};
    }
    return (XrtTaskStep){.result={.value=out.code}};
}

static XrtTaskStep start_tls_abi(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    TlsAbiProbe *probe = context;
    XrtManagedStatus began = probe->register_plan ?
        xrt_net_tls_handshake_begin(&probe->wait, &probe->call, probe->plan, 1) :
        xrt_native_net_tls_handshake_begin(&probe->wait, &probe->call, 1);
    CHECK(began == XRT_MANAGED_OK);
    if (probe->wait.ready == XRT_TASK_PARKED) {
        atomic_store_explicit(&probe->armed, true, memory_order_release);
        if (!strcmp(probe->mode, "abi-abandon")) {
            drop_tls_abi(probe);
            return (XrtTaskStep){.result={.value=11}};
        }
    }
    if (probe->wait.ready)
        return (XrtTaskStep){.wait_for=probe->wait.ready,.resume=resume_tls_abi,.frame=probe,
            .drop_frame=drop_tls_abi,.wait_source=1};
    return resume_tls_abi(probe, (XrtTaskResult){0});
}

static XrtTaskStep control_tls_abi(void *context, XrtTaskResult wake) {
    (void)wake;
    TlsAbiProbe *probe = context;
    if (!atomic_load_explicit(&probe->armed, memory_order_acquire))
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD,.resume=control_tls_abi,.frame=probe,
            .drop_frame=drop_tls_handshake,.wait_source=1};
    xr_socket_t raw = XR_INVALID_SOCKET;
    CHECK(!xrt_connect_socket_borrow(probe->call.connection, probe->plan, &raw));
    CHECK(xrt_sched_cancel(xrt_execution_tasks(), probe->task, 2) == XRT_MANAGED_OK);
    return (XrtTaskStep){0};
}

static XrtTaskStep start_tls_abi_control(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return control_tls_abi(context, (XrtTaskResult){0});
}

static void verify_tls_reservation(XrtManagedRoot *root, XrtManagedFrame *frame, XrtBillingOwner *billing,
    XrtManagedHeader *connection, XrtManagedHeader *hostname, XrtManagedHeader *alpn) {
    void *continuation = NULL;
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_native_task_frame_allocate_checked(sizeof(XrtNativeTlsCall), &continuation) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(!continuation && xrt_billing_finalizer_count(billing) == 1);

    const XrtManagedFrameCapture inputs[] = {{NULL, connection}, {NULL, hostname}, {NULL, alpn}};
    const XrtTaskFrameCaptures captures = {.managed=inputs,.managed_count=sizeof(inputs) / sizeof(*inputs)};
    int32_t before[sizeof(inputs) / sizeof(*inputs)];
    for (size_t i = 0; i < captures.managed_count; ++i)
        before[i] = atomic_load_explicit(&inputs[i].next->references, memory_order_relaxed);
    XrtManagedFrame *top = NULL, *parked = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &top) == XRT_MANAGED_OK);
    /* Frame retirement is refused after the three inputs acquired owners. */
    CHECK(xrt_native_task_park_captures(root, frame, &parked, &captures) == XRT_MANAGED_ARGUMENT && !parked);
    for (size_t i = 0; i < captures.managed_count; ++i)
        CHECK(atomic_load_explicit(&inputs[i].next->references, memory_order_relaxed) == before[i]);
    CHECK(xrt_managed_frame_leave(root, top) == XRT_MANAGED_OK);

    CHECK(xrt_native_task_park_captures(root, frame, &parked, &captures) == XRT_MANAGED_OK && parked == frame);
    XrtManagedFrameLocations resumed = {0};
    CHECK(xrt_managed_frame_resume(root, &parked, &resumed) == XRT_MANAGED_OK && !parked && resumed.frame == frame);
    for (size_t i = 0; i < captures.managed_count; ++i) {
        xrt_managed_drop(inputs[i].next);
        CHECK(atomic_load_explicit(&inputs[i].next->references, memory_order_relaxed) == before[i]);
    }
}

static void tls_abi_execution(void *userdata) {
    const TlsExecutionProbe *peer = userdata;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 4, &frame) == XRT_MANAGED_OK);
    xrt_native_string_create(frame, 0, "127.0.0.1", sizeof("127.0.0.1") - 1, 1);
    xrt_native_string_create(frame, 2, peer->host, strlen(peer->host), 1);
    const XrtBackingTypes *backings = NULL;
    CHECK(xrt_native_values_backings(xrt_value_root_active(), &backings) == XRT_MANAGED_OK);
    const uint8_t wire[] = {2, 'h', '2'};
    CHECK(xrt_array_backing_u8_create(frame, 3, backings, wire, sizeof(wire), sizeof(wire)) == XRT_MANAGED_OK);
    XrtManagedHeader *address = NULL, *hostname = NULL, *alpn = NULL, *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &address) == XRT_MANAGED_OK && address);
    CHECK(xrt_managed_slot_borrow(frame, 2, &hostname) == XRT_MANAGED_OK && hostname);
    CHECK(xrt_managed_slot_borrow(frame, 3, &alpn) == XRT_MANAGED_OK && alpn);
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!peer->ordinary_workers) scheduler->requested_workers = 1;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    const XrtNativeConnectCall dial = {.image=&tls_abi_image,.type=2,.frame=frame,.slot=1,
        .address=(const XrtStringBacking *)address,.port=peer->port,.deadline=(int64_t)operation_deadline()};
    XrtConnectWait connect = {0};
    CHECK(xrt_native_net_connect_begin(&connect, &dial, 1) == XRT_MANAGED_OK && connect.ready == XRT_TASK_PARKED);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(scheduler, connect.ready, &result) == XRT_MANAGED_OK);
    CHECK(xrt_native_net_connect_finish(&connect) == XRT_MANAGED_OK);
    CHECK(xrt_managed_slot_borrow(frame, 1, &owner) == XRT_MANAGED_OK && owner);
    xr_socket_t raw = XR_INVALID_SOCKET;
    const XrtValuePlan *plan = NULL;
    CHECK(xrt_native_net_conn_plan(&tls_abi_image, 2, owner, &plan) == XRT_MANAGED_OK);
    CHECK(xrt_connect_socket_borrow(owner, plan, &raw) && xrt_billing_finalizer_count(billing) == 1);
    verify_tls_reservation(root, frame, billing, owner, hostname, alpn);
    CHECK(xrt_connect_socket_borrow(owner, plan, &raw));

    TlsAbiProbe probe = {.mode=peer->mode,.plan=plan,.register_plan=peer->ordinary_workers,
        .call={.image=&tls_abi_image,.connection_type=2,.connection=owner,.hostname=hostname,
            .alpn=alpn,.deadline_ms=(int64_t)operation_deadline()}};
    atomic_init(&probe.armed, false);
    XrtNativeTlsCall invalid = probe.call;
    invalid.image = &tls_abi_foreign_image;
    CHECK(xrt_native_net_tls_handshake_begin(&probe.wait, &invalid, 1) == XRT_MANAGED_ARGUMENT &&
        !probe.wait.request && !probe.wait.ready && xrt_connect_socket_borrow(owner, plan, &raw));
    invalid = probe.call;
    invalid.alpn = hostname;
    CHECK(xrt_native_net_tls_handshake_begin(&probe.wait, &invalid, 1) == XRT_MANAGED_ARGUMENT &&
        !probe.wait.request && !probe.wait.ready && xrt_connect_socket_borrow(owner, plan, &raw));
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_native_net_tls_handshake_begin(&probe.wait, &probe.call, 1) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(!probe.wait.request && !probe.wait.ready && xrt_connect_socket_borrow(owner, plan, &raw));

    CHECK(xrt_sched_spawn(scheduler, start_tls_abi, &probe, 0, NULL, 0, &probe.task) == XRT_MANAGED_OK);
    const bool cancel = !strcmp(peer->mode, "abi-cancel");
    XrtTaskHandle controller = NULL;
    if (cancel)
        CHECK(xrt_sched_spawn(scheduler, start_tls_abi_control, &probe, 0, NULL, 0, &controller) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(scheduler, probe.task, &result) == XRT_MANAGED_OK);
    CHECK(xrt_sched_release(scheduler, probe.task) == XRT_MANAGED_OK);
    CHECK(!probe.wait.request && !probe.wait.ready && !xrt_connect_socket_borrow(owner, plan, &raw));
    if (controller) {
        CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 2);
        CHECK(xrt_sched_await(scheduler, controller, &result) == XRT_MANAGED_OK && result.kind == XRT_TASK_VALUE);
        CHECK(xrt_sched_release(scheduler, controller) == XRT_MANAGED_OK);
    } else if (!strcmp(peer->mode, "abi-exchange")) {
        CHECK(result.kind == XRT_TASK_VALUE && result.value == 0 && xrt_billing_finalizer_count(billing) == 1);
        XrtManagedHeader *carrier = NULL;
        CHECK(xrt_connect_secure_acquire(owner, plan, &carrier) == XRT_MANAGED_OK);
        XrtTlsStream *stream = xrt_tls_stream_borrow(carrier);
        CHECK(stream);
        const XrtNativeTlsReadCall read = {.image=&tls_abi_image,.connection_type=2,.connection=owner,
            .maximum=4,.deadline_ms=(int64_t)operation_deadline()};
        XrtNativeTlsReadWait waiting_read = {0};
        for (size_t allocation = 0; allocation < 2; allocation++) {
            xrt_billing_owner_fail_after(billing, allocation);
            CHECK(xrt_native_net_tls_read_begin(&waiting_read, &read, 1) == XRT_MANAGED_OOM);
            xrt_billing_owner_fail_after(billing, SIZE_MAX);
            CHECK(!waiting_read.request && !waiting_read.ready && xrt_billing_finalizer_count(billing) == 1);
        }
        exchange_managed_stream(stream);
        xrt_managed_drop(carrier);
    } else {
        CHECK(result.kind == XRT_TASK_VALUE && result.value == (!strcmp(peer->mode, "abi-abandon") ? 11 : 6));
        XrtManagedHeader *carrier = NULL;
        CHECK(xrt_connect_secure_acquire(owner, plan, &carrier) == XRT_MANAGED_CLOSED && !carrier);
    }
    const uint64_t limit = operation_deadline();
    while (xrt_billing_finalizer_count(billing) && xr_time_monotonic_ms() < limit)
        xr_time_sleep_ns(UINT64_C(100000));
    CHECK(!xrt_billing_finalizer_count(billing));
    XrtTlsPoller *poller = NULL, *same = NULL;
    CHECK(xrt_tls_poller_for_execution(scheduler, billing, &poller) == XRT_MANAGED_OK);
    CHECK(xrt_tls_poller_for_execution(scheduler, billing, &same) == XRT_MANAGED_OK && same == poller);
    CHECK(xrt_connect_socket_close(owner, plan) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static void run_tls_abi(uint16_t port, const char *host, const char *mode, bool ordinary_workers) {
    TlsExecutionProbe probe = {.port=port,.host=host,.mode=mode,.ordinary_workers=ordinary_workers};
    const XrtSourceLocation locations[] = {
        {.path="test-tls-abi",.path_length=12,.line=1,.column=1},
        {.path="test-tls-abi",.path_length=12,.line=2,.column=1},
    };
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(locations, 2, &owner) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    XrtValueRoot values = {0};
    CHECK(xrt_run_embedded_owned(owner, &failure, tls_abi_execution, &probe, &values) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&values));
    xrt_locations_release(owner);
    puts(mode);
}
