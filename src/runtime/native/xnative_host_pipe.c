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
#include "xnative_values.h"
#include "xray_native_runtime.h"
#include "base/xchecks.h"
#include "os/os_pipe_owned.h"
#include <stdatomic.h>

struct XrtHostPipe {
    XrtHostPipe *next;
    int64_t first_token;
    XrOsPipeOwner owner;
    bool open[2];
};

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

XRAY_API bool xrt_native_pipe_open(int64_t *read_token, int64_t *write_token, uint32_t source) {
    XR_CHECK(read_token && write_token && read_token != write_token, "pipe output fields must be distinct");
    XrtValueRoot *root = xrt_execution_resource_root(source);
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    if (root->implicit || (control && !control->current(control->context))) return false;
    XrtBillingOwner *billing = NULL;
    XrtHostPipes *pipes = xrt_native_values_pipes(root, &billing);
    if (!pipes) {
        if (xrt_native_values_prepare(root, &billing) != XRT_MANAGED_OK) return false;
        pipes = xrt_native_values_pipes(root, NULL);
        XR_CHECK(pipes, "a prepared explicit root owns its pipe list");
    }

    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    void *memory = NULL;
    if (policy.alloc(policy.context, sizeof(XrtHostPipe), &memory) != XR_OS_IO_OK) return false;
    int64_t token = pipe_reserve_tokens();
    if (!token) {
        policy.free(policy.context, memory);
        return false;
    }

    XrtHostPipe *pipe = memory;
    *pipe = (XrtHostPipe){0};
    bool opened = false;
    const XrOsPipeQuery query = {control ? control->context : NULL, control ? control->current : NULL};
    XrOsIoStatus status = xr_os_io_pipe_open(&policy, control ? &query : NULL, &pipe->owner, &opened);
    if (status != XR_OS_IO_OK || !opened) {
        bool disposed = false;
        (void)xr_os_io_pipe_dispose(&pipe->owner, &disposed);
        if (pipe->owner.state) pipe_link(pipes, pipe);
        else policy.free(policy.context, pipe);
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
    XrtHostPipe **link = &pipes->first;
    while (*link && (!(*link)->first_token ||
            (token != (*link)->first_token && token != (*link)->first_token + 1)))
        link = &(*link)->next;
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

XR_FUNC XrOsIoStatus xrt_host_pipes_drain(XrtHostPipes *pipes, XrtBillingOwner *billing) {
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    XrOsIoStatus status = XR_OS_IO_OK;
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
