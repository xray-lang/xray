/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * file_owned_unix.c - Synchronous file owners and unavailable worker provider
 */
#include "../os_file_owned.h"
#include "../file_metadata_path.inc.h"
#include "xpipe_guard.inc.h"
#include <stdio.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct OwnedFileState {
    XrOsFileOwner *anchor;
    XrOsIoPolicy memory;
    int descriptor;
    XrOsFileAction action;
    /* Not a regular file or directory: a pipe, FIFO, socket or device,
     * whose transfers may wait for a peer. */
    bool stream;
#if defined(XR_OS_MACOS)
    bool suppresses_sigpipe;
#endif
} OwnedFileState;

static OwnedFileState *owned_file_sync_state(const XrOsFileOwner *owner) {
    OwnedFileState *file = owner && !owner->busy ? owner->state : NULL;
    return file && file->anchor == owner && file->descriptor >= 0 &&
        (file->action == XR_OS_FILE_OPEN_READ || file->action == XR_OS_FILE_OPEN_WRITE) ? file : NULL;
}

/* Opening a FIFO waits for its other end. */
static XrOsBlockingWait owned_file_open_wait(const char *name) {
    struct stat info;
    return stat(name, &info) == 0 && S_ISFIFO(info.st_mode) ? XR_OS_WAIT_PEER : XR_OS_WAIT_STORAGE;
}

static bool owned_file_stream_mode(mode_t mode) {
    return !S_ISREG(mode) && !S_ISDIR(mode);
}

static bool owned_file_stream(int descriptor) {
    struct stat info;
    return fstat(descriptor, &info) == 0 && owned_file_stream_mode(info.st_mode);
}

/* A stream transfer waits for a peer unless the descriptor is ready now. A
 * device poll cannot judge (POLLNVAL) counts as not ready. */
static XrOsBlockingWait owned_file_transfer_wait(int descriptor, bool stream, short ready) {
    if (!stream) return XR_OS_WAIT_STORAGE;
    struct pollfd probe = {.fd=descriptor, .events=ready};
    int count;
    do { count = poll(&probe, 1, 0); } while (count < 0 && errno == EINTR);
    return count == 1 && !(probe.revents & POLLNVAL) ? XR_OS_WAIT_STORAGE : XR_OS_WAIT_PEER;
}

XR_FUNC XrOsIoStatus xr_os_io_file_open_observed(const XrOsIoPolicy *memory, XrOsPathSpan path,
    XrOsFileAction action, bool append, XrOsFileOwner *owner, bool *opened,
    const XrOsBlockingObserver *observer) {
    if (!io_policy_valid(memory) || !path.text || !owner || owner->state || owner->busy || !opened ||
        (action != XR_OS_FILE_OPEN_READ && action != XR_OS_FILE_OPEN_WRITE) ||
        (observer && (!observer->begin || !observer->end)))
        return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    XrIoContext io = {memory, XR_OS_IO_OK};
    char *name = NULL;
    io_status(&io, metadata_path_owned(memory, path.text, path.length, NULL, &name));
    OwnedFileState *file = io_alloc(&io, sizeof(*file));
    if (file) {
        int flags = O_CLOEXEC | O_NOCTTY;
        flags |= action == XR_OS_FILE_OPEN_READ ? O_RDONLY : O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC);
        int descriptor, error;
        if (observer) observer->begin(observer->context, owned_file_open_wait(name));
        do {
            descriptor = open(name, flags, 0644);
            error = descriptor < 0 ? errno : 0;
        } while (error == EINTR);
        if (observer) observer->end(observer->context);
        struct stat info = {0};
        if (descriptor >= 0 && fstat(descriptor, &info) == 0 && S_ISDIR(info.st_mode)) {
            /* POSIX opens a directory for reading and refuses only the read. */
            (void)close(descriptor);
            descriptor = -1;
            error = EISDIR;
        }
        if (descriptor >= 0) {
            *file = (OwnedFileState){.anchor=owner,.memory=*memory,.descriptor=descriptor,.action=action,
                .stream=info.st_mode && owned_file_stream_mode(info.st_mode)};
            owner->state = file;
        } else {
            io_status(&io, io_errno_refused(error));
            io_free(&io, file);
        }
    }
    io_free(&io, name);
    owner->busy = false;
    if (io.status == XR_OS_IO_OK) *opened = owner->state != NULL;
    return io.status;
}

XR_FUNC XrOsIoStatus xr_os_io_file_open_read_sync(const XrOsIoPolicy *memory,
    XrOsPathSpan path, XrOsFileOwner *owner, bool *opened) {
    return xr_os_io_file_open_observed(memory, path, XR_OS_FILE_OPEN_READ, false, owner, opened, NULL);
}

XR_FUNC XrOsIoStatus xr_os_io_file_open_write_sync(const XrOsIoPolicy *memory,
    XrOsPathSpan path, bool append, XrOsFileOwner *owner, bool *opened) {
    return xr_os_io_file_open_observed(memory, path, XR_OS_FILE_OPEN_WRITE, append, owner, opened, NULL);
}

XR_FUNC bool xr_os_io_file_readable_sync(const XrOsFileOwner *owner) {
    const OwnedFileState *file = owned_file_sync_state(owner);
    return file && file->action == XR_OS_FILE_OPEN_READ;
}

static XrOsIoStatus owned_file_refused(int64_t reason) {
    xr_io_refuse(reason);
    return XR_OS_IO_IO;
}

static XrOsIoStatus owned_file_transfer_error(int error) {
    if (error == ECANCELED) return XR_OS_IO_CANCELLED;
    XrOsIoStatus status = io_errno_refused(error);
    return status == XR_OS_IO_OK ? XR_OS_IO_IO : status;
}

static size_t owned_file_transfer_limit(void) {
#if defined(XR_OS_MACOS) || defined(XR_OS_LINUX)
    /* Darwin rejects larger sizes. Linux applies a page-dependent lower cap. */
    return INT_MAX;
#else
    return SSIZE_MAX;
#endif
}

XR_FUNC XrOsIoStatus xr_os_io_file_read_observed(XrOsFileOwner *owner, uint8_t *bytes,
    size_t capacity, size_t *received, const XrOsBlockingObserver *observer) {
    const OwnedFileState *file = owned_file_sync_state(owner);
    if (!file || !received || (capacity && !bytes) ||
        (observer && (!observer->begin || !observer->end))) return XR_OS_IO_BAD_ARGUMENT;
    if (!capacity) { *received = 0; return XR_OS_IO_OK; }
    if (file->action != XR_OS_FILE_OPEN_READ) return owned_file_refused(XR_IO_NOT_READABLE);

    size_t limit = owned_file_transfer_limit();
    size_t requested = capacity < limit ? capacity : limit;
    int descriptor = file->descriptor;
    owner->busy = true;
    if (observer) observer->begin(observer->context, owned_file_transfer_wait(descriptor, file->stream, POLLIN));
    ssize_t count;
    int error;
    do {
        count = read(descriptor, bytes, requested);
        error = count < 0 ? errno : 0;
    } while (error == EINTR);
    if (observer) observer->end(observer->context);
    owner->busy = false;
    if (count < 0) return owned_file_transfer_error(error);
    *received = (size_t)count;
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_os_io_file_read_sync(XrOsFileOwner *owner, uint8_t *bytes,
    size_t capacity, size_t *received) {
    return xr_os_io_file_read_observed(owner, bytes, capacity, received, NULL);
}

#if defined(XR_OS_MACOS)
static int owned_file_suppress_sigpipe(OwnedFileState *file) {
    if (file->suppresses_sigpipe) return 0;
    /* Darwin sends EPIPE's signal to the process. Protect this private descriptor. */
    int result;
    do { result = fcntl(file->descriptor, F_SETNOSIGPIPE, 1); } while (result < 0 && errno == EINTR);
    if (result < 0) return errno;
    file->suppresses_sigpipe = true;
    return 0;
}
#endif

XR_FUNC XrOsIoStatus xr_os_io_file_write_observed(XrOsFileOwner *owner, const uint8_t *bytes,
    size_t length, size_t *written, const XrOsBlockingObserver *observer) {
    OwnedFileState *file = owned_file_sync_state(owner);
    if (!file || !written || (length && !bytes) ||
        (observer && (!observer->begin || !observer->end))) return XR_OS_IO_BAD_ARGUMENT;
    if (!length) { *written = 0; return XR_OS_IO_OK; }
    if (file->action != XR_OS_FILE_OPEN_WRITE) return owned_file_refused(XR_IO_NOT_WRITABLE);

    size_t limit = owned_file_transfer_limit(), requested = length < limit ? length : limit;
    int descriptor = file->descriptor;
    owner->busy = true;
#if defined(XR_OS_MACOS)
    int error = owned_file_suppress_sigpipe(file);
#else
    XrOsPipeGuard guard;
    int error = xr_os_pipe_guard_begin(&guard);
#endif
    if (error) {
        owner->busy = false;
        return owned_file_transfer_error(error);
    }
    if (observer) observer->begin(observer->context, owned_file_transfer_wait(descriptor, file->stream, POLLOUT));
    ssize_t count;
    do {
        count = write(descriptor, bytes, requested);
        error = count < 0 ? errno : 0;
    } while (error == EINTR);
    if (observer) observer->end(observer->context);
#if !defined(XR_OS_MACOS)
    int guard_error = xr_os_pipe_guard_end(&guard, error == EPIPE);
    /* Preserve transferred bytes: the caller must never replay this prefix. */
    if (!count) error = guard_error;
#endif
    owner->busy = false;
    if (error) return owned_file_transfer_error(error);
    *written = (size_t)count;
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_os_io_file_write_sync(XrOsFileOwner *owner, const uint8_t *bytes,
    size_t length, size_t *written) {
    return xr_os_io_file_write_observed(owner, bytes, length, written, NULL);
}

/* EBADF says both that a descriptor is closed and that it is open the other way. */
static XrOsIoStatus standard_stream_error(int descriptor, int error, bool output) {
    if (error == EBADF && fcntl(descriptor, F_GETFD) != -1)
        return owned_file_refused(output ? XR_IO_NOT_WRITABLE : XR_IO_NOT_READABLE);
    return owned_file_transfer_error(error);
}

/* Borrowed output descriptors cannot have their signal policy changed.
 * Match native output's per-call containment and standalone SIGPIPE policy. */
static XrOsIoStatus standard_stream_transfer(int stream, uint8_t *input, const uint8_t *output,
    size_t length, size_t *actual, const XrOsBlockingObserver *observer) {
    const int descriptor = stream == 0 ? STDIN_FILENO : stream == 1 ? STDOUT_FILENO : STDERR_FILENO;
    const size_t limit = owned_file_transfer_limit();
    size_t requested = length < limit ? length : limit;
    XrOsPipeGuard guard;
    int error = output ? xr_os_pipe_guard_begin(&guard) : 0;
    if (error) return owned_file_transfer_error(error);
    if (observer) observer->begin(observer->context, owned_file_transfer_wait(descriptor,
        owned_file_stream(descriptor), output ? POLLOUT : POLLIN));
    ssize_t count;
    do {
        count = output ? write(descriptor, output, requested) : read(descriptor, input, requested);
        error = count < 0 ? errno : 0;
    } while (error == EINTR);
    if (observer) observer->end(observer->context);
    if (output) {
        int retired = xr_os_pipe_guard_end(&guard, error == EPIPE);
        if (!count) error = retired;
    }
    if (error) return standard_stream_error(descriptor, error, output != NULL);
    *actual = (size_t)count;
    return XR_OS_IO_OK;
}

static XrOsIoStatus standard_stream_flush(int stream, const XrOsBlockingObserver *observer) {
    XrOsPipeGuard guard;
    int error = xr_os_pipe_guard_begin(&guard);
    if (error) return owned_file_transfer_error(error);
    if (observer) {
        int descriptor = stream == 1 ? STDOUT_FILENO : STDERR_FILENO;
        observer->begin(observer->context, owned_file_transfer_wait(descriptor, owned_file_stream(descriptor), POLLOUT));
    }
    errno = 0;
    int result = fflush(stream == 1 ? stdout : stderr);
    error = result ? errno : 0;
    if (observer) observer->end(observer->context);
    int retired = xr_os_pipe_guard_end(&guard, error == EPIPE);
    if (result) return standard_stream_error(stream == 1 ? STDOUT_FILENO : STDERR_FILENO, error, true);
    return retired ? owned_file_transfer_error(retired) : XR_OS_IO_OK;
}

#include "../file_standard.inc.c"

XR_FUNC XrOsIoStatus xr_os_io_file_close_sync(XrOsFileOwner *owner, bool *closed) {
    if (!owner || owner->busy || !closed) return XR_OS_IO_BAD_ARGUMENT;
    if (!owner->state) { *closed = true; return XR_OS_IO_OK; }
    OwnedFileState *file = owner->state;
    if (file->anchor != owner) return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    /* Linux and Darwin retire this descriptor before reporting close errors. */
    XrOsIoStatus status = close(file->descriptor) == 0 ? XR_OS_IO_OK : owned_file_transfer_error(errno);
    XrOsIoPolicy memory = file->memory;
    owner->state = NULL;
    memory.free(memory.context, file);
    owner->busy = false;
    if (status == XR_OS_IO_OK) *closed = true;
    return status;
}

XR_FUNC XrOsIoStatus xr_os_io_file_open_begin(const XrOsIoPolicy *memory,
                                              const XrOsFileQuery *query,
                                              const XrOsFileRequest *request, XrOsFileOwner *owner,
                                              XrOsFileOperation *operation) {
    (void) memory;
    (void) query;
    (void) request;
    (void) owner;
    (void) operation;
    return XR_OS_IO_UNSUPPORTED;
}
XR_FUNC XrOsIoStatus xr_os_io_file_begin(const XrOsIoPolicy *memory, const XrOsFileQuery *query,
                                         const XrOsFileRequest *request, XrOsFileOwner *owner,
                                         XrOsFileOperation *operation) {
    (void) memory;
    (void) query;
    (void) request;
    (void) owner;
    (void) operation;
    return XR_OS_IO_UNSUPPORTED;
}
XR_FUNC XrOsIoStatus xr_os_io_file_poll(XrOsFileOperation *operation, XrOsFileProgress *output) {
    (void) operation;
    (void) output;
    return XR_OS_IO_UNSUPPORTED;
}
XR_FUNC XrOsIoStatus xr_os_io_file_cancel(XrOsFileOperation *operation) {
    (void) operation;
    return XR_OS_IO_UNSUPPORTED;
}
XR_FUNC XrOsIoStatus xr_os_io_file_operation_close(XrOsFileOperation *operation, bool *closed) {
    (void) operation;
    (void) closed;
    return XR_OS_IO_UNSUPPORTED;
}
XR_FUNC XrOsIoStatus xr_os_io_file_close(XrOsFileOwner *owner, bool *closed) {
    (void) owner;
    (void) closed;
    return XR_OS_IO_UNSUPPORTED;
}
