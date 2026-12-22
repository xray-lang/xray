/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_tls_task.h"
#include "base/xchecks.h"
#include "base/xsigned_rc.h"
#include "xnative_managed.h"
#include "xnative_values.h"
#include "xnative_task_record.h"
#include <string.h>

static bool tls_poll_retain(void *context) {
    XrtManagedHeader *guard = context;
    return xr_signed_rc_retain_published_leaf(&guard->references);
}

static void tls_poll_drop(void *context) {
    xrt_managed_drop(context);
}

/* The transport and its retirement charge stay with the connection. Readiness
 * records are allocated by the task that performs the handshake or I/O. */
static XrtManagedStatus tls_wait_billing(XrtNetPoller *poller, XrtManagedHeader *connection,
    const XrtValuePlan *plan, XrtBillingOwner **out) {
    XrtBillingOwner *billing = NULL;
    XrtValueRoot *active = xrt_value_root_active();
    XRT_PROVEN(active, "a TLS task prepares a wait inside a bound execution");
    XrtManagedStatus status = xrt_native_values_prepare(active, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_connect_io_billing(connection, plan, billing) ||
            !xrt_net_poller_matches(poller, xrt_execution_tasks(), billing)) return XRT_MANAGED_ARGUMENT;
    *out = billing;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus tls_ready_arm(XrtNetPoller *poller, XrtBillingOwner *billing, XrtManagedHeader *guard, xr_socket_t descriptor,
    XrOsTlsStatus want, uint64_t deadline, XrtNetReadiness **empty) {
    const XrtNetReadyOwner owner = {billing, guard, tls_poll_retain, tls_poll_drop};
    return xrt_net_ready_arm(poller, owner, descriptor, want == XR_OS_TLS_WANT_WRITE, deadline, empty);
}

static bool tls_ready_take(XrtNetReadiness **waiting, XrOsTlsStatus *out) {
    XrtNetReadyStatus observed;
    if (!xrt_net_ready_take(waiting, &observed)) return false;
    switch (observed) {
    case XRT_NET_READY: *out = XR_OS_TLS_PREPARED; break;
    case XRT_NET_READY_TIMEOUT: *out = XR_OS_TLS_TIMEOUT; break;
    case XRT_NET_READY_CANCELLED: *out = XR_OS_TLS_CANCELLED; break;
    case XRT_NET_READY_OOM: *out = XR_OS_TLS_OOM; break;
    case XRT_NET_READY_LIMIT: *out = XR_OS_TLS_LIMIT; break;
    case XRT_NET_READY_OVERFLOW: *out = XR_OS_TLS_OVERFLOW; break;
    case XRT_NET_READY_IO: *out = XR_OS_TLS_IO; break;
    default:
        XRT_PROVEN(false, "the poller reports a known readiness outcome");
        XR_UNREACHABLE();
    }
    return true;
}

static XrOsTlsStatus tls_ready_failure(XrtManagedStatus status) {
    switch (status) {
    case XRT_MANAGED_OOM: return XR_OS_TLS_OOM;
    case XRT_MANAGED_LIMIT: return XR_OS_TLS_LIMIT;
    case XRT_MANAGED_OVERFLOW: return XR_OS_TLS_OVERFLOW;
    default: return XR_OS_TLS_IO;
    }
}

static void tls_task_cancellation(XrtTaskResult wake, uint32_t source, XrtTaskResult *owned) {
    if (wake.kind == XRT_TASK_CANCELLED) *owned = wake;
    if (owned->kind != XRT_TASK_CANCELLED && xrt_sched_cancel_due(xrt_execution_tasks()))
        (void)xrt_native_task_take_cancel(source, owned);
}

XR_FUNC XrtManagedStatus xrt_tls_handshake_task_adopt(XrtTlsHandshakeTask *task, XrtNetPoller *poller,
    XrtTlsConnect *prepared, const XrtValuePlan *connection_plan) {
    XRT_PROVEN(task && !task->poller && prepared && prepared->upgrade.connection &&
        xrt_class_backing_matches(prepared->upgrade.connection, connection_plan),
        "a TLS handshake task adopts a prepared connection once");
    if (!prepared->deadline_ms || !xrt_tls_stream_borrow(prepared->stream)) return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = tls_wait_billing(poller, prepared->upgrade.connection, connection_plan, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    *task = (XrtTlsHandshakeTask){.poller=poller,.wait_billing=billing,.pending=*prepared,.connection_plan=connection_plan};
    xr_lock_init(&task->hold);
    *prepared = (XrtTlsConnect){0};
    return XRT_MANAGED_OK;
}

static XrtTaskHandle handshake_task_step(XrtTlsHandshakeTask *task, XrtTaskResult wake, uint32_t source) {
    if (task->completed) return NULL;
    tls_task_cancellation(wake, source, &task->cancellation);
    const bool cancelled = task->closing || task->cancellation.kind == XRT_TASK_CANCELLED;
    if (cancelled) xrt_net_ready_cancel(task->waiting);
    XrOsTlsStatus observed = XR_OS_TLS_PREPARED;
    if (task->waiting) {
        xrt_connect_secure_io_unwatch(task->pending.upgrade.connection, task->waiting);
        if (!tls_ready_take(&task->waiting, &observed)) {
            xrt_connect_upgrade_watch(&task->pending.upgrade, task->waiting);
            return XRT_TASK_YIELD;
        }
    }
    if (cancelled) task->outcome = XR_OS_TLS_CANCELLED;
    else if (observed != XR_OS_TLS_PREPARED && observed != XR_OS_TLS_TIMEOUT) task->outcome = observed;
    else {
        /* The task owns the staged descriptor. A concurrent close only
         * revokes the NetConn alias while OpenSSL verifies the peer. */
        xr_lock_release(&task->hold);
        const XrOsTlsStatus verified = xrt_tls_connect_advance(&task->pending);
        xr_lock_acquire(&task->hold);
        task->outcome = task->closing ? XR_OS_TLS_CANCELLED : verified;
        if (task->outcome == XR_OS_TLS_WANT_READ || task->outcome == XR_OS_TLS_WANT_WRITE) {
            XrtManagedStatus armed = tls_ready_arm(task->poller, task->wait_billing, task->pending.stream,
                xrt_tls_connect_poll_socket(&task->pending),
                task->outcome, task->pending.deadline_ms, &task->waiting);
            if (armed == XRT_MANAGED_OK) {
                xrt_connect_upgrade_watch(&task->pending.upgrade, task->waiting);
                return XRT_TASK_PARKED;
            }
            task->outcome = tls_ready_failure(armed);
        } else if (task->outcome == XR_OS_TLS_CONNECTED) {
            tls_task_cancellation((XrtTaskResult){0}, source, &task->cancellation);
            if (task->cancellation.kind == XRT_TASK_CANCELLED) task->outcome = XR_OS_TLS_CANCELLED;
            else {
                task->status = xrt_tls_connect_publish(&task->pending);
                if (task->status == XRT_MANAGED_CLOSED) {
                    task->outcome = XR_OS_TLS_CANCELLED;
                    task->status = XRT_MANAGED_OK;
                }
            }
        }
    }
    xrt_tls_connect_fail(&task->pending, task->outcome);
    task->completed = true;
    return NULL;
}

XR_FUNC XrtTaskHandle xrt_tls_handshake_task_step(XrtTlsHandshakeTask *task, XrtTaskResult wake, uint32_t source) {
    XR_CHECK(task && task->poller, "resume an owned TLS handshake");
    xr_lock_acquire(&task->hold);
    XrtTaskHandle wait = handshake_task_step(task, wake, source);
    xr_lock_release(&task->hold);
    return wait;
}

XR_FUNC bool xrt_tls_handshake_task_request_close(XrtTlsHandshakeTask *task) {
    XR_CHECK(task && task->poller, "close through an owned TLS handshake");
    xr_lock_acquire(&task->hold);
    const bool accepted = !task->completed;
    if (accepted && !task->closing) {
        task->closing = true;
        XR_CHECK(xrt_connect_socket_close(task->pending.upgrade.connection, task->connection_plan) == XRT_MANAGED_OK,
            "the close request carries the authenticated handshake connection");
        xrt_net_ready_cancel(task->waiting);
    }
    xr_lock_release(&task->hold);
    return accepted;
}

XR_FUNC bool xrt_tls_handshake_task_result(XrtTlsHandshakeTask *task, XrtManagedStatus *status,
    XrOsTlsStatus *outcome, XrtTaskResult *cancelled) {
    if (!task || !task->poller || !status || !outcome || !cancelled) return false;
    xr_lock_acquire(&task->hold);
    const bool completed = task->completed;
    if (completed) {
        *status = task->status;
        *outcome = task->outcome;
        *cancelled = task->cancellation;
    }
    xr_lock_release(&task->hold);
    return completed;
}

XR_FUNC void xrt_tls_handshake_task_drop(XrtTlsHandshakeTask *task) {
    if (!task || !task->poller) return;
    if (task->waiting) {
        xrt_connect_secure_io_unwatch(task->pending.upgrade.connection, task->waiting);
        xrt_net_ready_abandon(&task->waiting);
    }
    xrt_tls_connect_drop(&task->pending);
    xrt_billing_owner_drop(task->wait_billing);
    *task = (XrtTlsHandshakeTask){0};
}

static bool tls_io_code(XrOsTlsStatus outcome, XrNetErrorKind *code) {
    switch (outcome) {
    case XR_OS_TLS_READ: case XR_OS_TLS_WRITTEN: case XR_OS_TLS_EOF: *code = XR_NETERR_NONE; break;
    case XR_OS_TLS_TIMEOUT: *code = XR_NETERR_TIMEOUT; break;
    case XR_OS_TLS_CLOSED: *code = XR_NETERR_CLOSED; break;
    case XR_OS_TLS_CANCELLED: *code = XR_NETERR_CANCELLED; break;
    case XR_OS_TLS_PROTOCOL: case XR_OS_TLS_VERIFY: case XR_OS_TLS_CONFIG: *code = XR_NETERR_TLS; break;
    case XR_OS_TLS_IO: *code = XR_NETERR_IO; break;
    default: return false;
    }
    return true;
}

static void tls_read_record_outcome(XrtTlsReadTask *task) {
    XrNetErrorKind code;
    const bool report = tls_io_code(task->outcome, &code);
    xrt_connect_secure_io_complete(task->connection, task->carrier, report ? &code : NULL,
        xrt_tls_stream_poll_socket(task->stream) == XR_INVALID_SOCKET);
}

XR_FUNC XrtManagedStatus xrt_tls_read_task_begin(XrtTlsReadTask *task, XrtNetPoller *poller,
    XrtManagedHeader *connection, const XrtValuePlan *plan, size_t maximum, uint64_t deadline) {
    XRT_PROVEN(task && !task->connection && connection && connection->ops && plan,
        "a TLS read task starts empty with a connection");
    if (!maximum || !deadline) return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = tls_wait_billing(poller, connection, plan, &billing);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *carrier = NULL;
    status = xrt_connect_secure_read_acquire(connection, plan, &carrier, &deadline);
    if (status != XRT_MANAGED_OK) return status;
    XrtTlsStream *stream = NULL;
    if (carrier) {
        stream = xrt_tls_stream_borrow(carrier);
        XRT_PROVEN(stream, "an encrypted connection carries a TLS stream");
        if (!xrt_tls_stream_claim(stream)) {
            /* One operation at a time uses the stream; this one ends now. */
            xrt_managed_drop(carrier);
            carrier = NULL;
            stream = NULL;
            status = xrt_connect_socket_record_invalid(connection, plan);
            if (status != XRT_MANAGED_OK) return status;
        }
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
    *task = (XrtTlsReadTask){.poller=poller,.wait_billing=billing,.connection=connection,.carrier=carrier,.plan=plan,
        .stream=stream,.deadline=deadline};
    xr_lock_init(&task->hold);
    task->outcome = XR_OS_TLS_CLOSED;
    if (stream && xrt_connect_secure_io_lock(connection, carrier)) {
        task->outcome = xrt_tls_stream_read(stream, maximum, deadline);
        xrt_connect_secure_io_unlock(connection);
    }
    task->completed = task->outcome != XR_OS_TLS_PREPARED;
    if (stream && task->completed) tls_read_record_outcome(task);
    return XRT_MANAGED_OK;
}

/* Call with the read owner held, after the readiness owner has left. */
static void read_task_stop(XrtTlsReadTask *task, XrOsTlsStatus outcome) {
    (void)xrt_tls_stream_cancel(task->stream);
    task->outcome = outcome;
    task->completed = true;
}

XR_FUNC XrtTaskHandle xrt_tls_read_task_step(XrtTlsReadTask *task, XrtTaskResult wake, uint32_t source) {
    XR_CHECK(task && task->connection, "resume an owned TLS read");
    xr_lock_acquire(&task->hold);
    if (task->completed) {
        xr_lock_release(&task->hold);
        return NULL;
    }
    tls_task_cancellation(wake, source, &task->cancellation);
    const bool cancelled = task->closing || task->cancellation.kind == XRT_TASK_CANCELLED;
    XrOsTlsStatus observed = XR_OS_TLS_PREPARED;
    if (task->waiting) {
        xrt_connect_secure_io_unwatch(task->connection, task->waiting);
        if (cancelled) xrt_net_ready_cancel(task->waiting);
        if (!tls_ready_take(&task->waiting, &observed)) {
            xrt_connect_secure_io_watch(task->connection, task->carrier, task->waiting);
            xr_lock_release(&task->hold);
            return XRT_TASK_YIELD;
        }
    }
    XrtTaskHandle wait = NULL;
    if (cancelled) read_task_stop(task, XR_OS_TLS_CANCELLED);
    else if (!xrt_connect_secure_io_lock(task->connection, task->carrier))
        read_task_stop(task, XR_OS_TLS_CLOSED);
    else {
        if (observed != XR_OS_TLS_PREPARED && observed != XR_OS_TLS_TIMEOUT) read_task_stop(task, observed);
        else task->outcome = xrt_tls_stream_step(task->stream);
        xrt_connect_secure_io_unlock(task->connection);
        if (task->outcome == XR_OS_TLS_WANT_READ || task->outcome == XR_OS_TLS_WANT_WRITE) {
            XrtManagedStatus armed = tls_ready_arm(task->poller, task->wait_billing, task->carrier,
                xrt_tls_stream_poll_socket(task->stream),
                task->outcome, task->deadline, &task->waiting);
            if (armed == XRT_MANAGED_OK) {
                xrt_connect_secure_io_watch(task->connection, task->carrier, task->waiting);
                wait = XRT_TASK_PARKED;
            } else read_task_stop(task, tls_ready_failure(armed));
        } else task->completed = true;
    }
    if (task->completed) tls_read_record_outcome(task);
    xr_lock_release(&task->hold);
    return wait;
}

XR_FUNC void xrt_tls_read_task_request_close(XrtTlsReadTask *task) {
    XR_CHECK(task && task->connection, "request close through the live TLS operation");
    xr_lock_acquire(&task->hold);
    task->closing = true;
    XR_CHECK(xrt_connect_socket_close(task->connection, task->plan) == XRT_MANAGED_OK,
        "the close request carries the authenticated connection plan");
    if (task->completed) xrt_tls_stream_close_transport(task->stream);
    else xrt_net_ready_cancel(task->waiting);
    xr_lock_release(&task->hold);
}

XR_FUNC XrtManagedStatus xrt_tls_read_task_finish(XrtTlsReadTask *task, uint8_t *destination,
    size_t capacity, XrtTlsReadResult *output) {
    XRT_PROVEN(task && task->connection && (destination || !capacity) && output,
        "a TLS read result is delivered from a live task into a span and an output");
    xr_lock_acquire(&task->hold);
    XRT_PROVEN(task->completed && !task->delivered, "a TLS read delivers its completed result once");
    XrtTlsReadResult result = {.outcome=task->outcome,.cancellation=task->cancellation};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (result.outcome == XR_OS_TLS_READ) {
        const uint8_t *record = NULL;
        const bool held = xrt_tls_stream_record(task->stream, &record, &result.count);
        XRT_PROVEN(held && record && result.count, "a successful TLS read holds a nonempty record");
        if (result.count > capacity) status = XRT_MANAGED_BOUNDS;
        else memcpy(destination, record, result.count);
    }
    if (status == XRT_MANAGED_OK) {
        *output = result;
        task->delivered = true;
    }
    xr_lock_release(&task->hold);
    return status;
}

XR_FUNC void xrt_tls_read_task_drop(XrtTlsReadTask *task) {
    if (!task || !task->connection) return;
    if (task->waiting) {
        XR_CHECK(xrt_connect_socket_close(task->connection, task->plan) == XRT_MANAGED_OK,
            "an abandoned read revokes its authenticated connection");
        xrt_connect_secure_io_unwatch(task->connection, task->waiting);
        xrt_net_ready_abandon(&task->waiting);
    } else if (!task->completed) {
        read_task_stop(task, XR_OS_TLS_CLOSED);
        tls_read_record_outcome(task);
    }
    if (task->stream) xrt_tls_stream_release_claim(task->stream);
    xrt_managed_drop(task->carrier);
    xrt_managed_drop(task->connection);
    xrt_billing_owner_drop(task->wait_billing);
    *task = (XrtTlsReadTask){0};
}

#include "xnative_tls_write_task.inc.c"
