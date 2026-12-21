/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * file_metadata_unix.c - Complete stat metadata with an independent lstat fact
 */
#include "../os_file_metadata.h"
#include "../file_metadata_path.inc.h"
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

XR_FUNC XrOsIoStatus xr_os_io_file_metadata_close(XrOsFileMetadataOwner *owner) {
    if (!owner || owner->handle) return XR_OS_IO_BAD_ARGUMENT;
    return XR_OS_IO_OK;
}
/* The platform names the fraction of a second differently. */
#if defined(XR_OS_MACOS)
#define METADATA_TIME(info, name) ((info)->st_##name##timespec)
#else
#define METADATA_TIME(info, name) ((info)->st_##name##tim)
#endif
static int64_t metadata_milliseconds(struct timespec time) {
    int64_t milliseconds;
    if (__builtin_mul_overflow((int64_t)time.tv_sec, INT64_C(1000), &milliseconds) ||
        __builtin_add_overflow(milliseconds, (int64_t)time.tv_nsec / 1000000, &milliseconds))
        return time.tv_sec < 0 ? INT64_MIN : INT64_MAX;
    return milliseconds;
}
static XrOsIoStatus metadata_stat_fields(const struct stat *target, const struct stat *leaf,
    XrOsFileMetadata *output) {
    _Static_assert(sizeof(target->st_size) <= sizeof(int64_t), "stat size fits the signed output representation");
    uintmax_t uid = (uintmax_t)target->st_uid, gid = (uintmax_t)target->st_gid;
    if (target->st_size < 0 || uid > INT64_MAX || gid > INT64_MAX)
        return XR_OS_IO_OVERFLOW;
    _Static_assert(sizeof(target->st_dev) <= sizeof(uint64_t) && sizeof(target->st_ino) <= sizeof(uint64_t),
        "file identity fits the 64-bit output representation");
    uint64_t device = (uint64_t)target->st_dev, inode = (uint64_t)target->st_ino;
    *output = (XrOsFileMetadata){true, (int64_t)target->st_size, (int64_t)(target->st_mode & 07777),
        metadata_milliseconds(METADATA_TIME(target, m)), metadata_milliseconds(METADATA_TIME(target, a)),
        metadata_milliseconds(METADATA_TIME(target, c)),
        {true, (int64_t)uid}, {true, (int64_t)gid},
        S_ISREG(target->st_mode), S_ISDIR(target->st_mode), S_ISLNK(leaf->st_mode), 0, 0};
    memcpy(&output->device, &device, sizeof(device));
    memcpy(&output->inode, &inode, sizeof(inode));
    return XR_OS_IO_OK;
}
XR_FUNC XrOsIoStatus xr_os_io_file_metadata(const XrOsIoPolicy *policy,
    const char *path, size_t length, bool (*current)(void *context),
    XrOsFileMetadataOwner *owner, XrOsFileMetadata *output) {
    if (!io_policy_valid(policy) || !owner || owner->handle || !output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    char *terminated = NULL;
    XrOsFileMetadata result = {0};
    io_status(&io, metadata_path_owned(policy, path, length, current, &terminated));
    if (io.status == XR_OS_IO_OK) {
        struct stat target, leaf;
        if (stat(terminated, &target) != 0 || lstat(terminated, &leaf) != 0) {
            io_status(&io, io_errno_refused(errno));
        } else io_status(&io, metadata_stat_fields(&target, &leaf, &result));
    }
    io_free(&io, terminated);
    if (io.status == XR_OS_IO_OK && current && !current(policy->context)) io.status = XR_OS_IO_CANCELLED;
    if (io.status == XR_OS_IO_OK) *output = result;
    return io.status;
}
