/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

XR_FUNC XrtManagedStatus xrt_tls_write_task_begin(XrtTlsWriteTask *task, XrtNetPoller *poller,
    XrtManagedHeader *connection, const XrtValuePlan *plan, size_t length, uint64_t deadline) {
    XRT_PROVEN(task && !task->connection && connection && connection->ops && plan,
        "a TLS write task starts empty with a connection");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = tls_wait_billing(poller, connection, plan, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!deadline) deadline = UINT64_MAX;
    XrtManagedHeader *carrier = NULL;
    status = xrt_connect_secure_write_acquire(connection, plan, &carrier, &deadline);
    if (status != XRT_MANAGED_OK) return status;
    XrtTlsStream *stream = carrier ? xrt_tls_stream_borrow(carrier) : NULL;
    XRT_PROVEN(!carrier || stream, "an encrypted connection carries a TLS stream");
    if (stream && !xrt_tls_stream_claim(stream)) {
        /* One operation at a time uses the stream; this one ends now. */
        xrt_managed_drop(carrier);
        carrier = NULL;
        stream = NULL;
        status = xrt_connect_socket_record_invalid(connection, plan);
        if (status != XRT_MANAGED_OK) return status;
    }
    if (!xrt_managed_retain(connection)) {
        if (stream) xrt_tls_stream_release_claim(stream);
        xrt_managed_drop(carrier);
        return XRT_MANAGED_REFCOUNT;
    }
    if (!xrt_billing_owner_retain(billing)) {
        if (stream) xrt_tls_stream_release_claim(stream);
        xrt_managed_drop(carrier);
        xrt_managed_drop(connection);
        return XRT_MANAGED_REFCOUNT;
    }
    *task = (XrtTlsWriteTask){.poller=poller,.wait_billing=billing,.connection=connection,.carrier=carrier,.plan=plan,
        .stream=stream,.deadline=deadline,.length=length};
    return XRT_MANAGED_OK;
}

static void tls_write_complete(XrtTlsWriteTask *task, XrOsTlsStatus outcome) {
    task->completed = true;
    task->result.outcome = outcome == XR_OS_TLS_EOF ? XR_OS_TLS_CLOSED : outcome;
    if (!task->carrier) return;
    XrNetErrorKind code;
    const bool publish = tls_io_code(task->result.outcome, &code);
    xrt_connect_secure_io_complete(task->connection, task->carrier, publish ? &code : NULL,
        xrt_tls_stream_poll_socket(task->stream) == XR_INVALID_SOCKET);
}

/* A write that stops part way closes the connection. A record in flight
 * cannot be taken back, and a cancelled task never reports how many records
 * the peer already has. Closing between two records as well keeps the result
 * independent of the moment the interruption arrives. A write that sent
 * nothing leaves the connection usable. */
static void tls_write_end(XrtTlsWriteTask *task, XrOsTlsStatus outcome) {
    const bool partial = task->result.count && task->result.count < task->length;
    if (task->record_active || partial) xrt_tls_stream_close_transport(task->stream);
    task->record_active = false;
    tls_write_complete(task, outcome);
}

XR_FUNC XrtTaskHandle xrt_tls_write_task_step(XrtTlsWriteTask *task, const uint8_t *bytes, size_t length,
    XrtTaskResult wake, uint32_t source) {
    XR_CHECK(task && task->connection && task->length == length && (bytes || !length),
        "resume the TLS writer with the same source span");
    if (task->completed) return NULL;
    tls_task_cancellation(wake, source, &task->result.cancellation);
    const bool cancelled = task->result.cancellation.kind == XRT_TASK_CANCELLED;
    XrOsTlsStatus observed = XR_OS_TLS_PREPARED;
    if (task->waiting) {
        xrt_connect_secure_io_unwatch(task->connection, task->waiting);
        if (cancelled) xrt_net_ready_cancel(task->waiting);
        if (!tls_ready_take(&task->waiting, &observed)) {
            xrt_connect_secure_io_watch(task->connection, task->carrier, task->waiting);
            return XRT_TASK_YIELD;
        }
    }
    if (cancelled) {
        tls_write_end(task, XR_OS_TLS_CANCELLED);
        return NULL;
    }
    if (!task->carrier || !xrt_connect_secure_io_lock(task->connection, task->carrier)) {
        tls_write_end(task, XR_OS_TLS_CLOSED);
        return NULL;
    }
    XrOsTlsStatus outcome = observed;
    if (observed == XR_OS_TLS_PREPARED) {
        if (!length) outcome = XR_OS_TLS_WRITTEN;
        else {
            /* Keep one plaintext record owned by the provider across retries.
             * A completed record creates a scheduling and cancellation point. */
            const size_t record_limit = 16 * 1024;
            const size_t remaining = length - task->result.count;
            if (!task->record_active)
                outcome = xrt_tls_stream_write(task->stream, bytes + task->result.count,
                    remaining < record_limit ? remaining : record_limit, task->deadline);
            if (outcome == XR_OS_TLS_PREPARED) outcome = xrt_tls_stream_step(task->stream);
            if (outcome == XR_OS_TLS_WRITTEN) {
                const uint8_t *record = NULL;
                size_t count = 0;
                XR_CHECK(xrt_tls_stream_record(task->stream, &record, &count) && !record &&
                    count && count <= remaining && count <= record_limit,
                    "OpenSSL reports the accepted bytes for the current record");
                task->result.count += count;
            }
        }
        task->record_active = outcome == XR_OS_TLS_WANT_READ || outcome == XR_OS_TLS_WANT_WRITE;
    }
    xrt_connect_secure_io_unlock(task->connection);

    if (task->record_active && observed == XR_OS_TLS_PREPARED) {
        const XrtManagedStatus armed = tls_ready_arm(task->poller, task->wait_billing, task->carrier,
            xrt_tls_stream_poll_socket(task->stream), outcome, task->deadline, &task->waiting);
        if (armed == XRT_MANAGED_OK) {
            xrt_connect_secure_io_watch(task->connection, task->carrier, task->waiting);
            return XRT_TASK_PARKED;
        }
        outcome = tls_ready_failure(armed);
    }
    if (outcome == XR_OS_TLS_WRITTEN && task->result.count < length) return XRT_TASK_YIELD;
    tls_write_end(task, outcome);
    return NULL;
}

XR_FUNC XrtManagedStatus xrt_tls_write_task_finish(XrtTlsWriteTask *task, XrtTlsWriteResult *result) {
    XRT_PROVEN(task && result, "a TLS write task delivers to a result");
    if (!task->completed || task->delivered) return XRT_MANAGED_ARGUMENT;
    *result = task->result;
    task->delivered = true;
    return XRT_MANAGED_OK;
}

XR_FUNC void xrt_tls_write_task_drop(XrtTlsWriteTask *task) {
    if (!task || !task->connection) return;
    if (!task->completed) {
        XR_CHECK(xrt_connect_socket_close(task->connection, task->plan) == XRT_MANAGED_OK,
            "abandoning a TLS write closes its authenticated connection");
        if (task->waiting) {
            xrt_connect_secure_io_unwatch(task->connection, task->waiting);
            xrt_net_ready_abandon(&task->waiting);
        }
    }
    if (task->stream) xrt_tls_stream_release_claim(task->stream);
    xrt_managed_drop(task->carrier);
    xrt_managed_drop(task->connection);
    xrt_billing_owner_drop(task->wait_billing);
    *task = (XrtTlsWriteTask){0};
}
