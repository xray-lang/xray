/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * driver.c - Execute the exact audited Windows scalar fixture through an RX lease
 */
#include "app/cli/xcli_pe_scalar.h"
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
#include <wchar.h>

enum { FIXTURE_LIMIT = 8192 };
static const char bridge_name[] = "xrp_call_fixture_double";
/* The caller supplies paths, never the authorized digest or entry offset. */
static const uint8_t fixture_sha256[32] = {
    0xc1, 0x86, 0x55, 0xfe, 0x49, 0x2c, 0x15, 0x58, 0x22, 0x36, 0x25, 0xf8, 0xa8, 0x99, 0xfd, 0x3d,
    0xbc, 0x00, 0xa1, 0xdb, 0xac, 0x81, 0x56, 0x79, 0xf9, 0xe6, 0x48, 0x1c, 0x43, 0xfd, 0xea, 0x94,
};

typedef int64_t (__cdecl *FixtureScalar)(int64_t);
typedef enum FixtureResult { FIXTURE_IO_ERROR, FIXTURE_REFUSED, FIXTURE_PUBLISHED } FixtureResult;
typedef struct FixtureStats { unsigned mapped, published, calls, retired; } FixtureStats;
typedef struct FixtureInput {
    uint8_t object[FIXTURE_LIMIT], image[FIXTURE_LIMIT];
    size_t object_size, image_size;
} FixtureInput;
typedef struct FixtureText {
    volatile LONG references;
    void *address;
    size_t length;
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
        XR_CHECK(xr_mem_unmap(text->address, text->length), "retire the owned executable mapping");
        text->address = NULL;
        ++text->stats->retired;
    }
}

static bool text_protection(const void *address, DWORD protection) {
    MEMORY_BASIC_INFORMATION region;
    return VirtualQuery(address, &region, sizeof(region)) == sizeof(region) &&
        region.AllocationBase == address && region.State == MEM_COMMIT && region.Protect == protection;
}

static bool read_fixture(const wchar_t *path, uint8_t *bytes, size_t *size) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info = {0};
    bool ordinary = GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    DWORD received = 0;
    bool read = ordinary && !info.nFileSizeHigh && info.nFileSizeLow <= FIXTURE_LIMIT &&
        ReadFile(file, bytes, info.nFileSizeLow, &received, NULL) && received == info.nFileSizeLow;
    if (!CloseHandle(file) || !read) return false;
    *size = received;
    return true;
}

static bool fixture_shape(const FixtureInput *input, XrCliPeTextRange *text) {
    XrCliPeTextRange code;
    size_t name_length = sizeof(bridge_name) - 1;
    return xr_cli_pe_scalar_coff(input->object, input->object_size, bridge_name, name_length, &code) &&
        xr_cli_pe_scalar_image(input->image, input->image_size, bridge_name, name_length,
            input->object + code.offset, code.length, text);
}

static FixtureResult text_prepare(const FixtureInput *input, FixtureText *text) {
    uint8_t digest[sizeof(fixture_sha256)];
    xr_sha256(input->image, input->image_size, digest);
    if (memcmp(digest, fixture_sha256, sizeof(digest))) return FIXTURE_REFUSED;
    XrCliPeTextRange code;
    if (!fixture_shape(input, &code)) return FIXTURE_REFUSED;

    ++text->stats->mapped;
    void *memory = xr_mem_map(code.length, XR_MEM_PROT_READ | XR_MEM_PROT_WRITE);
    if (!memory) return FIXTURE_IO_ERROR;
    XR_CHECK(text_protection(memory, PAGE_READWRITE), "initial staging may write and has no execution access");
    memcpy(memory, input->image + code.offset, code.length);
    if (!xr_mem_protect(memory, code.length, XR_MEM_PROT_READ | XR_MEM_PROT_EXEC) ||
        !FlushInstructionCache(GetCurrentProcess(), memory, code.length) ||
        !text_protection(memory, PAGE_EXECUTE_READ)) {
        XR_CHECK(xr_mem_unmap(memory, code.length), "retire a failed mapping");
        return FIXTURE_IO_ERROR;
    }
    text->address = memory;
    text->length = code.length;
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

static int verify_coff_file(const wchar_t *path) {
    uint8_t bytes[FIXTURE_LIMIT];
    size_t size;
    XrCliPeTextRange code;
    if (!read_fixture(path, bytes, &size)) return 2;
    if (!xr_cli_pe_scalar_coff(bytes, size, bridge_name, sizeof(bridge_name) - 1, &code)) {
        puts("COFF REFUSED");
        return 1;
    }
    puts("COFF ACCEPTED");
    return 0;
}

int wmain(int argc, wchar_t **argv) {
    if (argc == 3 && !wcscmp(argv[1], L"--verify-coff")) return verify_coff_file(argv[2]);
    XR_CHECK(argc >= 5 && argc % 2 == 1, "supply authorized and refused COFF and PE pairs");
    FixtureStats stats = {0};
    for (int i = 3; i < argc; i += 2) {
        FixtureInput input;
        XR_CHECK(read_fixture(argv[i], input.object, &input.object_size) &&
            read_fixture(argv[i + 1], input.image, &input.image_size), "read an exact negative fixture pair");
        XrCliPeTextRange shape = {0};
        XR_CHECK(!fixture_shape(&input, &shape) && !shape.offset && !shape.length,
            "each negative fixture fails structural admission");
        FixtureText refused = {.stats = &stats};
        XR_CHECK(text_prepare(&input, &refused) == FIXTURE_REFUSED, "a negative pair cannot publish text");
        XR_CHECK(!refused.address && !refused.references, "a negative input owns no executable text");
    }
    XR_CHECK(!stats.mapped && !stats.published && !stats.calls, "negative inputs never reach mapping or execution");

    FixtureText text = {.stats = &stats};
    {
        FixtureInput input;
        XR_CHECK(read_fixture(argv[1], input.object, &input.object_size) &&
            read_fixture(argv[2], input.image, &input.image_size), "read the exact positive fixture pair");
        XR_CHECK(text_prepare(&input, &text) == FIXTURE_PUBLISHED, "publish the exact audited fixture");
    }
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
    printf("{\"rejected_before_map\":%d,\"code_bytes\":%zu,\"mapped\":%u,\"published_rx\":%u,"
           "\"typed_calls\":%u,\"retired\":%u,\"result\":%" PRId64 "}\n",
        (argc - 3) / 2, text.length, stats.mapped, stats.published, stats.calls, stats.retired, result);
    return 0;
}
