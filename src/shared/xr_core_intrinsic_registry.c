/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_core_intrinsic_registry.c - Core intrinsic registry lookup
 */

#include "xr_core_intrinsic.h"

static const XrCoreIntrinsicDesc g_core_intrinsics[] = {
#define XR_CORE_INTRINSIC(id, stable_id, source_name, category, max_arity) \
    {XR_CORE_BUILTIN_##id, source_name, XR_CORE_INTRINSIC_CATEGORY_##category, max_arity},
#include "xr_core_intrinsic.def"
#undef XR_CORE_INTRINSIC
};

_Static_assert(sizeof(g_core_intrinsics) / sizeof(g_core_intrinsics[0]) == XR_CORE_BUILTIN_COUNT,
               "core intrinsic descriptor count must match the stable ID domain");

size_t xr_core_intrinsic_count(void) {
    return sizeof(g_core_intrinsics) / sizeof(g_core_intrinsics[0]);
}

const XrCoreIntrinsicDesc *xr_core_intrinsic_at(size_t index) {
    return index < xr_core_intrinsic_count() ? &g_core_intrinsics[index] : NULL;
}

const XrCoreIntrinsicDesc *xr_core_intrinsic_by_id(XrCoreBuiltinId id) {
    for (size_t i = 0; i < xr_core_intrinsic_count(); i++) {
        if (g_core_intrinsics[i].id == id)
            return &g_core_intrinsics[i];
    }
    return NULL;
}

const XrCoreIntrinsicDesc *xr_core_intrinsic_by_source_name(const char *name, size_t length) {
    if (!name) return NULL;
    for (size_t i = 0; i < xr_core_intrinsic_count(); i++) {
        const char *candidate = g_core_intrinsics[i].source_name;
        for (size_t offset = 0;; offset++) {
            unsigned char expected = (unsigned char)candidate[offset];
            if (offset == length) {
                if (expected == 0) return &g_core_intrinsics[i];
                break;
            }
            if (expected == 0 || (unsigned char)name[offset] != expected) break;
        }
    }
    return NULL;
}

const char *const *xr_core_intrinsic_parameter_names(XrCoreBuiltinId id, uint32_t *count) {
    static const char *const checks[] = {"cond", "msg"};
    static const char *const equal[] = {"a", "b", "msg"};
    static const char *const throws[] = {"action", "msg"};
    switch (id) {
        case XR_CORE_BUILTIN_ASSERT:
        case XR_CORE_BUILTIN_EXPECT:
            *count = 2;
            return checks;
        case XR_CORE_BUILTIN_EXPECT_EQUAL:
            *count = 3;
            return equal;
        case XR_CORE_BUILTIN_EXPECT_THROWS:
            *count = 2;
            return throws;
        default:
            *count = 0;
            return NULL;
    }
}
