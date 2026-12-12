/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_pipe.c - Host handles stay behind their execution's endpoint tokens
 */
#include "xnative_host_pipe.h"
#include "xnative_host_nullable.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_array_backing.h"
#include "xnative_status.h"
#include "xnative_task_record.h"
#include "xnative_values.h"
#include "xray_native_pipe.h"
#include "xray_native_runtime.h"
#include "xray_native_values.h"
#include "base/xchecks.h"
#include "os/os_pipe_owned.h"
#include "os/os_time.h"
#include <stdatomic.h>

struct XrtHostPipe {
    XrtHostPipe *next;
    int64_t first_token;
    XrOsPipeOwner owner;
    bool open[2];
};

typedef struct XrtHostPipeTransfer {
    struct XrtHostPipeTransfer *next;
    XrtHostPipes *pipes;
    XrOsIoPolicy policy;
    XrtExternalWait wait;
    XrOsPipeOperation operation;
    XrOsPipeEnd end;
    XrtTaskResult cancelled;
    XrOsIoStatus began, observed;
    XrOsPipeProgress progress;
    uint32_t source;
    atomic_uint references;
    atomic_bool revoked, notified;
    bool cancelling;
} XrtHostPipeTransfer;

static void pipe_link(XrtHostPipes *pipes, XrtHostPipe *pipe) {
    xr_lock_acquire(&pipes->lock);
    pipe->next = pipes->first;
    pipes->first = pipe;
    xr_lock_release(&pipes->lock);
}

static XrtHostPipe **pipe_find(XrtHostPipes *pipes, int64_t token) {
    XrtHostPipe **link = &pipes->first;
    while (*link && (!(*link)->first_token ||
            (token != (*link)->first_token && token != (*link)->first_token + 1)))
        link = &(*link)->next;
    return link;
}

static XrtHostPipe *pipe_find_end(XrtHostPipes *pipes, int64_t token, XrOsPipeEnd end) {
    if (token <= 0) return NULL;
    XrtHostPipe *pipe = *pipe_find(pipes, token);
    return pipe && token == pipe->first_token + (end == XR_OS_PIPE_WRITE) && pipe->open[end] ? pipe : NULL;
}

XR_FUNC XrOsIoStatus xrt_host_pipe_stdio_close(XrtHostPipeStdio *output) {
    if (!output) return XR_OS_IO_BAD_ARGUMENT;
    XrOsIoStatus status = XR_OS_IO_OK;
    for (size_t stream = 0; stream < 3; ++stream) {
        XrOsIoStatus closed = xr_os_io_pipe_end_copy_close(&output->streams[stream]);
        if (status == XR_OS_IO_OK) status = closed;
    }
    return status;
}

static XrOsIoStatus pipe_stdio_copy_locked(XrtHostPipes *pipes, const XrtHostPipeStdioRequest *request,
    XrtHostPipeStdio *output, bool *attached) {
    const XrOsPipeEnd roles[] = {XR_OS_PIPE_READ, XR_OS_PIPE_WRITE, XR_OS_PIPE_WRITE};
    XrtHostPipe *owners[3] = {0};
    for (size_t stream = 0; stream < 3; ++stream) {
        if (!request->redirected[stream]) continue;
        owners[stream] = pipe_find_end(pipes, request->tokens[stream], roles[stream]);
        if (!owners[stream]) return XR_OS_IO_OK;
    }
    for (size_t stream = 0; stream < 3; ++stream) {
        if (!owners[stream]) continue;
        XrOsIoStatus status = xr_os_io_pipe_copy_end(&owners[stream]->owner, roles[stream], &output->streams[stream]);
        if (status == XR_OS_IO_BAD_ARGUMENT) return XR_OS_IO_OK;
        if (status != XR_OS_IO_OK) return status;
    }
    *attached = true;
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xrt_host_pipe_stdio_copy(const XrtHostPipeStdioRequest *request,
    XrtHostPipeStdio *output, bool *attached, uint32_t source) {
    if (!request || !output || !attached) return XR_OS_IO_BAD_ARGUMENT;
    for (size_t stream = 0; stream < 3; ++stream)
        if (output->streams[stream].anchor || output->streams[stream].handle) return XR_OS_IO_BAD_ARGUMENT;

    if (!request->redirected[0] && !request->redirected[1] && !request->redirected[2]) {
        *attached = true;
        return XR_OS_IO_OK;
    }
    XrtValueRoot *root = xrt_execution_resource_root(source);
    XrtHostPipes *pipes = xrt_native_values_pipes(root, NULL);
    bool copied = false;
    XrOsIoStatus status = XR_OS_IO_OK;
    if (pipes) {
        /* The registry holds each verified endpoint until the OS has copied
         * it. Environment and child setup run after this hold is released. */
        xr_lock_acquire(&pipes->lock);
        status = pipe_stdio_copy_locked(pipes, request, output, &copied);
        xr_lock_release(&pipes->lock);
    }
    if (!copied) {
        XrOsIoStatus retired = xrt_host_pipe_stdio_close(output);
        if (status == XR_OS_IO_OK) status = retired;
    }
    if (status == XR_OS_IO_OK) *attached = copied;
    return status;
}

typedef struct PipeOpenControl {
    const XrtHostExecutionControl *host;
    XrtTaskResult task;
    uint32_t source;
} PipeOpenControl;

static bool pipe_open_current(void *context) {
    PipeOpenControl *control = context;
    if (xrt_sched_cancel_due(xrt_execution_tasks()) &&
        xrt_native_task_take_cancel(control->source, &control->task)) return false;
    return !control->host || control->host->current(control->host->context);
}

XR_FUNC XrtHostPipeOpenResult xrt_host_pipe_open(uint32_t source) {
    XrtValueRoot *root = xrt_execution_resource_root(source);
    if (root->implicit) return (XrtHostPipeOpenResult){0};
    PipeOpenControl control = {.host=xrt_execution_host_control(), .source=source};
    if (!pipe_open_current(&control))
        return (XrtHostPipeOpenResult){.host=XR_OS_IO_CANCELLED,.cancelled=control.task,.source=source};
    XrtBillingOwner *billing = NULL;
    XrtHostPipes *pipes = xrt_native_values_pipes(root, &billing);
    if (!pipes) {
        XrtManagedStatus prepared = xrt_native_values_prepare(root, &billing);
        if (prepared != XRT_MANAGED_OK) return (XrtHostPipeOpenResult){.managed=prepared,.source=source};
        pipes = xrt_native_values_pipes(root, NULL);
        XR_CHECK(pipes, "a prepared explicit root owns its pipe list");
    }

    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    void *memory = NULL;
    XrOsIoStatus status = policy.alloc(policy.context, sizeof(XrtHostPipe), &memory);
    if (status != XR_OS_IO_OK) return (XrtHostPipeOpenResult){.host=status,.source=source};
    int64_t token = xrt_host_token_reserve(2);
    if (!token) {
        policy.free(policy.context, memory);
        return (XrtHostPipeOpenResult){.host=XR_OS_IO_OVERFLOW,.source=source};
    }

    XrtHostPipe *pipe = memory;
    *pipe = (XrtHostPipe){0};
    bool opened = false;
    const XrOsPipeQuery query = {&control, pipe_open_current};
    status = xr_os_io_pipe_open(&policy, &query, &pipe->owner, &opened);
    if (status != XR_OS_IO_OK || !opened) {
        bool disposed = false;
        XrOsIoStatus retired = xr_os_io_pipe_dispose(&pipe->owner, &disposed);
        if (pipe->owner.state) pipe_link(pipes, pipe);
        else policy.free(policy.context, pipe);
        return (XrtHostPipeOpenResult){.host=status == XR_OS_IO_OK ? retired : status,
            .cancelled=control.task,.source=source};
    }
    pipe->first_token = token;
    pipe->open[XR_OS_PIPE_READ] = true;
    pipe->open[XR_OS_PIPE_WRITE] = true;
    pipe_link(pipes, pipe);
    return (XrtHostPipeOpenResult){.read_token=token,.write_token=token + 1};
}

XR_FUNC bool xrt_host_pipe_open_failed(const XrtHostPipeOpenResult *result) {
    if (result->cancelled.kind == XRT_TASK_CANCELLED)
        return xrt_native_task_result_status(result->cancelled, result->source) != XRT_STATUS_OK;
    if (result->managed != XRT_MANAGED_OK)
        return xrt_fail_managed(xrt_exec_current(), result->managed, result->source) != XRT_STATUS_OK;
    if (result->host != XR_OS_IO_OK)
        return xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(result->host), result->source) != XRT_STATUS_OK;
    return false;
}

XRAY_API bool xrt_native_pipe_open(int64_t *read_token, int64_t *write_token, uint32_t source) {
    XR_CHECK(read_token && write_token && read_token != write_token, "pipe output fields must be distinct");
    XrtHostPipeOpenResult result = xrt_host_pipe_open(source);
    if (xrt_host_pipe_open_failed(&result) || !result.read_token) return false;
    *read_token = result.read_token;
    *write_token = result.write_token;
    return true;
}

enum { PIPE_OPEN_MANAGED = 1, PIPE_OPEN_HOST, PIPE_OPEN_TASK_CANCELLED };

XRAY_API uint64_t xrt_native_pipe_open_checked(int64_t *read_token, int64_t *write_token,
    bool *opened, uint32_t source) {
    XR_CHECK(read_token && write_token && read_token != write_token && opened,
        "checked pipe open has distinct, verified output fields");
    XrtHostPipeOpenResult result = xrt_host_pipe_open(source);
    if (result.cancelled.kind == XRT_TASK_CANCELLED)
        return ((uint64_t)result.cancelled.source_id << 32) | PIPE_OPEN_TASK_CANCELLED;
    if (result.managed != XRT_MANAGED_OK)
        return ((uint64_t)result.source << 32) | ((uint32_t)result.managed << 8) | PIPE_OPEN_MANAGED;
    if (result.host != XR_OS_IO_OK)
        return ((uint64_t)result.source << 32) | ((uint32_t)result.host << 8) | PIPE_OPEN_HOST;
    *opened = result.read_token != 0;
    if (*opened) {
        *read_token = result.read_token;
        *write_token = result.write_token;
    }
    return 0;
}

XRAY_API void xrt_native_pipe_open_failure(uint64_t failure) {
    uint32_t source = (uint32_t)(failure >> 32), code = (uint32_t)failure >> 8;
    XrtHostPipeOpenResult result = {.source=source};
    switch (failure & 255u) {
    case PIPE_OPEN_MANAGED:
        XR_CHECK(code && code <= XRT_MANAGED_DUPLICATE_KEY, "checked pipe allocation failed");
        result.managed = (XrtManagedStatus)code;
        break;
    case PIPE_OPEN_HOST:
        XR_CHECK(code && code <= XR_OS_IO_CLOCK_FAILURE, "checked host pipe open failed");
        result.host = (XrOsIoStatus)code;
        break;
    case PIPE_OPEN_TASK_CANCELLED: {
        /* The first request fixes the scope for this task. Ordinary cleanup
         * masks delivery and does not replace that request. */
        XrtTask *task = xrt_task_current(xrt_execution_tasks());
        XR_CHECK(!code && task && task->cancel_delivered, "pipe open delivered its task cancellation");
        result.cancelled = (XrtTaskResult){.kind=XRT_TASK_CANCELLED,.source_id=source,
            .cancel_scope=task->cancel_scope};
        break;
    }
    default:
        XR_CHECK(false, "checked pipe failure has a producer");
    }
    const bool failed = xrt_host_pipe_open_failed(&result);
    XR_CHECK(failed, "the checked pipe witness carries a failure");
}

static XrOsIoStatus pipe_close_endpoint(XrtHostPipes *pipes, XrtBillingOwner *billing,
    int64_t token, const XrOsPipeEnd *required, bool *closed) {
    *closed = false;
    if (!pipes || token <= 0) return XR_OS_IO_OK;
    XrOsIoStatus status = XR_OS_IO_OK;
    xr_lock_acquire(&pipes->lock);
    XrtHostPipe **link = pipe_find(pipes, token);
    XrtHostPipe *pipe = *link;
    bool empty = false;
    if (pipe) {
        XrOsPipeEnd end = token == pipe->first_token ? XR_OS_PIPE_READ : XR_OS_PIPE_WRITE;
        if (!required || end == *required) {
            bool consumed = false;
            if (pipe->open[end]) {
                status = xr_os_io_pipe_close_end(&pipe->owner, end, &consumed);
                *closed = status == XR_OS_IO_OK && consumed;
                if (consumed) pipe->open[end] = false;
            }
            if ((!required || consumed) && !pipe->open[0] && !pipe->open[1]) {
                bool disposed = false;
                XrOsIoStatus disposal = xr_os_io_pipe_dispose(&pipe->owner, &disposed);
                if (status == XR_OS_IO_OK) status = disposal;
                empty = !pipe->owner.state;
            }
        }
        if (empty) *link = pipe->next;
    }
    xr_lock_release(&pipes->lock);
    if (empty) {
        XrOsIoPolicy policy = xrt_host_io_policy(billing);
        policy.free(policy.context, pipe);
    }
    return status;
}

XRAY_API bool xrt_native_pipe_close(int64_t token, uint32_t source) {
    XrtValueRoot *root = xrt_execution_resource_root(source);
    XrtBillingOwner *billing = NULL;
    XrtHostPipes *pipes = xrt_native_values_pipes(root, &billing);
    bool closed = false;
    (void)pipe_close_endpoint(pipes, billing, token, NULL, &closed);
    return closed;
}

static XrOsIoStatus exec_pipe_close(int64_t read_token, int64_t write_token, uint32_t source, bool *closed) {
    XrtValueRoot *root = xrt_execution_resource_root(source);
    XrtBillingOwner *billing = NULL;
    XrtHostPipes *pipes = xrt_native_values_pipes(root, &billing);
    const XrOsPipeEnd read_end = XR_OS_PIPE_READ, write_end = XR_OS_PIPE_WRITE;
    bool read_closed = true, write_closed = true;
    XrOsIoStatus read_status = read_token == -1 ? XR_OS_IO_OK :
        pipe_close_endpoint(pipes, billing, read_token, &read_end, &read_closed);
    XrOsIoStatus write_status = write_token == -1 ? XR_OS_IO_OK :
        pipe_close_endpoint(pipes, billing, write_token, &write_end, &write_closed);
    /* A fault in the first end must not prevent retiring the second. */
    *closed = read_closed && write_closed;
    return read_status == XR_OS_IO_OK ? write_status : read_status;
}

XRAY_API bool xrt_native_exec_pipe_close(int64_t read_token, int64_t write_token, uint32_t source) {
    bool closed = false;
    XrOsIoStatus failure = exec_pipe_close(read_token, write_token, source, &closed);
    if (failure != XR_OS_IO_OK) {
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(failure), source);
        return false;
    }
    return closed;
}

XRAY_API bool xrt_native_exec_pipe_close_write(int64_t write_token, uint32_t source) {
    bool closed = false;
    return exec_pipe_close(-1, write_token, source, &closed) == XR_OS_IO_OK && closed;
}

typedef struct ExecPipeOpen {
    int64_t *read_token, *write_token;
    bool *opened;
    uint32_t source;
} ExecPipeOpen;

static void exec_pipe_open(void *context) {
    ExecPipeOpen *open = context;
    const bool opened = xrt_native_pipe_open(open->read_token, open->write_token, open->source);
    if (xrt_exec_current()->status == XRT_STATUS_OK) *open->opened = opened;
}

XRAY_API uint64_t xrt_native_exec_pipe_open_checked(int64_t *read_token, int64_t *write_token,
    bool *opened, uint32_t source) {
    ExecPipeOpen open = {read_token, write_token, opened, source};
    return xrt_native_pipe_call_checked(exec_pipe_open, &open, source) ? 0 : 1;
}

XRAY_API XrtStatus xrt_native_exec_pipe_cleanup_close(int64_t read_token, int64_t write_token, uint32_t source) {
    bool closed = false;
    XrOsIoStatus failure = exec_pipe_close(read_token, write_token, source, &closed);
    return failure == XR_OS_IO_OK ? XRT_STATUS_OK : xrt_execution_pipe_cleanup_failure(xrt_host_io_failure(failure), source);
}

static void pipe_transfer_release(void *context) {
    XrtHostPipeTransfer *transfer = context;
    if (atomic_fetch_sub_explicit(&transfer->references, 1, memory_order_acq_rel) != 1) return;
    XrOsIoPolicy policy = transfer->policy;
    policy.free(policy.context, transfer);
    xrt_billing_owner_drop(policy.context);
}

static bool pipe_transfer_revoke(void *context) {
    XrtHostPipeTransfer *transfer = context;
    XrtTaskPark park = transfer->wait.park;
    /* A root handback is not guest task cancellation. Its event keeps
     * the original root epoch until the real provider notification. */
    if (park.task && !park.task->root_continuation) {
        atomic_store_explicit(&transfer->revoked, true, memory_order_release);
        xrt_sched_unpark(transfer->wait.scheduler, park);
    }
    return false;
}

static void pipe_transfer_notify(void *context) {
    XrtHostPipeTransfer *transfer = context;
    xrt_sched_external_complete(&transfer->wait);
    atomic_store_explicit(&transfer->notified, true, memory_order_release);
}

static XrOsIoStatus pipe_transfer_close_locked(XrtHostPipeTransfer *transfer) {
    bool closed = false;
    XrOsIoStatus status = xr_os_io_pipe_operation_close(&transfer->operation, &closed);
    return status == XR_OS_IO_OK && !closed ? XR_OS_IO_IO : status;
}

static XrOsIoStatus pipe_transfer_close(XrtHostPipeTransfer *transfer) {
    /* The notification has left the scheduler hold before we join with the
     * pipe list held. Another acquisition can take core then pipe list. */
    XR_CHECK(atomic_load_explicit(&transfer->notified, memory_order_acquire),
        "join a transfer only after the completion callback leaves the scheduler");
    xr_lock_acquire(&transfer->pipes->lock);
    XrOsIoStatus status = pipe_transfer_close_locked(transfer);
    if (transfer->operation.state) {
        atomic_fetch_add_explicit(&transfer->references, 1, memory_order_relaxed);
        transfer->next = transfer->pipes->retained_transfers;
        transfer->pipes->retained_transfers = transfer;
    }
    xr_lock_release(&transfer->pipes->lock);
    return status;
}

static void pipe_transfer_retire(void *context) {
    XrtHostPipeTransfer *transfer = context;
    /* Only the shutdown owner waits here. Every running task has left
     * before the scheduler retires its external producer list. */
    while (!atomic_load_explicit(&transfer->notified, memory_order_acquire)) {
        xr_lock_acquire(&transfer->pipes->lock);
        (void)xr_os_io_pipe_cancel(&transfer->operation);
        xr_lock_release(&transfer->pipes->lock);
        xr_time_sleep_ns(UINT64_C(1000000));
    }
    (void)pipe_transfer_close(transfer);
}

static XrtManagedStatus pipe_transfer_begin(XrtPipeWait *output, int64_t token,
    XrOsPipeEnd end, const uint8_t *bytes, size_t length, uint32_t source) {
    XRT_PROVEN(output && !output->request && !output->ready && !output->host_cancelled,
        "a pipe transfer starts from an empty wait");
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtBillingOwner *billing = NULL;
    XrtHostPipes *pipes = xrt_native_values_pipes(xrt_execution_resource_root(source), &billing);
    if (!pipes || token <= 0) return XRT_MANAGED_OK;
    XRT_PROVEN(scheduler, "a pipe transfer runs inside a bound execution");
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    if (control && !control->current(control->context)) {
        output->host_cancelled = true;
        return XRT_MANAGED_OK;
    }

    xrt_sched_lock(scheduler);
    xr_lock_acquire(&pipes->lock);
    XrtHostPipe *pipe = pipe_find_end(pipes, token, end);
    if (!pipe) {
        xr_lock_release(&pipes->lock);
        xrt_sched_unlock(scheduler);
        return XRT_MANAGED_OK;
    }
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    void *memory = NULL;
    XrOsIoStatus allocated = policy.alloc(policy.context, sizeof(XrtHostPipeTransfer), &memory);
    if (allocated != XR_OS_IO_OK) {
        xr_lock_release(&pipes->lock);
        xrt_sched_unlock(scheduler);
        switch (allocated) {
        case XR_OS_IO_OUT_OF_MEMORY: return XRT_MANAGED_OOM;
        case XR_OS_IO_MEMORY_LIMIT: return XRT_MANAGED_LIMIT;
        case XR_OS_IO_OVERFLOW: return XRT_MANAGED_OVERFLOW;
        /* A fixed-size request reports any other failure only after the
         * execution's billing owner has closed. */
        default: return XRT_MANAGED_CLOSED;
        }
    }
    if (!xrt_billing_owner_retain(billing)) {
        xr_lock_release(&pipes->lock);
        xrt_sched_unlock(scheduler);
        policy.free(policy.context, memory);
        return XRT_MANAGED_REFCOUNT;
    }
    XrtHostPipeTransfer *transfer = memory;
    *transfer = (XrtHostPipeTransfer){.pipes=pipes, .policy=policy, .end=end, .source=source};
    atomic_init(&transfer->references, 2);
    atomic_init(&transfer->revoked, false);
    atomic_init(&transfer->notified, false);
    XrtManagedStatus armed = xrt_sched_external_arm(scheduler, pipe_transfer_revoke, pipe_transfer_retire, transfer, &transfer->wait);
    if (armed != XRT_MANAGED_OK) {
        xr_lock_release(&pipes->lock);
        xrt_sched_unlock(scheduler);
        policy.free(policy.context, memory);
        xrt_billing_owner_drop(billing);
        return armed;
    }
    transfer->wait.release = pipe_transfer_release;
    const XrOsPipeRequest request = {.end=end, .bytes=bytes, .length=length,
        .completion={transfer, pipe_transfer_notify}};
    transfer->began = xr_os_io_pipe_begin(&pipe->owner, &request, NULL, &transfer->operation);
    if (!transfer->operation.state) pipe_transfer_notify(transfer);
    *output = (XrtPipeWait){.request=transfer, .ready=XRT_TASK_PARKED};
    xr_lock_release(&pipes->lock);
    xrt_sched_unlock(scheduler);
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_pipe_read_begin(XrtPipeWait *output,
    int64_t token, int64_t length, uint32_t source) {
    XRT_PROVEN(output && !output->request && !output->ready && !output->host_cancelled,
        "a pipe read starts from an empty wait");
    if (length < 0) return XRT_MANAGED_OK;
#if SIZE_MAX < INT64_MAX
    if ((uint64_t)length > SIZE_MAX) return XRT_MANAGED_OVERFLOW;
#endif
    return pipe_transfer_begin(output, token, XR_OS_PIPE_READ, NULL, (size_t)length, source);
}

XRAY_API XrtManagedStatus xrt_native_pipe_write_begin(XrtPipeWait *output,
    int64_t token, const XrtManagedHeader *bytes, uint32_t source) {
    XRT_PROVEN(xrt_backing_array_matches(bytes, XRT_BACKING_ARRAY_U8) &&
        ((const XrtArrayBacking *)bytes)->length <= ((const XrtArrayBacking *)bytes)->capacity,
        "a pipe write sends a byte Array");
    const XrtArrayBacking *array = (const XrtArrayBacking *)bytes;
    if (array->length > INT64_MAX) return XRT_MANAGED_OVERFLOW;
    return pipe_transfer_begin(output, token, XR_OS_PIPE_WRITE, array->elements, array->length, source);
}

XRAY_API void xrt_native_pipe_resume(XrtPipeWait *output, XrtTaskResult wake) {
    XrtHostPipeTransfer *transfer = output->request;
    XR_CHECK(transfer && output->ready, "only an owned pipe transfer may resume");
    if (wake.kind == XRT_TASK_CANCELLED) transfer->cancelled = wake;
    if (transfer->cancelled.kind != XRT_TASK_CANCELLED && xrt_sched_cancel_due(xrt_execution_tasks()))
        (void)xrt_native_task_take_cancel(transfer->source, &transfer->cancelled);
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    const bool host_cancelled = control && !control->current(control->context);
    const bool cancelled = transfer->cancelled.kind == XRT_TASK_CANCELLED || host_cancelled;
    xr_lock_acquire(&transfer->pipes->lock);
    if (transfer->operation.state && (cancelled || atomic_load_explicit(&transfer->revoked, memory_order_acquire)) &&
        !transfer->cancelling) {
        transfer->cancelling = true;
        XrOsIoStatus status = xr_os_io_pipe_cancel(&transfer->operation);
        if (transfer->observed == XR_OS_IO_OK) transfer->observed = status;
    }
    if (host_cancelled && transfer->observed == XR_OS_IO_OK) transfer->observed = XR_OS_IO_CANCELLED;
    if (transfer->operation.state) {
        XrOsIoStatus status = xr_os_io_pipe_poll(&transfer->operation, &transfer->progress);
        if (transfer->observed == XR_OS_IO_OK) transfer->observed = status;
    }
    bool ready = atomic_load_explicit(&transfer->notified, memory_order_acquire) &&
        (!transfer->operation.state || transfer->progress.terminal);
    xr_lock_release(&transfer->pipes->lock);
    output->ready = ready ? NULL : XRT_TASK_YIELD;
}

XRAY_API void xrt_native_pipe_drop(XrtPipeWait *output) {
    if (!output) return;
    XrtHostPipeTransfer *transfer = output->request;
    *output = (XrtPipeWait){0};
    if (transfer) pipe_transfer_release(transfer);
}

static XrtHostPipeTransfer *pipe_transfer_ready(XrtPipeWait *output, uint32_t source) {
    XR_CHECK(output && !output->ready, "only an available pipe transfer can publish its result");
    if (output->host_cancelled) {
        *output = (XrtPipeWait){0};
        (void)xrt_fail_status(xrt_exec_current(), XR_XIR_VALUE_CANCELLED, source);
        return NULL;
    }
    return output->request;
}

static XrOsIoStatus pipe_transfer_status(const XrtHostPipeTransfer *transfer) {
    return transfer->began != XR_OS_IO_OK ? transfer->began :
        transfer->observed != XR_OS_IO_OK ? transfer->observed : transfer->progress.status;
}

static XrOsIoStatus pipe_transfer_finish(XrtPipeWait *output, uint32_t source) {
    XrtHostPipeTransfer *transfer = output->request;
    if (!transfer) return XR_OS_IO_OK;
    XrOsIoStatus host = pipe_transfer_status(transfer);
    XrtTaskResult cancelled = transfer->cancelled;
    XrOsIoStatus retired = pipe_transfer_close(transfer);
    if (host == XR_OS_IO_OK) host = retired;
    xrt_sched_external_release(&transfer->wait);
    xrt_native_pipe_drop(output);
    if (cancelled.kind == XRT_TASK_CANCELLED) (void)xrt_native_task_result_status(cancelled, source);
    return host;
}

XRAY_API XrtManagedHeader *xrt_native_pipe_read_finish(XrtPipeWait *output, uint32_t source) {
    XrtHostPipeTransfer *transfer = pipe_transfer_ready(output, source);
    XrtValueRoot *root = xrt_value_root_active();
    XRT_PROVEN(xrt_native_values_existing_root(root) && (!transfer || transfer->end == XR_OS_PIPE_READ),
        "a pipe read finishes a read transfer inside a live root");
    XrtManagedStatus status = XRT_MANAGED_OK;
    XrtManagedHeader *made = NULL;
    if (transfer && status == XRT_MANAGED_OK && pipe_transfer_status(transfer) == XR_OS_IO_OK &&
            transfer->cancelled.kind != XRT_TASK_CANCELLED) {
        const XrtBackingTypes *types = NULL;
        status = xrt_native_values_backings(root, &types);
        if (status == XRT_MANAGED_OK)
            status = xrt_array_backing_u8_create(types, transfer->progress.bytes, transfer->progress.count,
                transfer->progress.count, &made);
    }
    /* A cancelled or failed transfer made no Array; a failed close retires
     * the one it made before reporting. */
    XrOsIoStatus host = pipe_transfer_finish(output, source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) {
        xrt_managed_drop(made);
        return NULL;
    }
    if (host != XR_OS_IO_OK) {
        xrt_managed_drop(made);
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(host), source);
        return NULL;
    }
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(made);
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return NULL;
    }
    return made;
}

typedef struct XrtPipeReadStart {
    XrtPipeWait *wait;
    int64_t token, length;
    XrtTaskResult dependency;
    uint32_t source;
} XrtPipeReadStart;

static void pipe_read_begin_turn(void *context) {
    const XrtPipeReadStart *read = context;
    if (xrt_native_task_result_status(read->dependency, read->source) ||
        xrt_native_task_checkpoint_status(read->source)) return;
    const XrtManagedStatus status = xrt_native_pipe_read_begin(read->wait, read->token, read->length, read->source);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, read->source);
}

XRAY_API bool xrt_native_pipe_read_begin_checked(XrtPipeWait *wait, int64_t token, int64_t length,
    XrtTaskResult dependency, uint32_t source) {
    if (token < 0 || length < 0) return true;
    XrtPipeReadStart read = {wait, token, length, dependency, source};
    return xrt_native_pipe_call_checked(pipe_read_begin_turn, &read, source);
}

typedef struct XrtPipeReadFinish {
    XrtPipeWait *wait;
    const XrtNativeFileResult *result;
    size_t owner_offset;
    uint32_t source;
} XrtPipeReadFinish;

/* The checked form publishes the finished read through the caller's staging
 * slot pair: the destination keeps its old owner until the new one is staged
 * and the presence tag is written in the same publication. */
static void pipe_read_finish_turn(void *context) {
    const XrtPipeReadFinish *read = context;
    XR_CHECK(read->result, "a checked pipe read requires a result location");
    const XrtHostNullableSlots slots = {read->result->frame, read->result->destination, read->result->temporary,
        read->result->offset, read->owner_offset};
    XrtManagedRoot *active = xrt_native_values_existing_root(xrt_value_root_active());
    XrtHostNullablePlaces places = {0};
    XrtManagedStatus status = active ? xrt_host_nullable_prepare(&slots, active, &places) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK && places.current && !xrt_backing_array_matches(places.current, XRT_BACKING_ARRAY_U8))
        status = XRT_MANAGED_ARGUMENT;
    /* The transfer is finished whatever the staging check said; a recorded
     * failure already owns the outcome and made no Array. */
    XrtManagedHeader *made = xrt_native_pipe_read_finish(read->wait, read->source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) {
        xrt_managed_drop(made);
        return;
    }
    const bool present = made != NULL;
    if (status == XRT_MANAGED_OK && present)
        status = xrt_managed_slot_adopt(places.temporary.frame, places.temporary.slot, &made);
    if (status == XRT_MANAGED_OK) {
        status = xrt_host_nullable_publish(&places, present);
        /* A failed move leaves the prior destination intact and the
         * adopted Array in the caller's scratch slot. */
        if (status != XRT_MANAGED_OK && present)
            XR_CHECK(xrt_managed_slot_drop(places.temporary.frame, places.temporary.slot) == XRT_MANAGED_OK,
                "a rejected Pipe read retires its staged Array");
    }
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(made);
        (void)xrt_fail_managed(xrt_exec_current(), status, read->source);
    }
}

XRAY_API bool xrt_native_pipe_read_finish_checked(XrtPipeWait *wait, const XrtNativeFileResult *result,
    size_t owner_offset, uint32_t source) {
    XrtPipeReadFinish read = {wait, result, owner_offset, source};
    return xrt_native_pipe_call_checked(pipe_read_finish_turn, &read, source);
}

XRAY_API void xrt_native_pipe_managed_pending(XrtManagedStatus status, uint32_t source) {
    XR_CHECK(status != XRT_MANAGED_OK, "Pipe cleanup carries a failed staging status");
    xrt_execution_pipe_cleanup_failure(xrt_managed_value_status(status), source);
}

XRAY_API int64_t xrt_native_pipe_write_finish(XrtPipeWait *output, uint32_t source) {
    XrtHostPipeTransfer *transfer = pipe_transfer_ready(output, source);
    if (!transfer) return -1;
    XrOsPipeEnd end = transfer->end;
    size_t count = transfer->progress.count;
    XrOsIoStatus host = pipe_transfer_finish(output, source);
    XRT_PROVEN(end == XR_OS_PIPE_WRITE, "a pipe write finishes a write transfer");
    if (xrt_exec_current()->status != XRT_STATUS_OK) return -1;
    if (host == XR_OS_IO_END) return -1;
    if (host != XR_OS_IO_OK) {
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(host), source);
        return -1;
    }
    if (count > INT64_MAX) {
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_OVERFLOW, source);
        return -1;
    }
    return (int64_t)count;
}

XR_FUNC XrOsIoStatus xrt_host_pipes_drain(XrtHostPipes *pipes, XrtBillingOwner *billing) {
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    XrOsIoStatus status = XR_OS_IO_OK;
    XrtHostPipeTransfer **pending = &pipes->retained_transfers;
    while (*pending) {
        XrtHostPipeTransfer *transfer = *pending;
        XrOsIoStatus retired = pipe_transfer_close_locked(transfer);
        if (status == XR_OS_IO_OK) status = retired;
        if (!transfer->operation.state) {
            *pending = transfer->next;
            pipe_transfer_release(transfer);
        } else {
            pending = &transfer->next;
        }
    }
    /* All runners have left. Keep only explicitly retained handles for a
     * retry, and continue retiring pipes after the first host error. */
    XrtHostPipe **link = &pipes->first;
    while (*link) {
        XrtHostPipe *pipe = *link;
        bool disposed = false;
        XrOsIoStatus result = xr_os_io_pipe_dispose(&pipe->owner, &disposed);
        if (status == XR_OS_IO_OK && (result != XR_OS_IO_OK || !disposed))
            status = result == XR_OS_IO_OK ? XR_OS_IO_IO : result;
        if (!pipe->owner.state) {
            *link = pipe->next;
            policy.free(policy.context, pipe);
        } else {
            link = &pipe->next;
        }
    }
    return status;
}
