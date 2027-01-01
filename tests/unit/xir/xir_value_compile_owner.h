/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_value_compile_owner.h - Finite owners of type arenas and compile-time values
 *
 * KEY CONCEPT:
 *   Type arenas and values allocate from compile resources, whose every block
 *   is counted here and can be refused.
 */
#ifndef XIR_VALUE_COMPILE_OWNER_H
#define XIR_VALUE_COMPILE_OWNER_H
#include "xir/xxir_type_layout.h"
#include "xir_value_compile_blocks.h"
#include "types/xcompile_context.h"
#include "xir/xxir_compile_domain.h"
#include "xir_layout_fixture.h"
#include "types/xty_pool.h"
#include "xir/xxir_type_arena.h"
typedef struct ValueCompileOwner {
    XrXirCompileContext context;
    XrCompileResourceStats baseline;
} ValueCompileOwner;
static XrCompileResourceStats value_compile_stats(const XrXirCompileContext *context) {
    XrCompileResourceStats s = {0};
    CHECK(xr_compile_resources_stats(context->resources, &s) == XR_COMPILE_RESOURCE_OK);
    return s;
}
static XrCompileResourceLimits value_compile_limits(void) {
    return (XrCompileResourceLimits){0};
}
static XrXirStatus value_compile_owner_new(ValueCompileOwner *owner,
    XrCompileResourceLimits limits, uint32_t parameters) {
    CHECK(!owner->context.resources);
    XrCompileResourceStatus status = xr_compile_resources_new(&limits, &owner->context.resources);
    if (status != XR_COMPILE_RESOURCE_OK)
        return status == XR_COMPILE_RESOURCE_OUT_OF_MEMORY ? XR_XIR_OUT_OF_MEMORY :
            status == XR_COMPILE_RESOURCE_MEMORY_LIMIT ? XR_XIR_MEMORY_LIMIT :
            status == XR_COMPILE_RESOURCE_OVERFLOW ? XR_XIR_OVERFLOW : XR_XIR_BAD_STRUCTURE;
    owner->context.limits = xr_xir_compile_default_limits();
    owner->context.limits.parameters = parameters;
    owner->baseline = value_compile_stats(&owner->context);
    return XR_XIR_OK;
}
static void value_compile_owner_release(ValueCompileOwner *owner) {
    if (owner->context.resources) xr_compile_resources_release(owner->context.resources);
    *owner = (ValueCompileOwner){0};
}
static XrXirValueStatus value_compile_arena(const XrXirTypes *types, uint32_t parameters,
    XrCompileResourceLimits limits, XrXirTypeArena **output) {
    ValueCompileOwner owner = {0};
    XrXirStatus status = value_compile_owner_new(&owner, limits, parameters);
    if (status != XR_XIR_OK) return status == XR_XIR_OUT_OF_MEMORY ? XR_XIR_VALUE_OOM :
        status == XR_XIR_MEMORY_LIMIT ? XR_XIR_VALUE_MEMORY_LIMIT :
        status == XR_XIR_OVERFLOW ? XR_XIR_VALUE_OVERFLOW : XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirValueStatus result = xr_xir_compile_type_arena_new(&owner.context, types, output);
    /* The owned arena block pins this exact ledger after producer release. */
    value_compile_owner_release(&owner);
    return result;
}
static XrXirValueStatus value_domain_new(uint64_t limit, XrXirDomain **output) {
    ValueCompileOwner owner = {0};
    XrXirStatus status = value_compile_owner_new(&owner, value_compile_limits(), 0);
    if (status != XR_XIR_OK) return status == XR_XIR_OUT_OF_MEMORY ? XR_XIR_VALUE_OOM : XR_XIR_VALUE_BAD_ARGUMENT;
    XrXirValueStatus result = xr_xir_compile_domain_new(owner.context.resources, limit, output);
    /* The blocks of the domain pin these resources after the release. */
    value_compile_owner_release(&owner);
    return result;
}
typedef struct ValueCompileProbe {
    const XrXirTypes *types;
    const XrXirNominalTable *nominals;
    XrXirType type;
    uint32_t operation, parameters;
} ValueCompileProbe;
typedef struct ValueCompileResult {
    XrXirTypeArena *arena;
    XrXirNominalTable *nominals;
    XrXirLayout layout;
    uint32_t offsets[2];
} ValueCompileResult;
static XrXirStatus value_compile_probe(const XrXirCompileContext *c,
    const ValueCompileProbe *probe, ValueCompileResult *result) {
    if (probe->operation == 1)
        return xr_xir_compile_nominal_project(c, probe->nominals,NULL, &result->nominals);
    if (probe->operation == 2) {
        return xir_fixture_type_layout(c, probe->types, probe->type, &result->layout, result->offsets);
    }
    if (probe->operation == 3) return xr_xir_compile_class_field_verify(c, probe->types, probe->type);
    XrXirValueStatus status = xr_xir_compile_type_arena_new(c, probe->types, &result->arena);
    return status == XR_XIR_VALUE_OK ? XR_XIR_OK : status == XR_XIR_VALUE_OOM ? XR_XIR_OUT_OF_MEMORY :
        status == XR_XIR_VALUE_MEMORY_LIMIT ? XR_XIR_MEMORY_LIMIT :
        status == XR_XIR_VALUE_OVERFLOW ? XR_XIR_OVERFLOW :
        status == XR_XIR_VALUE_LIMIT ? XR_XIR_BUDGET : XR_XIR_BAD_TYPE;
}
static void value_compile_result_free(ValueCompileResult *result) {
    xr_xir_compile_type_arena_drop(result->arena);
    xr_xir_compile_nominal_free(result->nominals);
    *result = (ValueCompileResult){0};
}
/* Replay includes owner creation and never restores a stage snapshot. */
static XrXirStatus value_compile_attempt(const ValueCompileProbe *probe,
    XrCompileResourceLimits limits, XrCompileResourceStats *stats) {
    ValueCompileOwner owner = {0}; ValueCompileResult result = {0};
    XrXirStatus status = value_compile_owner_new(&owner, limits, probe->parameters);
    if (status == XR_XIR_OK) {
        XrXirCompileLimits original = owner.context.limits;
        result.offsets[0] = result.offsets[1] = 99;
        status = value_compile_probe(&owner.context, probe, &result);
        CHECK(!memcmp(&original, &owner.context.limits, sizeof(original)));
        XrCompileResourceStats performed = value_compile_stats(&owner.context);
        if (stats) *stats = performed;
        if (status != XR_XIR_OK) {
            CHECK(!result.arena && !result.nominals);
            if (probe->operation == 2)
                CHECK(!result.layout.size && !result.layout.alignment && result.offsets[0] == 99 && result.offsets[1] == 99);
        }
        value_compile_result_free(&result);
        XrCompileResourceStats released = value_compile_stats(&owner.context);
        CHECK(released.held_bytes == owner.baseline.held_bytes);
    }
    value_compile_owner_release(&owner);
    return status;
}
static void value_compile_boundaries(const ValueCompileProbe *probe, XrCompileResourceLimits limits) {
    size_t blocks = value_compile_live, bytes = value_compile_bytes, start = value_compile_calls;
    if (!probe->operation) {
        ValueCompileOwner owner = {0};
        CHECK(value_compile_owner_new(&owner, limits, probe->parameters) == XR_XIR_OK);
        XrXirTypeArena *occupied = (XrXirTypeArena *)(uintptr_t)1;
        XrXirTypeArena *before = occupied;
        XrCompileResourceStats stats = value_compile_stats(&owner.context);
        size_t physical_calls = value_compile_calls;
        CHECK(xr_xir_compile_type_arena_new(&owner.context, probe->types, &occupied) == XR_XIR_VALUE_BAD_ARGUMENT);
        CHECK(!memcmp(&before, &occupied, sizeof(before)) && value_compile_calls == physical_calls);
        XrCompileResourceStats after = value_compile_stats(&owner.context);
        CHECK(!memcmp(&stats, &after, sizeof(stats)));
        value_compile_owner_release(&owner);
        CHECK(value_compile_live == blocks && value_compile_bytes == bytes);
        start = value_compile_calls;
    }
    XrCompileResourceStats exact = {0}; value_compile_injected = false;
    CHECK(value_compile_attempt(probe, limits, &exact) == XR_XIR_OK);
    CHECK(value_compile_live == blocks && value_compile_bytes == bytes);
    size_t sites = value_compile_calls - start; CHECK(sites > 1);
    for (size_t i = 0; i < sites; ++i) {
        value_compile_injected = false; value_compile_fail_at = value_compile_calls + i;
        CHECK(value_compile_attempt(probe, limits, NULL) == XR_XIR_OUT_OF_MEMORY);
        CHECK(value_compile_injected && value_compile_live == blocks && value_compile_bytes == bytes);
        value_compile_fail_at = SIZE_MAX;
    }
    XrCompileResourceLimits required = {XR_COMPILE_MEMORY_FINITE, exact.peak_bytes, false};
    CHECK(value_compile_attempt(probe, required, NULL) == XR_XIR_OK);
    --required.memory_limit;
    CHECK(value_compile_attempt(probe, required, NULL) == XR_XIR_MEMORY_LIMIT);
    CHECK(value_compile_live == blocks && value_compile_bytes == bytes);
    fprintf(stderr, "value compiler probe op=%u: OOM=%zu held-peak=%llu physical=%zu/%zu\n",
        probe->operation, sites, (unsigned long long)exact.peak_bytes, blocks, bytes);
}
#endif // XIR_VALUE_COMPILE_OWNER_H
