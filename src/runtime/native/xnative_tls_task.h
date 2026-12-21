/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_TLS_TASK_H
#define XNATIVE_TLS_TASK_H

#include "xnative_tls_client.h"
#include "xnative_net_ready.h"
#include "os/os_lock.h"

typedef struct XrtTlsHandshakeTask {
    xr_lock_t hold;
    XrtNetPoller *poller;
    XrtBillingOwner *wait_billing;
    XrtNetReadiness *waiting;
    XrtTlsConnect pending;
    const XrtValuePlan *connection_plan;
    XrtTaskResult cancellation;
    XrtManagedStatus status;
    XrOsTlsStatus outcome;
    bool closing, completed;
} XrtTlsHandshakeTask;

/* This moves the exclusive client or server handshake to the task only
 * after an exact connection, poller and billing domain check. */
XR_FUNC XrtManagedStatus xrt_tls_handshake_task_adopt(XrtTlsHandshakeTask *, XrtNetPoller *,
    XrtTlsConnect *, const XrtValuePlan *);
XR_FUNC XrtTaskHandle xrt_tls_handshake_task_step(XrtTlsHandshakeTask *, XrtTaskResult wake, uint32_t source);
/* A true request revokes the original alias. Readiness and transport retire
 * before task result acknowledges the aborted handshake. */
XR_FUNC bool xrt_tls_handshake_task_request_close(XrtTlsHandshakeTask *);
XR_FUNC bool xrt_tls_handshake_task_result(XrtTlsHandshakeTask *, XrtManagedStatus *, XrOsTlsStatus *, XrtTaskResult *);
XR_FUNC void xrt_tls_handshake_task_drop(XrtTlsHandshakeTask *);

/* Keep this private receiver alive until both the close requester and the
 * reading task have left. The TLS caller transfers exclusive I/O to read. */
typedef struct XrtTlsReadTask {
    xr_lock_t hold;
    XrtNetPoller *poller;
    XrtBillingOwner *wait_billing;
    XrtNetReadiness *waiting;
    XrtManagedHeader *connection, *carrier;
    const XrtValuePlan *plan;
    XrtTlsStream *stream;
    XrtTaskResult cancellation;
    uint64_t deadline;
    XrOsTlsStatus outcome;
    bool closing, completed, delivered;
} XrtTlsReadTask;

typedef struct XrtTlsReadResult {
    XrOsTlsStatus outcome;
    size_t count;
    XrtTaskResult cancellation;
} XrtTlsReadResult;

XR_FUNC XrtManagedStatus xrt_tls_read_task_begin(XrtTlsReadTask *, XrtNetPoller *, XrtManagedHeader *,
    const XrtValuePlan *, size_t maximum, uint64_t deadline);
/* Returns PARKED for a genuine descriptor registration, YIELD while its
 * provider is leaving delivery, or NULL after terminal acknowledgement. */
XR_FUNC XrtTaskHandle xrt_tls_read_task_step(XrtTlsReadTask *, XrtTaskResult wake, uint32_t source);
/* Request abort through the original connection. The reading task's
 * terminal acknowledgement retires the transport and all readiness. */
XR_FUNC void xrt_tls_read_task_request_close(XrtTlsReadTask *);
/* Synchronously copy a terminal read into the caller's reserved writable span.
 * The provider holds no destination pointer during suspension. Failure preserves
 * the span and result, and an undersized span may retry the same record. */
XR_FUNC XrtManagedStatus xrt_tls_read_task_finish(XrtTlsReadTask *, uint8_t *, size_t, XrtTlsReadResult *);
/* The caller has observed completion, or execution shutdown has retired
 * external waits. It has also excluded any competing close requester. */
XR_FUNC void xrt_tls_read_task_drop(XrtTlsReadTask *);

typedef struct XrtTlsWriteResult {
    XrOsTlsStatus outcome;
    size_t count;
    XrtTaskResult cancellation;
} XrtTlsWriteResult;

/* One task owns the TLS claim. It borrows the original bytes for each step and
 * the OS provider owns the current record while waiting for readiness. A write
 * that sent something and then stops early closes the connection. */
typedef struct XrtTlsWriteTask {
    XrtNetPoller *poller;
    XrtBillingOwner *wait_billing;
    XrtNetReadiness *waiting;
    XrtManagedHeader *connection, *carrier;
    const XrtValuePlan *plan;
    XrtTlsStream *stream;
    uint64_t deadline;
    size_t length;
    XrtTlsWriteResult result;
    bool record_active, completed, delivered;
} XrtTlsWriteTask;

XR_FUNC XrtManagedStatus xrt_tls_write_task_begin(XrtTlsWriteTask *, XrtNetPoller *, XrtManagedHeader *,
    const XrtValuePlan *, size_t length, uint64_t deadline);
XR_FUNC XrtTaskHandle xrt_tls_write_task_step(XrtTlsWriteTask *, const uint8_t *, size_t length,
    XrtTaskResult wake, uint32_t source);
XR_FUNC XrtManagedStatus xrt_tls_write_task_finish(XrtTlsWriteTask *, XrtTlsWriteResult *);
XR_FUNC void xrt_tls_write_task_drop(XrtTlsWriteTask *);

#endif
