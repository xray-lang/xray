/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_value_image.h - Read-only physical descriptions for generated C
 *
 * KEY CONCEPT:
 *   Rows use indices and spans, never compiler or runtime-plan pointers.
 *   C images and bytecode images describe the same fixed value representation.
 */
#ifndef XRAY_NATIVE_VALUE_IMAGE_H
#define XRAY_NATIVE_VALUE_IMAGE_H
#include <stddef.h>
#include <stdint.h>
#include "xray_native_managed_root.h"

typedef enum XrtValueKind {
    XRT_VALUE_UNIT, XRT_VALUE_BOOL, XRT_VALUE_RUNE,
    XRT_VALUE_I8, XRT_VALUE_I16, XRT_VALUE_I32, XRT_VALUE_I64,
    XRT_VALUE_U8, XRT_VALUE_U16, XRT_VALUE_U32, XRT_VALUE_U64,
    XRT_VALUE_F32, XRT_VALUE_F64, XRT_VALUE_STRING,
    XRT_VALUE_ARRAY_I64, XRT_VALUE_ARRAY_STRING, XRT_VALUE_ARRAY_U8, XRT_VALUE_ARRAY_U64,
    /* Fixed storage repeats one unsigned scalar element. count is the element
     * count; element names the earlier scalar row, so size/alignment follow it. */
    XRT_VALUE_MAP_STRING_I64, XRT_VALUE_FIXED_INT, XRT_VALUE_TUPLE,
    XRT_VALUE_RECORD, XRT_VALUE_NULLABLE, XRT_VALUE_FUNCTION, XRT_VALUE_CELL,
    XRT_VALUE_ENVIRONMENT, XRT_VALUE_SLICE_I64, XRT_VALUE_SLICE_U8,
    XRT_VALUE_ARRAY_INLINE,
    XRT_VALUE_CLASS,
    /* A tagged sum keeps a compiler-assigned tag and one active variant
     * payload. Its owned leaf list is always empty: the tag selects a field
     * range, and a sum whose fields own anything is dynamic_owners. */
    XRT_VALUE_SUM,
    XRT_VALUE_ARRAY_F64,
    XRT_VALUE_SENDER_I64, XRT_VALUE_RECEIVER_I64,
    XRT_VALUE_SENDER_STRING, XRT_VALUE_RECEIVER_STRING,
    XRT_VALUE_ATOMIC_I64, XRT_VALUE_ATOMIC_BOOL, XRT_VALUE_ATOMIC_F64,
    XRT_VALUE_ERASED_ERROR,
    XRT_VALUE_ITERATOR, /* The element names what a pull brings. */
    XRT_VALUE_JSON_CONTAINER, /* An owning reference used only in the JSON sum. */
    XRT_VALUE_ARRAY_BOOL,
    XRT_VALUE_ARRAY_RUNE,
    XRT_VALUE_MUTABLE_WINDOW_U8, XRT_VALUE_SLICE_U64, XRT_VALUE_MUTABLE_WINDOW_U64,
    XRT_VALUE_ARRAY_U32, XRT_VALUE_SLICE_U32, XRT_VALUE_MUTABLE_WINDOW_U32,
    XRT_VALUE_SENDER, XRT_VALUE_RECEIVER,
    XRT_VALUE_MUTABLE_WINDOW_I64,
    XRT_VALUE_ARRAY_I8, XRT_VALUE_ARRAY_I16, XRT_VALUE_ARRAY_U16, XRT_VALUE_ARRAY_I32, XRT_VALUE_ARRAY_F32,
    /* The element names the value of a Map or the element of a Set. */
    XRT_VALUE_MAP, XRT_VALUE_SET,
    /* A counted reference to a task. The element names the result, a UNIT row
     * when there is none, and the key names the error, zero when it has none.
     * Whoever waits for the task reads both here. */
    XRT_VALUE_TASK,
    /* A borrowed window whose element names its exact record plan. */
    XRT_VALUE_SLICE_RECORD,
    /* Keeps members of the module State that their initializer gives up. */
    XRT_VALUE_KEEPER,
    XRT_VALUE_KIND_COUNT
} XrtValueKind;
static inline int xrt_value_kind_is_mutable_window(XrtValueKind kind) {
    return kind == XRT_VALUE_MUTABLE_WINDOW_U8 || kind == XRT_VALUE_MUTABLE_WINDOW_U32 ||
        kind == XRT_VALUE_MUTABLE_WINDOW_U64 || kind == XRT_VALUE_MUTABLE_WINDOW_I64;
}
static inline int xrt_value_kind_is_window(XrtValueKind kind) {
    return kind == XRT_VALUE_SLICE_I64 || kind == XRT_VALUE_SLICE_U8 || kind == XRT_VALUE_SLICE_U32 ||
        kind == XRT_VALUE_SLICE_U64 || kind == XRT_VALUE_SLICE_RECORD || xrt_value_kind_is_mutable_window(kind);
}
static inline int xrt_value_task_key_leaf(XrtValueKind kind) {
    return kind>=XRT_VALUE_BOOL && kind<=XRT_VALUE_STRING;
}
static inline int xrt_value_kind_is_atomic(XrtValueKind kind) {
    return kind == XRT_VALUE_ATOMIC_I64 || kind == XRT_VALUE_ATOMIC_BOOL || kind == XRT_VALUE_ATOMIC_F64;
}
/* The I64 endpoints carry any scalar as one word. SENDER and RECEIVER carry
 * one counted reference whose type is their element row. */
static inline int xrt_value_kind_is_sender(XrtValueKind kind) {
    return kind == XRT_VALUE_SENDER_I64 || kind == XRT_VALUE_SENDER_STRING || kind == XRT_VALUE_SENDER;
}
static inline int xrt_value_kind_is_receiver(XrtValueKind kind) {
    return kind == XRT_VALUE_RECEIVER_I64 || kind == XRT_VALUE_RECEIVER_STRING || kind == XRT_VALUE_RECEIVER;
}
static inline int xrt_value_kind_is_channel_endpoint(XrtValueKind kind) {
    return xrt_value_kind_is_sender(kind) || xrt_value_kind_is_receiver(kind);
}
/* The message kind an endpoint names by itself; XRT_VALUE_KIND_COUNT when its
 * element row names the message. */
static inline XrtValueKind xrt_value_channel_message(XrtValueKind kind) {
    if (kind == XRT_VALUE_SENDER_I64 || kind == XRT_VALUE_RECEIVER_I64) return XRT_VALUE_I64;
    if (kind == XRT_VALUE_SENDER_STRING || kind == XRT_VALUE_RECEIVER_STRING) return XRT_VALUE_STRING;
    return XRT_VALUE_KIND_COUNT;
}
/* One counted reference to an object of the runtime: an Atomic, an end of a
 * channel, a task, an Iterator or a keeper. Copies of it share that object. */
static inline int xrt_value_kind_is_handle(XrtValueKind kind) {
    return xrt_value_kind_is_atomic(kind) || xrt_value_kind_is_channel_endpoint(kind) || kind == XRT_VALUE_TASK ||
        kind == XRT_VALUE_ITERATOR || kind == XRT_VALUE_KEEPER;
}
/* Mutability received from the Checked field for the admitted Class Array
 * path. A flag describes the field and leaves access to the checked operation. */
enum {
    XRT_VALUE_FIELD_MUTABLE = 1u,
    /* A mutable field that a shared object changes only while it is locked. */
    XRT_VALUE_FIELD_GUARDED = 2u
};
/* A field is fixed, mutable, or mutable and guarded. */
static inline int xrt_value_field_flags_valid(uint32_t flags) {
    return !(flags & ~(uint32_t)(XRT_VALUE_FIELD_MUTABLE | XRT_VALUE_FIELD_GUARDED)) && flags != XRT_VALUE_FIELD_GUARDED;
}
static inline int xrt_value_kind_has_fields(XrtValueKind kind) {
    return kind == XRT_VALUE_RECORD || kind == XRT_VALUE_TUPLE;
}
static inline int xrt_value_kind_is_hash(XrtValueKind kind) {
    return kind == XRT_VALUE_MAP || kind == XRT_VALUE_SET;
}
static inline int xrt_value_kind_is_map_or_set(XrtValueKind kind) {
    return kind == XRT_VALUE_MAP_STRING_I64 || xrt_value_kind_is_hash(kind);
}
/* A counted handle or an immutable failure snapshot stored directly in a row. */
static inline int xrt_value_kind_is_array_handle(XrtValueKind kind) {
    return xrt_value_kind_is_handle(kind) || kind == XRT_VALUE_ERASED_ERROR;
}
static inline int xrt_value_inline_array_element_supported(XrtValueKind kind, uint32_t class_storage) {
    return xrt_value_kind_has_fields(kind) || xrt_value_kind_is_map_or_set(kind) || xrt_value_kind_is_array_handle(kind) ||
        kind == XRT_VALUE_FIXED_INT || (kind == XRT_VALUE_CLASS && !class_storage);
}
/* A number, a bool or a rune. */
static inline int xrt_value_kind_is_scalar(XrtValueKind kind) {
    return kind >= XRT_VALUE_BOOL && kind <= XRT_VALUE_F64;
}
/* The bytes of a scalar in a plan, or zero for any other kind. */
static inline size_t xrt_value_scalar_size(XrtValueKind kind) {
    switch (kind) {
    case XRT_VALUE_BOOL: case XRT_VALUE_I8: case XRT_VALUE_U8: return 1;
    case XRT_VALUE_I16: case XRT_VALUE_U16: return 2;
    case XRT_VALUE_I32: case XRT_VALUE_U32: case XRT_VALUE_F32: case XRT_VALUE_RUNE: return 4;
    case XRT_VALUE_I64: case XRT_VALUE_U64: case XRT_VALUE_F64: return 8;
    default: return 0;
    }
}
/* Narrow lanes are unsigned. A full-width lane preserves all signed or unsigned bits. */
static inline int xrt_value_kind_is_fixed_element(XrtValueKind kind) {
    return kind == XRT_VALUE_U8 || kind == XRT_VALUE_U32 || kind == XRT_VALUE_U64 || kind == XRT_VALUE_I64;
}
static inline int xrt_value_kind_is_scalar_array(XrtValueKind kind) {
    return (kind >= XRT_VALUE_ARRAY_I64 && kind <= XRT_VALUE_ARRAY_U64) ||
        kind == XRT_VALUE_ARRAY_F64 || kind == XRT_VALUE_ARRAY_BOOL ||
        kind == XRT_VALUE_ARRAY_RUNE || kind == XRT_VALUE_ARRAY_U32 ||
        (kind >= XRT_VALUE_ARRAY_I8 && kind <= XRT_VALUE_ARRAY_F32);
}
/* The families whose elements only exact scalar accesses may read. */
static inline int xrt_value_kind_is_compact_array(XrtValueKind kind) {
    return kind == XRT_VALUE_ARRAY_BOOL || kind == XRT_VALUE_ARRAY_RUNE ||
        (kind >= XRT_VALUE_ARRAY_I8 && kind <= XRT_VALUE_ARRAY_F32);
}
static inline int xrt_value_kind_is_array(XrtValueKind kind) {
    return xrt_value_kind_is_scalar_array(kind) || kind == XRT_VALUE_ARRAY_INLINE;
}
enum { XRT_VALUE_C_ABI = 2u, XRT_VALUE_SENDABLE = 256u };
/* Tuple and Nullable rows may carry a verified display closure. */
enum {
    XRT_VALUE_INLINE_DISPLAY = 4u,
    XRT_VALUE_TASK_LOCAL_KEY = 8u,
    XRT_VALUE_RECORD_SCALAR_OPTIONALS = 16u,
    XRT_VALUE_RECORD_JSON_FIELDS = 32u,
    /* The sealed Context class: one immutable i64 holding a retained binding chain. */
    XRT_VALUE_CONTEXT_SNAPSHOT = 128u,
    /* Signature rows keep XRT_VALUE_SENDABLE in the same flags word, so the
     * network handle marker skips bit 256. */
    XRT_VALUE_NET_HANDLE = 512u,
    XRT_VALUE_RECORD_ARRAY_ROWS = 1024u,
    /* An inline value record stores at least one enum or optional enum. */
    XRT_VALUE_RECORD_ENUM_FIELDS = 2048u,
    /* A class whose only field names an object without keeping it alive. */
    XRT_VALUE_WEAK_REFERENCE = 4096u
};

/* A value of the kind points at its contents, so its layout needs nothing of
 * them. Types that contain each other do so through one of these. */
static inline int xrt_value_kind_defers_contents(XrtValueKind kind) {
    return kind == XRT_VALUE_ARRAY_INLINE || xrt_value_kind_is_hash(kind) || kind == XRT_VALUE_FUNCTION ||
        kind == XRT_VALUE_SENDER || kind == XRT_VALUE_RECEIVER || kind == XRT_VALUE_CLASS || kind == XRT_VALUE_ITERATOR;
}

static inline int xrt_value_kind_is_display_leaf(XrtValueKind kind) {
    return xrt_value_kind_is_scalar(kind) || kind == XRT_VALUE_STRING;
}

/* Type references are one-based; zero means absent. Dependencies name earlier
 * rows. Types that contain each other form a group of adjacent rows, in which
 * a row that points at its contents may name a later one. Vector spans are zero-based. Empty spans start at zero.
 * Names are byte spans, without an implied trailing NUL. These native C
 * descriptors are not a wire format or permission to invoke an entry ordinal. */
typedef struct XrtValueImageSlot {
    uint32_t type, flags;
    size_t offset, name_offset, name_length;
} XrtValueImageSlot;
typedef struct XrtValueImageParameter {
    /* Modes are the admitted parameter contract: read=0, ref=1, move=2. */
    uint32_t type, mode, escaping;
    size_t name_offset, name_length;
} XrtValueImageParameter;
typedef struct XrtValueImageType {
    XrtValueKind kind;
    size_t size, alignment, count;
    uint32_t first_owned, owned_count;
    /* One when some owners depend on a sum tag. owned_count lists fixed owners. */
    uint32_t dynamic_owners;
    uint32_t first_field, field_count, first_capture, capture_count;
    uint32_t first_parameter, parameter_count;
    uint32_t nullable_element, result, flags, throws;
    size_t nullable_tag, nullable_payload;
    uint32_t entry_ordinal, entry_signature, element; /* Function elements name their typed error. */
    uint32_t key; /* Map key, the error of a task, or the Array that brings the error of an Iterator. */
    uint32_t class_parent; /* Earlier concrete class row, zero for a root. */
    uint32_t class_storage; /* Governed host storage identity, zero for an ordinary class. */
    /* Tagged sum: tag bytes precede one overlapping variant payload. Variant
     * rows index the same flattened field span as records and tuples. */
    size_t sum_tag, sum_tag_size, sum_payload;
    uint32_t first_variant, variant_count;
    uint32_t group_last; /* The last row of the group, zero outside one. */
} XrtValueImageType;
typedef struct XrtValueImageVariant {
    uint32_t first_field, field_count;
} XrtValueImageVariant;
/* Even without fixed owners, a dynamic row may own the active payload. */
static inline int xrt_value_image_type_owner_free(const XrtValueImageType *type) {
    return !type->owned_count && !type->dynamic_owners;
}
typedef struct XrtValueImage {
    const XrtValueImageType *types;
    uint32_t type_count;
    const XrtValueImageSlot *slots;
    uint32_t slot_count;
    const XrtValueImageParameter *parameters;
    uint32_t parameter_count;
    const size_t *owned_offsets;
    uint32_t owned_count;
    const char *names;
    size_t name_bytes;
    const XrtValueImageVariant *variants;
    uint32_t variant_count;
} XrtValueImage;

/* A class as one execution bound it: the plan its instances carry and what
 * allocates them. An operation that makes a native class takes one by value. */
typedef struct XrtBoundClass {
    const struct XrtValuePlan *plan;
    struct XrtManagedOps *ops;
} XrtBoundClass;

/* A direct borrow of one sealed physical description, without an image lookup
 * or another set of payload owners. Offsets are relative to the value bytes
 * and describe every Header leaf, including inactive Nullable payloads. */
typedef struct XrtInlineValueSpec {
    size_t size, alignment;
    const size_t *owned_offsets;
    size_t owned_count;
} XrtInlineValueSpec;

/* The byte span and its owner slots are a real home in one stable Frame.
 * Metadata and source bytes stay borrowed and immutable throughout the call.
 * These addresses supply storage, never mutation authority. */
typedef struct XrtInlineValueHome {
    XrtManagedFrame *frame;
    void *value;
    size_t first_owner;
} XrtInlineValueHome;

#ifdef __cplusplus
extern "C" {
#endif
/* Copy a caller-admitted complete natural value, including self-assignment.
 * NULL selects only a producer-confirmed cleanup or Nullable NONE, not a new
 * readable empty value of an otherwise nonnullable type. Every incoming leaf
 * is retained before any destination byte changes. All leaves and scalar/tag
 * bytes publish before old owners retire. Failure preserves the destination.
 * Values with more than sixteen owned leaves allocate one table for the
 * replaced owners. Owner-free POD spans need no Frame. */
XRAY_API XrtManagedStatus xrt_inline_value_replace(const XrtInlineValueHome *,
    const XrtInlineValueSpec *, const void *source);
#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_VALUE_IMAGE_H
