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

typedef struct TlsAbiProbe {
    XrtNativeWait wait;
    const XrtManagedHeader *context;
    XrtManagedHeader *connection, *hostname, *alpn;
    int64_t deadline_ms;
    XrtTaskHandle task;
    const char *mode;
    atomic_bool armed;
} TlsAbiProbe;

static void drop_tls_abi(void *context) {
    TlsAbiProbe *probe = context;
    xrt_native_wait_drop(&probe->wait);
}

/* Starts the handshake, and takes its answer after the wait. */
static int64_t call_tls_abi(TlsAbiProbe *probe) {
    const XrtStringBacking *hostname = (const XrtStringBacking *)probe->hostname;
    return probe->context ?
        xrt_net_tls_connect_with(&probe->wait, probe->context, probe->connection, hostname, probe->deadline_ms, 1) :
        xrt_net_tls_connect(&probe->wait, probe->connection, hostname, probe->deadline_ms, probe->alpn, 1);
}

static XrtTaskStep resume_tls_abi(void *context, XrtTaskResult wake) {
    TlsAbiProbe *probe = context;
    if (probe->wait.request) xrt_native_wait_resume(&probe->wait, wake);
    const int64_t code = probe->wait.ready ? 0 : call_tls_abi(probe);
    if (!probe->wait.ready) {
        /* The status of the execution carries a cancellation to the scheduler. */
        CHECK((xrt_exec_current()->status != XRT_STATUS_OK) == (code == XR_NETERR_CANCELLED));
        return (XrtTaskStep){.result={.value=code}};
    }
    if (probe->wait.ready == XRT_TASK_PARKED) {
        atomic_store_explicit(&probe->armed, true, memory_order_release);
        if (!strcmp(probe->mode, "abi-abandon")) {
            drop_tls_abi(probe);
            return (XrtTaskStep){.result={.value=11}};
        }
    }
    return (XrtTaskStep){.wait_for=probe->wait.ready,.resume=resume_tls_abi,.frame=probe,
        .drop_frame=drop_tls_abi,.wait_source=1};
}

static XrtTaskStep start_tls_abi(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return resume_tls_abi(context, (XrtTaskResult){0});
}

static XrtTaskStep control_tls_abi(void *context, XrtTaskResult wake) {
    (void)wake;
    TlsAbiProbe *probe = context;
    if (!atomic_load_explicit(&probe->armed, memory_order_acquire))
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD,.resume=control_tls_abi,.frame=probe,
            .drop_frame=drop_tls_handshake,.wait_source=1};
    xr_socket_t raw = XR_INVALID_SOCKET;
    CHECK(!xrt_connect_socket_borrow(probe->connection, &raw));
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
    CHECK(xrt_native_task_frame_allocate_checked(sizeof(TlsAbiProbe), &continuation) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(!continuation && xrt_billing_finalizer_count(billing) == 1);

    const XrtManagedFrameCapture inputs[] = {{NULL, connection}, {NULL, hostname}, {NULL, alpn}};
    const XrtTaskFrameCaptures captures = {.managed=inputs,.managed_count=sizeof(inputs) / sizeof(*inputs)};
    int32_t before[sizeof(inputs) / sizeof(*inputs)];
    for (size_t i = 0; i < captures.managed_count; ++i)
        before[i] = atomic_load_explicit(&inputs[i].next->references, memory_order_relaxed);
    XrtManagedFrame *parked = NULL;
    CHECK(xrt_native_task_park_captures(root, frame, &parked, &captures) == XRT_MANAGED_OK && parked == frame);
    XrtManagedFrameLocations resumed = {0};
    xrt_managed_frame_resume(root, &parked, &resumed);
    CHECK(!parked && resumed.frame == frame);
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
    slot_keep(frame, 2, xrt_native_string_create(peer->host, strlen(peer->host), 1));
    const XrtBackingTypes *backings = NULL;
    CHECK(xrt_native_values_backings(xrt_value_root_active(), &backings) == XRT_MANAGED_OK);
    const uint8_t wire[] = {2, 'h', '2'};
    CHECK(SLOT_INTO(frame, 3, xrt_array_backing_u8_create(backings, wire, sizeof(wire), sizeof(wire), &slot_out)) == XRT_MANAGED_OK);
    XrtManagedHeader *hostname = NULL, *alpn = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 2, &hostname) == XRT_MANAGED_OK && hostname);
    CHECK(xrt_managed_slot_borrow(frame, 3, &alpn) == XRT_MANAGED_OK && alpn);
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!peer->ordinary_workers) scheduler->requested_workers = 1;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtValueImagePlans *plans = NULL, *context_plans = NULL;
    XrtBoundClass connection = {0}, certificate = {0};
    CHECK(xrt_value_image_bind(billing, &tls_abi_image, (XrtManagedLease){0}, &plans) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(plans, 2, &connection) == XRT_MANAGED_OK);
    XrtManagedHeader *owner = open_connection(frame, 1, connection, peer->port);
    XrtTaskResult result = {0};
    xr_socket_t raw = XR_INVALID_SOCKET;
    CHECK(xrt_connect_socket_borrow(owner, &raw) && xrt_billing_finalizer_count(billing) == 1);
    verify_tls_reservation(root, frame, billing, owner, hostname, alpn);
    CHECK(xrt_connect_socket_borrow(owner, &raw));

    TlsAbiProbe probe = {.mode=peer->mode,.connection=owner,.hostname=hostname,.alpn=alpn,
        .deadline_ms=(int64_t)operation_deadline()};
    atomic_init(&probe.armed, false);
    XrtTlsConnect refused = {0};
    XrOsTlsStatus outcome = XR_OS_TLS_INVALID;
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_tls_connect_default_begin(owner, (XrOsTlsClientOptions){.hostname=peer->host,
        .hostname_length=strlen(peer->host),.deadline_ms=operation_deadline()}, wire, sizeof(wire), &refused,
        &outcome) == XRT_MANAGED_OOM && !refused.stream);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(xrt_connect_socket_borrow(owner, &raw));

    /* The two forms of the client handshake take turns. Both use the trust of
     * the platform; a context that cannot load it is refused at its creation. */
    if (peer->ordinary_workers) {
        context_plans = tls_test_context_image(billing, &certificate);
        XrtManagedHeader *none = xrt_native_string_create("", 0, 1);
        const XrtStringBacking *path = (const XrtStringBacking *)none;
        XrtManagedHeader *context = xrt_net_tls_client_context(certificate, path, path, path, alpn, 1);
        xrt_managed_drop(none);
        if (context) slot_keep(frame, 0, context);
        probe.context = context;
    }

    CHECK(xrt_sched_spawn(scheduler, start_tls_abi, &probe, 0, NULL, 0, &probe.task) == XRT_MANAGED_OK);
    const bool cancel = !strcmp(peer->mode, "abi-cancel");
    XrtTaskHandle controller = NULL;
    if (cancel)
        CHECK(xrt_sched_spawn(scheduler, start_tls_abi_control, &probe, 0, NULL, 0, &controller) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(scheduler, probe.task, &result) == XRT_MANAGED_OK);
    CHECK(xrt_sched_release(scheduler, probe.task) == XRT_MANAGED_OK);
    if (probe.context) CHECK(xrt_managed_slot_drop(frame, 0) == XRT_MANAGED_OK);
    CHECK(!probe.wait.request && !probe.wait.ready && !xrt_connect_socket_borrow(owner, &raw));
    if (controller) {
        CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 2);
        CHECK(xrt_sched_await(scheduler, controller, &result) == XRT_MANAGED_OK && result.kind == XRT_TASK_VALUE);
        CHECK(xrt_sched_release(scheduler, controller) == XRT_MANAGED_OK);
    } else if (!strcmp(peer->mode, "abi-exchange")) {
        CHECK(result.kind == XRT_TASK_VALUE && result.value == 0 && xrt_billing_finalizer_count(billing) == 1);
        XrtManagedHeader *carrier = NULL;
        CHECK(xrt_connect_secure_acquire(owner, &carrier) == XRT_MANAGED_OK);
        XrtTlsStream *stream = xrt_tls_stream_borrow(carrier);
        CHECK(stream);
        exchange_managed_stream(stream);
        xrt_managed_drop(carrier);
    } else {
        CHECK(result.kind == XRT_TASK_VALUE && result.value == (!strcmp(peer->mode, "abi-abandon") ? 11 : 6));
        XrtManagedHeader *carrier = NULL;
        CHECK(xrt_connect_secure_acquire(owner, &carrier) == XRT_MANAGED_CLOSED && !carrier);
    }
    const uint64_t limit = operation_deadline();
    while (xrt_billing_finalizer_count(billing) && xr_time_monotonic_ms() < limit)
        xr_time_sleep_ns(UINT64_C(100000));
    CHECK(!xrt_billing_finalizer_count(billing));
    XrtNetPoller *poller = NULL, *same = NULL;
    CHECK(xrt_net_poller_for_execution(scheduler, billing, &poller) == XRT_MANAGED_OK);
    CHECK(xrt_net_poller_for_execution(scheduler, billing, &same) == XRT_MANAGED_OK && same == poller);
    xrt_net_conn_close(owner, 1);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    xrt_value_image_drop(&plans);
    if (context_plans) xrt_value_image_drop(&context_plans);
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
