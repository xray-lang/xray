/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_file_owned.c - Synchronous bytes, anchored owners and cleanup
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

/* Without an observer. */
static XrOsIoStatus file_open_write(const XrOsIoPolicy *memory, XrOsPathSpan path, bool append,
    XrOsFileOwner *owner, bool *opened) {
    return xr_os_io_file_open_observed(memory, path, XR_OS_FILE_OPEN_WRITE, append, owner, opened, NULL);
}
static XrOsIoStatus file_open_read(const XrOsIoPolicy *memory, XrOsPathSpan path, XrOsFileOwner *owner, bool *opened) {
    return xr_os_io_file_open_observed(memory, path, XR_OS_FILE_OPEN_READ, false, owner, opened, NULL);
}
static XrOsIoStatus file_read(XrOsFileOwner *owner, uint8_t *bytes, size_t capacity, size_t *received) {
    return xr_os_io_file_read_observed(owner, bytes, capacity, received, NULL);
}
static XrOsIoStatus file_write(XrOsFileOwner *owner, const uint8_t *bytes, size_t length, size_t *written) {
    return xr_os_io_file_write_observed(owner, bytes, length, written, NULL);
}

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
    OwnedFileState *state = owned_file_sync_state(owner);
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
    CHECK(file_open_write(&memory, path, true, &owner, &opened) == XR_OS_IO_OK && opened);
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
        CHECK(file_open_write(&memory, path, false, &owner, &opened) == XR_OS_IO_OUT_OF_MEMORY);
        file_fail_at = SIZE_MAX;
        CHECK(opened && !owner.state && !owner.busy && !file_live && !file_bytes);
        file_sync_contents(native, expected, length);
    }

    XrOsPathSpan embedded_nul = {path.text, path.length + 1};
    CHECK(file_open_write(&memory, embedded_nul, false, &owner, &opened) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(opened && !owner.state && !owner.busy && !file_live && !file_bytes);
#if defined(XR_OS_WINDOWS)
    const char *separator = strrchr(path.text, '\\');
#else
    const char *separator = strrchr(path.text, '/');
#endif
    CHECK(separator && separator > path.text);
    XrOsPathSpan directory = {path.text, (size_t)(separator - path.text)};
    CHECK(file_open_write(&memory, directory, false, &owner, &opened) == XR_OS_IO_OK && !opened);
    CHECK(xr_io_refusal() == XR_IO_IS_DIRECTORY);
    CHECK(!owner.state && !owner.busy && !file_live && !file_bytes);
    opened = true;
    CHECK(file_open_read(&memory, directory, &owner, &opened) == XR_OS_IO_OK && !opened);
    CHECK(xr_io_refusal() == XR_IO_IS_DIRECTORY);
    CHECK(!owner.state && !owner.busy && !file_live && !file_bytes);
    file_sync_contents(native, expected, length);

    CHECK(file_open_write(&memory, path, false, &owner, &opened) == XR_OS_IO_OK && opened);
    file_sync_close(&owner, native);
    file_sync_contents(native, NULL, 0);
}

static void file_sync_transfer(XrOsPathSpan path, const FileNativePath *native) {
    static const uint8_t expected[] = {0x41, 0x00, 0xff, 0x0d, 0x0a, 0x1a, 0x80};
    XrOsIoPolicy memory = {&file_live, file_memory, file_memory_free};
    XrOsFileOwner owner = {0};
    bool opened = false;
    CHECK(file_open_write(&memory, path, false, &owner, &opened) == XR_OS_IO_OK && opened);
    size_t written = 123;
    XrOsFileOwner copy = owner;
    CHECK(file_write(&copy, expected, 1, &written) == XR_OS_IO_BAD_ARGUMENT && written == 123);
    CHECK(file_write(&owner, NULL, 1, &written) == XR_OS_IO_BAD_ARGUMENT && written == 123);
    CHECK(file_write(&owner, expected, 1, NULL) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(file_write(&owner, NULL, 0, &written) == XR_OS_IO_OK && written == 0);
#if defined(XR_OS_MACOS)
    int descriptor = ((const OwnedFileState *)owner.state)->descriptor;
    CHECK(fcntl(descriptor, F_GETNOSIGPIPE) == 0);
#endif
    CHECK(file_write(&owner, expected, 3, &written) == XR_OS_IO_OK && written == 3);
#if defined(XR_OS_MACOS)
    CHECK(fcntl(descriptor, F_GETNOSIGPIPE) == 1);
#endif
    CHECK(file_write(&owner, expected + 3, 2, &written) == XR_OS_IO_OK && written == 2);
    file_sync_close(&owner, native);
    file_sync_contents(native, expected, 5);

    CHECK(file_open_write(&memory, path, true, &owner, &opened) == XR_OS_IO_OK && opened);
    CHECK(file_write(&owner, expected + 5, 2, &written) == XR_OS_IO_OK && written == 2);
    file_sync_close(&owner, native);
    CHECK(file_write(&owner, expected, 1, &written) == XR_OS_IO_BAD_ARGUMENT && written == 2);
    CHECK(file_write(&owner, NULL, 0, &written) == XR_OS_IO_BAD_ARGUMENT && written == 2);
    file_sync_contents(native, expected, sizeof(expected));
}

static void file_sync_read_sequence(XrOsFileOwner *owner, const uint8_t *expected, size_t length) {
    uint8_t actual[32];
    CHECK(length > 3 && length < sizeof(actual));
    memset(actual, 0xa5, sizeof(actual));
    size_t received = 123;
    XrOsFileOwner copy = *owner;
    CHECK(!xr_os_io_file_readable_sync(&copy));
    CHECK(file_read(&copy, actual, 1, &received) == XR_OS_IO_BAD_ARGUMENT && received == 123);
    CHECK(file_read(owner, NULL, 1, &received) == XR_OS_IO_BAD_ARGUMENT && received == 123);
    CHECK(file_read(owner, actual, 1, NULL) == XR_OS_IO_BAD_ARGUMENT);

    size_t written = 123;
    CHECK(file_write(owner, expected, 1, &written) == XR_OS_IO_IO && written == 123);
    CHECK(xr_io_refusal() == XR_IO_NOT_WRITABLE);
    CHECK(file_write(owner, NULL, 0, &written) == XR_OS_IO_OK && written == 0);

    CHECK(file_read(owner, NULL, 0, &received) == XR_OS_IO_OK && received == 0);
    CHECK(file_read(owner, actual, 3, &received) == XR_OS_IO_OK && received == 3);
    CHECK(file_read(owner, actual + 3, sizeof(actual) - 3, &received) == XR_OS_IO_OK &&
          received == length - 3);
    CHECK(!memcmp(actual, expected, length) && actual[length] == 0xa5);
    CHECK(file_read(owner, actual + length, 1, &received) == XR_OS_IO_OK && received == 0 &&
          actual[length] == 0xa5);
    CHECK(file_read(owner, actual + length, 1, &received) == XR_OS_IO_OK && received == 0 &&
          actual[length] == 0xa5);
}

static void file_sync_read_execute(XrOsPathSpan path, const FileNativePath *native,
    const uint8_t *expected, size_t length) {
    XrOsIoPolicy memory = {&file_live, file_memory, file_memory_free};
    XrOsFileOwner owner = {0};
    bool opened = false;
    size_t first_attempt = file_attempts;
    CHECK(file_open_read(&memory, path, &owner, &opened) == XR_OS_IO_OK && opened);
    size_t allocations = file_attempts - first_attempt;
    CHECK(allocations >= 2 && file_live == 1 && xr_os_io_file_readable_sync(&owner));
    first_attempt = file_attempts;
    file_sync_read_sequence(&owner, expected, length);
    CHECK(file_attempts == first_attempt && file_live == 1 && !owner.busy);
    file_sync_close(&owner, native);
    CHECK(!xr_os_io_file_readable_sync(&owner));
    size_t received = 123;
    uint8_t byte = 0xa5;
    CHECK(file_read(&owner, &byte, 1, &received) == XR_OS_IO_BAD_ARGUMENT && received == 123);
    CHECK(file_read(&owner, NULL, 0, &received) == XR_OS_IO_BAD_ARGUMENT && received == 123);

    CHECK(file_open_write(&memory, path, true, &owner, &opened) == XR_OS_IO_OK && opened);
    CHECK(!xr_os_io_file_readable_sync(&owner));
    CHECK(file_read(&owner, &byte, 1, &received) == XR_OS_IO_IO && received == 123 && byte == 0xa5);
    CHECK(file_read(&owner, NULL, 0, &received) == XR_OS_IO_OK && received == 0);
    file_sync_close(&owner, native);

    for (size_t index = 0; index < allocations; ++index) {
        opened = true;
        file_fail_at = file_attempts + index;
        CHECK(file_open_read(&memory, path, &owner, &opened) == XR_OS_IO_OUT_OF_MEMORY);
        file_fail_at = SIZE_MAX;
        CHECK(opened && !owner.state && !owner.busy && !file_live && !file_bytes);
    }
    XrOsPathSpan embedded_nul = {path.text, path.length + 1};
    CHECK(file_open_read(&memory, embedded_nul, &owner, &opened) == XR_OS_IO_BAD_ARGUMENT && opened);
    CHECK(!owner.state && !owner.busy && !file_live && !file_bytes);
    CHECK(path.length > 4 && !memcmp(path.text + path.length - 4, ".bin", 4));
    XrOsPathSpan missing = {path.text, path.length - 4};
    CHECK(file_open_read(&memory, missing, &owner, &opened) == XR_OS_IO_OK && !opened);
    CHECK(!owner.state && !owner.busy && !file_live && !file_bytes);
    file_sync_contents(native, expected, length);
}

#if defined(XR_OS_WINDOWS)
static void file_kernel_execute(void) {
    size_t live = file_live, bytes = file_bytes;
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
    HANDLE created = CreateFileW(wide, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD written = 0;
    CHECK(created != INVALID_HANDLE_VALUE);
    CHECK(WriteFile(created, expected, sizeof(expected), &written, NULL) && written == sizeof(expected));
    CHECK(CloseHandle(created));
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
        CHECK(file_open_write(&memory, name, false, &owner, &opened) == XR_OS_IO_OK && opened);
        size_t written = 123;
        CHECK(file_write(&owner, payload, 5, &written) == XR_OS_IO_OK && written == 3);
        CHECK(file_write(&owner, payload + 3, 2, &written) == XR_OS_IO_IO && written == 3);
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
    CHECK(file_open_write(&memory, name, true, &owner, &opened) == XR_OS_IO_OK && opened);
    CHECK(close(reader) == 0);

    struct sigaction original, default_action = {.sa_handler=SIG_DFL};
    CHECK(sigemptyset(&default_action.sa_mask) == 0 && sigaction(SIGPIPE, &default_action, &original) == 0);
    sigset_t pipe, previous, current;
    CHECK(sigemptyset(&pipe) == 0 && sigaddset(&pipe, SIGPIPE) == 0);
    CHECK(pthread_sigmask(SIG_UNBLOCK, &pipe, &previous) == 0);
    const uint8_t byte = 42;
    size_t written = 123;
    CHECK(file_write(&owner, &byte, 1, &written) == XR_OS_IO_IO && written == 123);
    CHECK(pthread_sigmask(SIG_SETMASK, NULL, &current) == 0 && sigismember(&current, SIGPIPE) == 0);
    CHECK(sigpending(&current) == 0 && sigismember(&current, SIGPIPE) == 0);

    CHECK(pthread_sigmask(SIG_BLOCK, &pipe, NULL) == 0 && raise(SIGPIPE) == 0);
    CHECK(file_write(&owner, &byte, 1, &written) == XR_OS_IO_IO && written == 123);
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
    XrOsIoStatus status = file_open_write(&memory, filename, true, &owner, &opened);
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
