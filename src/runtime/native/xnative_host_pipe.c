/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_pipe.c - Host handles stay behind their execution's endpoint tokens
 */
#include "xnative_host_pipe.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_host_nullable.h"
#include "xnative_array_backing.h"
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

typedef struct XrtHostPipeRead {
    struct XrtHostPipeRead *next;
    XrtHostPipes *pipes;
    XrOsIoPolicy policy;
    XrtExternalWait wait;
    XrOsPipeOperation operation;
    XrtTaskResult cancelled;
    XrOsIoStatus began, observed;
    XrOsPipeProgress progress;
    uint32_t source;
    atomic_uint references;
    atomic_bool revoked, notified;
    bool cancelling;
} XrtHostPipeRead;

/* Tokens do not recycle even across roots, so a late close cannot identify
 * an unrelated pipe when the operating system reuses one of its handles. */
static atomic_uint_fast64_t pipe_sequence;

static int64_t pipe_reserve_tokens(void) {
    uint_fast64_t count = atomic_load_explicit(&pipe_sequence, memory_order_relaxed);
    while (count <= INT64_MAX - 2) {
        if (atomic_compare_exchange_weak_explicit(&pipe_sequence, &count, count + 2,
                memory_order_relaxed, memory_order_relaxed)) return (int64_t)count + 1;
    }
    return 0;
}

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

static _Noreturn void pipe_open_failure(const PipeOpenControl *control, XrOsIoStatus status) {
    if (control->task.kind == XRT_TASK_CANCELLED)
        xrt_native_task_check_result(control->task, control->source);
    xrt_value_failure(xrt_host_io_failure(status), control->source);
}

XRAY_API bool xrt_native_pipe_open(int64_t *read_token, int64_t *write_token, uint32_t source) {
    XR_CHECK(read_token && write_token && read_token != write_token, "pipe output fields must be distinct");
    XrtValueRoot *root = xrt_execution_resource_root(source);
    if (root->implicit) return false;
    PipeOpenControl control = {.host=xrt_execution_host_control(), .source=source};
    if (!pipe_open_current(&control)) pipe_open_failure(&control, XR_OS_IO_CANCELLED);
    XrtBillingOwner *billing = NULL;
    XrtHostPipes *pipes = xrt_native_values_pipes(root, &billing);
    if (!pipes) {
        XrtManagedStatus prepared = xrt_native_values_prepare(root, &billing);
        if (prepared != XRT_MANAGED_OK) xrt_native_managed_failure(prepared, source);
        pipes = xrt_native_values_pipes(root, NULL);
        XR_CHECK(pipes, "a prepared explicit root owns its pipe list");
    }

    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    void *memory = NULL;
    XrOsIoStatus status = policy.alloc(policy.context, sizeof(XrtHostPipe), &memory);
    if (status != XR_OS_IO_OK) pipe_open_failure(&control, status);
    int64_t token = pipe_reserve_tokens();
    if (!token) {
        policy.free(policy.context, memory);
        pipe_open_failure(&control, XR_OS_IO_OVERFLOW);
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
        if (status != XR_OS_IO_OK) pipe_open_failure(&control, status);
        if (retired != XR_OS_IO_OK) pipe_open_failure(&control, retired);
        return false;
    }
    pipe->first_token = token;
    pipe->open[XR_OS_PIPE_READ] = true;
    pipe->open[XR_OS_PIPE_WRITE] = true;
    pipe_link(pipes, pipe);
    *read_token = token;
    *write_token = token + 1;
    return true;
}

XRAY_API bool xrt_native_pipe_close(int64_t token, uint32_t source) {
    XrtValueRoot *root = xrt_execution_resource_root(source);
    XrtBillingOwner *billing = NULL;
    XrtHostPipes *pipes = xrt_native_values_pipes(root, &billing);
    if (!pipes || token <= 0) return false;

    xr_lock_acquire(&pipes->lock);
    XrtHostPipe **link = pipe_find(pipes, token);
    XrtHostPipe *pipe = *link;
    bool closed = false;
    bool empty = false;
    if (pipe) {
        XrOsPipeEnd end = token == pipe->first_token ? XR_OS_PIPE_READ : XR_OS_PIPE_WRITE;
        bool consumed = false;
        closed = pipe->open[end] && xr_os_io_pipe_close_end(&pipe->owner, end, &consumed) == XR_OS_IO_OK && consumed;
        if (closed) pipe->open[end] = false;
        if (!pipe->open[0] && !pipe->open[1]) {
            bool disposed = false;
            (void)xr_os_io_pipe_dispose(&pipe->owner, &disposed);
            empty = !pipe->owner.state;
        }
        if (empty) *link = pipe->next;
    }
    xr_lock_release(&pipes->lock);
    if (empty) {
        XrOsIoPolicy policy = xrt_host_io_policy(billing);
        policy.free(policy.context, pipe);
    }
    return closed;
}

static void pipe_read_release(void *context) {
    XrtHostPipeRead *read = context;
    if (atomic_fetch_sub_explicit(&read->references, 1, memory_order_acq_rel) != 1) return;
    XrOsIoPolicy policy = read->policy;
    policy.free(policy.context, read);
    xrt_billing_owner_drop(policy.context);
}

static bool pipe_read_revoke(void *context) {
    XrtHostPipeRead *read = context;
    XrtTaskPark park = read->wait.park;
    /* A root handback is not guest task cancellation. Its event keeps
     * the original root epoch until the real provider notification. */
    if (park.task && !park.task->root_continuation) {
        atomic_store_explicit(&read->revoked, true, memory_order_release);
        xrt_sched_unpark(read->wait.scheduler, park);
    }
    return false;
}

static void pipe_read_notify(void *context) {
    XrtHostPipeRead *read = context;
    xrt_sched_external_complete(&read->wait);
    atomic_store_explicit(&read->notified, true, memory_order_release);
}

static XrOsIoStatus pipe_read_close_locked(XrtHostPipeRead *read) {
    bool closed = false;
    XrOsIoStatus status = xr_os_io_pipe_operation_close(&read->operation, &closed);
    return status == XR_OS_IO_OK && !closed ? XR_OS_IO_IO : status;
}

static XrOsIoStatus pipe_read_close(XrtHostPipeRead *read) {
    /* The notification has left the scheduler hold before we join with the
     * pipe list held. Another acquisition can take core then pipe list. */
    XR_CHECK(atomic_load_explicit(&read->notified, memory_order_acquire),
        "join a read only after the completion callback leaves the scheduler");
    xr_lock_acquire(&read->pipes->lock);
    XrOsIoStatus status = pipe_read_close_locked(read);
    if (read->operation.state) {
        atomic_fetch_add_explicit(&read->references, 1, memory_order_relaxed);
        read->next = read->pipes->retained_reads;
        read->pipes->retained_reads = read;
    }
    xr_lock_release(&read->pipes->lock);
    return status;
}

static void pipe_read_retire(void *context) {
    XrtHostPipeRead *read = context;
    /* Only the shutdown owner waits here. Every running task has left
     * before the scheduler retires its external producer list. */
    while (!atomic_load_explicit(&read->notified, memory_order_acquire)) {
        xr_lock_acquire(&read->pipes->lock);
        (void)xr_os_io_pipe_cancel(&read->operation);
        xr_lock_release(&read->pipes->lock);
        xr_time_sleep_ns(UINT64_C(1000000));
    }
    (void)pipe_read_close(read);
}

XRAY_API XrtManagedStatus xrt_native_pipe_read_begin(XrtPipeReadWait *output,
    int64_t token, int64_t length, uint32_t source) {
    if (!output || output->request || output->ready || output->host_cancelled) return XRT_MANAGED_ARGUMENT;
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtBillingOwner *billing = NULL;
    XrtHostPipes *pipes = xrt_native_values_pipes(xrt_execution_resource_root(source), &billing);
    if (!pipes || token <= 0 || length < 0) return XRT_MANAGED_OK;
#if SIZE_MAX < INT64_MAX
    if ((uint64_t)length > SIZE_MAX) return XRT_MANAGED_OVERFLOW;
#endif
    if (!scheduler) return XRT_MANAGED_ARGUMENT;
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    if (control && !control->current(control->context)) {
        output->host_cancelled = true;
        return XRT_MANAGED_OK;
    }

    xrt_sched_lock(scheduler);
    xr_lock_acquire(&pipes->lock);
    XrtHostPipe *pipe = *pipe_find(pipes, token);
    if (!pipe || pipe->first_token != token || !pipe->open[XR_OS_PIPE_READ]) {
        xr_lock_release(&pipes->lock);
        xrt_sched_unlock(scheduler);
        return XRT_MANAGED_OK;
    }
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    void *memory = NULL;
    XrOsIoStatus allocated = policy.alloc(policy.context, sizeof(XrtHostPipeRead), &memory);
    if (allocated != XR_OS_IO_OK) {
        xr_lock_release(&pipes->lock);
        xrt_sched_unlock(scheduler);
        switch (allocated) {
        case XR_OS_IO_OUT_OF_MEMORY: return XRT_MANAGED_OOM;
        case XR_OS_IO_MEMORY_LIMIT: return XRT_MANAGED_LIMIT;
        case XR_OS_IO_OVERFLOW: return XRT_MANAGED_OVERFLOW;
        default: return XRT_MANAGED_ARGUMENT;
        }
    }
    if (!xrt_billing_owner_retain(billing)) {
        xr_lock_release(&pipes->lock);
        xrt_sched_unlock(scheduler);
        policy.free(policy.context, memory);
        return XRT_MANAGED_REFCOUNT;
    }
    XrtHostPipeRead *read = memory;
    *read = (XrtHostPipeRead){.pipes=pipes, .policy=policy, .source=source};
    atomic_init(&read->references, 2);
    atomic_init(&read->revoked, false);
    atomic_init(&read->notified, false);
    XrtManagedStatus armed = xrt_sched_external_arm(scheduler, pipe_read_revoke, pipe_read_retire, read, &read->wait);
    if (armed != XRT_MANAGED_OK) {
        xr_lock_release(&pipes->lock);
        xrt_sched_unlock(scheduler);
        policy.free(policy.context, memory);
        xrt_billing_owner_drop(billing);
        return armed;
    }
    read->wait.release = pipe_read_release;
    const XrOsPipeRequest request = {.end=XR_OS_PIPE_READ, .length=(size_t)length,
        .completion={read, pipe_read_notify}};
    read->began = xr_os_io_pipe_begin(&pipe->owner, &request, NULL, &read->operation);
    if (!read->operation.state) pipe_read_notify(read);
    *output = (XrtPipeReadWait){.request=read, .ready=XRT_TASK_PARKED};
    xr_lock_release(&pipes->lock);
    xrt_sched_unlock(scheduler);
    return XRT_MANAGED_OK;
}

XRAY_API void xrt_native_pipe_read_resume(XrtPipeReadWait *output, XrtTaskResult wake) {
    XrtHostPipeRead *read = output->request;
    XR_CHECK(read && output->ready, "only an owned pipe read may resume");
    if (wake.kind == XRT_TASK_CANCELLED) read->cancelled = wake;
    if (read->cancelled.kind != XRT_TASK_CANCELLED && xrt_sched_cancel_due(xrt_execution_tasks()))
        (void)xrt_native_task_take_cancel(read->source, &read->cancelled);
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    const bool host_cancelled = control && !control->current(control->context);
    const bool cancelled = read->cancelled.kind == XRT_TASK_CANCELLED || host_cancelled;
    xr_lock_acquire(&read->pipes->lock);
    if (read->operation.state && (cancelled || atomic_load_explicit(&read->revoked, memory_order_acquire)) &&
        !read->cancelling) {
        read->cancelling = true;
        XrOsIoStatus status = xr_os_io_pipe_cancel(&read->operation);
        if (read->observed == XR_OS_IO_OK) read->observed = status;
    }
    if (host_cancelled && read->observed == XR_OS_IO_OK) read->observed = XR_OS_IO_CANCELLED;
    if (read->operation.state) {
        XrOsIoStatus status = xr_os_io_pipe_poll(&read->operation, &read->progress);
        if (read->observed == XR_OS_IO_OK) read->observed = status;
    }
    bool ready = atomic_load_explicit(&read->notified, memory_order_acquire) &&
        (!read->operation.state || read->progress.terminal);
    xr_lock_release(&read->pipes->lock);
    output->ready = ready ? NULL : XRT_TASK_YIELD;
}

XRAY_API void xrt_native_pipe_read_drop(XrtPipeReadWait *output) {
    if (!output) return;
    XrtHostPipeRead *read = output->request;
    *output = (XrtPipeReadWait){0};
    if (read) pipe_read_release(read);
}

XRAY_API void xrt_native_pipe_read_finish(XrtPipeReadWait *output, const XrtNativeFileResult *result,
    size_t temporary_owner_offset, uint32_t source) {
    XR_CHECK(output && !output->ready && result, "only an available pipe read can publish its result");
    if (output->host_cancelled) {
        *output = (XrtPipeReadWait){0};
        xrt_value_failure(XR_XIR_VALUE_CANCELLED, source);
    }
    const XrtHostNullableSlots slots = {result->frame, result->destination, result->temporary,
        result->offset, temporary_owner_offset};
    XrtValueRoot *root = xrt_value_root_active();
    XrtManagedRoot *active = xrt_native_values_existing_root(root);
    XrtHostNullablePlaces places;
    XrtManagedStatus status = active ? xrt_host_nullable_prepare(&slots, active, &places) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK && places.current && !xrt_backing_array_matches(places.current, XRT_BACKING_ARRAY_U8))
        status = XRT_MANAGED_ARGUMENT;
    bool present = false;
    XrOsIoStatus host = XR_OS_IO_OK;
    XrtTaskResult cancelled = {0};
    XrtHostPipeRead *read = output->request;
    if (read) {
        cancelled = read->cancelled;
        host = read->began != XR_OS_IO_OK ? read->began :
            read->observed != XR_OS_IO_OK ? read->observed : read->progress.status;
        if (status == XRT_MANAGED_OK && host == XR_OS_IO_OK && cancelled.kind != XRT_TASK_CANCELLED) {
            const XrtBackingTypes *types = NULL;
            status = xrt_native_values_backings(root, &types);
            if (status == XRT_MANAGED_OK)
                status = xrt_array_backing_u8_create(places.temporary.frame, places.temporary.slot,
                    types, read->progress.bytes, read->progress.count, read->progress.count);
            present = status == XRT_MANAGED_OK;
        }
        XrOsIoStatus retired = pipe_read_close(read);
        if (host == XR_OS_IO_OK) host = retired;
        xrt_sched_external_release(&read->wait);
        xrt_native_pipe_read_drop(output);
    }
    if (cancelled.kind == XRT_TASK_CANCELLED) xrt_native_task_check_result(cancelled, source);
    if (host != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(host), source);
    if (status == XRT_MANAGED_OK) status = xrt_host_nullable_publish(&places, present);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XR_FUNC XrOsIoStatus xrt_host_pipes_drain(XrtHostPipes *pipes, XrtBillingOwner *billing) {
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    XrOsIoStatus status = XR_OS_IO_OK;
    XrtHostPipeRead **reading = &pipes->retained_reads;
    while (*reading) {
        XrtHostPipeRead *read = *reading;
        XrOsIoStatus retired = pipe_read_close_locked(read);
        if (status == XR_OS_IO_OK) status = retired;
        if (!read->operation.state) {
            *reading = read->next;
            pipe_read_release(read);
        } else {
            reading = &read->next;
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
