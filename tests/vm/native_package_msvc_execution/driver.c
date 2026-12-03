/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * driver.c - Execute the exact audited Windows scalar fixture through an RX lease
 */
#include "base/xchecks.h"
#include "base/xsha256.h"
#include "os/os_mem.h"
#include "vm/register/xrbc.h"

#if !defined(XR_OS_WINDOWS) || !defined(XR_ARCH_X86_64)
#error This proof requires the Windows x64 calling convention
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <inttypes.h>
#include <limits.h>
#include <string.h>

enum { FIXTURE_IMAGE_BYTES = 2048, FIXTURE_TEXT_OFFSET = 1024, FIXTURE_TEXT_BYTES = 35 };
/* The exact reproducible fixture fixes the direct export at the start of this
 * text range. Neither the image path nor the caller supplies an entry offset. */
static const uint8_t fixture_sha256[32] = {
    0xc1, 0x86, 0x55, 0xfe, 0x49, 0x2c, 0x15, 0x58, 0x22, 0x36, 0x25, 0xf8, 0xa8, 0x99, 0xfd, 0x3d,
    0xbc, 0x00, 0xa1, 0xdb, 0xac, 0x81, 0x56, 0x79, 0xf9, 0xe6, 0x48, 0x1c, 0x43, 0xfd, 0xea, 0x94,
};

typedef int64_t (__cdecl *FixtureScalar)(int64_t);
typedef enum FixtureResult { FIXTURE_IO_ERROR, FIXTURE_REFUSED, FIXTURE_PUBLISHED } FixtureResult;
typedef struct FixtureStats { unsigned mapped, published, calls, retired; } FixtureStats;
typedef struct FixtureText {
    volatile LONG references;
    void *address;
    FixtureStats *stats;
} FixtureText;

static bool text_retain(void *context) {
    FixtureText *text = context;
    LONG count = InterlockedCompareExchange(&text->references, 0, 0);
    while (count > 0 && count < LONG_MAX) {
        LONG current = InterlockedCompareExchange(&text->references, count + 1, count);
        if (current == count) return true;
        count = current;
    }
    return false;
}

static void text_release(void *context) {
    FixtureText *text = context;
    LONG count = InterlockedDecrement(&text->references);
    XR_CHECK(count >= 0, "only a held reference can release text");
    if (!count) {
        XR_CHECK(xr_mem_unmap(text->address, FIXTURE_TEXT_BYTES), "retire the owned executable mapping");
        text->address = NULL;
        ++text->stats->retired;
    }
}

static bool text_protection(const void *address, DWORD protection) {
    MEMORY_BASIC_INFORMATION region;
    return VirtualQuery(address, &region, sizeof(region)) == sizeof(region) &&
        region.AllocationBase == address && region.State == MEM_COMMIT && region.Protect == protection;
}

static FixtureResult text_prepare(const wchar_t *path, FixtureText *text) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) return FIXTURE_IO_ERROR;
    BY_HANDLE_FILE_INFORMATION info = {0};
    bool ordinary = GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    bool sized = ordinary && !info.nFileSizeHigh && info.nFileSizeLow == FIXTURE_IMAGE_BYTES;
    uint8_t bytes[FIXTURE_IMAGE_BYTES];
    DWORD received = 0;
    bool read = !sized || (ReadFile(file, bytes, FIXTURE_IMAGE_BYTES, &received, NULL) &&
        received == FIXTURE_IMAGE_BYTES);
    if (!CloseHandle(file) || !ordinary || !read) return FIXTURE_IO_ERROR;
    if (!sized) return FIXTURE_REFUSED;
    uint8_t digest[sizeof(fixture_sha256)];
    xr_sha256(bytes, sizeof(bytes), digest);
    if (memcmp(digest, fixture_sha256, sizeof(digest))) return FIXTURE_REFUSED;

    ++text->stats->mapped;
    void *memory = xr_mem_map(FIXTURE_TEXT_BYTES, XR_MEM_PROT_READ | XR_MEM_PROT_WRITE);
    if (!memory) return FIXTURE_IO_ERROR;
    XR_CHECK(text_protection(memory, PAGE_READWRITE), "initial staging may write and has no execution access");
    memcpy(memory, bytes + FIXTURE_TEXT_OFFSET, FIXTURE_TEXT_BYTES);
    if (!xr_mem_protect(memory, FIXTURE_TEXT_BYTES, XR_MEM_PROT_READ | XR_MEM_PROT_EXEC) ||
        !FlushInstructionCache(GetCurrentProcess(), memory, FIXTURE_TEXT_BYTES) ||
        !text_protection(memory, PAGE_EXECUTE_READ)) {
        XR_CHECK(xr_mem_unmap(memory, FIXTURE_TEXT_BYTES), "retire a failed mapping");
        return FIXTURE_IO_ERROR;
    }
    text->address = memory;
    text->references = 1;
    ++text->stats->published;
    return FIXTURE_PUBLISHED;
}

static int64_t invoke(const XrRbcCodeLease *lease, int64_t value) {
    FixtureText *text = lease->owner;
    XR_CHECK(InterlockedCompareExchange(&text->references, 0, 0) > 0, "the caller holds the text lease");
    XR_CHECK(text_protection(text->address, PAGE_EXECUTE_READ), "the call uses read-only executable pages");
    _Static_assert(sizeof(FixtureScalar) == sizeof(void *), "Windows x64 function pointers are flat addresses");
    FixtureScalar bridge;
    memcpy(&bridge, &text->address, sizeof(bridge));
    ++text->stats->calls;
    return bridge(value);
}

int wmain(int argc, wchar_t **argv) {
    XR_CHECK(argc >= 3, "supply the authorized fixture followed by rejected inputs");
    FixtureStats stats = {0};
    for (int i = 2; i < argc; ++i) {
        FixtureText refused = {.stats = &stats};
        XR_CHECK(text_prepare(argv[i], &refused) == FIXTURE_REFUSED, "a negative input must fail authentication");
        XR_CHECK(!refused.address && !refused.references, "a negative input owns no executable text");
    }
    XR_CHECK(!stats.mapped && !stats.published && !stats.calls, "negative inputs never reach mapping or execution");

    FixtureText text = {.stats = &stats};
    XR_CHECK(text_prepare(argv[1], &text) == FIXTURE_PUBLISHED, "publish the exact audited fixture");
    XrRbcCodeLease execution = {&text, text_retain, text_release};
    XR_CHECK(execution.retain(execution.owner), "execution retains its own reference");
    execution.release(execution.owner);
    XR_CHECK(!stats.retired, "dropping the producer leaves the execution reference live");
    uintptr_t retired_address = (uintptr_t)text.address;
    int64_t result = invoke(&execution, -21);
    XR_CHECK(result == -42, "invoke the exact i64-to-i64 bridge");
    XR_CHECK(invoke(&execution, INT64_MIN / 2) == INT64_MIN, "preserve the minimum signed result");
    XR_CHECK(invoke(&execution, INT64_MAX) == INT64_MAX, "preserve the maximum signed argument");
    execution.release(execution.owner);
    XR_CHECK(!text.address && !execution.retain(execution.owner), "the final release invalidates the lease");
    MEMORY_BASIC_INFORMATION region;
    XR_CHECK(VirtualQuery((void *)retired_address, &region, sizeof(region)) == sizeof(region) &&
        region.State == MEM_FREE, "the final release frees the executable pages");
    XR_CHECK(stats.mapped == 1 && stats.published == 1 && stats.calls == 3 && stats.retired == 1,
        "only the authorized image reached execution and retirement");
    printf("{\"rejected_before_map\":%d,\"mapped\":%u,\"published_rx\":%u,"
           "\"typed_calls\":%u,\"retired\":%u,\"result\":%" PRId64 "}\n",
        argc - 2, stats.mapped, stats.published, stats.calls, stats.retired, result);
    return 0;
}
