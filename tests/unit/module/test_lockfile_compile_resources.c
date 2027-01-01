/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lockfile_compile_resources.c - Mandatory shared resources for package metadata
 */
#include "base/xmalloc.h"
#include "base/xcompile_resources.h"
#include "base/xio_policy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
typedef struct Allocation { void *pointer; size_t bytes; } Allocation;
static Allocation allocations[256];
static size_t calls, live, physical, fail_at = SIZE_MAX;
static void *counted_malloc(size_t bytes) {
    if (calls++ == fail_at) return NULL;
    void *memory = xr_malloc(bytes); if (!memory) return NULL;
    for (size_t i = 0; i < 256; ++i) if (!allocations[i].pointer) {
        allocations[i] = (Allocation){memory, bytes}; ++live; physical += bytes; return memory;
    }
    CHECK(false); return NULL;
}
static void counted_free(void *memory) {
    if (!memory) return;
    for (size_t i = 0; i < 256; ++i) if (allocations[i].pointer == memory) {
        physical -= allocations[i].bytes; --live; allocations[i] = (Allocation){0}; xr_free(memory); return;
    }
    CHECK(false);
}
#pragma push_macro("xr_malloc")
#pragma push_macro("xr_free")
#undef xr_malloc
#undef xr_free
#define xr_malloc counted_malloc
#define xr_free counted_free
#include "base/xcompile_resources.c"
#pragma pop_macro("xr_free")
#pragma pop_macro("xr_malloc")

static const XrCompileResourceLimits unlimited = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
static XrCompileResources *ledger(XrCompileResourceLimits limits) {
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    return resources;
}
static void release(XrCompileResources *resources) {
    xr_compile_resources_release(resources); CHECK(!live && !physical);
}
#include "module/xlockfile.h"

#include "os/os_dir.h"
#ifdef XR_OS_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
static size_t handles;
static bool fail_read;
static HANDLE WINAPI tracked_open(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
    DWORD creation, DWORD flags, HANDLE template_file) {
    HANDLE result = CreateFileW(path, access, share, security, creation, flags, template_file);
    if (result != INVALID_HANDLE_VALUE) ++handles;
    return result;
}
static BOOL WINAPI tracked_close(HANDLE handle) { BOOL ok = CloseHandle(handle); CHECK(ok && handles); --handles; return ok; }
static BOOL WINAPI checked_read(HANDLE handle, LPVOID buffer, DWORD count, LPDWORD read, LPOVERLAPPED overlapped) {
    if (fail_read) { SetLastError(ERROR_READ_FAULT); return FALSE; }
    return ReadFile(handle, buffer, count, read, overlapped);
}
#define CreateFileW tracked_open
#define CloseHandle tracked_close
#define ReadFile checked_read
#include "os/win/fs_win.c"
#undef CreateFileW
#undef CloseHandle
#undef ReadFile
#else
#include <unistd.h>
static size_t handles;
#include "os/unix/fs_unix.c"
#endif
#include "module/xlockfile.c"
static XrOsIoPolicy system_policy;
static char directory[96], archive[128], path[128];
static size_t memory_boundaries, oom_points;
static const char expected_checksum[] = "sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
static const char expected_text[] =
    "# xray.lock - Auto-generated, do not edit manually\n# Format version: 1\n\n"
    "[package.a/b]\nversion = \"1.2.3\"\nresolved = \"url\"\nchecksum = \"sum\"\n"
    "dependencies = [\"c/d@^1\"]\n\n";
static XrCompileResourceStats statistics(XrCompileResources *resources) {
    XrCompileResourceStats stats; CHECK(xr_compile_resources_stats(resources, &stats) == XR_COMPILE_RESOURCE_OK); return stats;
}
static void released(XrCompileResources *resources) { release(resources); CHECK(!handles); }
static void write_fixture(const char *target, const char *text) {
    XrOsIoStatus removed = xr_os_io_remove(&system_policy, target);
    CHECK(removed == XR_OS_IO_OK || removed == XR_OS_IO_NOT_FOUND);
    CHECK(xr_os_io_write_new_file_sync(&system_policy, target, (const uint8_t *)text, strlen(text)) == XR_OS_IO_OK);
}
static void setup(void) {
    system_policy = xr_os_io_system_policy();
#ifdef XR_OS_WINDOWS
    unsigned long id = GetCurrentProcessId();
#else
    unsigned long id = (unsigned long)getpid();
#endif
    CHECK(snprintf(directory, sizeof(directory), "package-resources-%lu", id) > 0);
    CHECK(snprintf(archive, sizeof(archive), "%s/archive", directory) > 0);
    CHECK(snprintf(path, sizeof(path), "%s/xray.lock", directory) > 0);
    CHECK(xr_os_io_mkdir(&system_policy, directory, 0700) == XR_OS_IO_OK);
    write_fixture(archive, "abc"); write_fixture(path, expected_text);
}
static XrLockfile *fixture_lock(const XrOsIoPolicy *policy) {
    XrLockfile *lock = NULL; CHECK(xr_lockfile_load_owned(policy, path, &lock) == XR_OS_IO_OK); return lock;
}
static void constructors(void) {
    XrCompileResources *resources = ledger(unlimited); XrOsIoPolicy policy = xr_compile_io_policy(resources); XrLockfile *loaded = fixture_lock(&policy);
    CHECK(loaded->package_count == 1 && loaded->packages[0].dep_count == 1);
    CHECK(!strcmp(loaded->packages[0].dependencies[0], "c/d@^1"));
    const XrLockedPackage *out = (const XrLockedPackage *)(uintptr_t)1;
    CHECK(xr_lockfile_find_owned(&policy, loaded, "missing", &out) == XR_OS_IO_NOT_FOUND && out == (const XrLockedPackage *)(uintptr_t)1);
    CHECK(xr_lockfile_add_package_owned(loaded, "a/b", "2", NULL, NULL) == XR_OS_IO_OK);
    CHECK(loaded->packages[0].dep_count == 1 && !strcmp(loaded->packages[0].version, "2"));
    xr_lockfile_free_owned(loaded); released(resources);
}
static void owner_memory(void) {
    XrCompileResources *resources = ledger(unlimited); XrOsIoPolicy policy = xr_compile_io_policy(resources);
    XrLockfile *output = NULL;
    CHECK(xr_lockfile_new_owned(&policy, &output) == XR_OS_IO_OK && output);
    XrCompileResourceStats exact = statistics(resources);
    CHECK(exact.held_bytes == physical && exact.peak_bytes == physical);
    xr_lockfile_free_owned(output); released(resources);
    for (unsigned minus = 0; minus < 2; ++minus) {
        XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_FINITE, exact.peak_bytes - minus, true};
        resources = ledger(limits); policy = xr_compile_io_policy(resources); output = (XrLockfile *)(uintptr_t)1;
        CHECK(xr_lockfile_new_owned(&policy, &output) == (minus ? XR_OS_IO_MEMORY_LIMIT : XR_OS_IO_OK));
        if (minus) CHECK(output == (XrLockfile *)(uintptr_t)1);
        else {
            xr_lockfile_free_owned(output); output = NULL;
            CHECK(xr_lockfile_new_owned(&policy, &output) == XR_OS_IO_OK && output);
            xr_lockfile_free_owned(output);
        }
        released(resources); ++memory_boundaries;
    }
}
static void checksum_memory(bool verify) {
#ifdef XR_OS_WINDOWS
    XrCompileResources *resources = ledger(unlimited); XrOsIoPolicy policy = xr_compile_io_policy(resources);
    char checksum[72]; bool same = false;
    CHECK((verify ? xr_lockfile_verify_checksum_owned(&policy, archive, expected_checksum, &same) :
        xr_lockfile_checksum_file_owned(&policy, archive, checksum, sizeof(checksum))) == XR_OS_IO_OK);
    CHECK(verify ? same : !strcmp(checksum, expected_checksum));
    XrCompileResourceStats exact = statistics(resources); released(resources);
    for (unsigned minus = 0; minus < 2; ++minus) {
        XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_FINITE, exact.peak_bytes - minus, true};
        resources = ledger(limits); policy = xr_compile_io_policy(resources);
        char saved[72]; memset(checksum, 0xA5, sizeof(checksum)); memcpy(saved, checksum, sizeof(saved)); same = false;
        XrOsIoStatus status = verify ? xr_lockfile_verify_checksum_owned(&policy, archive, expected_checksum, &same) :
            xr_lockfile_checksum_file_owned(&policy, archive, checksum, sizeof(checksum));
        CHECK(status == (minus ? XR_OS_IO_MEMORY_LIMIT : XR_OS_IO_OK));
        if (minus) CHECK(!same && !memcmp(checksum, saved, sizeof(checksum)));
        else CHECK(verify ? same : !strcmp(checksum, expected_checksum));
        released(resources); ++memory_boundaries;
    }
#else
    (void)verify;
#endif
}
static XrOsIoStatus operation(unsigned op, const XrOsIoPolicy *policy, XrLockfile **lock) {
    if (!op) return xr_lockfile_new_owned(policy, lock);
    if (op == 1) return xr_lockfile_load_owned(policy, path, lock);
    if (op == 2) {
        char output[72], saved[72]; memset(output, 0xA5, sizeof(output)); memcpy(saved, output, sizeof(output));
        XrOsIoStatus status = xr_lockfile_checksum_file_owned(policy, archive, output, sizeof(output));
        if (status == XR_OS_IO_OK) CHECK(!strcmp(output, expected_checksum)); else CHECK(!memcmp(output, saved, sizeof(output)));
        return status;
    }
    if (op == 3) {
        bool output = false; XrOsIoStatus status = xr_lockfile_verify_checksum_owned(policy, archive, expected_checksum, &output);
        CHECK(output == (status == XR_OS_IO_OK)); return status;
    }
    if (op == 4 || op == 6) {
        int before = (*lock)->package_count;
        XrOsIoStatus status = xr_lockfile_add_package_owned(*lock, "new/pkg", "2.3.4", "url2", "sum2");
        CHECK((*lock)->package_count == before + (status == XR_OS_IO_OK)); return status;
    }
    XrOsIoStatus status = xr_lockfile_add_package_owned(*lock, "a/b", "2.3.4", "url2", "sum2");
    CHECK(!strcmp((*lock)->packages[0].version, status == XR_OS_IO_OK ? "2.3.4" : "1.2.3")); return status;
}
static XrLockfile *operation_input(unsigned op, const XrOsIoPolicy *policy) {
    XrLockfile *lock = op >= 4 ? fixture_lock(policy) : NULL;
    if (op == 6) for (unsigned i = 0; i < 15; ++i) {
        char name[32]; CHECK(snprintf(name, sizeof(name), "pkg/%u", i) > 0);
        CHECK(xr_lockfile_add_package_owned(lock, name, "1", NULL, NULL) == XR_OS_IO_OK);
    }
    return lock;
}
static void faults(void) {
    for (unsigned op = 0; op < 7; ++op) {
        XrCompileResources *resources = ledger(unlimited); XrOsIoPolicy policy = xr_compile_io_policy(resources); XrLockfile *lock = operation_input(op, &policy);
        size_t begin = calls;
        CHECK(operation(op, &policy, &lock) == XR_OS_IO_OK); size_t points = calls - begin;
        xr_lockfile_free_owned(lock); released(resources);
        for (size_t i = 0; i < points; ++i) {
            resources = ledger(unlimited); policy = xr_compile_io_policy(resources); lock = operation_input(op, &policy);
            if (op < 2) lock = (XrLockfile *)(uintptr_t)1;
            fail_at = calls + i; CHECK(operation(op, &policy, &lock) == XR_OS_IO_OUT_OF_MEMORY); fail_at = SIZE_MAX;
            if (op < 2) CHECK(lock == (XrLockfile *)(uintptr_t)1); else xr_lockfile_free_owned(lock);
            released(resources);
            ++oom_points;
        }
        printf("lock operation %u: %zu actual malloc points\n", op, points);
    }
}
static void error_states(void) {
    XrCompileResources *resources = ledger(unlimited); XrOsIoPolicy policy = xr_compile_io_policy(resources); XrLockfile *lock;
    bool same = true; CHECK(xr_lockfile_verify_checksum_owned(&policy, archive, "sha256:wrong", &same) == XR_OS_IO_OK && !same);
    same = true; CHECK(xr_lockfile_verify_checksum_owned(&policy, "missing-lockfile-archive", expected_checksum, &same) == XR_OS_IO_NOT_FOUND && same);
    char short_buffer[65], saved[65]; memset(short_buffer, 0xA5, sizeof(short_buffer)); memcpy(saved, short_buffer, sizeof(saved));
    CHECK(xr_lockfile_checksum_file_owned(&policy, archive, short_buffer, sizeof(short_buffer)) == XR_OS_IO_OVERFLOW && !memcmp(short_buffer, saved, sizeof(saved)));
#ifdef XR_OS_WINDOWS
    fail_read = true; same = true;
    CHECK(xr_lockfile_verify_checksum_owned(&policy, archive, expected_checksum, &same) == XR_OS_IO_IO && same); fail_read = false;
#endif
    released(resources);
    static const char *const malformed[] = {"[package.a/b]\ndependencies = [???]\n", "[package.a/b]\nversion = \"unterminated\n", "[package.a/b]\ndependencies = [\"x\"\n"};
    for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); ++i) {
        write_fixture(path, malformed[i]); resources = ledger(unlimited); policy = xr_compile_io_policy(resources); lock = (XrLockfile *)(uintptr_t)1;
        CHECK(xr_lockfile_load_owned(&policy, path, &lock) == XR_OS_IO_BAD_ARGUMENT && lock == (XrLockfile *)(uintptr_t)1); released(resources);
    }
    write_fixture(path, expected_text);
}
static void lifetime_and_growth(void) {
    XrCompileResources *resources = ledger(unlimited); XrOsIoPolicy policy = xr_compile_io_policy(resources); XrLockfile *lock = fixture_lock(&policy);
    for (unsigned i = 0; i < 20; ++i) {
        char name[32]; CHECK(snprintf(name, sizeof(name), "pkg/%u", i) > 0);
        CHECK(xr_lockfile_add_package_owned(lock, name, "1", NULL, NULL) == XR_OS_IO_OK);
    }
    CHECK(lock->package_count == 21 && lock->packages[0].dep_count == 1);
    xr_compile_resources_release(resources); CHECK(!strcmp(lock->packages[0].version, "1.2.3"));
    CHECK(!strcmp(lock->packages[20].name, "pkg/19")); xr_lockfile_free_owned(lock); CHECK(!live && !physical && !handles);
}
static XrOsIoStatus wrong_alloc(void *context, size_t bytes, void **out) { (void)context; (void)bytes; (void)out; CHECK(false); return XR_OS_IO_IO; }
static void wrong_free(void *context, void *memory) { (void)context; (void)memory; CHECK(false); }
static void policy_identity(void) {
    XrCompileResources *a = ledger(unlimited), *b = ledger(unlimited);
    XrOsIoPolicy ap = xr_compile_io_policy(a), bp = xr_compile_io_policy(b); XrLockfile *lock = fixture_lock(&ap);
    CHECK(xr_lockfile_uses_policy(lock, &ap) && !xr_lockfile_uses_policy(lock, &bp));
    for (unsigned i = 0; i < 3; ++i) {
        XrOsIoPolicy impostor = i ? ap : bp;
        if (i == 1) impostor.alloc = wrong_alloc;
        if (i == 2) impostor.free = wrong_free;
        CHECK(!xr_lockfile_uses_policy(lock, &impostor));
        const XrLockedPackage *output = (const XrLockedPackage *)(uintptr_t)1;
        CHECK(xr_lockfile_find_owned(&impostor, lock, "a/b", &output) == XR_OS_IO_BAD_ARGUMENT && output == (const XrLockedPackage *)(uintptr_t)1);
    }
    xr_lockfile_free_owned(lock); xr_compile_resources_release(a); released(b);
}
int main(void) {
    setup(); constructors(); policy_identity(); owner_memory(); checksum_memory(false); checksum_memory(true); error_states(); faults(); lifetime_and_growth();
    CHECK(xr_os_io_remove(&system_policy, archive) == XR_OS_IO_OK); CHECK(xr_os_io_remove(&system_policy, path) == XR_OS_IO_OK);
#ifdef XR_OS_WINDOWS
    CHECK(RemoveDirectoryA(directory));
#else
    CHECK(!rmdir(directory));
#endif
    printf("lockfile resources passed: %zu held boundaries, %zu malloc OOM points; physical zero\n",
        memory_boundaries, oom_points); return 0;
}
