/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_array.h - Shared Array prefix and scalar-family operations
 *
 * KEY CONCEPT:
 *   The admitted type supplies the tail layout. Every owned field of every
 *   capacity row holds a real Header owner or NULL, independent of length.
 */
#ifndef XRAY_NATIVE_ARRAY_H
#define XRAY_NATIVE_ARRAY_H
#include "xray_native_string_value.h"
#include "xray_native_place.h"
#include "xray_native_value_image.h"
#include "xray_native_function.h"

typedef enum XrtBackingArrayKind {
    XRT_BACKING_ARRAY_I64, XRT_BACKING_ARRAY_STRING,
    XRT_BACKING_ARRAY_U8, XRT_BACKING_ARRAY_U64, XRT_BACKING_ARRAY_F64,
    XRT_BACKING_ARRAY_BOOL, XRT_BACKING_ARRAY_U32, XRT_BACKING_ARRAY_RUNE,
    XRT_BACKING_ARRAY_I8, XRT_BACKING_ARRAY_I16, XRT_BACKING_ARRAY_U16, XRT_BACKING_ARRAY_I32, XRT_BACKING_ARRAY_F32,
    XRT_BACKING_ARRAY_COUNT
} XrtBackingArrayKind;

static inline XrtBackingArrayKind xrt_backing_array_kind_from_value(XrtValueKind kind) {
    if (kind == XRT_VALUE_ARRAY_F64) return XRT_BACKING_ARRAY_F64;
    if (kind == XRT_VALUE_ARRAY_BOOL) return XRT_BACKING_ARRAY_BOOL;
    if (kind == XRT_VALUE_ARRAY_RUNE) return XRT_BACKING_ARRAY_RUNE;
    if (kind == XRT_VALUE_ARRAY_U32) return XRT_BACKING_ARRAY_U32;
    if (kind >= XRT_VALUE_ARRAY_I8 && kind <= XRT_VALUE_ARRAY_F32)
        return (XrtBackingArrayKind)(XRT_BACKING_ARRAY_I8 + (kind - XRT_VALUE_ARRAY_I8));
    return xrt_value_kind_is_scalar_array(kind) ? (XrtBackingArrayKind)(kind - XRT_VALUE_ARRAY_I64) :
        XRT_BACKING_ARRAY_COUNT;
}
static inline XrtValueKind xrt_backing_array_value_kind(XrtBackingArrayKind kind) {
    if (kind == XRT_BACKING_ARRAY_F64) return XRT_VALUE_ARRAY_F64;
    if (kind == XRT_BACKING_ARRAY_BOOL) return XRT_VALUE_ARRAY_BOOL;
    if (kind == XRT_BACKING_ARRAY_RUNE) return XRT_VALUE_ARRAY_RUNE;
    if (kind == XRT_BACKING_ARRAY_U32) return XRT_VALUE_ARRAY_U32;
    if (kind >= XRT_BACKING_ARRAY_I8 && kind <= XRT_BACKING_ARRAY_F32)
        return (XrtValueKind)(XRT_VALUE_ARRAY_I8 + (kind - XRT_BACKING_ARRAY_I8));
    return (unsigned)kind < XRT_BACKING_ARRAY_COUNT ? (XrtValueKind)(XRT_VALUE_ARRAY_I64 + kind) : XRT_VALUE_UNIT;
}
/* The kind of one element. An Array keeps a rune in 32 bits. */
static inline XrtValueKind xrt_backing_array_element_kind(XrtBackingArrayKind kind) {
    switch (kind) {
    case XRT_BACKING_ARRAY_I64: return XRT_VALUE_I64;
    case XRT_BACKING_ARRAY_STRING: return XRT_VALUE_STRING;
    case XRT_BACKING_ARRAY_U8: return XRT_VALUE_U8;
    case XRT_BACKING_ARRAY_U64: return XRT_VALUE_U64;
    case XRT_BACKING_ARRAY_F64: return XRT_VALUE_F64;
    case XRT_BACKING_ARRAY_BOOL: return XRT_VALUE_BOOL;
    case XRT_BACKING_ARRAY_U32: return XRT_VALUE_U32;
    case XRT_BACKING_ARRAY_RUNE: return XRT_VALUE_RUNE;
    case XRT_BACKING_ARRAY_I8: return XRT_VALUE_I8;
    case XRT_BACKING_ARRAY_I16: return XRT_VALUE_I16;
    case XRT_BACKING_ARRAY_U16: return XRT_VALUE_U16;
    case XRT_BACKING_ARRAY_I32: return XRT_VALUE_I32;
    case XRT_BACKING_ARRAY_F32: return XRT_VALUE_F32;
    default: return XRT_VALUE_UNIT;
    }
}
typedef struct XrtArrayItem {
    XrtBackingArrayKind kind;
    /* Bool and u8 share the byte lane. Only 0 and 1 are Bool values. */
    union { int64_t i64; XrtStringBacking *string; const XrtManagedHeader *bytes; uint8_t u8; uint32_t u32, rune; uint64_t u64; double f64;
        int8_t i8; int16_t i16; uint16_t u16; int32_t i32; float f32; } value;
} XrtArrayItem;
typedef enum XrtArrayUpdateKind {
    XRT_ARRAY_UPDATE_SET, XRT_ARRAY_UPDATE_PUSH,
    /* Leave the binding's backing unshared with its elements unchanged. Use
     * index zero and the Array's item kind. The item value is unused. */
    XRT_ARRAY_UPDATE_UNSHARE,
    /* Append count bytes from distance behind the tail, with overlap. Use
     * index for distance, item.kind U8 and item.value.i64 for count. */
    XRT_ARRAY_UPDATE_REPEAT_BYTES,
    /* Append every element of the Array<u8> in item.value.bytes. Use index
     * zero and item.kind U8. The source is borrowed for the update. */
    XRT_ARRAY_UPDATE_APPEND_BYTES
} XrtArrayUpdateKind;
typedef struct XrtArrayUpdate {
    XrtArrayUpdateKind operation;
    int64_t index;
    XrtArrayItem item;
} XrtArrayUpdate;

typedef struct XrtArrayInput {
    XrtBackingArrayKind kind;
    const void *values;
    size_t count;
} XrtArrayInput;
typedef struct XrtArrayBacking XrtArrayBacking;
#ifndef __cplusplus
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4200) /* C11 flexible array member */
#endif
struct XrtArrayBacking {
    XrtManagedHeader managed;
    size_t length, capacity;
    unsigned char elements[];
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
_Static_assert(offsetof(XrtArrayBacking, length) == 16 && offsetof(XrtArrayBacking, capacity) == 24 &&
    offsetof(XrtArrayBacking, elements) == 32 && sizeof(XrtArrayBacking) == 32 &&
    32 % _Alignof(uint64_t) == 0 && 32 % _Alignof(double) == 0 && 32 % _Alignof(XrtManagedHeader *) == 0,
    "every Array tail begins at the same aligned physical prefix");
/* The first element of an Array tail. AArch64 has no load that adds a scaled
 * index and a constant offset together, so a compiler that folds the tail's
 * offset into each element load also adds the index on every iteration of a
 * loop. An empty asm hides the offset, and the address stays in a register
 * the loop computes once. */
static inline const unsigned char *xrt_array_elements(const XrtArrayBacking *array) {
    const unsigned char *elements = array->elements;
#if defined(__GNUC__) && defined(__aarch64__)
    __asm__("" : "+r"(elements));
#endif
    return elements;
}
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* These receivers consume compiler-admitted live borrows of the exact kind.
 * They neither validate arbitrary C pointers nor grant mutation authority.
 * Input values have their exact scalar array type, or XrtStringBacking *const[].
 * Bool inputs use canonical uint8_t values. Rune inputs are Unicode scalars.
 * Sources and RHS borrows remain live until return. Constructors return the
 * new owner for the caller to store; a failure records its status on the
 * execution and returns NULL after retiring the pending construction. */
XRAY_API XrtManagedHeader *xrt_native_array_create(const XrtArrayInput *, uint32_t source_id);
/* Generated callers provide the same one-based Array type id used by their
 * receiving homes. Row bytes and owners stay live until construction returns.
 * A successful read borrows the row while the caller keeps the Array live. */
XRAY_API XrtManagedHeader *xrt_native_array_inline_create(const XrtValueImage *, uint32_t type,
    const void *rows, size_t count, uint32_t source_id);
/* `length` copies of one row, and an empty Array with room for `capacity` rows.
 * Reserve returns the Array itself when it already has the room. */
XRAY_API XrtManagedHeader *xrt_native_array_inline_repeat(const XrtValueImage *, uint32_t type,
    const void *row, int64_t length, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_inline_with_capacity(const XrtValueImage *, uint32_t type,
    int64_t capacity, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_inline_reserve(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, int64_t capacity, uint32_t source_id);
/* Append through a verified local binding in the active execution frame. */
XRAY_API void xrt_native_array_inline_class_append(XrtPlace,
    const XrtValueImage *, uint32_t type, XrtManagedHeader *item, uint32_t source_id);
XRAY_API void xrt_native_array_inline_aggregate_append(XrtPlace,
    const XrtValueImage *, uint32_t type, const void *row, uint32_t source_id);
XRAY_API void xrt_native_array_json_append(XrtPlace,
    const XrtValueImage *, uint32_t type, const void *row, uint32_t source_id);
/* Replace one checked index through the same local binding transaction. */
XRAY_API void xrt_native_array_inline_aggregate_set(XrtPlace,
    const XrtValueImage *, uint32_t type, int64_t index, const void *row, uint32_t source_id);
XRAY_API void xrt_native_array_inline_nested_set(XrtPlace,
    const XrtValueImage *, uint32_t type, int64_t index, XrtManagedHeader *item, uint32_t source_id);
XRAY_API void xrt_native_array_json_set(XrtPlace,
    const XrtValueImage *, uint32_t type, int64_t index, const void *row, uint32_t source_id);
XRAY_API const void *xrt_native_array_inline_at(const XrtManagedHeader *, const XrtValueImage *,
    uint32_t type, int64_t index, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_repeat(const XrtArrayItem *, int64_t length, uint32_t source_id);
/* Construct an empty Array whose allocated tail holds `capacity` rows. The
 * receiver keeps every capacity row initialized, so no element owner exists
 * before the first append. A negative or oversized capacity is a failure, not
 * an empty Array. */
XRAY_API XrtManagedHeader *xrt_native_array_with_capacity(XrtBackingArrayKind, int64_t capacity, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_string_copy_bytes(const XrtStringBacking *, uint32_t source_id);
XRAY_API int64_t xrt_native_array_capacity(const XrtManagedHeader *, XrtBackingArrayKind, uint32_t source_id);
/* Return the complete candidate. The caller publishes it to the checked place
 * only after receiving it. */
XRAY_API XrtManagedHeader *xrt_native_array_reserve(const XrtManagedHeader *, XrtBackingArrayKind,
    int64_t capacity, uint32_t source_id);
/* Both Arrays remain borrowed until return. Errors leave the result unchanged. */
XRAY_API XrtManagedStatus xrt_native_array_equal(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, const XrtManagedHeader *, bool *equal, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_display(const XrtManagedHeader *, XrtBackingArrayKind,
    uint32_t source_id);
/* Leaves an empty owner in one row until the next store to that row. TYPE is
 * the inline Array type in the image, or zero for an Array of Strings. */
XRAY_API void xrt_native_array_vacate(XrtPlace, const XrtValueImage *, uint32_t type,
    int64_t index, uint32_t source_id);
/* Removes `count` rows from `start` on, which the Array has. TYPE is the
 * inline Array type in the image, or zero for an Array of the given kind. */
XRAY_API void xrt_native_array_cut(XrtPlace, XrtBackingArrayKind, const XrtValueImage *, uint32_t type,
    int64_t start, int64_t count, uint32_t source_id);
/* binding_kind is supplied independently by the binding's exact descriptor.
 * Its REPLACE guard proves readiness and the caller's existing authority.
 * No source retain forces COW. */
XRAY_API void xrt_native_array_update_place(XrtPlace, XrtBackingArrayKind binding_kind,
    const XrtArrayUpdate *, uint32_t source_id);
/* Generated code completes a held write here when the owner is shared, the
 * index is out of bounds or a push needs capacity, and makes the owner of a
 * loop that writes on every iteration unshared before it starts. The caller
 * holds exclusive access to the receiver field, writes back its length and
 * reloads the view on success because the backing may move. */
XRAY_API XrtManagedStatus xrt_native_array_held_update_owner(XrtManagedHeader **owner, XrtBackingArrayKind binding_kind,
    const XrtArrayUpdate *, uint32_t source_id);
/* The same for the Array in a field that nothing else reaches meanwhile. A
 * failure ends in the current execution. */
XRAY_API void xrt_native_array_update_field(void *field, const XrtArrayUpdate *, uint32_t source_id);
#ifdef __cplusplus
}
#else
/* Edits of an Array of references or of rows that hold some, where the Array
 * is. Each answers false and changes nothing when the runtime has to settle
 * the edit: others hold the Array, it is full, or it has no such row. */
static inline bool xrt_array_sole(const XrtManagedHeader *owner) {
    return atomic_load_explicit(&owner->references, memory_order_relaxed) == 1;
}
static inline bool xrt_array_reference_push(XrtManagedHeader **home, XrtManagedHeader *item) {
    XrtArrayBacking *array = (XrtArrayBacking *)*home;
    if (!xrt_array_sole(*home) || array->length >= array->capacity || !xrt_managed_hold(item)) return false;
    memcpy(array->elements + array->length++ * sizeof(item), &item, sizeof(item));
    return true;
}
static inline bool xrt_array_reference_set(XrtManagedHeader **home, int64_t index, XrtManagedHeader *item) {
    XrtArrayBacking *array = (XrtArrayBacking *)*home;
    if (!xrt_array_sole(*home) || (uint64_t)index >= array->length || !xrt_managed_hold(item)) return false;
    unsigned char *row = array->elements + (size_t)index * sizeof(item);
    XrtManagedHeader *old;
    memcpy(&old, row, sizeof(old));
    memcpy(row, &item, sizeof(item));
    /* A row whose reference has left it for a moment is empty. */
    if (old) xrt_managed_release(old);
    return true;
}
/* A whole row. One that owns nothing is copied. Any other is given: it comes
 * with what it owns and leaves zero bytes, the empty value, behind. */
static inline bool xrt_array_row_push(XrtManagedHeader **home, const void *row, size_t size) {
    XrtArrayBacking *array = (XrtArrayBacking *)*home;
    if (!xrt_array_sole(*home) || array->length >= array->capacity) return false;
    memcpy(array->elements + array->length++ * size, row, size);
    return true;
}
static inline bool xrt_array_row_give(XrtManagedHeader **home, void *row, size_t size) {
    if (!xrt_array_row_push(home, row, size)) return false;
    memset(row, 0, size);
    return true;
}
static inline bool xrt_array_row_set(XrtManagedHeader **home, int64_t index, const void *row, size_t size) {
    XrtArrayBacking *array = (XrtArrayBacking *)*home;
    if (!xrt_array_sole(*home) || (uint64_t)index >= array->length) return false;
    memcpy(array->elements + (size_t)index * size, row, size);
    return true;
}
/* The row and the one that it replaces change places by way of SPARE. */
static inline bool xrt_array_row_swap(XrtManagedHeader **home, int64_t index, void *row, void *spare, size_t size) {
    XrtArrayBacking *array = (XrtArrayBacking *)*home;
    if (!xrt_array_sole(*home) || (uint64_t)index >= array->length) return false;
    memcpy(spare, array->elements + (size_t)index * size, size);
    memcpy(array->elements + (size_t)index * size, row, size);
    memcpy(row, spare, size);
    return true;
}
/* One write to the scalar Array in a field, where the Array is. The update
 * above settles a shared Array, one that is full and an index outside it. */
static inline size_t xrt_array_scalar_size(XrtBackingArrayKind kind) {
    return kind == XRT_BACKING_ARRAY_U8 ? sizeof(uint8_t) : sizeof(uint64_t);
}
static inline void xrt_array_field_set(void *field, int64_t index, XrtArrayItem item, uint32_t source_id) {
    XrtArrayBacking *array = *(XrtArrayBacking **)field;
    const size_t size = xrt_array_scalar_size(item.kind);
    if (atomic_load_explicit(&array->managed.references, memory_order_relaxed) == 1 && (uint64_t)index < array->length)
        memcpy(array->elements + (size_t)index * size, &item.value, size);
    else xrt_native_array_update_field(field, &(XrtArrayUpdate){XRT_ARRAY_UPDATE_SET, index, item}, source_id);
}
static inline void xrt_array_field_push(void *field, XrtArrayItem item, uint32_t source_id) {
    XrtArrayBacking *array = *(XrtArrayBacking **)field;
    const size_t size = xrt_array_scalar_size(item.kind);
    if (atomic_load_explicit(&array->managed.references, memory_order_relaxed) == 1 && array->length < array->capacity)
        memcpy(array->elements + array->length++ * size, &item.value, size);
    else xrt_native_array_update_field(field, &(XrtArrayUpdate){XRT_ARRAY_UPDATE_PUSH, 0, item}, source_id);
}
#endif
#endif // XRAY_NATIVE_ARRAY_H
