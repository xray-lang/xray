/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * file_mutation_win.c - Wide path mutations with final-write cancellation
 */
#include "file_mutation_win.inc.h"

static XrOsIoStatus file_mutation_closed(XrOsFileMetadataOwner *owner, XrOsIoStatus status) {
    XrOsIoStatus closed = xr_os_io_file_metadata_close(owner);
    return status == XR_OS_IO_OK ? closed : status;
}
XR_FUNC XrOsIoStatus xr_os_io_path_mkdir(const XrOsIoPolicy *policy,
    XrOsPathSpan path, bool (*current)(void *), bool *output) {
    if (!io_policy_valid(policy) || !output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    wchar_t *wide = NULL; bool refused = false, changed = false;
    io_status(&io, file_mutation_locator(policy, path, current, &wide, &refused));
    if (io.status == XR_OS_IO_OK && !refused && file_mutation_current(policy, current, &io)) {
        changed = CreateDirectoryW(wide, NULL) != 0;
        if (!changed) {
            DWORD error = GetLastError();
            if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) {
                DWORD attributes = GetFileAttributesW(wide);
                if (attributes == INVALID_FILE_ATTRIBUTES) io_status(&io, io_windows_refused(GetLastError()));
                else if (attributes & FILE_ATTRIBUTE_DIRECTORY) changed = true;
                else xr_io_refuse(XR_IO_NOT_DIRECTORY);
            } else io_status(&io, io_windows_refused(error));
        }
    }
    io_free(&io, wide);
    if (io.status == XR_OS_IO_OK) *output = changed;
    return io.status;
}
XR_FUNC XrOsIoStatus xr_os_io_path_rename(const XrOsIoPolicy *policy,
    XrOsPathSpan old_path, XrOsPathSpan new_path, bool (*current)(void *), bool *output) {
    if (!io_policy_valid(policy) || !output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    wchar_t *from = NULL, *to = NULL;
    bool from_refused = false, to_refused = false, changed = false;
    io_status(&io, file_mutation_locator(policy, old_path, current, &from, &from_refused));
    if (io.status == XR_OS_IO_OK)
        io_status(&io, file_mutation_locator(policy, new_path, current, &to, &to_refused));
    if (io.status == XR_OS_IO_OK && !from_refused && !to_refused && file_mutation_current(policy, current, &io)) {
        changed = MoveFileExW(from, to, 0) != 0;
        if (!changed) io_status(&io, io_windows_refused(GetLastError()));
    }
    io_free(&io, to); io_free(&io, from);
    if (io.status == XR_OS_IO_OK) *output = changed;
    return io.status;
}

XR_FUNC XrOsIoStatus xr_os_io_path_remove(const XrOsIoPolicy *policy,
    XrOsPathSpan path, bool (*current)(void *), XrOsFileMetadataOwner *owner, bool *output) {
    if (!io_policy_valid(policy) || !owner || owner->handle || !output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    wchar_t *wide = NULL; bool refused = false, changed = false;
    io_status(&io, file_mutation_locator(policy, path, current, &wide, &refused));
    if (io.status == XR_OS_IO_OK && !refused && file_mutation_current(policy, current, &io)) {
        DWORD attributes = GetFileAttributesW(wide);
        if (attributes == INVALID_FILE_ATTRIBUTES) io_status(&io, io_windows_refused(GetLastError()));
        else {
            DWORD access = DELETE | FILE_READ_ATTRIBUTES;
            if (attributes & FILE_ATTRIBUTE_READONLY) access |= FILE_WRITE_ATTRIBUTES;
            HANDLE handle = CreateFileW(wide, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
            if (handle == INVALID_HANDLE_VALUE) io_status(&io, io_windows_refused(GetLastError()));
            else {
                owner->handle = (intptr_t)handle;
                changed = file_mutation_remove_handle(policy, current, handle, &io);
            }
        }
    }
    io_free(&io, wide);
    io.status = file_mutation_closed(owner, io.status);
    if (io.status == XR_OS_IO_OK) *output = changed;
    return io.status;
}
XR_FUNC XrOsIoStatus xr_os_io_path_utime_now(const XrOsIoPolicy *policy,
    XrOsPathSpan path, bool (*current)(void *), XrOsFileMetadataOwner *owner, bool *output) {
    if (!io_policy_valid(policy) || !owner || owner->handle || !output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    wchar_t *wide = NULL; bool refused = false, changed = false;
    io_status(&io, file_mutation_locator(policy, path, current, &wide, &refused));
    if (io.status == XR_OS_IO_OK && !refused && file_mutation_current(policy, current, &io)) {
        HANDLE handle = CreateFileW(wide, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (handle == INVALID_HANDLE_VALUE) io_status(&io, io_windows_refused(GetLastError()));
        else {
            owner->handle = (intptr_t)handle;
            FILETIME now; GetSystemTimeAsFileTime(&now);
            if (file_mutation_current(policy, current, &io)) {
                changed = SetFileTime(handle, NULL, &now, &now) != 0;
                if (!changed) io_status(&io, io_windows_refused(GetLastError()));
            }
        }
    }
    io_free(&io, wide);
    io.status = file_mutation_closed(owner, io.status);
    if (io.status == XR_OS_IO_OK) *output = changed;
    return io.status;
}
