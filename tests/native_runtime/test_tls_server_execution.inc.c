/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef struct TlsServerSlots {
    XrtHostNullableOwner listener, connection;
    XrtManagedHeader *staging;
} TlsServerSlots;

static XrtManagedHeader *managed_server_accept(XrtManagedRoot *root, XrtBoundClass listener, XrtBoundClass connection) {
    const size_t owned[] = {offsetof(TlsServerSlots, listener.owner), offsetof(TlsServerSlots, connection.owner),
        offsetof(TlsServerSlots, staging)};
    const XrtManagedFrameSpec layout = {.slot_count=3,.payload_size=sizeof(TlsServerSlots),
        .payload_alignment=_Alignof(TlsServerSlots),.owned_offsets=owned};
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter_layout(root, &layout, &frame) == XRT_MANAGED_OK);
    const XrtHostNullableSlots listen_output = {frame, 0, 2, offsetof(TlsServerSlots, listener), owned[2]};
    CHECK(xrt_listener_open(&listen_output, listener, (XrtListenerOptions){.backlog=8,.force_ipv4=true}, 1) ==
        XRT_MANAGED_OK);
    XrtManagedHeader *listener_owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &listener_owner) == XRT_MANAGED_OK && listener_owner);
    int64_t port;
    CHECK(xrt_listener_port(listener_owner, listener.plan, &port) == XRT_MANAGED_OK && port > 0 && port <= UINT16_MAX);
    FILE *notice = fopen("server-port", "wb");
    CHECK(notice && fprintf(notice, "%d\n", (int)port) > 0 && fclose(notice) == 0);

    XrtNativeAcceptCall call = {.listener=listener_owner,.listener_plan=listener.plan,.connection=connection,
        .output={frame, 1, 2, offsetof(TlsServerSlots, connection), owned[2]},.deadline_ms=operation_deadline()};
    XrtAcceptWait wait = {0};
    XrOsAcceptResult result;
    CHECK(xrt_native_accept_begin(&call, &wait, &result) == XRT_MANAGED_OK);
    if (wait.ready) {
        XrtTaskResult wake = {0};
        CHECK(result.status == XR_ACCEPT_PENDING &&
            xrt_sched_await(xrt_execution_tasks(), wait.ready, &wake) == XRT_MANAGED_OK);
        CHECK(xrt_native_accept_finish(&wait, &result) == XRT_MANAGED_OK);
    }
    CHECK(result.status == XR_ACCEPT_OK);
    XrtManagedHeader *accepted = NULL;
    CHECK(xrt_managed_slot_take(frame, 1, &accepted) == XRT_MANAGED_OK && accepted);
    CHECK(xrt_listener_close(listener_owner, listener.plan) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    return accepted;
}

static void managed_server_execution(void *userdata) {
    const TlsExecutionProbe *probe = userdata;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
    const XrtValuePlanSpec payload_spec = {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1};
    XrtValuePlan *payload = NULL;
    CHECK(xrt_value_plan_new(billing, &payload_spec, &payload) == XRT_MANAGED_OK);
    XrtValuePlan *connection_plan = tls_test_class(billing, payload, XR_NATIVE_DECLARATION_NET_CONN_STORAGE);
    XrtValuePlan *listener_plan = tls_test_class(billing, payload, XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE);
    xrt_value_plan_drop(payload);
    XrtBoundClass certificate = {0}, connection = {.plan=connection_plan},
        listener = {.plan=listener_plan};
    XrtValueImagePlans *context_image = tls_test_context_image(billing, &certificate);
    CHECK(xrt_class_backing_bind(billing, connection.plan, &connection.ops) == XRT_MANAGED_OK);
    CHECK(xrt_class_backing_bind(billing, listener.plan, &listener.ops) == XRT_MANAGED_OK);
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!probe->ordinary_workers) scheduler->requested_workers = 1;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    uint8_t alpn[] = {8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
    XrOsTlsServerContextOptions options = {.cert_file="server.pem",.key_file="key.pem",.ca_file="ca.pem",
        .alpn=alpn,.alpn_length=sizeof(alpn),.require_client_certificate=true};
    XrOsTlsStatus status = XR_OS_TLS_INVALID;
    CHECK(xrt_tls_server_context_create(frame, 0, certificate, options, &status) == XRT_MANAGED_OK &&
        status == XR_OS_TLS_PREPARED);
    memset(alpn, 0, sizeof(alpn));
    XrtManagedHeader *policy = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &policy) == XRT_MANAGED_OK && policy);
    XrtManagedHeader *owner = managed_server_accept(root, listener, connection);
    CHECK(xrt_billing_finalizer_count(billing) == 2);

    const bool timeout = !strcmp(probe->mode, "server-timeout");
    const uint64_t deadline = timeout ? xr_time_monotonic_ms() + 350 : operation_deadline();
    XrtTlsConnectInput input = {.connection=owner,.connection_plan=connection.plan,.context=policy,
        .context_plan=certificate.plan,.peer={.deadline_ms=deadline}};
    XrtNativeTlsWait invalid = {0};
    XrtNativeTlsServerCall call = {.connection=owner,.context=policy,.deadline_ms=(int64_t)deadline};
    CHECK(xrt_net_tls_handshake_server_begin(&invalid, &call, connection.plan, connection.plan, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(!invalid.request && !invalid.ready && xrt_billing_finalizer_count(billing) == 2);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_net_tls_handshake_server_begin(&invalid, &call, connection.plan, certificate.plan, 1) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(!invalid.request && !invalid.ready && xrt_billing_finalizer_count(billing) == 2);
    XrtTlsConnect pending = {0};
    CHECK(xrt_tls_connect_begin(&input, &pending, &status) == XRT_MANAGED_ARGUMENT && !pending.stream);
    xr_socket_t raw = XR_INVALID_SOCKET;
    CHECK(xrt_connect_socket_borrow(owner, connection.plan, &raw) && raw != XR_INVALID_SOCKET);
    CHECK(xrt_tls_accept_begin(&input, &pending, &status) == XRT_MANAGED_OK && status == XR_OS_TLS_PREPARED);
    CHECK(xrt_tls_connect_poll_socket(&pending) == raw);
    CHECK(!xrt_connect_socket_borrow(owner, connection.plan, &raw));
    CHECK(xrt_managed_slot_drop(frame, 0) == XRT_MANAGED_OK && xrt_billing_finalizer_count(billing) == 1);
    XrtNetPoller *poller = NULL;
    CHECK(xrt_net_poller_new(scheduler, billing, &poller) == XRT_MANAGED_OK);
    XrtTlsHandshakeTask rejected = {0};
    CHECK(xrt_tls_handshake_task_adopt(&rejected, poller, &pending, listener.plan) == XRT_MANAGED_ARGUMENT);
    CHECK(!rejected.poller && xrt_tls_connect_poll_socket(&pending) == raw);
    const TlsHandshakeAction action = !strcmp(probe->mode, "server-close") ? CLOSE_HANDSHAKE :
        !strcmp(probe->mode, "server-alias-close") ? CLOSE_HANDSHAKE_ALIAS :
        !strcmp(probe->mode, "server-cancel") ? CANCEL_HANDSHAKE : KEEP_HANDSHAKE;
    status = consume_tls_handshake(poller, &pending, connection.plan, action, "server-armed");
    CHECK(!xrt_connect_socket_borrow(owner, connection.plan, &raw));
    const bool exchange = !strcmp(probe->mode, "server-exchange");
    XrtManagedHeader *encrypted = NULL;
    if (exchange) {
        CHECK(status == XR_OS_TLS_CONNECTED && xrt_billing_finalizer_count(billing) == 1);
        CHECK(xrt_connect_secure_acquire(owner, connection.plan, &encrypted) == XRT_MANAGED_OK);
        XrtTlsStream *stream = xrt_tls_stream_borrow(encrypted);
        CHECK(stream);
        exchange_managed_stream(stream);
        xrt_managed_drop(encrypted);
    } else {
        if (timeout) CHECK(status == XR_OS_TLS_TIMEOUT && xr_time_monotonic_ms() >= deadline);
        else CHECK(status == (action == KEEP_HANDSHAKE ? XR_OS_TLS_VERIFY : XR_OS_TLS_CANCELLED));
        CHECK(xrt_connect_secure_acquire(owner, connection.plan, &encrypted) == XRT_MANAGED_CLOSED && !encrypted);
    }
    CHECK(!xrt_billing_finalizer_count(billing));
    CHECK(xrt_connect_socket_close(owner, connection.plan) == XRT_MANAGED_OK);
    xrt_managed_drop(owner);
    xrt_net_poller_drop(&poller);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    xrt_managed_ops_drop(connection.ops);
    xrt_managed_ops_drop(listener.ops);
    xrt_value_image_drop(&context_image);
    xrt_value_plan_drop(connection_plan);
    xrt_value_plan_drop(listener_plan);
}

static void run_managed_server(const char *mode, bool ordinary_workers) {
    CHECK(!strcmp(mode, "server-exchange") || !strcmp(mode, "server-reject") ||
        !strcmp(mode, "server-close") || !strcmp(mode, "server-alias-close") || !strcmp(mode, "server-cancel") || !strcmp(mode, "server-timeout"));
    TlsExecutionProbe probe = {.mode=mode,.ordinary_workers=ordinary_workers};
    const XrtSourceLocation source = {.path="test-tls-server",.path_length=15,.line=1,.column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&source, 1, &locations) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    XrtValueRoot values = {0};
    CHECK(xrt_run_embedded_owned(locations, &failure, managed_server_execution, &probe, &values) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&values));
    xrt_locations_release(locations);
    puts(mode);
}
