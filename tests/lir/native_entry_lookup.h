/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * native_entry_lookup.h - Registry numbers by C function name, for tests
 */
#ifndef NATIVE_ENTRY_LOOKUP_H
#define NATIVE_ENTRY_LOOKUP_H
#include "shared/xnative_registry.h"
#include <string.h>

/* Zero when no declaration names this function. */
static inline uint32_t native_entry_find(const char *symbol) {
    const XrNativeEntry *entry;
    for (uint32_t id = XR_NATIVE_ENTRY_FIRST; (entry = xr_native_entry(id)) != NULL; ++id)
        if (!strcmp(entry->symbol, symbol)) return id;
    return 0;
}
#endif // NATIVE_ENTRY_LOOKUP_H
