/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef struct TlsExecutionProbe {
    uint16_t port;
    const char *host, *ca, *mode;
} TlsExecutionProbe;

static XrtValuePlan *tls_test_class(XrtBillingOwner *billing, const XrtValuePlan *payload, uint32_t storage) {
    const size_t owner = 0;
    const XrtValuePlanSpec spec = {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),
        .owned_offsets=&owner,.owned_count=1,.element=payload,.class_storage=storage};
    XrtValuePlan *plan = NULL;
    CHECK(xrt_value_plan_new(billing, &spec, &plan) == XRT_MANAGED_OK);
    return plan;
}

static XrOsTlsStatus drive_managed_stream(XrtTlsStream *stream, uint64_t deadline) {
    for (;;) {
        XrOsTlsStatus status = xrt_tls_stream_step(stream);
        if (!waiting(status)) return status;
        wait_ready(xrt_tls_stream_poll_socket(stream), status, deadline);
    }
}

static void exchange_managed_stream(XrtTlsStream *stream) {
    const uint8_t request[] = {0, 0x80, 0xff}, response[] = {0xff, 0, 0x89, 0x0a};
    uint64_t deadline = operation_deadline();
    CHECK(xrt_tls_stream_write(stream, request, sizeof(request), deadline) == XR_OS_TLS_PREPARED);
    CHECK(drive_managed_stream(stream, deadline) == XR_OS_TLS_WRITTEN);
    for (size_t offset = 0; offset < sizeof(response);) {
        deadline = operation_deadline();
        CHECK(xrt_tls_stream_read(stream, sizeof(response) - offset, deadline) == XR_OS_TLS_PREPARED);
        CHECK(drive_managed_stream(stream, deadline) == XR_OS_TLS_READ);
        const uint8_t *bytes = NULL;
        size_t length = 0;
        CHECK(xrt_tls_stream_record(stream, &bytes, &length) && length && length <= sizeof(response) - offset);
        CHECK(!memcmp(bytes, response + offset, length));
        offset += length;
    }
    deadline = operation_deadline();
    CHECK(xrt_tls_stream_shutdown(stream, deadline) == XR_OS_TLS_PREPARED);
    CHECK(drive_managed_stream(stream, deadline) == XR_OS_TLS_CLOSED);
    CHECK(xrt_tls_stream_poll_socket(stream) == XR_INVALID_SOCKET);
}

static void managed_execution(void *userdata) {
    const TlsExecutionProbe *probe = userdata;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
    const XrtValuePlanSpec payload_spec = {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1};
    XrtValuePlan *payload = NULL;
    CHECK(xrt_value_plan_new(billing, &payload_spec, &payload) == XRT_MANAGED_OK);
    XrtValuePlan *certificate_plan = tls_test_class(billing, payload, XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE);
    XrtValuePlan *connection_plan = tls_test_class(billing, payload, XR_NATIVE_DECLARATION_NET_CONN_STORAGE);
    XrtBoundClass certificate = {.plan=certificate_plan}, connection = {.plan=connection_plan};
    XrtValuePlan *wrong = tls_test_class(billing, payload, XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE);
    xrt_value_plan_drop(payload);
    XrtManagedOps *refused = NULL;
    CHECK(xrt_tls_context_bind(billing, connection.plan, &refused) == XRT_MANAGED_ARGUMENT && !refused);
    CHECK(xrt_class_backing_bind(billing, certificate.plan, &refused) == XRT_MANAGED_ARGUMENT && !refused);
    CHECK(xrt_tls_context_bind(billing, certificate.plan, &certificate.ops) == XRT_MANAGED_OK);
    CHECK(xrt_class_backing_bind(billing, connection.plan, &connection.ops) == XRT_MANAGED_OK);

    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 4, &frame) == XRT_MANAGED_OK);
    XrOsTlsClientContextOptions policy = {.ca_file="missing.pem"};
    XrOsTlsStatus tls_status = XR_OS_TLS_INVALID;
    XrtManagedHeader *owner = NULL, *policy_owner = NULL, *address = NULL;
    CHECK(xrt_tls_context_create(frame, 2, certificate, policy, &tls_status) == XRT_MANAGED_OK);
    CHECK(tls_status == XR_OS_TLS_CONFIG && !xrt_billing_finalizer_count(billing));
    CHECK(xrt_managed_slot_borrow(frame, 2, &policy_owner) == XRT_MANAGED_OK && !policy_owner);
    policy.ca_file = probe->ca;
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_tls_context_create(frame, 2, certificate, policy, &tls_status) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(tls_status == XR_OS_TLS_CONFIG && !xrt_billing_finalizer_count(billing));
    CHECK(xrt_tls_context_create(frame, 2, certificate, policy, &tls_status) == XRT_MANAGED_OK);
    CHECK(tls_status == XR_OS_TLS_PREPARED && xrt_billing_finalizer_count(billing) == 1);
    CHECK(xrt_managed_slot_borrow(frame, 2, &policy_owner) == XRT_MANAGED_OK && policy_owner);
    CHECK(xrt_managed_retain(policy_owner));
    XrtManagedHeader *alias = policy_owner;
    CHECK(xrt_managed_slot_adopt(frame, 3, &alias) == XRT_MANAGED_OK && !alias);

    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 1;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    xrt_native_string_create(frame, 0, "127.0.0.1", sizeof("127.0.0.1") - 1, 1);
    CHECK(xrt_managed_slot_borrow(frame, 0, &address) == XRT_MANAGED_OK && address);
    XrtConnectWait wait = {0};
    XrOsConnectStatus tcp;
    CHECK(xrt_native_connect_begin((const XrtStringBacking *)address, probe->port, (int64_t)operation_deadline(),
        connection, &wait, frame, 1, &tcp) == XRT_MANAGED_OK && tcp == XR_OS_CONNECT_PENDING);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(scheduler, wait.ready, &result) == XRT_MANAGED_OK);
    CHECK(xrt_native_connect_finish(&wait, &tcp) == XRT_MANAGED_OK && tcp == XR_OS_CONNECT_OK);
    CHECK(xrt_managed_slot_borrow(frame, 1, &owner) == XRT_MANAGED_OK && owner);
    CHECK(xrt_managed_retain(owner));
    CHECK(xrt_billing_finalizer_count(billing) == 2);

    const uint64_t deadline = operation_deadline();
    XrtTlsConnectInput input = {.connection=owner,.connection_plan=connection.plan,.context=policy_owner,
        .context_plan=wrong,.peer={.hostname=probe->host,.hostname_length=strlen(probe->host),.deadline_ms=deadline}};
    XrtTlsConnect pending = {0};
    CHECK(xrt_tls_connect_begin(&input, &pending, &tls_status) == XRT_MANAGED_ARGUMENT);
    xr_socket_t raw = XR_INVALID_SOCKET;
    CHECK(xrt_connect_socket_borrow(owner, connection.plan, &raw) && raw != XR_INVALID_SOCKET);
    input.context_plan = certificate.plan;
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_tls_connect_begin(&input, &pending, &tls_status) == XRT_MANAGED_OOM && !pending.stream);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(xrt_connect_socket_borrow(owner, connection.plan, &raw) && xrt_billing_finalizer_count(billing) == 2);
    CHECK(xrt_tls_connect_begin(&input, &pending, &tls_status) == XRT_MANAGED_OK && tls_status == XR_OS_TLS_PREPARED);
    CHECK(xrt_tls_connect_poll_socket(&pending) == raw && xrt_billing_finalizer_count(billing) == 2);
    CHECK(!xrt_connect_socket_borrow(owner, connection.plan, &raw));
    CHECK(xrt_connect_secure_acquire(owner, connection.plan, &alias) == XRT_MANAGED_CLOSED && !alias);
    CHECK(xrt_managed_slot_drop(frame, 2) == XRT_MANAGED_OK && xrt_billing_finalizer_count(billing) == 2);
    CHECK(xrt_managed_slot_drop(frame, 3) == XRT_MANAGED_OK && xrt_billing_finalizer_count(billing) == 1);

    if (!strcmp(probe->mode, "managed-cancel"))
        CHECK(xrt_connect_socket_close(owner, connection.plan) == XRT_MANAGED_OK);
    do {
        CHECK(xrt_tls_connect_step(&pending, &tls_status) == XRT_MANAGED_OK);
        if (waiting(tls_status)) wait_ready(xrt_tls_connect_poll_socket(&pending), tls_status, deadline);
    } while (waiting(tls_status));
    CHECK(!pending.upgrade.connection && !pending.stream);
    CHECK(!xrt_connect_socket_borrow(owner, connection.plan, &raw));
    if (!strcmp(probe->mode, "managed-exchange") || !strcmp(probe->mode, "managed-close")) {
        CHECK(tls_status == XR_OS_TLS_CONNECTED && xrt_billing_finalizer_count(billing) == 1);
        CHECK(xrt_connect_secure_acquire(owner, connection.plan, &alias) == XRT_MANAGED_OK);
        XrtTlsStream *stream = xrt_tls_stream_borrow(alias);
        CHECK(stream && !xrt_tls_stream_borrow(owner));
        if (!strcmp(probe->mode, "managed-exchange")) exchange_managed_stream(stream);
        xrt_managed_drop(alias);
        alias = NULL;
    } else {
        CHECK(tls_status == (!strcmp(probe->mode, "managed-cancel") ? XR_OS_TLS_CANCELLED : XR_OS_TLS_VERIFY));
        CHECK(!xrt_billing_finalizer_count(billing));
    }
    if (strcmp(probe->mode, "managed-close")) {
        CHECK(xrt_connect_socket_close(owner, connection.plan) == XRT_MANAGED_OK);
        CHECK(xrt_connect_socket_close(owner, connection.plan) == XRT_MANAGED_OK);
        CHECK(xrt_connect_secure_acquire(owner, connection.plan, &alias) == XRT_MANAGED_CLOSED && !alias);
    }
    xrt_managed_drop(owner);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    CHECK(!xrt_billing_finalizer_count(billing));
    xrt_managed_ops_drop(certificate.ops);
    xrt_managed_ops_drop(connection.ops);
    xrt_value_plan_drop(certificate_plan);
    xrt_value_plan_drop(connection_plan);
    xrt_value_plan_drop(wrong);
}

static void run_managed(uint16_t port, const char *host, const char *ca, const char *mode) {
    TlsExecutionProbe probe = {.port=port,.host=host,.ca=ca,.mode=mode};
    const XrtSourceLocation source = {.path="test-tls",.path_length=8,.line=1,.column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&source, 1, &locations) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    XrtValueRoot values = {0};
    CHECK(xrt_run_embedded_owned(locations, &failure, managed_execution, &probe, &values) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&values));
    xrt_locations_release(locations);
    puts(mode);
}
