/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_registry.c - Lookup of what the library declares as native
 *
 * KEY CONCEPT:
 *   The rows are generated from the standard library sources.
 */
#include "xnative_registry.h"
#include "../base/xchecks.h"
#include <string.h>
#include "xnative_registry.inc.c"

enum {
    NATIVE_TYPE_COUNT = sizeof(native_types) / sizeof(*native_types),
    NATIVE_ENTRY_COUNT = sizeof(native_entries) / sizeof(*native_entries)
};
XR_STATIC_ASSERT((uint32_t)XR_NATIVE_OPERATION_COUNT <= (uint32_t)XR_NATIVE_ENTRY_FIRST,
    "one number names either an operation of a built-in type or a declaration of the library");
XR_STATIC_ASSERT(sizeof(native_entries) / sizeof(*native_entries) <= XR_NATIVE_ENTRY_LIMIT,
    "every declared operation has a number");

XR_FUNC const XrNativeShape *xr_native_shape(uint32_t type) {
    return &native_shapes[type < sizeof(native_shapes) / sizeof(*native_shapes) ? type : 0];
}

XR_FUNC const XrInternalStorageType *xr_internal_storage_table(uint32_t *count) {
    if (count) *count = (uint32_t)(sizeof(native_storage_types) / sizeof(*native_storage_types));
    return native_storage_types;
}

/* A number without a declaration has an empty row. */
XR_FUNC const XrNativeTypeDeclaration *xr_native_declaration_by_id(uint32_t id) {
    return id < NATIVE_TYPE_COUNT && native_types[id].name ? &native_types[id] : NULL;
}

XR_FUNC const XrNativeTypeDeclaration *xr_native_declaration_by_name(const char *name) {
    for (uint32_t id = 0; name && id < NATIVE_TYPE_COUNT; ++id)
        if (native_types[id].name && !strcmp(native_types[id].name, name)) return &native_types[id];
    return NULL;
}

XR_FUNC const XrNativeMemberDeclaration *xr_native_declaration_member(
    const XrNativeTypeDeclaration *declaration, const char *name) {
    if (!declaration || !name || !declaration->members || declaration->member_count > 64) return NULL;
    for (uint32_t i = 0; i < declaration->member_count; ++i)
        if (!strcmp(declaration->members[i].name, name)) return &declaration->members[i];
    return NULL;
}

XR_FUNC const XrNativeMemberDeclaration *xr_native_declaration_operation(
    const XrNativeTypeDeclaration *declaration, XrNativeOperation operation) {
    for (uint32_t i = 0; declaration && operation && i < declaration->member_count; ++i)
        if (declaration->members[i].operation == operation) return &declaration->members[i];
    return NULL;
}

XR_FUNC bool xr_native_declaration_validate(const XrNativeTypeDeclaration *declaration) {
    return declaration && declaration == xr_native_declaration_by_id(declaration->id);
}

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
