/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xio_policy.inc.h - Shared synchronous I/O admission and first-failure helpers
 */
#ifndef XIO_POLICY_INTERNAL_H
#define XIO_POLICY_INTERNAL_H
#include "xio_policy.h"
#include "xio_refusal.h"
#include <string.h>
#include <errno.h>

typedef struct XrIoContext {
    const XrOsIoPolicy *policy;
    XrOsIoStatus status;
} XrIoContext;
static inline bool io_policy_valid(const XrOsIoPolicy *policy) {
    return policy && policy->context && policy->alloc && policy->free;
}
static inline bool io_status(XrIoContext *io, XrOsIoStatus status) {
    if (io->status == XR_OS_IO_OK) io->status = status;
    return io->status == XR_OS_IO_OK;
}
static inline void *io_alloc(XrIoContext *io, size_t bytes) {
    void *memory = NULL;
    if (io->status == XR_OS_IO_OK) io_status(io, io->policy->alloc(io->policy->context, bytes, &memory));
    return memory;
}
static inline void io_free(XrIoContext *io, void *memory) {
    if (memory) io->policy->free(io->policy->context, memory);
}
static inline bool io_length(XrIoContext *io, const char *text, size_t *length) {
    size_t n = 0;
    if (!text) return io_status(io, XR_OS_IO_BAD_ARGUMENT);
    while ((io)->status == XR_OS_IO_OK) {
        if (!text[n]) { *length = n; return true; }
        if (n == SIZE_MAX - 1) return io_status(io, XR_OS_IO_OVERFLOW);
        ++n;
    }
    return false;
}
static inline bool io_copy(XrIoContext *io, void *target, const void *source, size_t bytes) {
    if (!((io)->status == XR_OS_IO_OK)) return false;
    if (bytes) memcpy(target, source, bytes);
    return true;
}
static inline bool io_clear(XrIoContext *io, void *target, size_t bytes) {
    if (!((io)->status == XR_OS_IO_OK)) return false;
    if (bytes) memset(target, 0, bytes);
    return true;
}
static inline XrOsIoStatus io_errno_status(int error) {
    if (error == ENOMEM) return XR_OS_IO_OUT_OF_MEMORY;
    if (error == ENAMETOOLONG || error == ERANGE) return XR_OS_IO_OVERFLOW;
    if (error == ENOENT || error == ENOTDIR) return XR_OS_IO_NOT_FOUND;
    if (error == EEXIST) return XR_OS_IO_EXISTS;
    if (error == EINVAL) return XR_OS_IO_BAD_ARGUMENT;
    return XR_OS_IO_IO;
}
static inline int64_t io_errno_refusal(int error) {
    switch (error) {
    case ENOENT: return XR_IO_NOT_FOUND;
    case EACCES: case EPERM: return XR_IO_PERMISSION_DENIED;
    case EISDIR: return XR_IO_IS_DIRECTORY;
    case ENOTDIR: return XR_IO_NOT_DIRECTORY;
    case EEXIST: return XR_IO_ALREADY_EXISTS;
#if ENOTEMPTY != EEXIST
    case ENOTEMPTY: return XR_IO_DIRECTORY_NOT_EMPTY;
#endif
    case ENOSPC: return XR_IO_NO_SPACE;
#if defined(EDQUOT)
    case EDQUOT: return XR_IO_QUOTA_EXCEEDED;
#endif
    case EMFILE: case ENFILE: return XR_IO_TOO_MANY_OPEN_FILES;
    case EROFS: return XR_IO_READ_ONLY_FILE_SYSTEM;
    case EXDEV: return XR_IO_DIFFERENT_FILE_SYSTEMS;
    case EBUSY: case ETXTBSY: return XR_IO_IN_USE;
    case ELOOP: case EMLINK: return XR_IO_TOO_MANY_LINKS;
    case ENAMETOOLONG: return XR_IO_NAME_TOO_LONG;
    case EPIPE: return XR_IO_BROKEN_PIPE;
    case EIO: case ENXIO: case ENODEV: return XR_IO_DEVICE_ERROR;
    case EINVAL: return XR_IO_INVALID_ARGUMENT;
    case EBADF: return XR_IO_FILE_CLOSED;
    case ENOSYS: case ENOTSUP: return XR_IO_NOT_SUPPORTED;
#if defined(EOPNOTSUPP) && EOPNOTSUPP != ENOTSUP
    case EOPNOTSUPP: return XR_IO_NOT_SUPPORTED;
#endif
    case EFBIG: case EOVERFLOW: return XR_IO_FILE_TOO_LARGE;
    default: return XR_IO_SYSTEM_ERROR | (uint32_t)error;
    }
}
/* Only memory of this process running out ends a file request; every other
 * error number is a refusal, which the caller publishes with OK. */
static inline XrOsIoStatus io_errno_refused(int error) {
    if (error == ENOMEM) return XR_OS_IO_OUT_OF_MEMORY;
    xr_io_refuse(io_errno_refusal(error));
    return XR_OS_IO_OK;
}
#endif /* XIO_POLICY_INTERNAL_H */
