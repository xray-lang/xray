/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * file_mutation_win.inc.h - Steps that every removal on Windows shares
 */
#ifndef XR_OS_FILE_MUTATION_WIN_INTERNAL_H
#define XR_OS_FILE_MUTATION_WIN_INTERNAL_H
#include "../os_file_mutation.h"
#include "../file_metadata_path.inc.h"
#include "../../base/xwindows_utf8.h"

static inline XrOsIoStatus file_mutation_locator(const XrOsIoPolicy *policy, XrOsPathSpan path,
    bool (*current)(void *), wchar_t **output, bool *refused) {
    char *terminated = NULL;
    XrOsIoStatus status = metadata_path_owned(policy, path.text, path.length, current, &terminated);
    *refused = false;
    if (status != XR_OS_IO_OK) return status;
    /* Full UTF validation precedes this UTF-16 capacity consequence. */
    if (path.length > (size_t)32767 * 3) xr_win_path_refuse(refused, XR_IO_NAME_TOO_LONG);
    else {
        status = xr_win_utf8_path_owned_classified(policy, terminated, output, refused);
        if (*refused) status = XR_OS_IO_OK;
    }
    policy->free(policy->context, terminated);
    if (status == XR_OS_IO_OK && current && !current(policy->context)) status = XR_OS_IO_CANCELLED;
    return status;
}
static inline bool file_mutation_current(const XrOsIoPolicy *policy, bool (*current)(void *), XrIoContext *io) {
    return !current || current(policy->context) || io_status(io, XR_OS_IO_CANCELLED);
}
/* Removes the entry that a handle names, also a read-only one. The handle has
 * the right to write attributes if the entry may be read-only. */
static inline bool file_mutation_remove_handle(const XrOsIoPolicy *policy, bool (*current)(void *),
    HANDLE handle, XrIoContext *io) {
    FILE_ATTRIBUTE_TAG_INFO tag;
    if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag, sizeof(tag))) {
        io_status(io, io_windows_refused(GetLastError()));
        return false;
    }
    if (tag.FileAttributes & FILE_ATTRIBUTE_READONLY) {
        FILE_BASIC_INFO basic = {0};
        basic.FileAttributes = tag.FileAttributes & ~FILE_ATTRIBUTE_READONLY;
        if (!basic.FileAttributes) basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
        if (!file_mutation_current(policy, current, io)) return false;
        if (!SetFileInformationByHandle(handle, FileBasicInfo, &basic, sizeof(basic))) {
            io_status(io, io_windows_refused(GetLastError()));
            return false;
        }
    }
    if (!file_mutation_current(policy, current, io)) return false;
    FILE_DISPOSITION_INFO disposition = {TRUE};
    if (!SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition))) {
        io_status(io, io_windows_refused(GetLastError()));
        return false;
    }
    return true;
}
#endif
