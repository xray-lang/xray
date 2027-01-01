/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * directory_clear_win.c - Removal below a directory through handles
 */
#include "../os_directory_owned.h"
#include "file_mutation_win.inc.h"
#include "relative_open_win.inc.h"

#define CLEAR_SEPARATOR '\\'

typedef struct ClearDirectory {
    HANDLE handle;
} ClearDirectory;

static intptr_t clear_handle(const ClearDirectory *directory) {
    return (intptr_t)directory->handle;
}

static void clear_close(ClearDirectory *directory) {
    (void)CloseHandle(directory->handle);
}
#include "../directory_clear.inc.h"

static void clear_refused(ClearWork *work, const char *name, DWORD error) {
    if (io_status(&work->io, io_windows_refused(error))) clear_keep(work, name);
}

/* Opens an entry of the innermost directory, and a link as the link. */
static DWORD clear_open(ClearWork *work, wchar_t *name, size_t units, ACCESS_MASK access, ULONG options,
    HANDLE *output) {
    RelativeOpenApi api = {0};
    if (!relative_open_api(&api)) return ERROR_NOT_SUPPORTED;
    if (units > USHRT_MAX / sizeof(wchar_t)) return ERROR_FILENAME_EXCED_RANGE;
    const USHORT bytes = (USHORT)(units * sizeof(wchar_t));
    UNICODE_STRING text = {bytes, bytes, name};
    /* The name comes from the directory itself, so its case is exact. */
    OBJECT_ATTRIBUTES attributes = {sizeof(attributes), clear_top(work)->directory.handle, &text, 0, NULL, NULL};
    IO_STATUS_BLOCK observed = {0};
    HANDLE handle = NULL;
    const NTSTATUS called = api.create(&handle, access | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &attributes, &observed,
        NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN,
        options | FILE_OPEN_REPARSE_POINT | FILE_OPEN_FOR_BACKUP_INTENT | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (called < 0) return api.error(called);
    *output = handle;
    return ERROR_SUCCESS;
}

/* A mount point or a symbolic link stands for another directory. */
static DWORD clear_shape(HANDLE handle, FILE_ATTRIBUTE_TAG_INFO *shape, bool *walk) {
    if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, shape, sizeof(*shape))) return GetLastError();
    const bool link = (shape->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
        IsReparseTagNameSurrogate(shape->ReparseTag);
    *walk = (shape->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !link;
    return ERROR_SUCCESS;
}

/* Removes a file, a link or an empty directory. */
static void clear_delete(ClearWork *work, const char *name, wchar_t *wide, size_t units) {
    FILE_ATTRIBUTE_TAG_INFO shape = {0};
    HANDLE handle = NULL;
    bool walk = false;
    DWORD error = clear_open(work, wide, units, DELETE, 0, &handle);
    if (error == ERROR_SUCCESS) {
        error = clear_shape(handle, &shape, &walk);
        if (error == ERROR_SUCCESS && (shape.FileAttributes & FILE_ATTRIBUTE_READONLY)) {
            (void)CloseHandle(handle);
            handle = NULL;
            error = clear_open(work, wide, units, DELETE | FILE_WRITE_ATTRIBUTES, 0, &handle);
        }
    }
    if (error != ERROR_SUCCESS) clear_refused(work, name, error);
    else if (!file_mutation_remove_handle(work->io.policy, work->current, handle, &work->io)) clear_keep(work, name);
    if (handle) (void)CloseHandle(handle);
}

static void clear_take(ClearWork *work, const char *name) {
    wchar_t *wide = NULL;
    size_t units = 0;
    if (!io_status(&work->io, xr_win_utf8_owned(work->io.policy, name, &wide, &units))) return;
    FILE_ATTRIBUTE_TAG_INFO shape = {0};
    HANDLE inner = NULL;
    bool walk = false;
    DWORD error = clear_open(work, wide, units, FILE_LIST_DIRECTORY, FILE_DIRECTORY_FILE, &inner);
    if (error == ERROR_SUCCESS) error = clear_shape(inner, &shape, &walk);
    else if (error == ERROR_DIRECTORY) error = ERROR_SUCCESS;
    if (error != ERROR_SUCCESS) clear_refused(work, name, error);
    if (walk) {
        clear_push(work, (ClearDirectory){.handle=inner}, name);
    } else {
        if (inner) (void)CloseHandle(inner);
        if (clear_current(work)) clear_delete(work, name, wide, units);
    }
    io_free(&work->io, wide);
}

static void clear_leave(ClearWork *work) {
    const char *name = clear_top(work)->name;
    clear_pop(work);
    wchar_t *wide = NULL;
    size_t units = 0;
    if (!io_status(&work->io, xr_win_utf8_owned(work->io.policy, name, &wide, &units))) return;
    clear_delete(work, name, wide, units);
    io_free(&work->io, wide);
}

static void clear_root(ClearWork *work, const wchar_t *path) {
    HANDLE handle = CreateFileW(path, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (handle == INVALID_HANDLE_VALUE) {
        clear_refused(work, NULL, GetLastError());
        return;
    }
    FILE_ATTRIBUTE_TAG_INFO shape = {0};
    bool walk = false;
    const DWORD error = clear_shape(handle, &shape, &walk);
    if (error == ERROR_SUCCESS && walk) {
        clear_push(work, (ClearDirectory){.handle=handle}, NULL);
        return;
    }
    (void)CloseHandle(handle);
    clear_refused(work, NULL, error == ERROR_SUCCESS ? ERROR_DIRECTORY : error);
}

XR_FUNC XrOsIoStatus xr_os_io_directory_clear(const XrOsIoPolicy *policy,
    XrOsPathSpan path, bool (*current)(void *), XrOsDirectoryText *left) {
    if (!io_policy_valid(policy) || !left || left->bytes || left->length) return XR_OS_IO_BAD_ARGUMENT;
    ClearWork work = {.io={policy, XR_OS_IO_OK}, .current=current};
    wchar_t *root = NULL;
    bool refused = false;
    io_status(&work.io, file_mutation_locator(policy, path, current, &root, &refused));
    if (refused) clear_keep(&work, NULL);
    else if (clear_current(&work)) clear_root(&work, root);
    io_free(&work.io, root);
    return clear_run(&work, left);
}
