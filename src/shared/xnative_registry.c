/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_registry.c - Lookup of declared native operations
 *
 * KEY CONCEPT:
 *   The rows are generated from the standard library sources.
 */
#include "xnative_registry.h"
#include "../base/xchecks.h"
#include <string.h>
#include "xnative_registry.inc.c"

enum { NATIVE_ENTRY_COUNT = sizeof(native_entries) / sizeof(*native_entries) };
XR_STATIC_ASSERT(sizeof(native_entries) / sizeof(*native_entries) <= XR_NATIVE_ENTRY_LIMIT,
    "every declared operation has a number");

XR_FUNC const XrNativeEntry *xr_native_entry(uint32_t id) {
    return id >= XR_NATIVE_ENTRY_FIRST && id - XR_NATIVE_ENTRY_FIRST < NATIVE_ENTRY_COUNT ?
        &native_entries[id - XR_NATIVE_ENTRY_FIRST] : NULL;
}

XR_FUNC uint32_t xr_native_entry_find(const char *symbol) {
    for (uint32_t i = 0; i < NATIVE_ENTRY_COUNT; ++i)
        if (!strcmp(native_entries[i].symbol, symbol)) return XR_NATIVE_ENTRY_FIRST + i;
    return 0;
}
