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
    XRT_BACKING_ARRAY_BOOL, XRT_BACKING_ARRAY_U32, XRT_BACKING_ARRAY_RUNE, XRT_BACKING_ARRAY_COUNT
} XrtBackingArrayKind;

static inline XrtBackingArrayKind xrt_backing_array_kind_from_value(XrtValueKind kind) {
    if (kind == XRT_VALUE_ARRAY_F64) return XRT_BACKING_ARRAY_F64;
    if (kind == XRT_VALUE_ARRAY_BOOL) return XRT_BACKING_ARRAY_BOOL;
    if (kind == XRT_VALUE_ARRAY_RUNE) return XRT_BACKING_ARRAY_RUNE;
    if (kind == XRT_VALUE_ARRAY_U32) return XRT_BACKING_ARRAY_U32;
    return xrt_value_kind_is_scalar_array(kind) ? (XrtBackingArrayKind)(kind - XRT_VALUE_ARRAY_I64) :
        XRT_BACKING_ARRAY_COUNT;
}
static inline XrtValueKind xrt_backing_array_value_kind(XrtBackingArrayKind kind) {
    if (kind == XRT_BACKING_ARRAY_F64) return XRT_VALUE_ARRAY_F64;
    if (kind == XRT_BACKING_ARRAY_BOOL) return XRT_VALUE_ARRAY_BOOL;
    if (kind == XRT_BACKING_ARRAY_RUNE) return XRT_VALUE_ARRAY_RUNE;
    if (kind == XRT_BACKING_ARRAY_U32) return XRT_VALUE_ARRAY_U32;
    return (unsigned)kind < XRT_BACKING_ARRAY_COUNT ? (XrtValueKind)(XRT_VALUE_ARRAY_I64 + kind) : XRT_VALUE_UNIT;
}
typedef union XrtNativeScalarMapper {
    int64_t (*i64)(uintptr_t, int64_t);
    uint8_t (*u8)(uintptr_t, int64_t);
    uint64_t (*u64)(uintptr_t, int64_t);
    double (*f64)(uintptr_t, int64_t);
} XrtNativeScalarMapper;
/* The admitted Array kind selects the exact mapper signature and tail layout.
 * The binding stays unpublished until every lane has retired. */
XRAY_API XrtManagedHeader *xrt_native_parallel_map_scalar(
    XrtBackingArrayKind, int64_t start, int64_t count, int64_t workers, XrtNativeScalarMapper,
    uintptr_t environment, uint32_t source_id);
/* The same, recording a failure on the execution for the caller's landing
 * instead of leaving; a failed map returns no Array. */
XRAY_API XrtManagedHeader *xrt_native_parallel_map_scalar_status(
    XrtBackingArrayKind, int64_t start, int64_t count, int64_t workers, XrtNativeScalarMapper,
    uintptr_t environment, uint32_t source_id);
/* Each generated adapter owns its lane's writes and uses a real two-slot
 * String landing. The active worker frame owns any untransferred result. */
typedef void (*XrtNativeStringMapLane)(const XrtFunction *, XrtManagedFrame *, XrtManagedHeader **,
    int64_t start, uint64_t begin, uint64_t end, unsigned char *output, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_parallel_map_string(int64_t start,
    int64_t count, int64_t workers, XrtFunction, XrtNativeStringMapLane, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_parallel_map_string_status(int64_t start,
    int64_t count, int64_t workers, XrtFunction, XrtNativeStringMapLane, uint32_t source_id);
/* Reuses or replaces the Array only after every lane has succeeded. */
XRAY_API void xrt_native_parallel_map_into_scalar(const XrtPlace *output,
    XrtBackingArrayKind, int64_t start, int64_t count,
    int64_t workers, XrtNativeScalarMapper, uintptr_t environment, uint32_t source_id);
typedef struct XrtArrayItem {
    XrtBackingArrayKind kind;
    /* Bool and u8 share the byte lane. Only 0 and 1 are Bool values. */
    union { int64_t i64; XrtStringBacking *string; uint8_t u8; uint32_t u32; uint64_t u64, rune; double f64; } value;
} XrtArrayItem;
typedef enum XrtArrayUpdateKind {
    XRT_ARRAY_UPDATE_SET, XRT_ARRAY_UPDATE_PUSH,
    /* Fill the logical elements of Array<u8> from the system CSPRNG.
     * Use index zero and item.kind U8. The item value is unused. */
    XRT_ARRAY_UPDATE_RANDOM_BYTES,
    /* Leave the binding's backing unshared with its elements unchanged. Use
     * index zero and the Array's item kind. The item value is unused. */
    XRT_ARRAY_UPDATE_UNSHARE,
    /* Append count bytes from distance behind the tail, with overlap. Use
     * index for distance, item.kind U8 and item.value.i64 for count. */
    XRT_ARRAY_UPDATE_REPEAT_BYTES
} XrtArrayUpdateKind;
typedef struct XrtArrayUpdate {
    XrtArrayUpdateKind operation;
    int64_t index;
    XrtArrayItem item;
} XrtArrayUpdate;
/* The checked shift failure edge reserves this value for cancellation. */
#define XRT_ARRAY_I64_SHIFT_CANCELLED UINT64_MAX

/* The value is independent of the old backing. A cancelled operation has not
 * published a field or result. A nonzero managed status leaves this untouched. */
typedef struct XrtArrayI64Shift {
    int64_t value;
    bool present, cancelled;
} XrtArrayI64Shift;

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
 * Bool inputs use canonical uint8_t values. Rune inputs use uint64_t lanes that
 * are checked before they are stored as compact uint32_t Unicode scalars.
 * Sources and RHS borrows remain live until return. Constructors return the
 * new owner for the caller to store; a failure records its status on the
 * execution and returns NULL after retiring the pending construction. */
XRAY_API XrtManagedHeader *xrt_native_array_create(const XrtArrayInput *, uint32_t source_id);
/* Each _status entry is its namesake for code that takes a failure edge: a
 * failure is recorded on the execution as the status and the entry returns
 * like a success, with a NULL owner or an untouched output. */
XRAY_API XrtManagedHeader *xrt_native_array_create_status(const XrtArrayInput *, uint32_t source_id);
/* Generated callers provide the same one-based Array type id used by their
 * receiving homes. Row bytes and owners stay live until construction returns.
 * A successful read borrows the row while the caller keeps the Array live. */
XRAY_API XrtManagedHeader *xrt_native_array_inline_create(const XrtValueImage *, uint32_t type,
    const void *rows, size_t count, uint32_t source_id);
/* Allocate the actual zero-capacity backing of the active execution into a
 * true-empty output. An error leaves the output empty and does not transfer
 * control. Inline arrays use the receiver's exact image binding. */
XRAY_API XrtManagedStatus xrt_native_array_empty_checked(XrtBackingArrayKind kind, XrtManagedHeader **empty);
XRAY_API XrtManagedStatus xrt_native_array_inline_empty_checked(const XrtValueImage *, uint32_t type,
    XrtManagedHeader **empty);
/* Append through a verified local binding in the active execution frame. */
XRAY_API void xrt_native_array_inline_class_append(XrtPlace,
    const XrtValueImage *, uint32_t type, XrtManagedHeader *item, uint32_t source_id);
XRAY_API void xrt_native_array_inline_aggregate_append(XrtPlace,
    const XrtValueImage *, uint32_t type, const void *row, uint32_t source_id);
XRAY_API void xrt_native_array_json_append(XrtPlace,
    const XrtValueImage *, uint32_t type, const void *row, uint32_t source_id);
/* Replace one checked index through the same local binding transaction. */
XRAY_API void xrt_native_array_inline_record_set(XrtPlace,
    const XrtValueImage *, uint32_t type, int64_t index, const void *row, uint32_t source_id);
XRAY_API void xrt_native_array_inline_nested_set(XrtPlace,
    const XrtValueImage *, uint32_t type, int64_t index, XrtManagedHeader *item, uint32_t source_id);
XRAY_API void xrt_native_array_json_set(XrtPlace,
    const XrtValueImage *, uint32_t type, int64_t index, const void *row, uint32_t source_id);
XRAY_API const void *xrt_native_array_inline_at(const XrtManagedHeader *, const XrtValueImage *,
    uint32_t type, int64_t index, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_repeat(const XrtArrayItem *, int64_t length, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_repeat_status(const XrtArrayItem *, int64_t length, uint32_t source_id);
/* Construct an empty Array whose allocated tail holds `capacity` rows. The
 * receiver keeps every capacity row initialized, so no element owner exists
 * before the first append. A negative or oversized capacity is a failure, not
 * an empty Array. */
XRAY_API XrtManagedHeader *xrt_native_array_with_capacity(XrtBackingArrayKind, int64_t capacity, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_with_capacity_status(XrtBackingArrayKind, int64_t capacity,
    uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_string_copy_bytes(const XrtStringBacking *, uint32_t source_id);
XRAY_API int64_t xrt_native_array_capacity(const XrtManagedHeader *, XrtBackingArrayKind, uint32_t source_id);
/* Return the complete candidate. The caller publishes it to the checked place
 * only after receiving it. */
XRAY_API XrtManagedHeader *xrt_native_array_reserve(const XrtManagedHeader *, XrtBackingArrayKind,
    int64_t capacity, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_append_bytes(const XrtManagedHeader *prefix, const XrtManagedHeader *suffix, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_repeat_bytes(const XrtManagedHeader *, int64_t distance, int64_t count, uint32_t source_id);
/* Borrow two admitted Array<u8> values and compare their logical byte spans.
 * Failure leaves the output unchanged. No allocation or binding change. */
XRAY_API XrtManagedStatus xrt_native_array_timing_equal(const XrtManagedHeader *,
    const XrtManagedHeader *, bool *);
/* String GET returns a synchronous borrow, not a new owner. */
XRAY_API void xrt_native_array_get(const XrtManagedHeader *, XrtBackingArrayKind,
    int64_t index, XrtArrayItem *output, uint32_t source_id);
XRAY_API XrtManagedStatus xrt_native_capture_byte_get(const XrtManagedHeader *, int64_t index, uint8_t *byte);
XRAY_API void xrt_native_array_get_status(const XrtManagedHeader *, XrtBackingArrayKind,
    int64_t index, XrtArrayItem *output, uint32_t source_id);
/* Keep the Array live while its String is borrowed and retained. Return the
 * new reference for the caller to store. */
XRAY_API XrtManagedHeader *xrt_native_array_string_read_copy(const XrtManagedHeader *, int64_t index,
    uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_string_read_copy_status(const XrtManagedHeader *, int64_t index,
    uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_array_display(const XrtManagedHeader *, XrtBackingArrayKind,
    uint32_t source_id);
/* binding_kind is supplied independently by the binding's exact descriptor.
 * Its REPLACE guard proves readiness and the caller's existing authority.
 * No source retain forces COW. */
XRAY_API void xrt_native_array_update_place(XrtPlace, XrtBackingArrayKind binding_kind,
    const XrtArrayUpdate *, uint32_t source_id);
XRAY_API void xrt_native_array_update_place_status(XrtPlace, XrtBackingArrayKind binding_kind,
    const XrtArrayUpdate *, uint32_t source_id);
/* Checked generated code receives the operation status before leaving an
 * active cleanup scope. The binding is a Frame slot of the active root. */
XRAY_API XrtManagedStatus xrt_native_array_update_place_checked(XrtPlace, XrtBackingArrayKind binding_kind,
    const XrtArrayUpdate *);
/* Generated code completes a held write here when the owner is shared, the
 * index is out of bounds or a push needs capacity, and makes the owner of a
 * loop that writes on every iteration unshared before it starts. The held view's length was
 * written back first; the backing may move, so the caller reloads its view. */
XRAY_API void xrt_native_array_held_update_place(XrtPlace, XrtBackingArrayKind binding_kind,
    const XrtArrayUpdate *, uint32_t source_id);
#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_ARRAY_H
