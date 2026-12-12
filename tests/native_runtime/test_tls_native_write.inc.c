/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef struct TlsWriteProbe {
    XrtTlsWriteTask operation;
    XrtTlsWriteResult result;
    XrtTaskHandle consumer;
    const uint8_t *bytes;
    size_t length;
    atomic_bool parked;
    bool close;
} TlsWriteProbe;

static void drop_tls_write(void *context) { (void)context; }

static XrtTaskStep resume_tls_write(void *context, XrtTaskResult wake) {
    TlsWriteProbe *probe = context;
    XrtTaskHandle wait = xrt_tls_write_task_step(&probe->operation, probe->bytes, probe->length, wake, 1);
    if (wait) {
        if (wait == XRT_TASK_PARKED && !atomic_exchange_explicit(&probe->parked, true, memory_order_acq_rel)) {
            FILE *notice = fopen("write-armed", "wb");
            CHECK(notice && fclose(notice) == 0);
        }
        return (XrtTaskStep){.wait_for=wait,.resume=resume_tls_write,.frame=probe,
            .drop_frame=drop_tls_write,.wait_source=1};
    }
    CHECK(xrt_tls_write_task_finish(&probe->operation, &probe->result) == XRT_MANAGED_OK);
    if (probe->result.cancellation.kind == XRT_TASK_CANCELLED)
        return (XrtTaskStep){.result=probe->result.cancellation};
    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}};
}

static XrtTaskStep start_tls_write(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return resume_tls_write(context, (XrtTaskResult){0});
}

static XrtTaskStep control_tls_write(void *context, XrtTaskResult wake) {
    (void)wake;
    TlsWriteProbe *probe = context;
    if (!atomic_load_explicit(&probe->parked, memory_order_acquire))
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD,.resume=control_tls_write,.frame=probe,
            .drop_frame=drop_tls_write,.wait_source=1};
    if (probe->close)
        CHECK(xrt_connect_socket_close(probe->operation.connection, probe->operation.plan) == XRT_MANAGED_OK);
    else
        CHECK(xrt_sched_cancel(xrt_execution_tasks(), probe->consumer, 1) == XRT_MANAGED_OK);
    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}};
}

static XrtTaskStep start_tls_write_control(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return control_tls_write(context, (XrtTaskResult){0});
}

static void consume_tls_write(XrtNetPoller *poller, XrtManagedHeader *owner,
    const XrtValuePlan *plan, XrtBillingOwner *billing, const char *mode) {
    const bool timeout = !strcmp(mode, "managed-async-write-timeout");
    const bool close = !strcmp(mode, "managed-async-write-close");
    const bool cancel = !strcmp(mode, "managed-async-write-cancel");
    const bool interrupted = timeout || close || cancel;
    const size_t length = 16 * 1024 * 1024;
    uint8_t *bytes = malloc(length);
    CHECK(bytes);
    for (size_t i = 0; i < length; ++i) bytes[i] = (uint8_t)(i * 29u + 0x80u);
    TlsWriteProbe probe = {.bytes=bytes,.length=length,.close=close};
    atomic_init(&probe.parked, false);
    bool changed = false;
    uint64_t now = xr_time_monotonic_ms();
    CHECK(xrt_connect_socket_set_deadline(owner, plan, (int64_t)now, 0, &changed) == XRT_MANAGED_OK && changed);
    if (timeout)
        CHECK(xrt_connect_socket_set_deadline(owner, plan, (int64_t)(now + 700), 1, &changed) == XRT_MANAGED_OK && changed);
    CHECK(xrt_tls_write_task_begin(&probe.operation, poller, owner, plan, length, operation_deadline()) ==
        XRT_MANAGED_OK);
    XrtTlsReadTask competing = {0};
    CHECK(xrt_tls_read_task_begin(&competing, poller, owner, plan, 1, operation_deadline()) == XRT_MANAGED_CLOSED);
    CHECK(xrt_tls_write_task_finish(&probe.operation, &probe.result) == XRT_MANAGED_ARGUMENT);
    XrtScheduler *scheduler = xrt_execution_tasks();
    CHECK(xrt_sched_spawn(scheduler, start_tls_write, &probe, 0, NULL, 0, &probe.consumer) == XRT_MANAGED_OK);
    XrtTaskHandle controller = NULL;
    if (close || cancel)
        CHECK(xrt_sched_spawn(scheduler, start_tls_write_control, &probe, 0, NULL, 0, &controller) == XRT_MANAGED_OK);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(scheduler, probe.consumer, &result) == XRT_MANAGED_OK &&
        result.kind == (cancel ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
    if (cancel) CHECK(result.source_id == 1 && probe.result.cancellation.source_id == 1);
    if (controller) {
        CHECK(xrt_sched_await(scheduler, controller, &result) == XRT_MANAGED_OK && result.kind == XRT_TASK_VALUE);
        CHECK(xrt_sched_release(scheduler, controller) == XRT_MANAGED_OK);
    }
    CHECK(xrt_sched_release(scheduler, probe.consumer) == XRT_MANAGED_OK);
    CHECK(atomic_load_explicit(&probe.parked, memory_order_acquire));
    XrOsTlsStatus outcome = cancel ? XR_OS_TLS_CANCELLED : close ? XR_OS_TLS_CLOSED :
        timeout ? XR_OS_TLS_TIMEOUT : XR_OS_TLS_WRITTEN;
    CHECK(probe.result.outcome == outcome);
    CHECK(interrupted ? (probe.result.count > 0 && probe.result.count < length) : (probe.result.count == length));
    int64_t code = -1;
    XrNetErrorKind expected = cancel ? XR_NETERR_CANCELLED : close ? XR_NETERR_CLOSED :
        timeout ? XR_NETERR_TIMEOUT : XR_NETERR_NONE;
    CHECK(xrt_connect_socket_last_code(owner, plan, &code) == XRT_MANAGED_OK && code == expected);
    bool secure = false;
    CHECK(xrt_connect_socket_is_tls(owner, plan, &secure) == XRT_MANAGED_OK && secure);
    CHECK(xrt_tls_write_task_finish(&probe.operation, &probe.result) == XRT_MANAGED_ARGUMENT);
    xrt_tls_write_task_drop(&probe.operation);
    free(bytes);

    XrtTlsWriteTask empty = {0};
    XrtTlsWriteResult empty_result = {0};
    CHECK(xrt_tls_write_task_begin(&empty, poller, owner, plan, 0, 0) == XRT_MANAGED_OK);
    CHECK(!xrt_tls_write_task_step(&empty, NULL, 0, (XrtTaskResult){0}, 1));
    CHECK(xrt_tls_write_task_finish(&empty, &empty_result) == XRT_MANAGED_OK);
    CHECK(empty_result.outcome == (interrupted ? XR_OS_TLS_CLOSED : XR_OS_TLS_WRITTEN) && !empty_result.count);
    xrt_tls_write_task_drop(&empty);
    CHECK(xrt_billing_finalizer_count(billing) == (interrupted ? 0 : 1));
    FILE *receipt = fopen("write-settled", "wb");
    CHECK(receipt && fprintf(receipt, "%zu\n", probe.result.count) > 0 && fclose(receipt) == 0);
}
