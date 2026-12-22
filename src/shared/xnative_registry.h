/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_registry.h - Native operations declared with @native in the library
 *
 * KEY CONCEPT:
 *   A declaration in the standard library names the C function that implements
 *   it. The build turns every declaration into one row here, one C prototype
 *   and one register VM call, all under the same number.
 */
#ifndef XNATIVE_REGISTRY_H
#define XNATIVE_REGISTRY_H
#include "../base/xdefs.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum XrNativeValue {
    XR_NATIVE_VALUE_UNIT, XR_NATIVE_VALUE_BOOL, XR_NATIVE_VALUE_I64, XR_NATIVE_VALUE_F64
} XrNativeValue;

typedef enum XrNativeEntryFlags {
    /* The compiler may call it while it evaluates a constant expression. */
    XR_NATIVE_ENTRY_CTFE = 1u,
    /* A program that calls it runs with live-value counting turned on. */
    XR_NATIVE_ENTRY_COUNTS_VALUES = 2u
} XrNativeEntryFlags;

enum {
    /* Smaller numbers belong to operations that have no declaration yet. */
    XR_NATIVE_ENTRY_FIRST = 1024,
    XR_NATIVE_ENTRY_LIMIT = 256,
    XR_NATIVE_ENTRY_PARAMETERS = 2
};

typedef struct XrNativeEntry {
    const char *symbol; /* C function; a trailing source location follows its parameters */
    const char *module; /* canonical identity of the declaring module */
    const char *name;
    uint32_t flags;
    XrNativeValue result;
    uint32_t parameter_count;
    XrNativeValue parameters[XR_NATIVE_ENTRY_PARAMETERS];
} XrNativeEntry;

/* NULL for a number that no declaration owns. */
XR_FUNC const XrNativeEntry *xr_native_entry(uint32_t id);
/* The number of the declaration that names this C function, or zero. */
XR_FUNC uint32_t xr_native_entry_find(const char *symbol);
#endif // XNATIVE_REGISTRY_H
