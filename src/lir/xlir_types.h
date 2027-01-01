/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_types.h - Module-owned physical aggregate identities
 *
 * KEY CONCEPT:
 *   Constructed IDs belong to their receiving module. Their complete shape
 *   is the type of values and signatures, including module-state payloads.
 */
#ifndef XLIR_TYPES_H
#define XLIR_TYPES_H
#include "xlir.h"
#include "base/xmax_align.h"

typedef enum XrLirTypeKind {
    XR_LIR_TYPE_BUILTIN,
    XR_LIR_TYPE_FIXED_ARRAY,
    XR_LIR_TYPE_NULLABLE,
    XR_LIR_TYPE_CALLABLE,
    XR_LIR_TYPE_CELL,
    XR_LIR_TYPE_TUPLE,
    XR_LIR_TYPE_RECORD,
    XR_LIR_TYPE_SLICE,
    XR_LIR_TYPE_CLASS,
    /* Tagged sum: one stored tag plus one active variant payload. Variant
     * fields are flattened in declaration order and each variant owns one
     * contiguous range; every variant payload starts at the same offset. */
    XR_LIR_TYPE_SUM,
    /* The element is the value and the count names the key type. A Map of
     * String keys and i64 values keeps its builtin number instead. */
    XR_LIR_TYPE_MAP,
    /* An element identity for Array<Array<T>>. Values still use XR_LIR_ARRAY
     * and carry the token in their Array shape, never as a value type. */
    XR_LIR_TYPE_ARRAY_ELEMENT,
    XR_LIR_TYPE_SET,
    XR_LIR_TYPE_VALUE_REF,
    /* The two ends of a channel. The element is the message. Channels of
     * integers and of Strings keep their builtin numbers instead. */
    XR_LIR_TYPE_SENDER,
    XR_LIR_TYPE_RECEIVER,
    /* The handle of a task. The element is what the worker delivers, and the
     * count is the error that it can end with, or zero. */
    XR_LIR_TYPE_TASK,
    /* The handle that owns the body of a generator. The element is what the
     * body yields, as a channel carries a message, or Unit. The count names
     * the row of the Array that brings the error of the body, or zero. */
    XR_LIR_TYPE_ITERATOR
} XrLirTypeKind;

typedef struct XrLirTypeView {
    XrLirTypeKind kind;
    XrLirType element;
    /* Slice uses zero for shared access and one for exclusive access. */
    uint32_t count;
} XrLirTypeView;

typedef struct XrLirTypeLayout {
    uint64_t size;
    uint32_t alignment, scalar_count;
    bool managed;
} XrLirTypeLayout;

typedef struct XrLirScalarPart {
    XrLirType type;
    uint64_t offset;
} XrLirScalarPart;

typedef struct XrLirRecordField {
    const char *name;
    uint32_t name_length;
    XrLirType type;
    uint32_t flags;
    XrLirType array_element;
} XrLirRecordField;

enum {
    XR_LIR_RECORD_PRIVATE = 1u,
    XR_LIR_RECORD_PROTECTED = 2u,
    XR_LIR_RECORD_MUTABLE = 4u,
    /* A private mutable field of a shared class. Whoever takes the value out
     * holds the lock of the object until the field has a value again. */
    XR_LIR_RECORD_GUARDED = 8u,
    XR_LIR_RECORD_MODULE_LITERAL = 2u
};
/* A declaration's explicit alignment keeps the Checked encoding: one plus its
 * base-2 exponent occupies the same flags above the kind-specific bits. */
#define XR_LIR_RECORD_ALIGN_SHIFT 2u
#define XR_LIR_RECORD_ALIGN_MASK (63u << XR_LIR_RECORD_ALIGN_SHIFT)
static inline uint32_t xr_lir_record_alignment(uint32_t flags) {
    uint32_t encoded = (flags & XR_LIR_RECORD_ALIGN_MASK) >> XR_LIR_RECORD_ALIGN_SHIFT;
    return xr_decode_alignment(encoded);
}

/* Enums with the same payloads share one physical type, yet a class or struct
 * over one of them is another type than the same one over the other. The
 * ordinal in the producer's type pool, zero without one, keeps them apart. */
typedef struct XrLirRecordArgument {
    XrLirType type, array_element;
    uint32_t source_type;
} XrLirRecordArgument;
typedef struct XrLirSumVariant {
    uint32_t field_begin, field_count;
    const char *name;
    uint32_t name_length;
} XrLirSumVariant;
/* Physical tag width is shared by every producer of a tagged sum. */
static inline uint32_t xr_lir_sum_tag_size(uint32_t variant_count) {
    return variant_count <= 1 ? 0 : variant_count <= 256 ? 1 :
        variant_count <= 65536 ? 2 : 4;
}

/* What the runtime itself does with a declared type. The Checked declaration
 * decides, and lowering carries the fact: no rule reads it from a name. */
typedef enum XrLirTypeRole {
    XR_LIR_TYPE_ROLE_NONE,
    XR_LIR_TYPE_ROLE_CONTEXT,        /* Owns a snapshot of task-local bindings. */
    XR_LIR_TYPE_ROLE_TASK_LOCAL_KEY, /* Selects one task-local binding. */
    XR_LIR_TYPE_ROLE_TEST_FAILURE,   /* The error of a failed test. */
    XR_LIR_TYPE_ROLE_SHARED,         /* A declared Sendable class: tasks may share an instance. */
    XR_LIR_TYPE_ROLE_WEAK,           /* Names an object that it does not keep alive. */
    XR_LIR_TYPE_ROLE_COUNT
} XrLirTypeRole;

/* Actual nominal arguments remain distinct even when they do not occupy a
 * field. Byte spans and argument arrays are copied into the receiving module. */
typedef struct XrLirRecordIdentity {
    const char *module, *name;
    uint32_t module_length, name_length;
    const XrLirRecordArgument *arguments;
    uint32_t argument_count, exported, flags;
    uint32_t native_id;
    XrLirTypeRole role;
} XrLirRecordIdentity;

/* Finished-module inventory. An unreadable module returns zero. Constructed
 * ordinals start at XR_LIR_TYPE_COUNT and follow their owned interning order. */
XR_FUNC uint32_t xr_lir_constructed_type_count(const XrLirModule *);

/* Interning copies the complete shape and preserves output on failure.
 * Fixed arrays keep their exact element type and Checked count 1..65535.
 * Builtin ordinals remain global. Other IDs are local to the given module.
 * No descriptor borrows a frontend type pool or allocates an execution value. */
XR_FUNC XrLirStatus xr_lir_fixed_array_type(XrLirModule *, XrLirType element,
    uint32_t count, XrLirType *output);
/* A fixed array of records has an inline plan with one slot per element. */
XR_FUNC bool xr_lir_fixed_record_array(const XrLirModule *, XrLirType type);
/* Nullable keeps an inline tag for a physical payload. The common value
 * plan describes constructed payloads and any owner leaves. Authority
 * capabilities have no nullable physical projection here. */
XR_FUNC XrLirStatus xr_lir_nullable_type(XrLirModule *, XrLirType element, XrLirType *output);
/* Array payloads retain their element family beyond the ordinary type view. */
XR_FUNC XrLirStatus xr_lir_nullable_array_type(XrLirModule *, XrLirType array_element, XrLirType *output);
XR_FUNC XrLirType xr_lir_nullable_array_element(const XrLirModule *, XrLirType);
static inline bool xr_lir_nullable_bytes(const XrLirModule *m, XrLirType type) {
    return xr_lir_nullable_array_element(m, type) == XR_LIR_U8;
}
/* Tuple identity consists of its ordered field types. Positional fields have
 * no name, visibility or mutation metadata. The module owns the copied fields. */
XR_FUNC XrLirStatus xr_lir_tuple_type(XrLirModule *, const XrLirRecordField *, uint32_t count, XrLirType *output);
/* Tagged sum identity consists of its variants and their flattened field
 * types. Variant ranges are contiguous and cover every field. P1 admits only
 * owner-free payload fields, so a sum's copied bytes are its complete state. */
XR_FUNC XrLirStatus xr_lir_sum_type(XrLirModule *, const XrLirRecordField *, uint32_t field_count,
    const XrLirSumVariant *, uint32_t variant_count, XrLirType *output);
/* The same physical tagged sum with a distinct, owned nominal error key.
 * Its fields and variants retain the names needed by uncaught diagnostics. */
XR_FUNC XrLirStatus xr_lir_error_sum_type(XrLirModule *, const XrLirRecordIdentity *,
    const XrLirRecordField *, uint32_t field_count, const XrLirSumVariant *, uint32_t variant_count,
    XrLirType *output);
XR_FUNC bool xr_lir_error_sum_identity(const XrLirModule *, XrLirType, XrLirRecordIdentity *);
/* What an error boundary hands on: a named error enum, a union of them, or
 * an erased Error, which any of them can enter through ERROR_SNAPSHOT. */
XR_FUNC bool xr_lir_error_carrier(const XrLirModule *, XrLirType);
/* An error union is the synthesized enum of its member error enums: one
 * unnamed single-field variant per member, in the caller's canonical order.
 * Its identity arguments are those members and its name is "A | B". */
XR_FUNC XrLirStatus xr_lir_error_union_type(XrLirModule *, const XrLirType *members, uint32_t count,
    XrLirType *output);
XR_FUNC bool xr_lir_error_union(const XrLirModule *, XrLirType);
/* The variant of the error union `to` that receives a widened value: the
 * member's own variant when `from` is a member enum (from_variant unused),
 * or the variant holding the member that variant from_variant of the error
 * union `from` carries. Both backends build their tag maps from this. */
XR_FUNC bool xr_lir_sum_widen_variant(const XrLirModule *, XrLirType from, XrLirType to,
    uint32_t from_variant, uint32_t *to_variant);
/* Returns the flattened field span and its variant ranges. */
XR_FUNC bool xr_lir_sum_variants(const XrLirModule *, XrLirType,
    const XrLirRecordField **fields, uint32_t *field_count,
    const XrLirSumVariant **variants, uint32_t *variant_count);
/* The State preparation pack is a Tuple with one I64 field per target slot. */
XR_FUNC XrLirStatus xr_lir_tuple_i64_type(XrLirModule *, uint32_t count, XrLirType *output);
/* Fields retain declaration order. A real nominal identity is mandatory.
 * The receiving module owns every name and exact dependency; no frontend metadata is borrowed.
 * String, I64, Bool, F64 and earlier inline aggregates have complete transports. */
XR_FUNC XrLirStatus xr_lir_record_type(XrLirModule *, const XrLirRecordIdentity *, const XrLirRecordField *,
    uint32_t count, XrLirType *output);
/* Returns declared fields for a record or positions for a Tuple. */
XR_FUNC XrLirStatus xr_lir_aggregate_fields(const XrLirModule *, XrLirType,
    const XrLirRecordField **, uint32_t *count);
/* The copied descriptor borrows only separately owned module storage, so
 * growing the type vector does not invalidate its byte spans or arguments. */
XR_FUNC XrLirStatus xr_lir_record_identity(const XrLirModule *, XrLirType, XrLirRecordIdentity *);
XR_FUNC bool xr_lir_member_type(const XrLirModule *, XrLirType, XrLirType array_element);
/* A position in a Tuple can also own a retained failure snapshot. */
static inline bool xr_lir_tuple_field_type(const XrLirModule *module, XrLirType type, XrLirType element) {
    return xr_lir_failure_snapshot(type) ? !element : xr_lir_member_type(module, type, element);
}
/* A class owns one Header and uses a fixed nominal Field payload plan. The
 * payload type describes the allocation's fields, not the class value ABI. */
XR_FUNC bool xr_lir_class_payload(const XrLirModule *, XrLirType, XrLirType *);
/* The storage of an inline value, and the capability of a call over the
 * storage of its caller. Integers, Strings, Arrays, Maps and Sets
 * have carriers of their own. */
XR_FUNC bool xr_lir_inline_payload(const XrLirModule *, XrLirType);
XR_FUNC XrLirStatus xr_lir_value_ref_type(XrLirModule *, XrLirType payload, XrLirType *);
XR_FUNC XrLirType xr_lir_value_ref_payload(const XrLirModule *, XrLirType);
/* The payload only if it lies in the storage itself. Of an object that is the
 * counted reference to it. */
XR_FUNC XrLirType xr_lir_inline_ref_payload(const XrLirModule *, XrLirType);
/* The row of fields behind an object, or behind a reference to a record. */
XR_FUNC XrLirType xr_lir_field_host(const XrLirModule *, XrLirType);
XR_FUNC uint32_t xr_lir_class_storage(const XrLirModule *, XrLirType);
/* Zero means a root class. This fact grants no implicit upcast or dispatch. */
XR_FUNC XrLirType xr_lir_class_parent(const XrLirModule *, XrLirType);
XR_FUNC bool xr_lir_boxed_type(const XrLirModule *, XrLirType);

/* Recv<String> has one owned value arm and three empty status arms. */
static inline bool xr_lir_string_receive_layout(const XrLirModule *module, XrLirType type) {
    const XrLirRecordField *fields;
    const XrLirSumVariant *variants;
    uint32_t field_count, variant_count;
    return xr_lir_sum_variants(module, type, &fields, &field_count, &variants, &variant_count) &&
        field_count == 1 && variant_count == 4 && fields[0].type == XR_LIR_STRING &&
        variants[0].field_count == 1 && !variants[1].field_count &&
        !variants[2].field_count && !variants[3].field_count;
}
/* Values of these types follow the block-local consuming edge protocol: an
 * owned value is released or passed as an edge argument on every successor.
 * A transformation that splits a block must treat each such value it finds
 * in the function as possibly live across the split. Cells and references
 * keep their own lifetime rules and are not included. */
XR_FUNC bool xr_lir_block_owner_type(const XrLirModule *, XrLirType);
XR_FUNC bool xr_lir_function_owner_type(const XrLirModule *, XrLirType);
XR_FUNC bool xr_lir_environment_type(const XrLirModule *, XrLirType);
/* Selects the common inline plan for named and positional aggregate values,
 * including Nullable over an inline aggregate. It does not imply ownership. */
XR_FUNC bool xr_lir_inline_aggregate_type(const XrLirModule *, XrLirType);
/* An optional scalar or fixed integer array uses the canonical inline POD field layout
 * in value records. */
XR_FUNC bool xr_lir_record_scalar_optional(const XrLirModule *, XrLirType);
/* Natural Array windows have no owned leaves. Loan validity and private
 * keepers are separate facts. */
XR_FUNC XrLirStatus xr_lir_slice_type(XrLirModule *, XrLirType element, XrLirType *output);
XR_FUNC XrLirStatus xr_lir_mutable_window_type(XrLirModule *, XrLirType element, XrLirType *output);
static inline bool xr_lir_unsigned_window_element(XrLirType element) {
    return element == XR_LIR_U8 || element == XR_LIR_U32 || element == XR_LIR_U64;
}
static inline bool xr_lir_array_window_element(XrLirType element) {
    return element == XR_LIR_I64 || xr_lir_unsigned_window_element(element);
}
/* POD queries accept a live, unfailed construction or a finished module.
 * They preserve output on failure. Capabilities retain their dedicated ABI
 * and have no ordinary storage layout or scalar-leaf projection here. */
XR_FUNC XrLirStatus xr_lir_type_view(const XrLirModule *, XrLirType, XrLirTypeView *);
XR_FUNC bool xr_lir_task_key_argument(const XrLirModule *, XrLirType);
XR_FUNC bool xr_lir_context_class(const XrLirModule *, XrLirType);
XR_FUNC uint32_t xr_lir_net_argument_storage(const XrLirModule *, XrLirType);
static inline bool xr_lir_task_callable_argument(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    return xr_lir_type_view(module, type, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_CALLABLE;
}
/* A declared Sendable class that is no network handle wrapper. Tasks share an
 * instance by retaining it: no field changes after construction, except for a
 * guarded one, and the source rules proved each field Sendable. Such a class
 * has no subclass that could add a field. A weak reference to an instance that
 * tasks may share is one too. */
XR_FUNC bool xr_lir_shared_class(const XrLirModule *, XrLirType);
/* The class whose instances a weak reference names, or XR_LIR_TYPE_INVALID for
 * every other type. Its field is no owner, so only an upgrade reads it. */
XR_FUNC XrLirType xr_lir_weak_target(const XrLirModule *, XrLirType);
/* Whether field INDEX of the class TYPE is guarded and owns heap storage, so
 * taking its value out and putting one back brackets a change of the storage. */
XR_FUNC bool xr_lir_guarded_field(const XrLirModule *, XrLirType type, uint64_t index);
/* A class a task may take as an argument: a shared class, or a network
 * handle wrapper whose storage family the runtime checks against the
 * actual backing. */
static inline bool xr_lir_task_class_argument(const XrLirModule *m, XrLirType type) {
    return xr_lir_shared_class(m, type) || xr_lir_net_argument_storage(m, type);
}
/* A value that is one block owner a task may hold as an argument. */
XR_FUNC bool xr_lir_task_owner_argument(const XrLirModule *, XrLirType);
/* One number, truth value or character. A step result, a stored function, a
 * task argument and a channel carry each of them as one word. */
static inline bool xr_lir_word_scalar(XrLirType type) {
    return (type >= XR_LIR_I1 && type <= XR_LIR_F64) || type == XR_LIR_RUNE;
}
/* A number or a character that a task takes as a plain word. The word of a
 * truth value has a tag of its own. */
static inline bool xr_lir_task_word_argument(XrLirType type) {
    return xr_lir_word_scalar(type) && type != XR_LIR_I1;
}

/* A task whose arguments are not all plain words receives them as ordered,
 * tagged ones, and any other task as a vector of integers. */
static inline bool xr_lir_task_mixed_parameters(const XrLirModule *module, uint32_t count, const XrLirType *types) {
    bool mixed = false;
    for (uint32_t i = 0; types && i < count; ++i) {
        if (xr_lir_task_word_argument(types[i])) continue;
        if (types[i] != XR_LIR_I1 && !xr_lir_task_owner_argument(module, types[i]) &&
            !xr_lir_task_callable_argument(module, types[i])) return false;
        mixed = true;
    }
    return mixed;
}

/* The continuation result ABI transports these exact success carriers. */
static inline bool xr_lir_task_continuation_result(XrLirType type) {
    return type == XR_LIR_UNIT || xr_lir_word_scalar(type) || type == XR_LIR_STRING || type == XR_LIR_ARRAY;
}

/* A message is one scalar, or one counted reference that a task may hold as
 * an argument. An Array message keeps its element. */
XR_FUNC XrLirStatus xr_lir_channel_type(XrLirModule *, bool sending, XrLirType message, XrLirType array_element,
    XrLirType *output);
/* The message that an end with this direction transports, or no type. */
static inline XrLirType xr_lir_channel_element(const XrLirModule *module, XrLirType type, bool sending) {
    if (type < XR_LIR_TYPE_COUNT) {
        const XrLirType word = sending ? XR_LIR_SENDER_I64 : XR_LIR_RECEIVER_I64;
        const XrLirType text = sending ? XR_LIR_SENDER_STRING : XR_LIR_RECEIVER_STRING;
        return type == word ? XR_LIR_I64 : type == text ? XR_LIR_STRING : XR_LIR_TYPE_INVALID;
    }
    XrLirTypeView shape;
    return xr_lir_type_view(module, type, &shape) == XR_LIR_OK &&
        shape.kind == (sending ? XR_LIR_TYPE_SENDER : XR_LIR_TYPE_RECEIVER) ? shape.element : XR_LIR_TYPE_INVALID;
}
XR_FUNC XrLirType xr_lir_channel_array_element(const XrLirModule *, XrLirType endpoint);
/* ERROR is the row of the Array that brings an error, XR_LIR_ERASED_ERROR where
 * the reference itself does, or no type. */
XR_FUNC XrLirStatus xr_lir_iterator_type(XrLirModule *, XrLirType element, XrLirType array_element, XrLirType error,
    XrLirType *output);
static inline bool xr_lir_iterator_view(const XrLirModule *module, XrLirType type, XrLirTypeView *shape) {
    return type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(module, type, shape) == XR_LIR_OK &&
        shape->kind == XR_LIR_TYPE_ITERATOR;
}
static inline bool xr_lir_iterator_handle(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    return xr_lir_iterator_view(module, type, &shape);
}
/* What a pull of an Iterator transports, or no type for any other value. */
static inline XrLirType xr_lir_iterator_element(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    return xr_lir_iterator_view(module, type, &shape) ? shape.element : XR_LIR_TYPE_INVALID;
}
static inline XrLirType xr_lir_iterator_error(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    return xr_lir_iterator_view(module, type, &shape) ? (XrLirType)shape.count : XR_LIR_TYPE_INVALID;
}
/* The type of the value that brings an ERROR of such an Iterator. */
static inline XrLirType xr_lir_iterator_error_carrier(XrLirType error) {
    return error == XR_LIR_TYPE_INVALID || error == XR_LIR_ERASED_ERROR ? error : XR_LIR_ARRAY;
}
static inline XrLirType xr_lir_iterator_error_row(XrLirType error) {
    return error == XR_LIR_ERASED_ERROR ? XR_LIR_TYPE_INVALID : error;
}
XR_FUNC XrLirType xr_lir_iterator_array_element(const XrLirModule *, XrLirType iterator);
/* What an Iterator keeps for its body as it is: one word or one reference. Any
 * other argument comes to the body in an Array. */
static inline bool xr_lir_generator_argument(const XrLirModule *module, XrLirType type) {
    return xr_lir_word_scalar(type) || xr_lir_iterator_handle(module, type) ||
        (xr_lir_task_owner_argument(module, type) && !xr_lir_net_argument_storage(module, type));
}
static inline bool xr_lir_channel_endpoint(const XrLirModule *module, XrLirType type) {
    return xr_lir_channel_element(module, type, true) || xr_lir_channel_element(module, type, false);
}

/* What a worker hands over as its result: nothing, a truth value, an integer,
 * a String or an Array. Any other result travels as the only row of an Array. */
static inline bool xr_lir_task_result(XrLirType type) {
    return type == XR_LIR_UNIT || type == XR_LIR_I1 || type == XR_LIR_I64 || type == XR_LIR_STRING || type == XR_LIR_ARRAY;
}
/* An Array result names its element. ERROR is what the worker can throw, or zero. */
XR_FUNC XrLirStatus xr_lir_task_type(XrLirModule *, XrLirType result, XrLirType array_element, XrLirType error,
    XrLirType *output);
static inline bool xr_lir_task_handle(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape;
    return type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(module, type, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_TASK;
}
/* What a wait for the task of a handle gives, or no type for any other value. */
static inline XrLirType xr_lir_task_payload(const XrLirModule *module, XrLirType task) {
    XrLirTypeView shape;
    return task >= XR_LIR_TYPE_COUNT && xr_lir_type_view(module, task, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_TASK ? shape.element : XR_LIR_TYPE_INVALID;
}
static inline XrLirType xr_lir_task_error(const XrLirModule *module, XrLirType task) {
    XrLirTypeView shape;
    return task >= XR_LIR_TYPE_COUNT && xr_lir_type_view(module, task, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_TASK ? (XrLirType)shape.count : XR_LIR_TYPE_INVALID;
}
XR_FUNC XrLirType xr_lir_task_array_element(const XrLirModule *, XrLirType task);
/* One counted reference to an object of the runtime: an Atomic, an end of a
 * channel or a task. Copies of it share that object. */
static inline bool xr_lir_runtime_handle(const XrLirModule *module, XrLirType type) {
    return xr_lir_atomic_handle(type) || xr_lir_channel_endpoint(module, type) || xr_lir_task_handle(module, type) ||
        xr_lir_iterator_handle(module, type);
}
/* Whether the messages of a channel are scalar words. */
static inline bool xr_lir_channel_scalar(XrLirType message) {
    return xr_lir_word_scalar(message);
}
/* Whether the messages of ENDPOINT are counted references. */
static inline bool xr_lir_channel_owner_message(const XrLirModule *module, XrLirType endpoint, bool sending) {
    XrLirType message = xr_lir_channel_element(module, endpoint, sending);
    return message && !xr_lir_channel_scalar(message);
}
static inline bool xr_lir_channel_send(XrLirOp op) {
    return op == XR_LIR_CHANNEL_SEND || op == XR_LIR_CHANNEL_TRY_SEND || op == XR_LIR_CHANNEL_SEND_TIMEOUT;
}

typedef enum XrLirChannelArm {
    XR_LIR_SELECT_INVALID, XR_LIR_SELECT_RECEIVE, XR_LIR_SELECT_SEND, XR_LIR_SELECT_CLOSED
} XrLirChannelArm;
enum { XR_LIR_SELECT_WAIT, XR_LIR_SELECT_DEFAULT, XR_LIR_SELECT_AFTER };
/* What an arm of a select does, and the message that its channel transports.
 * An Array message keeps its element. */
typedef struct XrLirSelectArm {
    XrLirChannelArm kind;
    XrLirType message, array_element;
} XrLirSelectArm;

/* A receiving arm is the Receiver, a sending one the pair of the Sender and
 * the message, and one that waits for the close a tuple of the end alone. */
static inline XrLirSelectArm xr_lir_channel_select_arm(const XrLirModule *module, XrLirType type) {
    XrLirSelectArm arm = {XR_LIR_SELECT_RECEIVE, xr_lir_channel_element(module, type, false), XR_LIR_TYPE_INVALID};
    const XrLirRecordField *fields = NULL;
    uint32_t count = 0;
    XrLirTypeView shape;
    XrLirType endpoint = type;
    if (!arm.message) {
        if (type < XR_LIR_TYPE_COUNT || xr_lir_type_view(module, type, &shape) != XR_LIR_OK ||
            shape.kind != XR_LIR_TYPE_TUPLE || xr_lir_aggregate_fields(module, type, &fields, &count) != XR_LIR_OK ||
            !count || count > 2) return (XrLirSelectArm){0};
        endpoint = fields[0].type;
        arm.kind = count == 2 ? XR_LIR_SELECT_SEND : XR_LIR_SELECT_CLOSED;
        arm.message = xr_lir_channel_element(module, endpoint, true);
        if (!arm.message && count == 1) arm.message = xr_lir_channel_element(module, endpoint, false);
        if (!arm.message) return (XrLirSelectArm){0};
    }
    arm.array_element = xr_lir_channel_array_element(module, endpoint);
    if (arm.kind == XR_LIR_SELECT_SEND && (fields[1].type != arm.message || fields[1].array_element != arm.array_element))
        return (XrLirSelectArm){0};
    return arm;
}

static inline XrLirType xr_lir_channel_pair_element(const XrLirModule *module, XrLirType type) {
    const XrLirRecordField *fields = NULL;
    uint32_t count = 0;
    XrLirTypeView shape;
    if (type < XR_LIR_TYPE_COUNT || xr_lir_type_view(module, type, &shape) != XR_LIR_OK ||
        shape.kind != XR_LIR_TYPE_TUPLE || xr_lir_aggregate_fields(module, type, &fields, &count) != XR_LIR_OK ||
        count != 2) return XR_LIR_TYPE_INVALID;
    XrLirType sender = fields[0].type, receiver = fields[1].type, element = xr_lir_channel_element(module, sender, true);
    return element == xr_lir_channel_element(module, receiver, false) &&
        xr_lir_channel_array_element(module, sender) == xr_lir_channel_array_element(module, receiver) ?
        element : XR_LIR_TYPE_INVALID;
}
static inline bool xr_lir_channel_pair(const XrLirModule *module, XrLirType type) {
    return xr_lir_channel_pair_element(module, type) != XR_LIR_TYPE_INVALID;
}
XR_FUNC XrLirStatus xr_lir_type_layout(const XrLirModule *, XrLirType, XrLirTypeLayout *);
XR_FUNC XrLirStatus xr_lir_type_scalar(const XrLirModule *, XrLirType, uint32_t ordinal,
    XrLirScalarPart *);
/* Cross-owner transport imports structure into the receiving pool. A numeric
 * ordinal alone does not establish correspondence between two modules. */
XR_FUNC XrLirStatus xr_lir_import_type(XrLirModule *target, const XrLirModule *source,
    XrLirType type, XrLirType *output);
/* Copy a finished module's complete pool into an empty receiving pool before
 * copying registry entries or signatures. The copied ordinals remain exact. */
XR_FUNC XrLirStatus xr_lir_copy_types(XrLirModule *target, const XrLirModule *source);

/* Fixed storage repeats one admitted integer element; the byte extent follows
 * that element's own width instead of restating a single u8 rule. */
static inline uint32_t xr_lir_fixed_element_size(XrLirType element) {
    return element == XR_LIR_U8 ? 1u : element == XR_LIR_U32 ? 4u :
        (element == XR_LIR_U64 || element == XR_LIR_I64) ? 8u : 0u;
}
/* FIXED_ARRAY_NEW has its exact constructed result type and exactly count
 * element operands. FIXED_ARRAY_GET returns the element from a fixed value and signed I64
 * index. Negative and out-of-range indices fail at that instruction's source,
 * including when its result is unused. Both ops have zero bits/callee/intrinsic.
 * Length is an I64 constant derived from this type, after receiver evaluation.
 * Such a fold preserves the receiver's calls, state reads and possible traps. */

#endif // XLIR_TYPES_H
