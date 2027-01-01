/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_semver_compile_resources.c - Mandatory shared resources for package metadata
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
#include "module/xsemver.h"

static size_t memory_boundaries, oom_points;
static XrCompileResourceStats statistics(XrCompileResources *resources) {
    XrCompileResourceStats result; CHECK(xr_compile_resources_stats(resources, &result) == XR_COMPILE_RESOURCE_OK); return result;
}
static void grammar(void) {
    static const struct { const char *text; bool valid; } cases[] = {
        {"0", true}, {"v1.2", true}, {" V12.34.56-alpha.2+tag ", true}, {"2147483647.0.0", true},
        {"01.2.3", false}, {"1.02.3", false}, {"1.2.03", false}, {"2147483648.1.1", false},
        {"x", false}, {"1.2.3?", false}, {"1.2.3-", true}, {"1ignored", true}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        XrCompileResources *resources = ledger(unlimited); XrOsIoPolicy policy = xr_compile_io_policy(resources);
        bool valid = !cases[i].valid;
        CHECK(xr_semver_is_valid_owned(&policy, cases[i].text, &valid) == XR_OS_IO_OK && valid == cases[i].valid);
        release(resources);
    }
}
static XrOsIoStatus operation(const XrOsIoPolicy *policy) {
    bool output = false; XrOsIoStatus status = xr_semver_is_valid_owned(policy, "1.2.3-alpha.1+long-build", &output);
    CHECK(output == (status == XR_OS_IO_OK)); return status;
}
static void faults(void) {
    XrCompileResources *rejected = NULL;
    fail_at = calls;
    CHECK(xr_compile_resources_new(&unlimited, &rejected) == XR_COMPILE_RESOURCE_OUT_OF_MEMORY && !rejected);
    fail_at = SIZE_MAX; CHECK(!live && !physical); ++oom_points;
    XrCompileResources *resources = ledger(unlimited);
    XrCompileResourceStats baseline = statistics(resources);
    XrOsIoPolicy policy = xr_compile_io_policy(resources); size_t start = calls;
    CHECK(operation(&policy) == XR_OS_IO_OK);
    size_t points = calls - start;
    XrCompileResourceStats exact = statistics(resources);
    CHECK(exact.held_bytes == baseline.held_bytes && exact.held_bytes == physical);
    release(resources);
    for (size_t i = 0; i < points; ++i) {
        resources = ledger(unlimited); policy = xr_compile_io_policy(resources); fail_at = calls + i;
        CHECK(operation(&policy) == XR_OS_IO_OUT_OF_MEMORY);
        fail_at = SIZE_MAX; release(resources); ++oom_points;
    }
    for (unsigned minus = 0; minus < 2; ++minus) {
        XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_FINITE, exact.peak_bytes - minus, true};
        resources = NULL;
        XrCompileResourceStatus created = xr_compile_resources_new(&limits, &resources);
        if (created != XR_COMPILE_RESOURCE_OK) {
            CHECK(minus && created == XR_COMPILE_RESOURCE_MEMORY_LIMIT && !resources && !live && !physical);
        } else {
            policy = xr_compile_io_policy(resources);
            CHECK(operation(&policy) == (minus ? XR_OS_IO_MEMORY_LIMIT : XR_OS_IO_OK));
            release(resources);
        }
        ++memory_boundaries;
    }
}
int main(void) {
    grammar(); faults();
    printf("semver resources passed: %zu held memory boundaries, %zu malloc OOM points; physical zero\n", memory_boundaries, oom_points); return 0;
}
