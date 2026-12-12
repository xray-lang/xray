/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * file_temp_unix.c - Darwin and Linux exclusive temporary creation
 */
#include "../os_file_temp.h"
#include "../../base/xio_policy.inc.h"

XR_FUNC XrOsFileTempMode xr_os_io_temp_mode(bool directory) {
    (void)directory;
#if defined(XR_OS_MACOS) || defined(XR_OS_LINUX)
    return XR_OS_TEMP_COMMIT_ON_CREATE;
#else
    return XR_OS_TEMP_UNAVAILABLE;
#endif
}

static bool file_temp_request_valid(const XrOsFileTempRequest *request,
    const XrOsFileTempOwner *owner, const bool *created) {
    return request && owner && !owner->state && created && request->prepare &&
        request->root.text && io_policy_valid(request->policy);
}

#if defined(XR_OS_MACOS) || defined(XR_OS_LINUX)
#include "../file_metadata_path.inc.h"
#include "../os_random.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static XrOsIoStatus file_temp_allocate(void *context, size_t bytes, void **output) {
    const XrOsIoPolicy *policy = ((const XrOsFileTempRequest *)context)->policy;
    return policy->alloc(policy->context, bytes, output);
}

static void file_temp_free(void *context, void *bytes) {
    const XrOsIoPolicy *policy = ((const XrOsFileTempRequest *)context)->policy;
    policy->free(policy->context, bytes);
}

static bool file_temp_current(void *context) {
    const XrOsFileTempRequest *request = context;
    return !request->current || request->current(request->context);
}

static XrOsIoStatus file_temp_error(int error) {
    switch (error) {
    case EACCES: case EPERM: case ENOENT: case ENOTDIR: case EROFS: case ELOOP:
    case ENAMETOOLONG: case ENOSPC: case EMLINK: case EDQUOT:
        return XR_OS_IO_OK;
    case EMFILE: case ENFILE: return XR_OS_IO_MEMORY_LIMIT;
    case EOVERFLOW: return XR_OS_IO_OVERFLOW;
    default: return io_errno_status(error);
    }
}

static void file_temp_leaf(char *name) {
    static const char hex[] = "0123456789abcdef";
    unsigned char random[16];
    xr_random_bytes(random, sizeof(random));
    memcpy(name, "xr-", 3);
    for (size_t index = 0; index < sizeof(random); ++index) {
        name[3 + index * 2] = hex[random[index] >> 4];
        name[4 + index * 2] = hex[random[index] & 15];
    }
    name[35] = 0;
}

/* The child descriptor is consumed even after a late close error. */
static bool file_temp_create_at(int parent, const char *leaf, bool directory) {
    if (directory) return mkdirat(parent, leaf, 0700) == 0;
    int file = openat(parent, leaf, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (file < 0) return false;
    (void)close(file);
    return true;
}

static XrOsIoStatus file_temp_commit(XrOsFileTempRequest *request, const char *root,
    bool directory, bool *created) {
    size_t length = request->root.length;
    if (length > (size_t)INT_MAX - 36) return XR_OS_IO_OVERFLOW;
    size_t prefix = length + (root[length - 1] != '/');
    XrIoContext io = {request->policy, XR_OS_IO_OK};
    char *candidate = io_alloc(&io, prefix + 36);
    if (!candidate) return io.status == XR_OS_IO_OK ? XR_OS_IO_BAD_ARGUMENT : io.status;
    memcpy(candidate, root, length);
    if (prefix != length) candidate[length] = '/';
    int parent = -1;
    if (!file_temp_current(request)) io.status = XR_OS_IO_CANCELLED;
    else {
        /* Keep a directory reference without requiring read permission.
         * Child creation checks search and write access on that directory. */
#if defined(XR_OS_LINUX)
        parent = open(root, O_PATH | O_DIRECTORY | O_CLOEXEC);
#else
        parent = open(root, O_SEARCH | O_CLOEXEC);
#endif
        if (parent < 0) io.status = file_temp_error(errno);
    }
    for (unsigned attempt = 0; parent >= 0 && attempt < 32; ++attempt) {
        if (!file_temp_current(request)) { io.status = XR_OS_IO_CANCELLED; break; }
        file_temp_leaf(candidate + prefix);
        io.status = request->prepare(request->context, candidate, prefix + 35);
        if (io.status != XR_OS_IO_OK) break;
        if (!file_temp_current(request)) { io.status = XR_OS_IO_CANCELLED; break; }
        if (file_temp_create_at(parent, candidate + prefix, directory)) {
            *created = true;
            break;
        }
        int error = errno;
        if (error != EEXIST) { io.status = file_temp_error(error); break; }
    }
    /* Both platforms consume the descriptor even on a late close error.
     * After exclusive creation commits, retirement cannot change the result. */
    if (parent >= 0 && close(parent) != 0 && !*created)
        io_status(&io, io_errno_status(errno));
    io_free(&io, candidate);
    return io.status;
}
#endif

static XrOsIoStatus file_temp_create(const XrOsFileTempRequest *request,
    XrOsFileTempOwner *owner, bool *created, bool directory) {
    if (!file_temp_request_valid(request, owner, created)) return XR_OS_IO_BAD_ARGUMENT;
#if defined(XR_OS_MACOS) || defined(XR_OS_LINUX)
    XrOsFileTempRequest work = *request;
    XrOsIoPolicy proxy = {&work, file_temp_allocate, file_temp_free};
    char *root = NULL;
    XrOsIoStatus status = metadata_path_owned(&proxy, request->root.text, request->root.length,
        file_temp_current, &root);
    bool committed = false;
    if (status == XR_OS_IO_OK && request->root.length)
        status = file_temp_commit(&work, root, directory, &committed);
    if (root) proxy.free(proxy.context, root);
    if (status == XR_OS_IO_OK) *created = committed;
    return status;
#else
    (void)directory;
    return XR_OS_IO_UNSUPPORTED;
#endif
}

XR_FUNC XrOsIoStatus xr_os_io_temp_directory(const XrOsFileTempRequest *request,
    XrOsFileTempOwner *owner, bool *created) {
    return file_temp_create(request, owner, created, true);
}

XR_FUNC XrOsIoStatus xr_os_io_temp_file(const XrOsFileTempRequest *request,
    XrOsFileTempOwner *owner, bool *created) {
    return file_temp_create(request, owner, created, false);
}

XR_FUNC XrOsIoStatus xr_os_io_temp_finish(const XrOsIoPolicy *policy, XrOsFileTempOwner *owner, bool keep) {
    (void)keep;
    if (!owner || owner->state || !io_policy_valid(policy)) return XR_OS_IO_BAD_ARGUMENT;
    return XR_OS_IO_OK;
}
