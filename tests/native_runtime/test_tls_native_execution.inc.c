/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef struct TlsExecutionProbe {
    uint16_t port;
    const char *host, *ca, *mode;
    bool ordinary_workers;
} TlsExecutionProbe;

typedef struct TlsReadProbe {
    XrtTlsReadTask operation;
    XrtTaskHandle consumer;
    const char *mode;
    atomic_bool armed;
    XrtTlsReadResult result;
    uint8_t bytes[4];
} TlsReadProbe;

static const uint8_t untouched_tls_buffer[] = {0x71, 0x71, 0x71, 0x71};

static bool tls_read_peer_replies(const char *mode) {
    return !strcmp(mode, "managed-async-read") || !strcmp(mode, "managed-async-eof") ||
        !strcmp(mode, "managed-async-truncated");
}

static void drop_tls_read(void *context) { (void)context; }

static XrtTaskStep resume_tls_read(void *context, XrtTaskResult wake) {
    TlsReadProbe *probe = context;
    const bool fail_registration = !strcmp(probe->mode, "managed-async-register-oom");
    XrtBillingOwner *billing = probe->operation.connection->ops->billing;
    if (fail_registration) xrt_billing_owner_fail_after(billing, 0);
    XrtTaskHandle wait = xrt_tls_read_task_step(&probe->operation, wake, 1);
    if (fail_registration) xrt_billing_owner_fail_after(billing, SIZE_MAX);
    if (wait) {
        if (wait == XRT_TASK_PARKED)
            CHECK(atomic_load_explicit(&probe->operation.carrier->references, memory_order_relaxed) < 0);
        if (wait == XRT_TASK_PARKED &&
                !atomic_exchange_explicit(&probe->armed, true, memory_order_acq_rel) &&
                tls_read_peer_replies(probe->mode)) {
            FILE *notice = fopen("read-armed", "wb");
            CHECK(notice && fclose(notice) == 0);
        }
        return (XrtTaskStep){.wait_for=wait,.resume=resume_tls_read,.frame=probe,
            .drop_frame=drop_tls_read,.wait_source=1};
    }
    if (!strcmp(probe->mode, "managed-async-read")) {
        XrtTlsReadResult untouched = {.outcome=XR_OS_TLS_INVALID,.count=20};
        CHECK(xrt_tls_read_task_finish(&probe->operation, probe->bytes, 1, &untouched) == XRT_MANAGED_BOUNDS);
        CHECK(untouched.outcome == XR_OS_TLS_INVALID && untouched.count == 20);
        CHECK(!memcmp(probe->bytes, untouched_tls_buffer, sizeof(probe->bytes)));
    }
    CHECK(xrt_tls_read_task_finish(&probe->operation, probe->bytes, sizeof(probe->bytes),
        &probe->result) == XRT_MANAGED_OK);
    if (probe->result.cancellation.kind == XRT_TASK_CANCELLED)
        return (XrtTaskStep){.result=probe->result.cancellation};
    return (XrtTaskStep){.result={.value=(int64_t)probe->result.outcome}};
}

static XrtTaskStep start_tls_read(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return resume_tls_read(context, (XrtTaskResult){0});
}

static XrtTaskStep control_tls_read(void *context, XrtTaskResult wake) {
    (void)wake;
    TlsReadProbe *probe = context;
    if (!atomic_load_explicit(&probe->armed, memory_order_acquire))
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD,.resume=control_tls_read,.frame=probe,
            .drop_frame=drop_tls_read,.wait_source=1};
    if (!strcmp(probe->mode, "managed-async-close")) xrt_tls_read_task_request_close(&probe->operation);
    else if (!strcmp(probe->mode, "managed-async-alias-close"))
        CHECK(xrt_connect_socket_close(probe->operation.connection, probe->operation.plan) == XRT_MANAGED_OK);
    else CHECK(xrt_sched_cancel(xrt_execution_tasks(), probe->consumer, 1) == XRT_MANAGED_OK);
    return (XrtTaskStep){0};
}

static XrtTaskStep start_tls_control(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return control_tls_read(context, (XrtTaskResult){0});
}

static void check_reused_tls_read(TlsReadProbe *probe, XrtNetPoller *poller, XrtManagedHeader *owner,
    const XrtValuePlan *plan, XrtScheduler *scheduler) {
    const uint8_t first[] = {0xff, 0x80, 0, 0x41};
    CHECK(probe->result.count == sizeof(first) && !memcmp(probe->bytes, first, sizeof(first)));
    XrtTlsReadResult duplicate = {.outcome=XR_OS_TLS_INVALID,.count=20};
    CHECK(xrt_tls_read_task_finish(&probe->operation, probe->bytes, sizeof(probe->bytes), &duplicate) == XRT_MANAGED_ARGUMENT);
    CHECK(duplicate.outcome == XR_OS_TLS_INVALID && duplicate.count == 20);

    xrt_tls_read_task_drop(&probe->operation);
    CHECK(xrt_tls_read_task_begin(&probe->operation, poller, owner, plan, sizeof(probe->bytes),
        operation_deadline()) == XRT_MANAGED_OK);
    XrtTaskResult wake = {0};
    for (XrtTaskHandle wait; (wait = xrt_tls_read_task_step(&probe->operation, wake, 1));)
        CHECK(xrt_sched_await(scheduler, wait, &wake) == XRT_MANAGED_OK);
    CHECK(xrt_tls_read_task_finish(&probe->operation, probe->bytes, sizeof(probe->bytes),
        &probe->result) == XRT_MANAGED_OK);
    const uint8_t remaining[] = {0x42, 0, 0, 0x41};
    CHECK(probe->result.outcome == XR_OS_TLS_READ && probe->result.count == 2 &&
        !memcmp(probe->bytes, remaining, sizeof(remaining)));
}

static void check_closed_tls_read(XrtNetPoller *poller, XrtManagedHeader *owner, const XrtValuePlan *plan,
    uint64_t deadline) {
    int64_t code = -1;
    CHECK(xrt_connect_socket_last_code(owner, plan, &code) == XRT_MANAGED_OK && code == XR_NETERR_CLOSED);
    XrtTlsReadTask task = {0};
    CHECK(xrt_tls_read_task_begin(&task, poller, owner, plan, 1, deadline) == XRT_MANAGED_OK);
    CHECK(!xrt_tls_read_task_step(&task, (XrtTaskResult){0}, 1));
    XrtTlsReadResult result = {0};
    CHECK(xrt_tls_read_task_finish(&task, NULL, 0, &result) == XRT_MANAGED_OK);
    CHECK(result.outcome == XR_OS_TLS_CLOSED && !result.count);
    xrt_tls_read_task_drop(&task);
}

static void consume_tls_read(XrtNetPoller *poller, XrtManagedHeader *owner, const XrtValuePlan *plan,
    XrtBillingOwner *billing, const char *mode) {
    TlsReadProbe probe = {.mode=mode};
    atomic_init(&probe.armed, false);
    memcpy(probe.bytes, untouched_tls_buffer, sizeof(probe.bytes));
    const bool timeout = !strcmp(mode, "managed-async-timeout");
    const bool alias_close = !strcmp(mode, "managed-async-alias-close");
    const bool fail_registration = !strcmp(mode, "managed-async-register-oom");
    uint64_t deadline = operation_deadline();
    if (timeout) deadline = xr_time_monotonic_ms() + 350;
    if (alias_close) deadline = UINT64_MAX;
    CHECK(xrt_tls_read_task_begin(&probe.operation, poller, owner, plan, 0, deadline) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_tls_read_task_begin(&probe.operation, poller, owner, plan, sizeof(probe.bytes), 0) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_tls_read_task_begin(&probe.operation, poller, owner, plan, sizeof(probe.bytes), deadline) == XRT_MANAGED_OK);
    CHECK(xrt_tls_read_task_finish(&probe.operation, probe.bytes, sizeof(probe.bytes), &probe.result) == XRT_MANAGED_ARGUMENT);
    CHECK(!memcmp(probe.bytes, untouched_tls_buffer, sizeof(probe.bytes)));
    XrtTlsReadTask competing = {0};
    CHECK(xrt_tls_read_task_begin(&competing, poller, owner, plan, 1, operation_deadline()) == XRT_MANAGED_CLOSED);
    if (!strcmp(mode, "managed-async-abandon-read")) {
        xrt_tls_read_task_drop(&probe.operation);
        CHECK(!xrt_billing_finalizer_count(billing));
        check_closed_tls_read(poller, owner, plan, deadline);
        return;
    }
    XrtScheduler *scheduler = xrt_execution_tasks();
    CHECK(xrt_sched_spawn(scheduler, start_tls_read, &probe, 0, NULL, 0, &probe.consumer) == XRT_MANAGED_OK);
    const bool replies = tls_read_peer_replies(mode);
    const bool close_requested = !strcmp(mode, "managed-async-close");
    XrtTaskHandle controller = NULL;
    if (!replies && !timeout && !fail_registration)
        CHECK(xrt_sched_spawn(scheduler, start_tls_control, &probe, 0, NULL, 0, &controller) == XRT_MANAGED_OK);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(scheduler, probe.consumer, &result) == XRT_MANAGED_OK);
    CHECK(atomic_load_explicit(&probe.armed, memory_order_acquire) == !fail_registration);
    const XrOsTlsStatus status = probe.result.outcome;
    if (!strcmp(mode, "managed-async-read")) {
        CHECK(result.kind == XRT_TASK_VALUE && status == XR_OS_TLS_READ);
        check_reused_tls_read(&probe, poller, owner, plan, scheduler);
        CHECK(xrt_billing_finalizer_count(billing) == 1);
        xrt_tls_read_task_request_close(&probe.operation);
    } else {
        CHECK(!probe.result.count && !memcmp(probe.bytes, untouched_tls_buffer, sizeof(probe.bytes)));
        if (!strcmp(mode, "managed-async-eof")) {
            CHECK(result.kind == XRT_TASK_VALUE && status == XR_OS_TLS_EOF);
            CHECK(xrt_billing_finalizer_count(billing) == 1);
            xrt_tls_read_task_request_close(&probe.operation);
        } else if (!strcmp(mode, "managed-async-truncated")) {
            CHECK(result.kind == XRT_TASK_VALUE && (status == XR_OS_TLS_PROTOCOL || status == XR_OS_TLS_IO));
        } else if (timeout) {
            CHECK(result.kind == XRT_TASK_VALUE && status == XR_OS_TLS_TIMEOUT && xr_time_monotonic_ms() >= deadline);
        } else if (fail_registration) {
            CHECK(result.kind == XRT_TASK_VALUE && status == XR_OS_TLS_OOM);
        } else if (alias_close) {
            CHECK(result.kind == XRT_TASK_VALUE && status == XR_OS_TLS_CLOSED);
            CHECK(xrt_sched_await(scheduler, controller, &result) == XRT_MANAGED_OK);
            CHECK(xrt_sched_release(scheduler, controller) == XRT_MANAGED_OK);
        } else {
            CHECK(status == XR_OS_TLS_CANCELLED);
            CHECK(result.kind == (close_requested ? XRT_TASK_VALUE : XRT_TASK_CANCELLED));
            if (!close_requested) CHECK(result.source_id == 1 && probe.result.cancellation.source_id == 1);
            CHECK(xrt_sched_await(scheduler, controller, &result) == XRT_MANAGED_OK);
            CHECK(xrt_sched_release(scheduler, controller) == XRT_MANAGED_OK);
        }
    }
    CHECK(xrt_tls_stream_poll_socket(probe.operation.stream) == XR_INVALID_SOCKET);
    XrtTlsReadResult duplicate = {.outcome=XR_OS_TLS_INVALID,.count=20};
    CHECK(xrt_tls_read_task_finish(&probe.operation, probe.bytes, sizeof(probe.bytes), &duplicate) == XRT_MANAGED_ARGUMENT);
    CHECK(duplicate.outcome == XR_OS_TLS_INVALID && duplicate.count == 20);
    CHECK(!xrt_billing_finalizer_count(billing));
    CHECK(xrt_sched_release(scheduler, probe.consumer) == XRT_MANAGED_OK);
    xrt_tls_read_task_drop(&probe.operation);
    if (alias_close || fail_registration) check_closed_tls_read(poller, owner, plan, deadline);
}

typedef enum TlsHandshakeAction { KEEP_HANDSHAKE, CLOSE_HANDSHAKE, CLOSE_HANDSHAKE_ALIAS, CANCEL_HANDSHAKE } TlsHandshakeAction;

typedef struct TlsHandshakeProbe {
    XrtTlsHandshakeTask operation;
    XrtTaskHandle consumer;
    XrtManagedHeader *connection;
    const XrtValuePlan *plan;
    TlsHandshakeAction action;
    const char *notice;
    atomic_bool armed;
} TlsHandshakeProbe;

static void drop_tls_handshake(void *context) { (void)context; }

static XrtTaskStep resume_tls_handshake(void *context, XrtTaskResult wake) {
    TlsHandshakeProbe *probe = context;
    XrtTaskHandle wait = xrt_tls_handshake_task_step(&probe->operation, wake, 1);
    if (wait) {
        if (wait == XRT_TASK_PARKED)
            CHECK(atomic_load_explicit(&probe->operation.pending.stream->references, memory_order_relaxed) < 0);
        if (wait == XRT_TASK_PARKED &&
                !atomic_exchange_explicit(&probe->armed, true, memory_order_acq_rel) && probe->notice) {
            FILE *notice = fopen(probe->notice, "wb");
            CHECK(notice && fclose(notice) == 0);
        }
        return (XrtTaskStep){.wait_for=wait,.resume=resume_tls_handshake,.frame=probe,
            .drop_frame=drop_tls_handshake,.wait_source=1};
    }
    XrtManagedStatus managed;
    XrOsTlsStatus outcome;
    XrtTaskResult cancellation = {0};
    CHECK(xrt_tls_handshake_task_result(&probe->operation, &managed, &outcome, &cancellation) &&
        managed == XRT_MANAGED_OK);
    if (cancellation.kind == XRT_TASK_CANCELLED) return (XrtTaskStep){.result=cancellation};
    return (XrtTaskStep){.result={.value=outcome}};
}

static XrtTaskStep start_tls_handshake(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return resume_tls_handshake(context, (XrtTaskResult){0});
}

static XrtTaskStep control_tls_handshake(void *context, XrtTaskResult wake) {
    (void)wake;
    TlsHandshakeProbe *probe = context;
    if (!atomic_load_explicit(&probe->armed, memory_order_acquire))
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD,.resume=control_tls_handshake,.frame=probe,
            .drop_frame=drop_tls_handshake,.wait_source=1};
    xr_socket_t forbidden = XR_INVALID_SOCKET;
    XrtManagedHeader *secure = NULL;
    CHECK(!xrt_connect_socket_borrow(probe->connection, probe->plan, &forbidden));
    CHECK(xrt_connect_secure_acquire(probe->connection, probe->plan, &secure) == XRT_MANAGED_CLOSED && !secure);
    if (probe->action == CLOSE_HANDSHAKE) CHECK(xrt_tls_handshake_task_request_close(&probe->operation));
    else if (probe->action == CLOSE_HANDSHAKE_ALIAS) {
        CHECK(xrt_connect_socket_close(probe->connection, probe->plan) == XRT_MANAGED_OK);
        CHECK(xrt_connect_socket_close(probe->connection, probe->plan) == XRT_MANAGED_OK);
    } else CHECK(xrt_sched_cancel(xrt_execution_tasks(), probe->consumer, 1) == XRT_MANAGED_OK);
    return (XrtTaskStep){0};
}

static XrtTaskStep start_tls_handshake_control(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return control_tls_handshake(context, (XrtTaskResult){0});
}

static XrOsTlsStatus consume_tls_handshake(XrtNetPoller *poller, XrtTlsConnect *pending, const XrtValuePlan *plan,
    TlsHandshakeAction action, const char *notice) {
    TlsHandshakeProbe probe = {.connection=pending->upgrade.connection,.plan=plan,.action=action,.notice=notice};
    atomic_init(&probe.armed, false);
    XrtScheduler *scheduler = xrt_execution_tasks();
    CHECK(xrt_tls_connect_publish(pending) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_tls_handshake_task_adopt(&probe.operation, poller, pending, plan) == XRT_MANAGED_OK);
    CHECK(!pending->stream && !pending->upgrade.connection);
    CHECK(xrt_sched_spawn(scheduler, start_tls_handshake, &probe, 0, NULL, 0, &probe.consumer) == XRT_MANAGED_OK);
    XrtTaskHandle controller = NULL;
    if (action != KEEP_HANDSHAKE)
        CHECK(xrt_sched_spawn(scheduler, start_tls_handshake_control, &probe, 0, NULL, 0, &controller) ==
            XRT_MANAGED_OK);
    XrtManagedStatus managed;
    XrOsTlsStatus outcome;
    XrtTaskResult result = {0}, cancellation = {0};
    CHECK(xrt_sched_await(scheduler, probe.consumer, &result) == XRT_MANAGED_OK);
    CHECK(xrt_tls_handshake_task_result(&probe.operation, &managed, &outcome, &cancellation) &&
        managed == XRT_MANAGED_OK);
    CHECK(result.kind == (action == CANCEL_HANDSHAKE ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    if (notice || controller) CHECK(atomic_load_explicit(&probe.armed, memory_order_acquire));
    if (controller) {
        CHECK(xrt_sched_await(scheduler, controller, &result) == XRT_MANAGED_OK && result.kind == XRT_TASK_VALUE);
        CHECK(xrt_sched_release(scheduler, controller) == XRT_MANAGED_OK);
        CHECK(outcome == XR_OS_TLS_CANCELLED);
    }
    CHECK(!probe.operation.waiting && !probe.operation.pending.stream);
    CHECK(xrt_sched_release(scheduler, probe.consumer) == XRT_MANAGED_OK);
    xrt_tls_handshake_task_drop(&probe.operation);
    return outcome;
}

static XrtValuePlan *tls_test_class(XrtBillingOwner *billing, const XrtValuePlan *payload, uint32_t storage) {
    const size_t owner = 0;
    const XrtValuePlanSpec spec = {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),
        .owned_offsets=&owner,.owned_count=1,.element=payload,.class_storage=storage};
    XrtValuePlan *plan = NULL;
    CHECK(xrt_value_plan_new(billing, &spec, &plan) == XRT_MANAGED_OK);
    return plan;
}

static XrtValueImagePlans *tls_test_context_image(XrtBillingOwner *billing, XrtBoundClass *binding) {
    const size_t owner = 0;
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,
            .element=1,.class_storage=XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE},
    };
    const XrtValueImage image = {.types=types,.type_count=2,.owned_offsets=&owner,.owned_count=1};
    XrtValueImagePlans *plans = NULL;
    CHECK(xrt_value_image_bind(billing, &image, (XrtManagedLease){0}, &plans) == XRT_MANAGED_OK);
    CHECK(xrt_value_image_class(plans, 2, binding) == XRT_MANAGED_OK);
    return plans;
}

static XrOsTlsStatus drive_managed_stream(XrtTlsStream *stream, uint64_t deadline) {
    for (;;) {
        XrOsTlsStatus status = xrt_tls_stream_step(stream);
        if (!waiting(status)) return status;
        wait_ready(xrt_tls_stream_poll_socket(stream), status, deadline);
    }
}

/* Registration failure closes the transport immediately. Read a byte from
 * the authenticated peer before injecting it so both handshake results are observable. */
static void await_tls_registration_peer(XrtManagedHeader *owner, const XrtValuePlan *plan) {
    XrtManagedHeader *carrier = NULL;
    CHECK(xrt_connect_secure_acquire(owner, plan, &carrier) == XRT_MANAGED_OK);
    XrtTlsStream *stream = xrt_tls_stream_borrow(carrier);
    const uint64_t deadline = operation_deadline();
    CHECK(xrt_tls_stream_read(stream, 1, deadline) == XR_OS_TLS_PREPARED);
    CHECK(drive_managed_stream(stream, deadline) == XR_OS_TLS_READ);
    const uint8_t *bytes = NULL;
    size_t count = 0;
    CHECK(xrt_tls_stream_record(stream, &bytes, &count) && count == 1 && bytes[0] == 'R');
    xrt_managed_drop(carrier);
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

#include "test_tls_native_write.inc.c"

#define XR_TEST_NET_READ_INTO_TLS
#include "test_native_read_into.inc.c"
#undef XR_TEST_NET_READ_INTO_TLS

static void publish_into_tls_peer(void *context) {
    (void)context;
    FILE *notice = fopen("read-armed", "wb");
    CHECK(notice && fclose(notice) == 0);
}

static void managed_execution(void *userdata) {
    const TlsExecutionProbe *probe = userdata;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
    const XrtValuePlanSpec payload_spec = {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1};
    XrtValuePlan *payload = NULL;
    CHECK(xrt_value_plan_new(billing, &payload_spec, &payload) == XRT_MANAGED_OK);
    XrtValuePlan *connection_plan = tls_test_class(billing, payload, XR_NATIVE_DECLARATION_NET_CONN_STORAGE);
    XrtBoundClass certificate = {0}, connection = {.plan=connection_plan};
    XrtValueImagePlans *context_image = tls_test_context_image(billing, &certificate);
    XrtValuePlan *wrong = tls_test_class(billing, payload, XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE);
    xrt_value_plan_drop(payload);
    XrtManagedOps *refused = NULL;
    CHECK(xrt_tls_context_bind(billing, connection.plan, &refused) == XRT_MANAGED_ARGUMENT && !refused);
    CHECK(xrt_class_backing_bind(billing, certificate.plan, &refused) == XRT_MANAGED_ARGUMENT && !refused);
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
    if (!probe->ordinary_workers) scheduler->requested_workers = 1;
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
    const bool suspended = !strncmp(probe->mode, "managed-async-", sizeof("managed-async-") - 1);
    if (suspended || !strcmp(probe->mode, "managed-exchange"))
        CHECK(xrt_managed_publish(billing, owner) == XRT_MANAGED_OK);

    const uint64_t deadline = operation_deadline();
    XrtTlsConnectInput input = {.connection=owner,.connection_plan=connection.plan,.context=policy_owner,
        .context_plan=wrong,.peer={.hostname=probe->host,.hostname_length=strlen(probe->host),.deadline_ms=deadline}};
    XrtTlsConnect pending = {0};
    CHECK(xrt_tls_connect_begin(&input, &pending, &tls_status) == XRT_MANAGED_ARGUMENT);
    xr_socket_t raw = XR_INVALID_SOCKET;
    CHECK(xrt_connect_socket_borrow(owner, connection.plan, &raw) && raw != XR_INVALID_SOCKET);
    input.context_plan = certificate.plan;
    XrtTlsConnectInput server_input = input;
    server_input.peer = (XrOsTlsClientOptions){.deadline_ms=deadline};
    CHECK(xrt_tls_accept_begin(&server_input, &pending, &tls_status) == XRT_MANAGED_ARGUMENT && !pending.stream);
    CHECK(xrt_connect_socket_borrow(owner, connection.plan, &raw) && raw != XR_INVALID_SOCKET);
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

    XrtNetPoller *poller = NULL;
    if (suspended) CHECK(xrt_net_poller_new(scheduler, billing, &poller) == XRT_MANAGED_OK);
    if (!strcmp(probe->mode, "managed-cancel"))
        CHECK(xrt_connect_socket_close(owner, connection.plan) == XRT_MANAGED_OK);
    if (poller) tls_status = consume_tls_handshake(poller, &pending, connection.plan, KEEP_HANDSHAKE, NULL);
    else do {
        CHECK(xrt_tls_connect_step(&pending, &tls_status) == XRT_MANAGED_OK);
        if (waiting(tls_status)) wait_ready(xrt_tls_connect_poll_socket(&pending), tls_status, deadline);
    } while (waiting(tls_status));
    CHECK(!pending.upgrade.connection && !pending.stream);
    CHECK(!xrt_connect_socket_borrow(owner, connection.plan, &raw));
    if (suspended) {
        CHECK(tls_status == XR_OS_TLS_CONNECTED && xrt_billing_finalizer_count(billing) == 1);
        if (!strcmp(probe->mode, "managed-async-register-oom"))
            await_tls_registration_peer(owner, connection.plan);
        if (!strncmp(probe->mode, "managed-async-write", sizeof("managed-async-write") - 1))
            consume_tls_write(poller, owner, connection.plan, billing, probe->mode);
        else if (!strcmp(probe->mode, "managed-async-read-into"))
            check_native_read_into(owner, connection.plan, publish_into_tls_peer, NULL);
        else consume_tls_read(poller, owner, connection.plan, billing, probe->mode);
        xrt_net_poller_drop(&poller);
    } else
    if (!strcmp(probe->mode, "managed-exchange") || !strcmp(probe->mode, "managed-close")) {
        CHECK(tls_status == XR_OS_TLS_CONNECTED && xrt_billing_finalizer_count(billing) == 1);
        CHECK(xrt_connect_secure_acquire(owner, connection.plan, &alias) == XRT_MANAGED_OK);
        if (!strcmp(probe->mode, "managed-close")) {
            CHECK(xr_signed_rc_read(&owner->references) > 0 && xr_signed_rc_read(&alias->references) < 0);
            CHECK(xrt_managed_publish(billing, owner) == XRT_MANAGED_OK);
        }
        CHECK(xr_signed_rc_read(&owner->references) < 0 && xr_signed_rc_read(&alias->references) < 0);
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
    xrt_managed_ops_drop(connection.ops);
    xrt_value_image_drop(&context_image);
    xrt_value_plan_drop(connection_plan);
    xrt_value_plan_drop(wrong);
}

static void run_managed(uint16_t port, const char *host, const char *ca, const char *mode, bool ordinary_workers) {
    TlsExecutionProbe probe = {.port=port,.host=host,.ca=ca,.mode=mode,.ordinary_workers=ordinary_workers};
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
