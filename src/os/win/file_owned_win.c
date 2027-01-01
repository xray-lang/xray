/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * file_owned_win.c - Synchronous file owners
 */
#include "../os_file_owned.h"
#include "../file_metadata_path.inc.h"
#include "../../base/xwindows_utf8.h"
#include <stdio.h>

typedef struct OwnedFileState {
    XrOsFileOwner *anchor;
    XrOsIoPolicy memory;
    HANDLE handle;
    XrOsFileAction action;
    /* The handle's file type, for the blocking hint of a read. */
    DWORD type;
} OwnedFileState;

static OwnedFileState *owned_file_sync_state(const XrOsFileOwner *owner) {
    OwnedFileState *file = owner && !owner->busy ? owner->state : NULL;
    return file && file->anchor == owner && file->handle && file->handle != INVALID_HANDLE_VALUE ? file : NULL;
}
static XrOsIoStatus owned_file_path(const XrOsIoPolicy *memory, XrOsPathSpan path, wchar_t **output, bool *refused) {
    char *text = NULL;
    XrOsIoStatus status = metadata_path_owned(memory, path.text, path.length, NULL, &text);
    if (status == XR_OS_IO_OK && path.length > (size_t)32767 * 3) xr_win_path_refuse(refused, XR_IO_NAME_TOO_LONG);
    if (status == XR_OS_IO_OK && !*refused) {
        status = xr_win_utf8_path_owned_classified(memory, text, output, refused);
        if (*refused) status = XR_OS_IO_OK;
    }
    if (text) memory->free(memory->context, text);
    return status;
}

static HANDLE owned_file_open(const wchar_t *path, XrOsFileAction action, bool append) {
    DWORD access = action == XR_OS_FILE_OPEN_READ ? GENERIC_READ : (append ? FILE_APPEND_DATA : GENERIC_WRITE);
    DWORD creation = action == XR_OS_FILE_OPEN_READ ? OPEN_EXISTING : (append ? OPEN_ALWAYS : CREATE_ALWAYS);
    return CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
        creation, FILE_ATTRIBUTE_NORMAL, NULL);
}
static DWORD owned_file_transfer_length(size_t length) {
    return length > MAXDWORD ? MAXDWORD : (DWORD)length;
}
static XrOsIoStatus owned_file_refused(int64_t reason) {
    xr_io_refuse(reason);
    return XR_OS_IO_IO;
}
static XrOsIoStatus owned_file_transfer_error(DWORD error) {
    XrOsIoStatus status = io_windows_refused(error);
    return status == XR_OS_IO_OK ? XR_OS_IO_IO : status;
}
/* Bytes that did arrive are a result, unless this process ran out of memory. */
static XrOsIoStatus owned_file_transferred(BOOL okay, DWORD count, DWORD error) {
    XrOsIoStatus status = okay ? XR_OS_IO_OK : owned_file_transfer_error(error);
    return status == XR_OS_IO_IO && count ? XR_OS_IO_OK : status;
}
static bool owned_file_input_ended(DWORD error) {
    return error == ERROR_HANDLE_EOF || error == ERROR_BROKEN_PIPE;
}
/* Windows reports a directory as access denied. */
static XrOsIoStatus owned_file_open_refused(const wchar_t *path, DWORD error) {
    DWORD attributes = error == ERROR_ACCESS_DENIED ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY))
        return io_windows_refused(error);
    xr_io_refuse(XR_IO_IS_DIRECTORY);
    return XR_OS_IO_OK;
}

/* A console read waits for input. A pipe read waits for a peer unless bytes
 * are already there. Opening a pipe never waits: a busy pipe refuses. */
static XrOsBlockingWait owned_file_read_wait(HANDLE handle, DWORD type) {
    if (type == FILE_TYPE_CHAR) return XR_OS_WAIT_PEER;
    if (type != FILE_TYPE_PIPE) return XR_OS_WAIT_STORAGE;
    DWORD available = 0;
    return PeekNamedPipe(handle, NULL, 0, NULL, &available, NULL) && available ?
        XR_OS_WAIT_STORAGE : XR_OS_WAIT_PEER;
}

XR_FUNC XrOsIoStatus xr_os_io_file_open_observed(const XrOsIoPolicy *memory, XrOsPathSpan path,
    XrOsFileAction action, bool append, XrOsFileOwner *owner, bool *opened,
    const XrOsBlockingObserver *observer) {
    if (!io_policy_valid(memory) || !path.text || !owner || owner->state || owner->busy || !opened ||
        (action != XR_OS_FILE_OPEN_READ && action != XR_OS_FILE_OPEN_WRITE) ||
        (observer && (!observer->begin || !observer->end)))
        return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    wchar_t *wide = NULL;
    bool refused = false;
    XrIoContext io = {memory, XR_OS_IO_OK};
    io_status(&io, owned_file_path(memory, path, &wide, &refused));
    OwnedFileState *file = refused ? NULL : io_alloc(&io, sizeof(*file));
    if (file) {
        if (observer) observer->begin(observer->context, XR_OS_WAIT_STORAGE);
        HANDLE handle = owned_file_open(wide, action, append);
        DWORD error = handle == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
        if (observer) observer->end(observer->context);
        if (handle != INVALID_HANDLE_VALUE) {
            *file = (OwnedFileState){.anchor=owner,.memory=*memory,.handle=handle,.action=action,
                .type=GetFileType(handle)};
            owner->state = file;
        } else {
            io_status(&io, owned_file_open_refused(wide, error));
            io_free(&io, file);
        }
    }
    io_free(&io, wide);
    owner->busy = false;
    if (io.status == XR_OS_IO_OK) *opened = owner->state != NULL;
    return io.status;
}

XR_FUNC bool xr_os_io_file_readable_sync(const XrOsFileOwner *owner) {
    const OwnedFileState *file = owned_file_sync_state(owner);
    return file && file->action == XR_OS_FILE_OPEN_READ;
}

XR_FUNC XrOsIoStatus xr_os_io_file_read_observed(XrOsFileOwner *owner, uint8_t *bytes,
    size_t capacity, size_t *received, const XrOsBlockingObserver *observer) {
    const OwnedFileState *file = owned_file_sync_state(owner);
    if (!file || !received || (capacity && !bytes) ||
        (observer && (!observer->begin || !observer->end))) return XR_OS_IO_BAD_ARGUMENT;
    if (!capacity) { *received = 0; return XR_OS_IO_OK; }
    if (file->action != XR_OS_FILE_OPEN_READ) return owned_file_refused(XR_IO_NOT_READABLE);

    HANDLE handle = file->handle;
    DWORD requested = owned_file_transfer_length(capacity);
    DWORD count = 0;
    owner->busy = true;
    if (observer) observer->begin(observer->context, owned_file_read_wait(handle, file->type));
    BOOL okay = ReadFile(handle, bytes, requested, &count, NULL);
    DWORD error = okay ? ERROR_SUCCESS : GetLastError();
    if (observer) observer->end(observer->context);
    owner->busy = false;
    XrOsIoStatus status = owned_file_transferred(okay || owned_file_input_ended(error), count, error);
    if (status == XR_OS_IO_OK) *received = count;
    return status;
}

XR_FUNC XrOsIoStatus xr_os_io_file_write_observed(XrOsFileOwner *owner, const uint8_t *bytes,
    size_t length, size_t *written, const XrOsBlockingObserver *observer) {
    OwnedFileState *file = owned_file_sync_state(owner);
    if (!file || !written || (length && !bytes) ||
        (observer && (!observer->begin || !observer->end))) return XR_OS_IO_BAD_ARGUMENT;
    if (!length) { *written = 0; return XR_OS_IO_OK; }
    if (file->action != XR_OS_FILE_OPEN_WRITE) return owned_file_refused(XR_IO_NOT_WRITABLE);

    HANDLE handle = file->handle;
    DWORD requested = owned_file_transfer_length(length);
    DWORD count = 0;
    owner->busy = true;
    if (observer) observer->begin(observer->context, XR_OS_WAIT_STORAGE);
    BOOL okay = WriteFile(handle, bytes, requested, &count, NULL);
    DWORD error = okay ? ERROR_SUCCESS : GetLastError();
    if (observer) observer->end(observer->context);
    owner->busy = false;
    XrOsIoStatus status = owned_file_transferred(okay, count, error);
    if (status == XR_OS_IO_OK) *written = count;
    return status;
}

/* Borrow the same Win32 handles as native print. CRT text-mode input
 * would fold CRLF and stop at Ctrl-Z, and fread can wait for a full buffer. */
static XrOsIoStatus standard_stream_transfer(int stream, uint8_t *input, const uint8_t *output,
    size_t length, size_t *actual, const XrOsBlockingObserver *observer) {
    HANDLE handle = GetStdHandle(stream == 0 ? STD_INPUT_HANDLE :
        stream == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    if (!handle || handle == INVALID_HANDLE_VALUE) return owned_file_refused(XR_IO_FILE_CLOSED);
    DWORD requested = owned_file_transfer_length(length), count = 0;
    /* A write-only pipe cannot be probed with PeekNamedPipe. Use the
     * ordinary observed file-write hint until a wait is established. */
    if (observer) observer->begin(observer->context,
        input ? owned_file_read_wait(handle, GetFileType(handle)) : XR_OS_WAIT_STORAGE);
    BOOL okay = input ? ReadFile(handle, input, requested, &count, NULL) :
        WriteFile(handle, output, requested, &count, NULL);
    DWORD error = okay ? ERROR_SUCCESS : GetLastError();
    if (observer) observer->end(observer->context);
    XrOsIoStatus status = owned_file_transferred(okay || (input && owned_file_input_ended(error)), count, error);
    if (status == XR_OS_IO_OK) *actual = count;
    return status;
}

static XrOsIoStatus standard_stream_flush(int stream, const XrOsBlockingObserver *observer) {
    HANDLE handle = GetStdHandle(stream == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    if (!handle || handle == INVALID_HANDLE_VALUE) return owned_file_refused(XR_IO_FILE_CLOSED);
    if (observer) observer->begin(observer->context, XR_OS_WAIT_STORAGE);
    (void)_set_doserrno(0);
    int result = fflush(stream == 1 ? stdout : stderr);
    unsigned long error = 0;
    if (result) (void)_get_doserrno(&error);
    if (observer) observer->end(observer->context);
    return result ? owned_file_transfer_error(error) : XR_OS_IO_OK;
}

#include "../file_standard.inc.c"

XR_FUNC XrOsIoStatus xr_os_io_file_close_sync(XrOsFileOwner *owner, bool *closed) {
    if (!owner || owner->busy || !closed) return XR_OS_IO_BAD_ARGUMENT;
    if (!owner->state) { *closed = true; return XR_OS_IO_OK; }
    OwnedFileState *file = owned_file_sync_state(owner);
    if (!file) return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    DWORD error = CloseHandle(file->handle) ? ERROR_SUCCESS : GetLastError();
    DWORD flags = 0;
    bool retired = error == ERROR_SUCCESS || (error == ERROR_INVALID_HANDLE &&
        !GetHandleInformation(file->handle, &flags) && GetLastError() == ERROR_INVALID_HANDLE);
    if (retired) {
        XrOsIoPolicy memory = file->memory;
        owner->state = NULL;
        memory.free(memory.context, file);
    }
    owner->busy = false;
    if (error == ERROR_SUCCESS) *closed = true;
    return error == ERROR_SUCCESS ? XR_OS_IO_OK : owned_file_transfer_error(error);
}
