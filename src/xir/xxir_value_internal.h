/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_value_internal.h - Shared physical allocation and atomic ownership primitives
 *
 * KEY CONCEPT:
 *   Every allocation pins its accounting domain until its physical release.
 */
#ifndef XXIR_VALUE_INTERNAL_H
#define XXIR_VALUE_INTERNAL_H
#include "xxir_value.h"
#include "xxir.h"
#include "../base/xchecks.h"
#include "base/xsigned_rc.h"
#include "../../include/xray_string_cursor.h"
#include <stdatomic.h>

/* Storage generations are distinct from logical descriptor kinds. */
enum { XIR_OBJECT_JSON_VALUE = 262u,
       XIR_OBJECT_CLASS = 260u,
       XIR_OBJECT_CELL = 258u,
       XIR_OBJECT_FUNCTION = 259u };
_Static_assert((uint32_t)XIR_OBJECT_CLASS > (uint32_t)XR_XIR_TYPE_CHANNEL &&
    (uint32_t)XIR_OBJECT_CELL > (uint32_t)XR_XIR_TYPE_CHANNEL && (uint32_t)XIR_OBJECT_FUNCTION > (uint32_t)XR_XIR_TYPE_CHANNEL &&
    XIR_OBJECT_CLASS != 0x100u && XIR_OBJECT_CLASS != 257u && XIR_OBJECT_CELL != 0x100u &&
    XIR_OBJECT_FUNCTION != 0x100u, "storage tags exclude retired generations");
_Static_assert(XIR_OBJECT_CLASS != XIR_OBJECT_CELL &&
    XIR_OBJECT_CLASS != XIR_OBJECT_FUNCTION && XIR_OBJECT_CELL != XIR_OBJECT_FUNCTION,
    "storage tags are distinct");

/* Compile-time evaluation runs on one thread, so a plain count suffices. */
typedef struct XirObject {
    uint32_t references;
    XrXirDomain *domain;
    XrXirTypeArena *arena;
    XrXirType type;
    uint32_t kind;
    struct XirObject *release_next;
} XirObject;
static inline bool xir_object_retain(XirObject *object) {
    if (!object->references || object->references == UINT32_MAX) return false;
    ++object->references;
    return true;
}
static inline bool xir_object_release(XirObject *object) {
    XR_CHECK(object->references, "object reference count underflow");
    return !--object->references;
}
static inline bool xir_object_unique(const XirObject *object) {
    return object->references == 1;
}
/* The canonical String carrier. The body holds length bytes and one NUL;
 * runes caches the Unicode scalar count. */
typedef struct XirString {
    XirObject object;
    char *bytes;
    size_t length, runes, capacity;
} XirString;
/* Empty enum descriptors belong to the arena; their backpointers are weak.
 * Each external value holds an arena lease instead of a descriptor reference. */
typedef struct XirNominalValue {
    XirObject object;
    uint32_t count, variant;
    XrXirValue *fields;
} XirNominalValue;
typedef struct XirTuple {
    XirObject object;
    uint32_t count;
    XrXirValue *fields;
} XirTuple;
typedef struct XirFixedArray {
    XirObject object;
    /* Element count; the owned extent is length * element width bytes. */
    uint32_t length;
    uint8_t *bytes;
} XirFixedArray;
XR_FUNC const XirNominalValue *xr_xir_compile_type_arena_empty_variant(
    const XrXirTypeArena *arena, XrXirType type, uint32_t variant);

static inline bool xr_xir_reference_retain(_Atomic(uint32_t) *references) {
    uint32_t count = atomic_load_explicit(references, memory_order_relaxed);
    for (;;) {
        if (!count || count == UINT32_MAX) return false;
        if (atomic_compare_exchange_weak_explicit(references, &count, count + 1,
                memory_order_relaxed, memory_order_relaxed)) return true;
    }
}
static inline bool xr_xir_reference_release(_Atomic(uint32_t) *references) {
    uint32_t count = atomic_load_explicit(references, memory_order_relaxed);
    for (;;) {
        XR_CHECK(count, "reference count underflow");
        if (atomic_compare_exchange_weak_explicit(references, &count, count - 1,
                memory_order_acq_rel, memory_order_relaxed)) return count == 1;
    }
}
/* Reads only the immutable eight-byte prefix, before current storage access. */
XR_FUNC bool xr_xir_domain_current(const XrXirDomain *domain);
XR_FUNC bool xr_xir_domain_retain(XrXirDomain *domain);
XR_FUNC void *xr_xir_domain_allocate(XrXirDomain *domain, size_t bytes, XrXirValueStatus *status);
XR_FUNC void xr_xir_domain_deallocate(XrXirDomain *domain, void *memory, size_t bytes);
#endif // XXIR_VALUE_INTERNAL_H
