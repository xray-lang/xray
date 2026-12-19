/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * pipe_owned_unix.c - Owned endpoints and cancellable single-operation workers
 */
#include "../os_pipe_owned.h"
#include "../os_pipe.h"
#include "../../base/xio_policy.inc.h"
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>

typedef struct OwnedPipe OwnedPipe;
enum { PIPE_WORKER_READY = 1u, PIPE_CANCEL_REQUESTED = 2u, PIPE_COMPLETE = 4u };
typedef struct OwnedPipeOp {
    XrOsPipeOperation *anchor;
    struct OwnedPipeOp *next;
    OwnedPipe *pipe;
    pthread_t thread;
    XrPipeHandle descriptor;
    XrOsPipeEnd end;
    uint8_t *buffer;
    size_t length;
    XrOsPipeProgress result;
    XrOsPipeCompletion completion;
    atomic_uint worker_flags;
    bool started, holds_key;
#if defined(XR_OS_MACOS)
    bool suppresses_sigpipe;
#endif
} OwnedPipeOp;

struct OwnedPipe {
    XrOsPipeOwner *anchor;
    XrOsIoPolicy memory;
    XrPipeHandle ends[2];
    OwnedPipeOp *operations;
#if defined(XR_OS_MACOS)
    size_t silenced_writes;
    int saved_sigpipe_flag;
#endif
};

static OwnedPipe *owned_pipe_state(XrOsPipeOwner *owner) {
    OwnedPipe *state = owner ? owner->state : NULL;
    return state && state->anchor == owner && !owner->busy ? state : NULL;
}

static bool owned_pipe_end_valid(XrOsPipeEnd end) {
    return end == XR_OS_PIPE_READ || end == XR_OS_PIPE_WRITE;
}

static OwnedPipeOp *owned_pipe_operation(XrOsPipeOperation *owner) {
    OwnedPipeOp *operation = owner ? owner->state : NULL;
    return operation && operation->anchor == owner && !owner->busy && !operation->pipe->anchor->busy
        ? operation : NULL;
}

static XrOsIoStatus owned_pipe_allocate(const XrOsIoPolicy *memory, size_t length, size_t alignment, void **output) {
    void *storage = NULL;
    XrOsIoStatus status = memory->alloc(memory->context, length, &storage);
    if (status == XR_OS_IO_OK && (!storage || (uintptr_t)storage % alignment))
        status = XR_OS_IO_BAD_ARGUMENT;
    if (status == XR_OS_IO_OK) *output = storage;
    else if (storage) memory->free(memory->context, storage);
    return status;
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_open(const XrOsIoPolicy *memory, const XrOsPipeQuery *query,
    XrOsPipeOwner *owner, bool *opened) {
    if (!io_policy_valid(memory) || !owner || owner->state || owner->busy || !opened ||
        (query && !query->current)) return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    XrOsIoStatus status = XR_OS_IO_CANCELLED;
    if (!query || query->current(query->context)) {
        void *storage = NULL;
        status = owned_pipe_allocate(memory, sizeof(OwnedPipe), _Alignof(OwnedPipe), &storage);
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

static void owned_pipe_publish(OwnedPipeOp *operation) {
    const XrOsPipeCompletion completion = operation->completion;
    atomic_fetch_or_explicit(&operation->worker_flags, PIPE_COMPLETE, memory_order_release);
    if (completion.notify) completion.notify(completion.context);
}

static bool owned_pipe_complete(const OwnedPipeOp *operation) {
    return (atomic_load_explicit(&operation->worker_flags, memory_order_acquire) & PIPE_COMPLETE) != 0;
}

/* Deferred cancellation can end a worker inside its blocking syscall.
 * POSIX runs thread-specific destructors before join returns. An ordinary
 * return already published its result and needs no second notification. */
static void owned_pipe_worker_exit(void *context) {
    OwnedPipeOp *operation = context;
    if (owned_pipe_complete(operation)) return;
    operation->result.status = XR_OS_IO_CANCELLED;
    owned_pipe_publish(operation);
}

/* One key across all concurrent pairs, held from before creation through
 * join. No host thread binds a value. The last close deletes the key so a
 * later unload cannot leave a destructor pointing into this provider. */
static pthread_mutex_t pipe_key_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t pipe_worker_key;
static size_t pipe_key_users;

static XrOsIoStatus owned_pipe_key_acquire(OwnedPipeOp *operation) {
    int error = pthread_mutex_lock(&pipe_key_lock);
    if (error) return io_errno_status(error);
    if (!pipe_key_users) error = pthread_key_create(&pipe_worker_key, owned_pipe_worker_exit);
    else if (pipe_key_users == SIZE_MAX) error = ERANGE;
    if (!error) {
        ++pipe_key_users;
        operation->holds_key = true;
    }
    int unlocked = pthread_mutex_unlock(&pipe_key_lock);
    if (error == EAGAIN) return XR_OS_IO_MEMORY_LIMIT;
    return error || unlocked ? io_errno_status(error ? error : unlocked) : XR_OS_IO_OK;
}

static XrOsIoStatus owned_pipe_key_release(OwnedPipeOp *operation) {
    int error = pthread_mutex_lock(&pipe_key_lock);
    if (error) return io_errno_status(error);
    if (pipe_key_users == 1) error = pthread_key_delete(pipe_worker_key);
    if (!error) {
        --pipe_key_users;
        operation->holds_key = false;
    }
    int unlocked = pthread_mutex_unlock(&pipe_key_lock);
    return error || unlocked ? io_errno_status(error ? error : unlocked) : XR_OS_IO_OK;
}

#if defined(XR_OS_MACOS)
static int owned_pipe_sigpipe_flag(XrPipeHandle descriptor, int command, int value) {
    int result;
    do { result = fcntl((int)descriptor, command, value); } while (result < 0 && errno == EINTR);
    return result;
}

/* Darwin sends SIGPIPE to the process. The flag belongs to the write
 * file description, so the last joined writer restores its exact value. */
static XrOsIoStatus owned_pipe_silence(OwnedPipeOp *operation) {
    OwnedPipe *pipe = operation->pipe;
    if (pipe->silenced_writes == SIZE_MAX) return XR_OS_IO_OVERFLOW;
    if (!pipe->silenced_writes) {
        int previous = owned_pipe_sigpipe_flag(operation->descriptor, F_GETNOSIGPIPE, 0);
        if (previous < 0) return io_errno_status(errno);
        if (!previous && owned_pipe_sigpipe_flag(operation->descriptor, F_SETNOSIGPIPE, 1) < 0)
            return io_errno_status(errno);
        pipe->saved_sigpipe_flag = previous;
    }
    ++pipe->silenced_writes;
    operation->suppresses_sigpipe = true;
    return XR_OS_IO_OK;
}

static XrOsIoStatus owned_pipe_restore(OwnedPipeOp *operation) {
    if (!operation->suppresses_sigpipe) return XR_OS_IO_OK;
    OwnedPipe *pipe = operation->pipe;
    if (pipe->silenced_writes == 1 && !pipe->saved_sigpipe_flag &&
        owned_pipe_sigpipe_flag(operation->descriptor, F_SETNOSIGPIPE, 0) < 0)
        return io_errno_status(errno);
    --pipe->silenced_writes;
    operation->suppresses_sigpipe = false;
    return XR_OS_IO_OK;
}
#endif

static void owned_pipe_transfer(OwnedPipeOp *operation) {
    const bool writing = operation->end == XR_OS_PIPE_WRITE;
    int mask_error = 0;
#if !defined(XR_OS_MACOS)
    if (writing) {
        /* SIGPIPE is thread-directed. Keep it blocked on this private
         * worker until exit, without changing the host's disposition. */
        sigset_t blocked;
        sigemptyset(&blocked);
        sigaddset(&blocked, SIGPIPE);
        mask_error = pthread_sigmask(SIG_BLOCK, &blocked, NULL);
    }
#endif
    pthread_testcancel();
    if (mask_error) {
        operation->result.native_error = (uint32_t)mask_error;
        operation->result.status = io_errno_status(mask_error);
    } else {
        int64_t count = writing ?
            xr_pipe_write(operation->descriptor, operation->buffer, operation->length) :
            xr_pipe_read(operation->descriptor, operation->buffer, operation->length);
        if (count < 0) {
            const int error = errno;
            operation->result.native_error = (uint32_t)error;
            operation->result.status = writing && error == EPIPE ? XR_OS_IO_END : io_errno_status(error);
        } else if ((uint64_t)count > operation->length) {
            operation->result.status = XR_OS_IO_IO;
        } else {
            operation->result.count = (size_t)count;
        }
    }
}

static void *owned_pipe_worker(void *context) {
    OwnedPipeOp *operation = context;
    int error = pthread_setspecific(pipe_worker_key, operation);
    if (error) {
        operation->result.native_error = (uint32_t)error;
        operation->result.status = io_errno_status(error);
        owned_pipe_publish(operation);
        return NULL;
    }
    /* Before the exit hook is bound only the shared bit can change.
     * Later requests can interrupt the actual syscall. */
    unsigned flags = atomic_fetch_or_explicit(&operation->worker_flags, PIPE_WORKER_READY, memory_order_acq_rel);
    if (flags & PIPE_CANCEL_REQUESTED) operation->result.status = XR_OS_IO_CANCELLED;
    else owned_pipe_transfer(operation);
    /* The syscall's result has won. Cancellation cannot interrupt its delivery. */
    (void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
    owned_pipe_publish(operation);
    return NULL;
}

static XrOsIoStatus owned_pipe_cancel(OwnedPipeOp *operation) {
    if (!operation->started || owned_pipe_complete(operation)) return XR_OS_IO_OK;
    unsigned flags = atomic_fetch_or_explicit(&operation->worker_flags, PIPE_CANCEL_REQUESTED, memory_order_acq_rel);
    if (!(flags & PIPE_WORKER_READY) || (flags & PIPE_COMPLETE))
        return XR_OS_IO_OK;
    int error = pthread_cancel(operation->thread);
    if (!error || (error == ESRCH && owned_pipe_complete(operation)))
        return XR_OS_IO_OK;
    return io_errno_status(error);
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_begin(XrOsPipeOwner *owner, const XrOsPipeRequest *request,
    const XrOsPipeQuery *query, XrOsPipeOperation *operation) {
    OwnedPipe *pipe = owned_pipe_state(owner);
    if (!pipe || !request || !owned_pipe_end_valid(request->end) || !operation || operation->state ||
        operation->busy || (query && !query->current) || pipe->ends[request->end] == XR_PIPE_INVALID ||
        (request->end == XR_OS_PIPE_READ ? request->bytes != NULL : !request->bytes && request->length))
        return XR_OS_IO_BAD_ARGUMENT;
    if (request->length > (size_t)SSIZE_MAX) return XR_OS_IO_OVERFLOW;

    owner->busy = operation->busy = true;
    void *storage = NULL;
    XrOsIoStatus status = query && !query->current(query->context) ? XR_OS_IO_CANCELLED :
        owned_pipe_allocate(&pipe->memory, sizeof(OwnedPipeOp), _Alignof(OwnedPipeOp), &storage);
    if (status == XR_OS_IO_OK) {
        OwnedPipeOp *state = storage;
        *state = (OwnedPipeOp){.anchor=operation, .pipe=pipe, .descriptor=pipe->ends[request->end],
            .length=request->length, .end=request->end, .completion=request->completion};
        atomic_init(&state->worker_flags, 0);
        operation->state = state;
        state->next = pipe->operations;
        pipe->operations = state;
        if (state->length) {
            void *buffer = NULL;
            status = owned_pipe_allocate(&pipe->memory, state->length, _Alignof(uint8_t), &buffer);
            state->buffer = buffer;
        }
        if (status == XR_OS_IO_OK && state->end == XR_OS_PIPE_WRITE) {
            for (size_t at = 0; at < state->length;) {
                if (query && !query->current(query->context)) { status = XR_OS_IO_CANCELLED; break; }
                size_t chunk = state->length - at;
                if (chunk > 65536) chunk = 65536;
                memcpy(state->buffer + at, request->bytes + at, chunk);
                at += chunk;
            }
        }
        if (status == XR_OS_IO_OK && query && !query->current(query->context)) status = XR_OS_IO_CANCELLED;
#if defined(XR_OS_MACOS)
        if (status == XR_OS_IO_OK && state->length && state->end == XR_OS_PIPE_WRITE)
            status = owned_pipe_silence(state);
#endif
        if (status == XR_OS_IO_OK && state->length) status = owned_pipe_key_acquire(state);
        if (status == XR_OS_IO_OK && state->length) {
            int error = pthread_create(&state->thread, NULL, owned_pipe_worker, state);
            if (!error) state->started = true;
            else status = error == EAGAIN ? XR_OS_IO_MEMORY_LIMIT : io_errno_status(error);
        }
        if (!state->started) {
            state->result.status = status;
            owned_pipe_publish(state);
        } else if (query && !query->current(query->context)) {
            status = owned_pipe_cancel(state);
            if (status == XR_OS_IO_OK) status = XR_OS_IO_CANCELLED;
        }
    }
    operation->busy = owner->busy = false;
    return status;
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_poll(XrOsPipeOperation *owner, XrOsPipeProgress *output) {
    OwnedPipeOp *operation = owned_pipe_operation(owner);
    if (!operation || !output) return XR_OS_IO_BAD_ARGUMENT;
    XrOsPipeProgress progress = {0};
    if (owned_pipe_complete(operation)) {
        progress = operation->result;
        progress.terminal = true;
        if (operation->end == XR_OS_PIPE_READ && progress.status == XR_OS_IO_OK)
            progress.bytes = operation->buffer;
    }
    *output = progress;
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_cancel(XrOsPipeOperation *owner) {
    OwnedPipeOp *operation = owned_pipe_operation(owner);
    return operation ? owned_pipe_cancel(operation) : XR_OS_IO_BAD_ARGUMENT;
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_operation_close(XrOsPipeOperation *owner, bool *closed) {
    if (!owner || owner->busy || !closed) return XR_OS_IO_BAD_ARGUMENT;
    if (!owner->state) { *closed = true; return XR_OS_IO_OK; }
    OwnedPipeOp *operation = owned_pipe_operation(owner);
    if (!operation) return XR_OS_IO_BAD_ARGUMENT;
    if (!owned_pipe_complete(operation)) {
        XrOsIoStatus status = owned_pipe_cancel(operation);
        if (status == XR_OS_IO_OK) *closed = false;
        return status;
    }

    OwnedPipe *pipe = operation->pipe;
    OwnedPipeOp **link = &pipe->operations;
    while (*link && *link != operation) link = &(*link)->next;
    if (!*link) return XR_OS_IO_BAD_ARGUMENT;
    if (operation->started) {
        int error = pthread_join(operation->thread, NULL);
        if (error) return io_errno_status(error);
        operation->started = false;
    }
    if (operation->holds_key) {
        XrOsIoStatus status = owned_pipe_key_release(operation);
        if (status != XR_OS_IO_OK) return status;
    }
#if defined(XR_OS_MACOS)
    XrOsIoStatus restored = owned_pipe_restore(operation);
    if (restored != XR_OS_IO_OK) return restored;
#endif
    owner->busy = pipe->anchor->busy = true;
    *link = operation->next;
    owner->state = NULL;
    if (operation->buffer) pipe->memory.free(pipe->memory.context, operation->buffer);
    pipe->memory.free(pipe->memory.context, operation);
    pipe->anchor->busy = owner->busy = false;
    *closed = true;
    return XR_OS_IO_OK;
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
    for (OwnedPipeOp *operation = state->operations; operation; operation = operation->next) {
        if (operation->end == end) { *closed = false; return XR_OS_IO_OK; }
    }
    XrOsIoStatus status = owned_pipe_close(&state->ends[end]);
    /* An error can still leave the descriptor irreversibly retired. */
    *closed = true;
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
    if (state->operations) { *closed = false; return XR_OS_IO_OK; }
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
#if defined(XR_OS_MACOS)
    if (end == XR_OS_PIPE_WRITE && state->silenced_writes) return XR_OS_IO_BAD_ARGUMENT;
#endif
    *output = state->ends[end];
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_copy_end(XrOsPipeOwner *owner, XrOsPipeEnd end,
    XrOsPipeEndCopy *copy) {
    if (!copy || copy->anchor || copy->handle) return XR_OS_IO_BAD_ARGUMENT;
    intptr_t borrowed;
    XrOsIoStatus status = xr_os_io_pipe_borrow(owner, end, &borrowed);
    if (status != XR_OS_IO_OK) return status;

    /* Preserve close-on-exec atomically and keep the source distinct from
     * every destination in the child's standard descriptor set. */
    int descriptor;
    do { descriptor = fcntl((int)borrowed, F_DUPFD_CLOEXEC, 3); } while (descriptor < 0 && errno == EINTR);
    if (descriptor < 0) return errno == EINVAL ? XR_OS_IO_IO : io_errno_status(errno);
    *copy = (XrOsPipeEndCopy){copy, descriptor};
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_os_io_pipe_end_copy_close(XrOsPipeEndCopy *copy) {
    if (!copy || (copy->anchor ? copy->anchor != copy : copy->handle != 0))
        return XR_OS_IO_BAD_ARGUMENT;
    if (!copy->anchor) return XR_OS_IO_OK;
    XrPipeHandle handle = copy->handle;
    XrOsIoStatus status = owned_pipe_close(&handle);
    *copy = (XrOsPipeEndCopy){0};
    return status;
}
