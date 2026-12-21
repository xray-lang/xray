/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_file_owned.c - Synchronous and worker bytes, anchored owners and cleanup
 */
#include "os/os_file_owned.h"
#include "os/xfullpath_owned.h"
#include "base/xmalloc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "owned file %d: %s\n", __LINE__, #condition);                          \
            abort();                                                                               \
        }                                                                                          \
    } while (0)

typedef union FileBlock {
    long double alignment;
    void *pointer;
    size_t bytes;
} FileBlock;
static size_t file_live, file_bytes, file_attempts, file_fail_at = SIZE_MAX;
static XrOsIoStatus file_memory(void *context, size_t bytes, void **output) {
    CHECK(context == &file_live && output && !*output);
    if (file_attempts++ == file_fail_at)
        return XR_OS_IO_OUT_OF_MEMORY;
    if (bytes > SIZE_MAX - sizeof(FileBlock))
        return XR_OS_IO_OVERFLOW;
    FileBlock *block = xr_malloc(sizeof(*block) + bytes);
    if (!block)
        return XR_OS_IO_OUT_OF_MEMORY;
    block->bytes = bytes;
    ++file_live;
    file_bytes += bytes;
    *output = block + 1;
    return XR_OS_IO_OK;
}
static void file_memory_free(void *context, void *pointer) {
    CHECK(context == &file_live);
    if (!pointer)
        return;
    FileBlock *block = (FileBlock *) pointer - 1;
    CHECK(file_live && file_bytes >= block->bytes);
    --file_live;
    file_bytes -= block->bytes;
    xr_free(block);
}
#if defined(XR_OS_WINDOWS)
#include "os/win/file_owned_win.c"
typedef wchar_t FileNativePath;
#else
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "os/unix/file_owned_unix.c"
typedef char FileNativePath;
#endif

static void file_sync_contents(const FileNativePath *path, const uint8_t *expected, size_t length) {
    uint8_t actual[32];
    CHECK(length < sizeof(actual));
#if defined(XR_OS_WINDOWS)
    HANDLE handle = CreateFileW(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD got = 0;
    CHECK(handle != INVALID_HANDLE_VALUE);
    CHECK(ReadFile(handle, actual, sizeof(actual), &got, NULL));
    CHECK(CloseHandle(handle));
#else
    int descriptor = open(path, O_RDONLY | O_CLOEXEC);
    CHECK(descriptor >= 0);
    ssize_t got = read(descriptor, actual, sizeof(actual));
    CHECK(got >= 0 && close(descriptor) == 0);
#endif
    CHECK((size_t)got == length && (!length || !memcmp(actual, expected, length)));
}

static void file_sync_close(XrOsFileOwner *owner, const FileNativePath *path) {
    XrOsFileOwner copy = *owner;
    bool closed = false;
    CHECK(xr_os_io_file_close_sync(&copy, &closed) == XR_OS_IO_BAD_ARGUMENT && !closed);
#if defined(XR_OS_WINDOWS)
    HANDLE handle = CreateFileW(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(handle == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION);
#else
    (void)path;
    int descriptor = ((const OwnedFileState *)owner->state)->descriptor;
    CHECK(fcntl(descriptor, F_GETFD) != -1);
#endif
    CHECK(xr_os_io_file_close_sync(owner, &closed) == XR_OS_IO_OK && closed);
    CHECK(!owner->state && !owner->busy && !file_live && !file_bytes);
#if !defined(XR_OS_WINDOWS)
    CHECK(fcntl(descriptor, F_GETFD) == -1 && errno == EBADF);
#endif
    closed = false;
    CHECK(xr_os_io_file_close_sync(owner, &closed) == XR_OS_IO_OK && closed);
}

#if defined(XR_OS_WINDOWS)
static void file_sync_close_refused(XrOsFileOwner *owner) {
    OwnedFileState *state = owned_file_state(owner);
    CHECK(state);
    HANDLE handle = state->handle;
    size_t bytes = file_bytes;
    /* A close-protected real handle stays valid even when CloseHandle reports ERROR_INVALID_HANDLE. */
    DWORD protection = HANDLE_FLAG_PROTECT_FROM_CLOSE;
    CHECK(SetHandleInformation(handle, protection, protection));
    bool closed = false;
    CHECK(xr_os_io_file_close_sync(owner, &closed) == XR_OS_IO_IO && !closed);
    CHECK(owner->state == state && !owner->busy && file_live == 1 && file_bytes == bytes);
    DWORD flags = 0;
    CHECK(GetHandleInformation(handle, &flags) && (flags & protection));
    CHECK(SetHandleInformation(handle, protection, 0));
}
#endif

static void file_sync_execute(XrOsPathSpan path, const FileNativePath *native,
    const uint8_t *expected, size_t length) {
#if defined(XR_OS_WINDOWS)
    CHECK(io_windows_refused(ERROR_DISK_FULL) == XR_OS_IO_OK && xr_io_refusal() == XR_IO_NO_SPACE);
    CHECK(io_windows_refused(ERROR_HANDLE_DISK_FULL) == XR_OS_IO_OK && xr_io_refusal() == XR_IO_NO_SPACE);
    CHECK(io_windows_refused(ERROR_DISK_QUOTA_EXCEEDED) == XR_OS_IO_OK && xr_io_refusal() == XR_IO_QUOTA_EXCEEDED);
    CHECK(io_windows_refused(ERROR_OUTOFMEMORY) == XR_OS_IO_OUT_OF_MEMORY);
#else
    CHECK(io_errno_refused(ENOSPC) == XR_OS_IO_OK && xr_io_refusal() == XR_IO_NO_SPACE);
#if defined(EDQUOT)
    CHECK(io_errno_refused(EDQUOT) == XR_OS_IO_OK && xr_io_refusal() == XR_IO_QUOTA_EXCEEDED);
#endif
    CHECK(io_errno_refused(ENOMEM) == XR_OS_IO_OUT_OF_MEMORY);
#endif
    XrOsIoPolicy memory = {&file_live, file_memory, file_memory_free};
    XrOsFileOwner owner = {0};
    bool opened = false;
    size_t first_attempt = file_attempts;
    CHECK(xr_os_io_file_open_write_sync(&memory, path, true, &owner, &opened) == XR_OS_IO_OK && opened);
    size_t allocations = file_attempts - first_attempt;
    CHECK(owner.state && !owner.busy && file_live == 1 && allocations >= 2);
#if defined(XR_OS_WINDOWS)
    file_sync_close_refused(&owner);
#endif
    file_sync_close(&owner, native);
    file_sync_contents(native, expected, length);

    for (size_t index = 0; index < allocations; ++index) {
        opened = true;
        file_fail_at = file_attempts + index;
        CHECK(xr_os_io_file_open_write_sync(&memory, path, false, &owner, &opened) == XR_OS_IO_OUT_OF_MEMORY);
        file_fail_at = SIZE_MAX;
        CHECK(opened && !owner.state && !owner.busy && !file_live && !file_bytes);
        file_sync_contents(native, expected, length);
    }

    XrOsPathSpan embedded_nul = {path.text, path.length + 1};
    CHECK(xr_os_io_file_open_write_sync(&memory, embedded_nul, false, &owner, &opened) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(opened && !owner.state && !owner.busy && !file_live && !file_bytes);
#if defined(XR_OS_WINDOWS)
    const char *separator = strrchr(path.text, '\\');
#else
    const char *separator = strrchr(path.text, '/');
#endif
    CHECK(separator && separator > path.text);
    XrOsPathSpan directory = {path.text, (size_t)(separator - path.text)};
    CHECK(xr_os_io_file_open_write_sync(&memory, directory, false, &owner, &opened) == XR_OS_IO_OK && !opened);
    CHECK(xr_io_refusal() == XR_IO_IS_DIRECTORY);
    CHECK(!owner.state && !owner.busy && !file_live && !file_bytes);
    opened = true;
    CHECK(xr_os_io_file_open_read_sync(&memory, directory, &owner, &opened) == XR_OS_IO_OK && !opened);
    CHECK(xr_io_refusal() == XR_IO_IS_DIRECTORY);
    CHECK(!owner.state && !owner.busy && !file_live && !file_bytes);
    file_sync_contents(native, expected, length);

    CHECK(xr_os_io_file_open_write_sync(&memory, path, false, &owner, &opened) == XR_OS_IO_OK && opened);
    file_sync_close(&owner, native);
    file_sync_contents(native, NULL, 0);
}

static void file_sync_transfer(XrOsPathSpan path, const FileNativePath *native) {
    static const uint8_t expected[] = {0x41, 0x00, 0xff, 0x0d, 0x0a, 0x1a, 0x80};
    XrOsIoPolicy memory = {&file_live, file_memory, file_memory_free};
    XrOsFileOwner owner = {0};
    bool opened = false;
    CHECK(xr_os_io_file_open_write_sync(&memory, path, false, &owner, &opened) == XR_OS_IO_OK && opened);
    size_t written = 123;
    XrOsFileOwner copy = owner;
    CHECK(xr_os_io_file_write_sync(&copy, expected, 1, &written) == XR_OS_IO_BAD_ARGUMENT && written == 123);
    CHECK(xr_os_io_file_write_sync(&owner, NULL, 1, &written) == XR_OS_IO_BAD_ARGUMENT && written == 123);
    CHECK(xr_os_io_file_write_sync(&owner, expected, 1, NULL) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_file_write_sync(&owner, NULL, 0, &written) == XR_OS_IO_OK && written == 0);
#if defined(XR_OS_MACOS)
    int descriptor = ((const OwnedFileState *)owner.state)->descriptor;
    CHECK(fcntl(descriptor, F_GETNOSIGPIPE) == 0);
#endif
    CHECK(xr_os_io_file_write_sync(&owner, expected, 3, &written) == XR_OS_IO_OK && written == 3);
#if defined(XR_OS_MACOS)
    CHECK(fcntl(descriptor, F_GETNOSIGPIPE) == 1);
#endif
    CHECK(xr_os_io_file_write_sync(&owner, expected + 3, 2, &written) == XR_OS_IO_OK && written == 2);
    file_sync_close(&owner, native);
    file_sync_contents(native, expected, 5);

    CHECK(xr_os_io_file_open_write_sync(&memory, path, true, &owner, &opened) == XR_OS_IO_OK && opened);
    CHECK(xr_os_io_file_write_sync(&owner, expected + 5, 2, &written) == XR_OS_IO_OK && written == 2);
    file_sync_close(&owner, native);
    CHECK(xr_os_io_file_write_sync(&owner, expected, 1, &written) == XR_OS_IO_BAD_ARGUMENT && written == 2);
    CHECK(xr_os_io_file_write_sync(&owner, NULL, 0, &written) == XR_OS_IO_BAD_ARGUMENT && written == 2);
    file_sync_contents(native, expected, sizeof(expected));
}

static void file_sync_read_sequence(XrOsFileOwner *owner, const uint8_t *expected, size_t length) {
    uint8_t actual[32];
    CHECK(length > 3 && length < sizeof(actual));
    memset(actual, 0xa5, sizeof(actual));
    size_t received = 123;
    XrOsFileOwner copy = *owner;
    CHECK(!xr_os_io_file_readable_sync(&copy));
    CHECK(xr_os_io_file_read_sync(&copy, actual, 1, &received) == XR_OS_IO_BAD_ARGUMENT && received == 123);
    CHECK(xr_os_io_file_read_sync(owner, NULL, 1, &received) == XR_OS_IO_BAD_ARGUMENT && received == 123);
    CHECK(xr_os_io_file_read_sync(owner, actual, 1, NULL) == XR_OS_IO_BAD_ARGUMENT);
    OwnedFileState *state = owner->state;
    state->action = XR_OS_FILE_FLUSH;
    CHECK(!xr_os_io_file_readable_sync(owner));
    CHECK(xr_os_io_file_read_sync(owner, actual, 1, &received) == XR_OS_IO_BAD_ARGUMENT && received == 123);
    state->action = XR_OS_FILE_OPEN_READ;

    size_t written = 123;
    CHECK(xr_os_io_file_write_sync(owner, expected, 1, &written) == XR_OS_IO_IO && written == 123);
    CHECK(xr_io_refusal() == XR_IO_NOT_WRITABLE);
    CHECK(xr_os_io_file_write_sync(owner, NULL, 0, &written) == XR_OS_IO_OK && written == 0);

    CHECK(xr_os_io_file_read_sync(owner, NULL, 0, &received) == XR_OS_IO_OK && received == 0);
    CHECK(xr_os_io_file_read_sync(owner, actual, 3, &received) == XR_OS_IO_OK && received == 3);
    CHECK(xr_os_io_file_read_sync(owner, actual + 3, sizeof(actual) - 3, &received) == XR_OS_IO_OK &&
          received == length - 3);
    CHECK(!memcmp(actual, expected, length) && actual[length] == 0xa5);
    CHECK(xr_os_io_file_read_sync(owner, actual + length, 1, &received) == XR_OS_IO_OK && received == 0 &&
          actual[length] == 0xa5);
    CHECK(xr_os_io_file_read_sync(owner, actual + length, 1, &received) == XR_OS_IO_OK && received == 0 &&
          actual[length] == 0xa5);
}

static void file_sync_read_execute(XrOsPathSpan path, const FileNativePath *native,
    const uint8_t *expected, size_t length) {
    XrOsIoPolicy memory = {&file_live, file_memory, file_memory_free};
    XrOsFileOwner owner = {0};
    bool opened = false;
    size_t first_attempt = file_attempts;
    CHECK(xr_os_io_file_open_read_sync(&memory, path, &owner, &opened) == XR_OS_IO_OK && opened);
    size_t allocations = file_attempts - first_attempt;
    CHECK(allocations >= 2 && file_live == 1 && xr_os_io_file_readable_sync(&owner));
    first_attempt = file_attempts;
    file_sync_read_sequence(&owner, expected, length);
    CHECK(file_attempts == first_attempt && file_live == 1 && !owner.busy);
    file_sync_close(&owner, native);
    CHECK(!xr_os_io_file_readable_sync(&owner));
    size_t received = 123;
    uint8_t byte = 0xa5;
    CHECK(xr_os_io_file_read_sync(&owner, &byte, 1, &received) == XR_OS_IO_BAD_ARGUMENT && received == 123);
    CHECK(xr_os_io_file_read_sync(&owner, NULL, 0, &received) == XR_OS_IO_BAD_ARGUMENT && received == 123);

    CHECK(xr_os_io_file_open_write_sync(&memory, path, true, &owner, &opened) == XR_OS_IO_OK && opened);
    CHECK(!xr_os_io_file_readable_sync(&owner));
    CHECK(xr_os_io_file_read_sync(&owner, &byte, 1, &received) == XR_OS_IO_IO && received == 123 && byte == 0xa5);
    CHECK(xr_os_io_file_read_sync(&owner, NULL, 0, &received) == XR_OS_IO_OK && received == 0);
    file_sync_close(&owner, native);

    for (size_t index = 0; index < allocations; ++index) {
        opened = true;
        file_fail_at = file_attempts + index;
        CHECK(xr_os_io_file_open_read_sync(&memory, path, &owner, &opened) == XR_OS_IO_OUT_OF_MEMORY);
        file_fail_at = SIZE_MAX;
        CHECK(opened && !owner.state && !owner.busy && !file_live && !file_bytes);
    }
    XrOsPathSpan embedded_nul = {path.text, path.length + 1};
    CHECK(xr_os_io_file_open_read_sync(&memory, embedded_nul, &owner, &opened) == XR_OS_IO_BAD_ARGUMENT && opened);
    CHECK(!owner.state && !owner.busy && !file_live && !file_bytes);
    CHECK(path.length > 4 && !memcmp(path.text + path.length - 4, ".bin", 4));
    XrOsPathSpan missing = {path.text, path.length - 4};
    CHECK(xr_os_io_file_open_read_sync(&memory, missing, &owner, &opened) == XR_OS_IO_OK && !opened);
    CHECK(!owner.state && !owner.busy && !file_live && !file_bytes);
    file_sync_contents(native, expected, length);
}

#if defined(XR_OS_WINDOWS)
static bool file_current(void *context) {
    return !*(bool *) context;
}
static XrOsFileProgress file_terminal(XrOsFileOperation *operation) {
    ULONGLONG end = GetTickCount64() + 5000;
    XrOsFileProgress result = {0};
    do {
        CHECK(xr_os_io_file_poll(operation, &result) == XR_OS_IO_OK);
        if (result.terminal)
            return result;
        Sleep(0);
    } while (GetTickCount64() < end);
    CHECK(false);
    return result;
}
static void file_operation_done(XrOsFileOperation *operation) {
    bool closed = false;
    CHECK(xr_os_io_file_operation_close(operation, &closed) == XR_OS_IO_OK && closed &&
          !operation->state);
}
static void file_opened(const XrOsIoPolicy *memory, const XrOsFileQuery *query, const char *path,
                        bool writing, bool append, XrOsFileOwner *owner) {
    XrOsFileOperation operation = {0};
    XrOsFileRequest request = {.action = writing ? XR_OS_FILE_OPEN_WRITE : XR_OS_FILE_OPEN_READ,
                               .path = path,
                               .path_length = strlen(path),
                               .append = append,
                               .standard_stream = -1};
    CHECK(xr_os_io_file_open_begin(memory, query, &request, owner, &operation) == XR_OS_IO_OK);
    XrOsFileOperation premature = {0};
    XrOsFileRequest read = {.action = XR_OS_FILE_READ, .standard_stream = -1, .length = 1};
    CHECK(xr_os_io_file_begin(memory, query, &read, owner, &premature) == XR_OS_IO_BAD_ARGUMENT &&
          !premature.state);
    XrOsFileProgress result = file_terminal(&operation);
    CHECK(result.status == XR_OS_IO_OK && result.success);
    bool closed = true;
    CHECK(xr_os_io_file_close(owner, &closed) == XR_OS_IO_OK && !closed);
    XrOsFileOwner copied = *owner;
    closed = true;
    CHECK(xr_os_io_file_close(&copied, &closed) == XR_OS_IO_BAD_ARGUMENT && closed);
    XrOsFileOperation copied_operation = operation;
    XrOsFileProgress unchanged = {.count = 123};
    CHECK(xr_os_io_file_poll(&copied_operation, &unchanged) == XR_OS_IO_BAD_ARGUMENT &&
          unchanged.count == 123);
    file_operation_done(&operation);
}
static void file_written(const XrOsIoPolicy *memory, const XrOsFileQuery *query,
                         XrOsFileOwner *owner, const uint8_t *bytes, size_t length) {
    size_t written = 123;
    CHECK(xr_os_io_file_write_sync(owner, bytes, length, &written) == XR_OS_IO_BAD_ARGUMENT && written == 123);
    XrOsFileOperation operation = {0};
    XrOsFileRequest request = {
        .action = XR_OS_FILE_WRITE, .standard_stream = -1, .bytes = bytes, .length = length};
    CHECK(xr_os_io_file_begin(memory, query, &request, owner, &operation) == XR_OS_IO_OK);
    XrOsFileProgress result = file_terminal(&operation);
    CHECK(result.status == XR_OS_IO_OK && result.success && result.count == length);
    file_operation_done(&operation);
}
static void file_owner_done(XrOsFileOwner *owner) {
    bool closed = false;
    CHECK(xr_os_io_file_close(owner, &closed) == XR_OS_IO_OK && closed && !owner->state);
    closed = false;
    CHECK(xr_os_io_file_close(owner, &closed) == XR_OS_IO_OK && closed);
}
typedef struct FileReentry {
    const XrOsIoPolicy *memory;
    XrOsFileOwner *owner;
    XrOsFileOperation *operation;
    const char *path;
    bool observed, current;
} FileReentry;
static bool file_reentrant_current(void *context) {
    FileReentry *query = context;
    if (query->observed)
        return query->current;
    query->observed = true;
    bool closed = false;
    CHECK(xr_os_io_file_close(query->owner, &closed) == XR_OS_IO_BAD_ARGUMENT && !closed);
    CHECK(xr_os_io_file_operation_close(query->operation, &closed) == XR_OS_IO_BAD_ARGUMENT &&
          !closed);
    XrOsFileRequest open = {.action = XR_OS_FILE_OPEN_READ,
                            .path = query->path,
                            .path_length = strlen(query->path),
                            .standard_stream = -1};
    CHECK(xr_os_io_file_open_begin(query->memory, NULL, &open, query->owner, query->operation) ==
          XR_OS_IO_BAD_ARGUMENT);
    XrOsFileRequest read = {.action = XR_OS_FILE_READ, .standard_stream = -1, .length = 1};
    CHECK(xr_os_io_file_begin(query->memory, NULL, &read, query->owner, query->operation) ==
          XR_OS_IO_BAD_ARGUMENT);
    return query->current;
}
static void file_query_reentry(const XrOsIoPolicy *memory, const char *path) {
    XrOsFileOwner owner = {0};
    XrOsFileOperation operation = {0};
    FileReentry context = {memory, &owner, &operation, path, false, true};
    XrOsFileQuery query = {&context, file_reentrant_current};
    XrOsFileRequest request = {.action = XR_OS_FILE_OPEN_READ,
                               .path = path,
                               .path_length = strlen(path),
                               .standard_stream = -1};
    CHECK(xr_os_io_file_open_begin(memory, &query, &request, &owner, &operation) == XR_OS_IO_OK);
    CHECK(context.observed && file_terminal(&operation).success);
    file_operation_done(&operation);
    request = (XrOsFileRequest) {.action = XR_OS_FILE_READ, .standard_stream = -1, .length = 1};
    context.observed = false;
    CHECK(xr_os_io_file_begin(memory, &query, &request, &owner, &operation) == XR_OS_IO_OK);
    CHECK(context.observed && file_terminal(&operation).success);
    file_operation_done(&operation);
    context.observed = false;
    context.current = false;
    CHECK(xr_os_io_file_begin(memory, &query, &request, &owner, &operation) == XR_OS_IO_CANCELLED);
    CHECK(context.observed && !owner.busy && !operation.busy && !operation.state);
    file_owner_done(&owner);
    context.observed = false;
    request = (XrOsFileRequest) {.action = XR_OS_FILE_OPEN_READ,
                                 .path = path,
                                 .path_length = strlen(path),
                                 .standard_stream = -1};
    CHECK(xr_os_io_file_open_begin(memory, &query, &request, &owner, &operation) ==
          XR_OS_IO_CANCELLED);
    CHECK(context.observed && !owner.busy && !operation.busy && !owner.state && !operation.state);
    CHECK(!file_live && !file_bytes);
}
static void file_open_allocation_failures(const XrOsIoPolicy *memory, const XrOsFileQuery *query,
                                          const char *path) {
    for (size_t index = 0; index < 16; ++index) {
        XrOsFileOwner owner = {0};
        XrOsFileOperation operation = {0};
        XrOsFileRequest request = {.action = XR_OS_FILE_OPEN_READ,
                                   .path = path,
                                   .path_length = strlen(path),
                                   .standard_stream = -1};
        file_fail_at = file_attempts + index;
        XrOsIoStatus status = xr_os_io_file_open_begin(memory, query, &request, &owner, &operation);
        file_fail_at = SIZE_MAX;
        CHECK(status == XR_OS_IO_OK || status == XR_OS_IO_OUT_OF_MEMORY);
        if (status == XR_OS_IO_OK) {
            XrOsFileProgress progress = file_terminal(&operation);
            CHECK(progress.success && progress.status == XR_OS_IO_OK);
        }
        file_operation_done(&operation);
        file_owner_done(&owner);
        CHECK(!file_live && !file_bytes);
        if (status == XR_OS_IO_OK) {
            CHECK(index >= 4);
            return;
        }
    }
    CHECK(false);
}
static void file_kernel_execute(void) {
    size_t live = file_live, bytes = file_bytes;
    bool cancelled = false;
    XrOsIoPolicy memory = {&file_live, file_memory, file_memory_free};
    XrOsFileQuery query = {&cancelled, file_current};
    wchar_t temporary[32768], directory[32768], wide[32768];
    char path[98304];
    DWORD length = GetTempPathW(32768, temporary);
    CHECK(length && length < 32768);
    CHECK(swprintf(directory, 32768, L"%lsxray-file-%lu-%llu-\x4e2d", temporary,
                   GetCurrentProcessId(), GetTickCount64()) > 0);
    CHECK(CreateDirectoryW(directory, NULL));
    CHECK(swprintf(wide, 32768, L"%ls\\bytes-\x6587.bin", directory) > 0);
    int encoded = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, path,
                                      (int) sizeof(path), NULL, NULL);
    CHECK(encoded > 0);
    static const uint8_t expected[] = {0x0d, 0x0a, 0x1a, 0x00, 0xff, 0x42, 0x00, 0xe4, 0xb8, 0xad};
    uint8_t input[sizeof(expected)];
    memcpy(input, expected, sizeof(input));
    XrOsFileOwner owner = {0};
    file_opened(&memory, &query, path, true, false, &owner);
    file_written(&memory, &query, &owner, input, sizeof(input));
    file_owner_done(&owner);
    file_opened(&memory, &query, path, true, false, &owner);
    file_written(&memory, &query, &owner, input, 7);
    XrOsFileOperation operation = {0};
    XrOsFileRequest flush = {.action = XR_OS_FILE_FLUSH, .standard_stream = -1};
    CHECK(xr_os_io_file_begin(&memory, &query, &flush, &owner, &operation) == XR_OS_IO_OK);
    XrOsFileProgress result = file_terminal(&operation);
    CHECK(result.status == XR_OS_IO_OK && result.success);
    file_operation_done(&operation);
    file_owner_done(&owner);
    file_opened(&memory, &query, path, true, true, &owner);
    file_written(&memory, &query, &owner, input + 7, sizeof(input) - 7);
    file_owner_done(&owner);
    CHECK(!memcmp(input, expected, sizeof(input)));
    HANDLE exclusive =
        CreateFileW(wide, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(exclusive != INVALID_HANDLE_VALUE);
    uint8_t actual[sizeof(expected) + 1] = {0};
    DWORD got = 0;
    CHECK(ReadFile(exclusive, actual, sizeof(actual), &got, NULL) && got == sizeof(expected) &&
          !memcmp(actual, expected, sizeof(expected)));
    CHECK(CloseHandle(exclusive));
    file_opened(&memory, &query, path, false, false, &owner);
    size_t used = 0;
    do {
        XrOsFileRequest read = {.action = XR_OS_FILE_READ, .standard_stream = -1, .length = 4};
        CHECK(xr_os_io_file_begin(&memory, &query, &read, &owner, &operation) == XR_OS_IO_OK);
        result = file_terminal(&operation);
        CHECK(result.status == XR_OS_IO_OK && result.success && result.count <= 4 &&
              used + result.count <= sizeof(expected));
        if (result.count) {
            CHECK(result.bytes);
            memcpy(actual + used, result.bytes, result.count);
            used += result.count;
        }
        file_operation_done(&operation);
    } while (result.count);
    CHECK(used == sizeof(expected) && !memcmp(actual, expected, sizeof(expected)));
    file_owner_done(&owner);
    XrOsFileRequest request = {.action = XR_OS_FILE_OPEN_READ,
                               .path = path,
                               .path_length = strlen(path),
                               .standard_stream = -1};
    file_fail_at = file_attempts;
    CHECK(xr_os_io_file_open_begin(&memory, &query, &request, &owner, &operation) ==
          XR_OS_IO_OUT_OF_MEMORY);
    file_fail_at = SIZE_MAX;
    CHECK(!owner.state && !operation.state);
    cancelled = true;
    CHECK(xr_os_io_file_open_begin(&memory, &query, &request, &owner, &operation) ==
              XR_OS_IO_CANCELLED &&
          !owner.state && !operation.state);
    cancelled = false;
    char invalid[1];
    memset(invalid, 0xff, sizeof(invalid));
    request.path = invalid;
    request.path_length = sizeof(invalid);
    CHECK(xr_os_io_file_open_begin(&memory, &query, &request, &owner, &operation) ==
          XR_OS_IO_BAD_ARGUMENT);
    file_operation_done(&operation);
    file_owner_done(&owner);
    file_query_reentry(&memory, path);
    file_open_allocation_failures(&memory, &query, path);
    XrOsPathSpan filename = {path, (size_t)encoded - 1};
    file_sync_read_execute(filename, wide, expected, sizeof(expected));
    file_sync_execute(filename, wide, expected, sizeof(expected));
    file_sync_transfer(filename, wide);
    CHECK(DeleteFileW(wide) && RemoveDirectoryW(directory));
    CHECK(file_live == live && file_bytes == bytes);
}
#else
static void file_sync_short_write(XrOsPathSpan name) {
    static const uint8_t payload[] = "ABCDE";
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        struct sigaction ignored = {.sa_handler=SIG_IGN};
        CHECK(sigemptyset(&ignored.sa_mask) == 0 && sigaction(SIGXFSZ, &ignored, NULL) == 0);
        struct rlimit limit;
        CHECK(getrlimit(RLIMIT_FSIZE, &limit) == 0);
        limit.rlim_cur = 3;
        CHECK(setrlimit(RLIMIT_FSIZE, &limit) == 0);
        XrOsIoPolicy memory = {&file_live, file_memory, file_memory_free};
        XrOsFileOwner owner = {0};
        bool opened = false;
        CHECK(xr_os_io_file_open_write_sync(&memory, name, false, &owner, &opened) == XR_OS_IO_OK && opened);
        size_t written = 123;
        CHECK(xr_os_io_file_write_sync(&owner, payload, 5, &written) == XR_OS_IO_OK && written == 3);
        CHECK(xr_os_io_file_write_sync(&owner, payload + 3, 2, &written) == XR_OS_IO_IO && written == 3);
        file_sync_close(&owner, name.text);
        _exit(0);
    }
    int status = 0;
    pid_t completed;
    do { completed = waitpid(child, &status, 0); } while (completed < 0 && errno == EINTR);
    CHECK(completed == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    file_sync_contents(name.text, payload, 3);
}

static void file_sync_broken_pipe(const char *directory) {
    char fifo[128];
    int length = snprintf(fifo, sizeof(fifo), "%s/broken-pipe", directory);
    CHECK(length > 0 && (size_t)length < sizeof(fifo) && mkfifo(fifo, 0600) == 0);
    int reader = open(fifo, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    CHECK(reader >= 0);
    XrOsIoPolicy memory = {&file_live, file_memory, file_memory_free};
    XrOsFileOwner owner = {0};
    XrOsPathSpan name = {fifo, (size_t)length};
    bool opened = false;
    CHECK(xr_os_io_file_open_write_sync(&memory, name, true, &owner, &opened) == XR_OS_IO_OK && opened);
    CHECK(close(reader) == 0);

    struct sigaction original, default_action = {.sa_handler=SIG_DFL};
    CHECK(sigemptyset(&default_action.sa_mask) == 0 && sigaction(SIGPIPE, &default_action, &original) == 0);
    sigset_t pipe, previous, current;
    CHECK(sigemptyset(&pipe) == 0 && sigaddset(&pipe, SIGPIPE) == 0);
    CHECK(pthread_sigmask(SIG_UNBLOCK, &pipe, &previous) == 0);
    const uint8_t byte = 42;
    size_t written = 123;
    CHECK(xr_os_io_file_write_sync(&owner, &byte, 1, &written) == XR_OS_IO_IO && written == 123);
    CHECK(pthread_sigmask(SIG_SETMASK, NULL, &current) == 0 && sigismember(&current, SIGPIPE) == 0);
    CHECK(sigpending(&current) == 0 && sigismember(&current, SIGPIPE) == 0);

    CHECK(pthread_sigmask(SIG_BLOCK, &pipe, NULL) == 0 && raise(SIGPIPE) == 0);
    CHECK(xr_os_io_file_write_sync(&owner, &byte, 1, &written) == XR_OS_IO_IO && written == 123);
    CHECK(pthread_sigmask(SIG_SETMASK, NULL, &current) == 0 && sigismember(&current, SIGPIPE) == 1);
    CHECK(sigpending(&current) == 0 && sigismember(&current, SIGPIPE) == 1);
    int pending;
    CHECK(sigwait(&pipe, &pending) == 0 && pending == SIGPIPE);
    CHECK(sigaction(SIGPIPE, &original, NULL) == 0 && pthread_sigmask(SIG_SETMASK, &previous, NULL) == 0);

    file_sync_close(&owner, fifo);
    CHECK(unlink(fifo) == 0);
}

static void file_kernel_execute(void) {
    XrOsFileOwner owner = {0};
    XrOsFileOperation operation = {0};
    XrOsFileProgress progress = {.count = 123};
    bool closed = false;
    XrOsFileRequest request = {.action = XR_OS_FILE_READ, .standard_stream = 0, .length = 1};
    CHECK(xr_os_io_file_open_begin(NULL, NULL, &request, &owner, &operation) ==
          XR_OS_IO_UNSUPPORTED);
    CHECK(xr_os_io_file_begin(NULL, NULL, &request, &owner, &operation) == XR_OS_IO_UNSUPPORTED);
    CHECK(xr_os_io_file_poll(&operation, &progress) == XR_OS_IO_UNSUPPORTED &&
          progress.count == 123);
    CHECK(xr_os_io_file_cancel(&operation) == XR_OS_IO_UNSUPPORTED);
    CHECK(xr_os_io_file_operation_close(&operation, &closed) == XR_OS_IO_UNSUPPORTED && !closed);
    CHECK(xr_os_io_file_close(&owner, &closed) == XR_OS_IO_UNSUPPORTED && !closed && !owner.state &&
          !operation.state);

    char directory[] = "/tmp/xray-file-XXXXXX";
    char path[sizeof(directory) + 32];
    CHECK(mkdtemp(directory));
    int count = snprintf(path, sizeof(path), "%s/bytes-\xe6\x96\x87.bin", directory);
    CHECK(count > 0 && (size_t)count < sizeof(path));
    static const uint8_t expected[] = {0x0d, 0x0a, 0x1a, 0x00, 0xff, 0x42, 0x00, 0xe4, 0xb8, 0xad};
    int descriptor = open(path, O_CREAT | O_WRONLY | O_EXCL | O_CLOEXEC, 0600);
    CHECK(descriptor >= 0);
    CHECK(write(descriptor, expected, sizeof(expected)) == (ssize_t)sizeof(expected));
    CHECK(close(descriptor) == 0);
    XrOsPathSpan filename = {path, (size_t)count};
    file_sync_read_execute(filename, path, expected, sizeof(expected));
    file_sync_execute(filename, path, expected, sizeof(expected));
    file_sync_transfer(filename, path);
    file_sync_short_write(filename);
    file_sync_broken_pipe(directory);
    CHECK(unlink(path) == 0);

    XrOsIoPolicy memory = {&file_live, file_memory, file_memory_free};
    bool opened = false;
    mode_t previous = umask(0);
    XrOsIoStatus status = xr_os_io_file_open_write_sync(&memory, filename, true, &owner, &opened);
    (void)umask(previous);
    CHECK(status == XR_OS_IO_OK && opened);
    struct stat created;
    CHECK(stat(path, &created) == 0 && (created.st_mode & 07777) == 0644);
    file_sync_close(&owner, path);
    CHECK(unlink(path) == 0 && rmdir(directory) == 0);
}
#endif

static bool file_path_current(void *context) {
    CHECK(context == &file_live);
    return true;
}
static void file_fullpath(void) {
    XrOsIoPolicy memory = {&file_live, file_memory, file_memory_free};
    char *output = NULL;
#if defined(XR_OS_WINDOWS)
    wchar_t wide[32768];
    char expected[98304];
    DWORD count = GetCurrentDirectoryW(32768, wide);
    CHECK(count && count < 32768);
    CHECK(xr_win_utf16_to_utf8(wide, count, expected, sizeof(expected)));
    size_t length = strlen(expected);
    if (length && expected[length - 1] != '\\')
        expected[length++] = '\\';
    memcpy(expected + length, "leaf", 5);
    size_t first_attempt = file_attempts;
    CHECK(xr_os_io_fullpath_owned(&memory, ".\\absent-parent\\..\\leaf", file_path_current,
                                  &output) == XR_OS_IO_OK);
    CHECK(output && !strcmp(output, expected));
    size_t allocations = file_attempts - first_attempt;
    file_memory_free(memory.context, output);
    output = NULL;
    CHECK(allocations && !file_live && !file_bytes);
    for (size_t index = 0; index < allocations; ++index) {
        file_fail_at = file_attempts + index;
        CHECK(xr_os_io_fullpath_owned(&memory, ".\\leaf", file_path_current, &output) ==
              XR_OS_IO_OUT_OF_MEMORY);
        CHECK(!output && !file_live && !file_bytes);
        file_fail_at = SIZE_MAX;
    }
    CHECK(xr_os_io_fullpath_owned(&memory, "\xc0\x80", file_path_current, &output) ==
          XR_OS_IO_BAD_ARGUMENT);
    CHECK(!output && !file_live && !file_bytes);
#else
    CHECK(xr_os_io_fullpath_owned(&memory, "/tmp/absent", file_path_current, &output) ==
          XR_OS_IO_UNSUPPORTED);
    CHECK(!output && !file_live && !file_bytes);
#endif
}
#include "file_standard_test.inc.c"

int main(int argc, char **argv) {
    if (argc == 2) return file_standard_test(argv[1]);
    CHECK(argc == 1);
    file_kernel_execute();
    file_fullpath();
    CHECK(!file_live && !file_bytes);
    puts("owned file bytes, synchronous transfers, cleanup and lexical absolute paths PASS");
    return 0;
}
