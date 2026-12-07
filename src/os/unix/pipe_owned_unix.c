/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * pipe_owned_unix.c - Ownership and synchronous borrowing of pipe endpoints
 */
#include "../os_pipe_owned.h"
#include "../os_pipe.h"
#include "../../base/xio_policy.inc.h"

typedef struct OwnedPipe {
    XrOsPipeOwner *anchor;
    XrOsIoPolicy memory;
    XrPipeHandle ends[2];
} OwnedPipe;

static OwnedPipe *owned_pipe_state(XrOsPipeOwner *owner) {
    OwnedPipe *state = owner ? owner->state : NULL;
    return state && state->anchor == owner && !owner->busy ? state : NULL;
}

static bool owned_pipe_end_valid(XrOsPipeEnd end) {
    return end == XR_OS_PIPE_READ || end == XR_OS_PIPE_WRITE;
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_open(const XrOsIoPolicy *memory, const XrOsPipeQuery *query,
    XrOsPipeOwner *owner, bool *opened) {
    if (!io_policy_valid(memory) || !owner || owner->state || owner->busy || !opened ||
        (query && !query->current)) return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    XrOsIoStatus status = XR_OS_IO_CANCELLED;
    if (!query || query->current(query->context)) {
        void *storage = NULL;
        status = memory->alloc(memory->context, sizeof(OwnedPipe), &storage);
        if (status == XR_OS_IO_OK && (!storage || (uintptr_t)storage % _Alignof(OwnedPipe)))
            status = XR_OS_IO_BAD_ARGUMENT;
        if (status == XR_OS_IO_OK) {
            if (query && !query->current(query->context)) status = XR_OS_IO_CANCELLED;
            else {
                XrPipe pipe;
                if (xr_pipe_create(&pipe, NULL) != 0) {
                    const int failure = errno;
                    if (failure == EMFILE || failure == ENFILE || failure == EACCES || failure == EPERM)
                        *opened = false;
                    else status = io_errno_status(failure);
                }
                else {
                    OwnedPipe *state = storage;
                    *state = (OwnedPipe){.anchor=owner, .memory=*memory, .ends={pipe.read, pipe.write}};
                    owner->state = state;
                    if (query && !query->current(query->context)) status = XR_OS_IO_CANCELLED;
                    else *opened = true;
                }
            }
        }
        if (storage && !owner->state) memory->free(memory->context, storage);
    }
    owner->busy = false;
    return status;
}
XR_FUNC XrOsIoStatus xr_os_io_pipe_begin(XrOsPipeOwner *owner,const XrOsPipeRequest *request,const XrOsPipeQuery *query,XrOsPipeOperation *operation){
    (void)owner;(void)request;(void)query;(void)operation;return XR_OS_IO_UNSUPPORTED;
}
XR_FUNC XrOsIoStatus xr_os_io_pipe_poll(XrOsPipeOperation *operation,XrOsPipeProgress *output){
    (void)operation;(void)output;return XR_OS_IO_UNSUPPORTED;
}
XR_FUNC XrOsIoStatus xr_os_io_pipe_cancel(XrOsPipeOperation *operation){(void)operation;return XR_OS_IO_UNSUPPORTED;}
XR_FUNC XrOsIoStatus xr_os_io_pipe_operation_close(XrOsPipeOperation *operation,bool *closed){
    (void)operation;(void)closed;return XR_OS_IO_UNSUPPORTED;
}
static XrOsIoStatus owned_pipe_close(XrPipeHandle *handle) {
    if (*handle == XR_PIPE_INVALID) return XR_OS_IO_OK;
    XrOsIoStatus status = xr_pipe_close(*handle) == 0 ? XR_OS_IO_OK : io_errno_status(errno);
    /* Linux and Darwin retire the descriptor before reporting close errors. */
    *handle = XR_PIPE_INVALID;
    return status;
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_close_end(XrOsPipeOwner *owner, XrOsPipeEnd end, bool *closed) {
    OwnedPipe *state = owned_pipe_state(owner);
    if (!state || !owned_pipe_end_valid(end) || !closed) return XR_OS_IO_BAD_ARGUMENT;
    XrOsIoStatus status = owned_pipe_close(&state->ends[end]);
    if (status == XR_OS_IO_OK) *closed = true;
    return status;
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_dispose(XrOsPipeOwner *owner, bool *closed) {
    if (!owner || owner->busy || !closed) return XR_OS_IO_BAD_ARGUMENT;
    if (!owner->state) {
        *closed = true;
        return XR_OS_IO_OK;
    }
    OwnedPipe *state = owned_pipe_state(owner);
    if (!state) return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    XrOsIoStatus read_status = owned_pipe_close(&state->ends[XR_OS_PIPE_READ]);
    XrOsIoStatus write_status = owned_pipe_close(&state->ends[XR_OS_PIPE_WRITE]);
    XrOsIoPolicy memory = state->memory;
    owner->state = NULL;
    memory.free(memory.context, state);
    owner->busy = false;
    XrOsIoStatus status = read_status == XR_OS_IO_OK ? write_status : read_status;
    if (status == XR_OS_IO_OK) *closed = true;
    return status;
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_borrow(XrOsPipeOwner *owner, XrOsPipeEnd end, intptr_t *output) {
    const OwnedPipe *state = owned_pipe_state(owner);
    if (!state || !owned_pipe_end_valid(end) || !output || state->ends[end] == XR_PIPE_INVALID)
        return XR_OS_IO_BAD_ARGUMENT;
    *output = state->ends[end];
    return XR_OS_IO_OK;
}
