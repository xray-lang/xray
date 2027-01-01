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
#include "xnative_declaration.h"
#include "xr_target_fact.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The values from STRING on are managed. A C function borrows such an argument
 * and returns an owned reference. One that returns a native class instance
 * first takes the class that the compiler bound for it. */
typedef enum XrNativeValue {
    XR_NATIVE_VALUE_UNIT, XR_NATIVE_VALUE_BOOL, XR_NATIVE_VALUE_I64, XR_NATIVE_VALUE_F64,
    XR_NATIVE_VALUE_STRING, XR_NATIVE_VALUE_BYTES /* Array<u8> */, XR_NATIVE_VALUE_STRINGS /* Array<string> */,
    XR_NATIVE_VALUE_INTS /* Array<i64> */, XR_NATIVE_VALUE_FLOATS /* Array<f64> */,
    XR_NATIVE_VALUE_HANDLER /* escaping fn(), which the operation keeps */,
    XR_NATIVE_VALUE_BYTE_VIEW /* Slice<u8> */, XR_NATIVE_VALUE_MUT_BYTE_VIEW /* MutSlice<u8> */,
    XR_NATIVE_VALUE_BUFFER_REF /* ref Buffer, the class of the declaring module that owns a byte storage */,
    XR_NATIVE_VALUE_JSON /* JSON.Value */, XR_NATIVE_VALUE_JSON_ARRAY /* Array<JSON.Value> */,
    XR_NATIVE_VALUE_JSON_OBJECT /* JSON.Object */,
    /* An instance of a native class or a pointer into byte storage adds its
     * storage identity. */
    XR_NATIVE_VALUE_CLASS = 64
} XrNativeValue;
/* Zero for a value that is not a native class instance. */
static inline uint32_t xr_native_value_storage(XrNativeValue value) {
    return value > XR_NATIVE_VALUE_CLASS ? (uint32_t)value - XR_NATIVE_VALUE_CLASS : 0;
}

typedef enum XrNativeEntryFlags {
    /* The compiler may call it while it evaluates a constant expression. */
    XR_NATIVE_ENTRY_CTFE = 1u,
    /* A program that calls it runs with live-value counting turned on. */
    XR_NATIVE_ENTRY_COUNTS_VALUES = 2u,
    /* The compiler answers it from the compilation target; no C function exists. */
    XR_NATIVE_ENTRY_TARGET = 4u,
    /* The calling task can park in it. It is a cancellation point, and the C
     * function takes a wait before its other parameters. */
    XR_NATIVE_ENTRY_SUSPENDS = 8u,
    /* Only the main task may call it. */
    XR_NATIVE_ENTRY_MAIN = 16u,
    /* No back end has it yet. A program is checked against the declaration, and
     * one that can reach a call is refused when it is compiled. */
    XR_NATIVE_ENTRY_UNIMPLEMENTED = 32u,
    /* The compiler expands it itself and the symbol names the expansion; no C
     * function exists. */
    XR_NATIVE_ENTRY_BUILTIN = 64u,
    /* A call takes no memory from the allocator, whatever its arguments are. */
    XR_NATIVE_ENTRY_NEVER_ALLOCATES = 128u
} XrNativeEntryFlags;

enum {
    /* Smaller numbers are the operations of the built-in types. */
    XR_NATIVE_ENTRY_FIRST = 1024,
    XR_NATIVE_ENTRY_LIMIT = 256,
    XR_NATIVE_ENTRY_PARAMETERS = 9
};

typedef struct XrNativeEntry {
    const char *symbol; /* C function, whose last parameter is the source location; or the target fact */
    const char *module; /* canonical identity of the declaring module */
    const char *name;
    uint32_t flags;
    XrNativeValue result;
    bool nullable; /* a managed result can be null, for which the C function returns NULL */
    uint32_t lender; /* one more than the parameter whose storage the result borrows, or zero */
    uint32_t parameter_count;
    XrNativeValue parameters[XR_NATIVE_ENTRY_PARAMETERS];
    XrTargetFact target;
} XrNativeEntry;

/* NULL for a number that no declaration owns. */
XR_FUNC const XrNativeEntry *xr_native_entry(uint32_t id);
/* The number of the declaration this module makes under this name, or zero. */
XR_FUNC uint32_t xr_native_entry_declaration(const char *module, size_t module_length, const char *name);
/* Whether every call is written where it is used, because the operation has a
 * managed value or can suspend. */
XR_FUNC bool xr_native_entry_direct(const XrNativeEntry *entry);
/* Whether it is an ordinary external function, which a function value or a task
 * can name too. An entry without a C function is neither. */
XR_FUNC bool xr_native_entry_external(const XrNativeEntry *entry);
/* Whether the operation only lets time pass: it waits, takes one number of
 * milliseconds and answers nothing. Such a wait ends at the deadline of a
 * test at the latest. */
XR_FUNC bool xr_native_entry_delay(const XrNativeEntry *entry);
#endif // XNATIVE_REGISTRY_H
