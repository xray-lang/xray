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

XR_FUNC uint32_t xr_native_entry_declaration(const char *module, size_t module_length, const char *name) {
    for (uint32_t i = 0; i < NATIVE_ENTRY_COUNT; ++i)
        if (strlen(native_entries[i].module) == module_length && !memcmp(native_entries[i].module, module, module_length) &&
            !strcmp(native_entries[i].name, name)) return XR_NATIVE_ENTRY_FIRST + i;
    return 0;
}

static bool native_entry_callable(const XrNativeEntry *entry) {
    return !(entry->flags & (XR_NATIVE_ENTRY_TARGET | XR_NATIVE_ENTRY_UNIMPLEMENTED | XR_NATIVE_ENTRY_BUILTIN));
}

XR_FUNC bool xr_native_entry_direct(const XrNativeEntry *entry) {
    bool direct = entry->result >= XR_NATIVE_VALUE_STRING || (entry->flags & XR_NATIVE_ENTRY_SUSPENDS);
    for (uint32_t p = 0; p < entry->parameter_count; ++p) direct |= entry->parameters[p] >= XR_NATIVE_VALUE_STRING;
    return direct && native_entry_callable(entry);
}

XR_FUNC bool xr_native_entry_external(const XrNativeEntry *entry) {
    return native_entry_callable(entry) && !xr_native_entry_direct(entry);
}

XR_FUNC bool xr_native_entry_delay(const XrNativeEntry *entry) {
    return (entry->flags & XR_NATIVE_ENTRY_SUSPENDS) && entry->result == XR_NATIVE_VALUE_UNIT &&
        entry->parameter_count == 1 && entry->parameters[0] == XR_NATIVE_VALUE_I64;
}
