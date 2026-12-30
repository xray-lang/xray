/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_value_plan.h - Independent typed metadata for inline owned values
 *
 * KEY CONCEPT:
 *   Immutable plans own receiving descriptions and code leases. Inline payloads
 *   own only their declared Header leaves, without allocating a record box.
 */
#ifndef XNATIVE_VALUE_PLAN_H
#define XNATIVE_VALUE_PLAN_H
#include "xnative_managed.h"
#include "shared/xr_param_mode.h"
#include "xray_native_value_image.h"
#include "shared/xr_json_arms.h"
#include "types/xty_task_result.h"

typedef struct XrtValuePlan XrtValuePlan;
typedef struct XrtValueSlotSpec {
    const XrtValuePlan *type;
    size_t offset;
    const char *name;
    size_t name_length;
    uint32_t flags;
} XrtValueSlotSpec;
typedef struct XrtValueParameterSpec {
    const XrtValuePlan *type;
    XrParamMode mode;
    bool escaping;
    const char *name;
    size_t name_length;
} XrtValueParameterSpec;
typedef struct XrtValueSignatureSpec {
    const XrtValueParameterSpec *parameters;
    size_t parameter_count;
    const XrtValuePlan *result;
    uint32_t flags;
    bool throws;
} XrtValueSignatureSpec;
typedef struct XrtValueNullableSpec {
    size_t tag_offset, payload_offset;
    const XrtValuePlan *element;
} XrtValueNullableSpec;
/* One variant owns one contiguous range of the flattened sum field span. All
 * variants start at the one payload offset and overlap, so a field's owners
 * exist only while the tag selects its variant. */
typedef struct XrtValueSumVariantSpec {
    size_t field_begin, field_count;
} XrtValueSumVariantSpec;
typedef struct XrtValueSumSpec {
    size_t tag_offset, tag_size, payload_offset;
    const XrtValueSumVariantSpec *variants;
    size_t variant_count;
} XrtValueSumSpec;
/* Portable C has no zero-sized object, so a sum whose only variant carries no
 * payload still occupies one private padding byte. The LIR value layout and
 * plan validation share this one rule instead of each rounding on its own. */
static inline size_t xrt_value_sum_size(size_t extent, size_t alignment) {
    size_t size = (extent + alignment - 1) & ~(alignment - 1);
    return size ? size : 1;
}
static inline bool xrt_payloadless_sum_layout(size_t variants, size_t tag, size_t size, size_t alignment) {
    if (!variants || variants > UINT32_MAX) return false;
    size_t width = variants == 1 ? 0 : variants <= 256 ? 1 : variants <= 65536 ? 2 : 4;
    size_t extent = width ? width : 1;
    return tag == width && size == extent && alignment == extent;
}
typedef struct XrtValueEntrySpec {
    uint32_t ordinal;
    const XrtValuePlan *signature;
} XrtValueEntrySpec;
/* owned_offsets is the precomputed result of the owner walk for a plan whose
 * owners sit at fixed offsets. A plan whose owners depend on a sum tag sets
 * dynamic_owners instead; its owned_count is zero and only the walk finds
 * its owners. The producer supplies the flag and validation recomputes it.
 * A Nullable inherits its child's dynamic walk, guarded by its presence tag. */
typedef struct XrtValuePlanSpec {
    XrtValueKind kind;
    size_t size, alignment, count;
    const size_t *owned_offsets;
    size_t owned_count;
    bool dynamic_owners;
    const XrtValueSlotSpec *fields;
    size_t field_count;
    XrtValueNullableSpec nullable;
    XrtValueSumSpec sum;
    const XrtValueSlotSpec *captures;
    size_t capture_count;
    XrtValueSignatureSpec signature;
    XrtValueEntrySpec entry;
    /* Cell/class payload, inline Array or Slice row, Map value, Set or Iterator element, Function error or Task result. */
    const XrtValuePlan *element;
    const XrtValuePlan *key; /* Map key, Task error, or the Array that brings the error of an Iterator. */
    const XrtValuePlan *class_parent;
    uint32_t class_storage;
    XrtManagedLease code;
    /* Only the compiler-authorized JSON scalar sum sets this bit. */
    bool json_scalar;
    uint32_t net_wrapper_storage;
    bool task_local_key; /* Sealed canonical key with a verified immutable leaf. */
    bool context_snapshot; /* Sealed Context class whose i64 field owns a task's bindings. */
    bool record_scalar_optionals; /* Inline value row with at least one scalar optional field. */
    bool record_json_fields; /* Inline value row with at least one authenticated JSON.Value field. */
    bool record_array_rows; /* Inline value row with at least one Array of structs, tuples, enums or objects. */
    bool record_enum_fields; /* Inline value row with at least one enum or optional enum field. */
} XrtValuePlanSpec;

/* How one row of a Map or Set is laid out. A value that owns nothing is plain
 * bytes and has no plan here. */
typedef struct XrtHashLayout {
    size_t stride, value_size;
    const XrtValuePlan *value;
    XrtValueKind key; /* String, a scalar kind, or XRT_VALUE_SUM for an enum without payloads. */
} XrtHashLayout;

/* A zero owned_count alone does not mean plain bytes: a dynamic plan reports
 * zero static owners. Every byte-copy or POD decision asks this instead. */
static inline bool xrt_value_spec_owner_free(const XrtValuePlanSpec *spec) {
    return !spec->owned_count && !spec->dynamic_owners;
}

static inline bool xrt_value_spec_payloadless_sum(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_SUM && !spec->field_count && xrt_value_spec_owner_free(spec) &&
        !spec->sum.tag_offset && spec->sum.payload_offset == spec->sum.tag_size &&
        xrt_payloadless_sum_layout(spec->sum.variant_count, spec->sum.tag_size, spec->size, spec->alignment);
}

static inline XrtValueKind xrt_value_json_scalar_arm_kind(XrXirJsonArm arm) {
    switch (arm) {
    case XR_XIR_JSON_BOOL_ARM: return XRT_VALUE_BOOL;
    case XR_XIR_JSON_I64_ARM: return XRT_VALUE_I64;
    case XR_XIR_JSON_F64_ARM: return XRT_VALUE_F64;
    case XR_XIR_JSON_STRING_ARM: return XRT_VALUE_STRING;
    case XR_XIR_JSON_ARRAY_ARM: case XR_XIR_JSON_OBJECT_ARM: return XRT_VALUE_JSON_CONTAINER;
    default: return XRT_VALUE_UNIT;
    }
}

static inline bool xrt_value_json_owns(uint32_t tag) {
    return tag >= XR_XIR_JSON_STRING_ARM && tag < XR_XIR_JSON_ARM_COUNT;
}
/* The authenticated JSON payload lane is one aligned word after its tag. */
static inline bool xrt_value_json_owned_lane(const XrtManagedHeader *owner, size_t offset) {
    const unsigned char *bytes = (const unsigned char *)owner;
    return xrt_value_json_owns(bytes[offset - _Alignof(uint64_t)]);
}

/* With a plan, check the exact receiving container identity. Cold callers
 * can check the producer before taking the pin that survives plan binding. */
XR_FUNC bool xrt_value_json_input_valid(const XrtValuePlan *, const void *);

/* Earlier plans are independent immutable runtime owners, never compiler pool
 * rows. The constructor copies all vectors and name bytes, retains every plan
 * dependency and takes its own optional code lease. Code context must be an
 * independent owner of executable code, unbound raw constants/bytes and
 * complete read-only descriptions; bound managed payloads are forbidden. It
 * must not own Layout, State, ValuePlan, Ops or value RuntimeTypePlan objects.
 * An entry ordinal describes metadata and grants no executable address.
 * Plans describe the admitted subset; they grant no new language admission,
 * escaping permission, exclusive mutation authority or reference-cycle support.
 * An empty record has one private C11 padding byte, alignment one and no owned
 * leaves; its logical field count stays zero. Metadata references remain in
 * the shared counter band. */
/* The constructor assumes a row this predicate admits. Ask first for a row
 * that no one has checked: borrowed bytecode, or a type a program declares. */
XR_FUNC bool xrt_value_plan_admits(const XrtValuePlanSpec *);
XR_FUNC XrtManagedStatus xrt_value_plan_new(XrtBillingOwner *, const XrtValuePlanSpec *, XrtValuePlan **empty);
/* Types that contain each other through a handle, such as a struct with an
 * Array of itself, form one group of plans. Add the handles first; they may
 * leave their contents NULL. Then add the other members, each after those that
 * it contains, complete every handle, and seal the group. The first member
 * stands for the group and is NULL while adding it.
 * Every added plan is a reference to the whole group, sealed or not, so each
 * is dropped on failure. No single member can be checked alone: sealing checks
 * them all and returns ARGUMENT for one that no layout has. */
XR_FUNC XrtManagedStatus xrt_value_plan_group_add(XrtBillingOwner *, const XrtValuePlanSpec *,
    XrtValuePlan *first, XrtValuePlan **empty);
XR_FUNC void xrt_value_plan_group_complete(XrtValuePlan *handle, const XrtValuePlanSpec *);
XR_FUNC XrtManagedStatus xrt_value_plan_group_seal(XrtValuePlan *first);
/* The first member of the plan's group, or NULL outside a group. */
XR_FUNC const XrtValuePlan *xrt_value_plan_group(const XrtValuePlan *);

XR_FUNC bool xrt_value_plan_retain(XrtValuePlan *);
XR_FUNC void xrt_value_plan_drop(XrtValuePlan *);
/* All returned slices and dependency pointers borrow the retained plan. */
XR_FUNC bool xrt_value_plan_bind_native_entry(XrtValuePlan *, const void *);
XR_FUNC bool xrt_value_plan_matches_native_entry(const XrtValuePlan *, const void *);
/* Some value of the type holds an Array, a Map or a Set of its own. What an
 * object or a function value reaches is not part of the value. */
XR_FUNC bool xrt_value_plan_holds_storage(const XrtValuePlan *);
XR_FUNC XrtManagedStatus xrt_value_plan_view(const XrtValuePlan *, XrtValuePlanSpec *);
/* The row layout of a Map or Set type. */
XR_FUNC const XrtHashLayout *xrt_value_plan_hash_layout(const XrtValuePlan *);
/* Ordinary record plans with fixed ownership may back an immutable row box. */
XR_FUNC bool xrt_value_plan_fixed_record(const XrtValuePlan *, XrtValuePlanSpec *);
/* A fixed integer array or a tuple of identical contiguous records. */
XR_FUNC const XrtValuePlan *xrt_value_plan_fixed_element(const XrtValuePlan *, size_t *count);

/* These payloads use fixed scalar homes or a single String owner. */
static inline unsigned xrt_value_scalar_union_member(XrtValueKind kind) {
    switch (kind) {
    case XRT_VALUE_BOOL: return 1;
    case XRT_VALUE_I64: return 2;
    case XRT_VALUE_F64: return 4;
    case XRT_VALUE_STRING: return 8;
    case XRT_VALUE_RUNE: return 16;
    default: return 0;
    }
}

static inline bool xrt_value_plan_scalar_union(const XrtValuePlanSpec *shape) {
    size_t count = shape->sum.variant_count;
    if (shape->kind != XRT_VALUE_SUM || shape->json_scalar || count < 2 || count > 5 ||
        shape->field_count != count || !shape->fields || !shape->sum.variants ||
        shape->sum.tag_offset || shape->sum.tag_size != 1) return false;
    unsigned seen = 0;
    for (size_t i = 0; i < count; ++i) {
        const XrtValueSlotSpec *field = &shape->fields[i];
        XrtValuePlanSpec child;
        if (shape->sum.variants[i].field_begin != i || shape->sum.variants[i].field_count != 1 ||
            field->name_length || field->flags || field->offset != shape->sum.payload_offset ||
            xrt_value_plan_view(field->type, &child) != XRT_MANAGED_OK) return false;
        unsigned member = xrt_value_scalar_union_member(child.kind);
        if (!member || (seen & member)) return false;
        seen |= member;
    }
    return true;
}

static inline bool xrt_value_json_scalar_array_kind(XrtValueKind kind) {
    return kind == XRT_VALUE_ARRAY_I64 || kind == XRT_VALUE_ARRAY_STRING ||
        kind == XRT_VALUE_ARRAY_BOOL || kind == XRT_VALUE_ARRAY_F64;
}

static inline bool xrt_value_kind_is_nullable_array_payload(XrtValueKind kind) {
    return xrt_value_kind_is_scalar(kind) || kind == XRT_VALUE_STRING;
}

static inline XrtValueKind xrt_value_plan_nullable_array_payload(const XrtValuePlanSpec *shape) {
    XrtValuePlanSpec payload;
    return shape->kind == XRT_VALUE_NULLABLE && shape->nullable.element &&
        xrt_value_plan_view(shape->nullable.element, &payload) == XRT_MANAGED_OK &&
        xrt_value_kind_is_nullable_array_payload(payload.kind) ? payload.kind : XRT_VALUE_KIND_COUNT;
}

/* A row that is itself an Array. The plan of that Array admitted its elements. */
static inline bool xrt_value_plan_nested_array_element(const XrtValuePlanSpec *shape) {
    if (shape->size != sizeof(XrtManagedHeader *) || shape->alignment != _Alignof(XrtManagedHeader *) ||
        shape->owned_count != 1 || !shape->owned_offsets || shape->owned_offsets[0]) return false;
    return shape->kind == XRT_VALUE_ARRAY_INLINE ? shape->element != NULL :
        xrt_value_kind_is_scalar_array(shape->kind) && !shape->element;
}
/* A row that is one counted reference, other than an object of a class. */
static inline bool xrt_value_plan_owner_row(const XrtValuePlanSpec *shape) {
    return xrt_value_plan_nested_array_element(shape) || xrt_value_kind_is_map_or_set(shape->kind) ||
        xrt_value_kind_is_array_handle(shape->kind);
}

static inline bool xrt_value_plan_collection_union(const XrtValuePlanSpec *shape) {
    const size_t alignment = _Alignof(XrtManagedHeader *);
    if (shape->kind != XRT_VALUE_SUM || shape->json_scalar || !shape->dynamic_owners || shape->owned_count ||
        shape->field_count != 2 || !shape->fields || shape->sum.variant_count != 2 || !shape->sum.variants ||
        shape->sum.tag_offset || shape->sum.tag_size != 1 || shape->sum.payload_offset != alignment ||
        shape->alignment != alignment ||
        shape->size != xrt_value_sum_size(alignment + sizeof(XrtManagedHeader *), alignment)) return false;
    XrtValuePlanSpec children[2], item;
    for (size_t i = 0; i < 2; ++i) {
        const XrtValueSlotSpec *field = &shape->fields[i];
        if (shape->sum.variants[i].field_begin != i || shape->sum.variants[i].field_count != 1 ||
            field->name || field->name_length || field->flags || field->offset != alignment ||
            xrt_value_plan_view(field->type, &children[i]) != XRT_MANAGED_OK) return false;
    }
    if (children[0].kind == XRT_VALUE_I64)
        return children[1].kind == XRT_VALUE_ARRAY_F64 && !children[1].element;
    if (children[0].kind != XRT_VALUE_STRING) return false;
    if (children[1].kind == XRT_VALUE_MAP_STRING_I64 || xrt_value_json_scalar_array_kind(children[1].kind))
        return !children[1].element;
    if (children[1].kind == XRT_VALUE_MAP) return true;
    if (children[1].kind != XRT_VALUE_ARRAY_INLINE) return false;
    if (xrt_value_plan_view(children[1].element, &item) != XRT_MANAGED_OK) return false;
    return (item.json_scalar && item.sum.variant_count == XR_XIR_JSON_ARM_COUNT) ||
        xrt_value_plan_nested_array_element(&item);
}

static inline bool xrt_value_array_sum_field(XrtValueKind kind) {
    return kind == XRT_VALUE_BOOL || (kind >= XRT_VALUE_I8 && kind <= XRT_VALUE_STRING) ||
        xrt_value_kind_is_scalar_array(kind);
}
/* A C function is an entry without an owner, so no other value keeps one. */
static inline bool xrt_value_spec_function(const XrtValuePlanSpec *shape) {
    return shape->kind == XRT_VALUE_FUNCTION && !(shape->signature.flags & XRT_VALUE_C_ABI);
}
/* An enum row has an exact active-arm owner plan. A nullable row holds nothing
 * or a value of its payload. */
static inline bool xrt_value_plan_inline_array_element(const XrtValuePlanSpec *shape) {
    return xrt_value_inline_array_element_supported(shape->kind, shape->class_storage) || xrt_value_spec_function(shape) ||
        shape->kind == XRT_VALUE_SUM || shape->kind == XRT_VALUE_NULLABLE || xrt_value_plan_nested_array_element(shape);
}
static inline bool xrt_value_plan_json_capture(const XrtValuePlanSpec *shape) {
    return shape->kind == XRT_VALUE_SUM && shape->json_scalar && shape->dynamic_owners &&
        shape->sum.variant_count == XR_XIR_JSON_ARM_COUNT;
}
/* OWNER is an object of a handle kind. */
XR_FUNC bool xrt_value_handle_matches(const XrtManagedHeader *owner, XrtValueKind);
/* What an environment can keep: a scalar, one counted reference, a function
 * value, a JSON value, a fixed array, or a struct, tuple, enum or nullable
 * value. */
static inline bool xrt_value_plan_capture(const XrtValuePlanSpec *shape) {
    switch (shape->kind) {
    case XRT_VALUE_BOOL: case XRT_VALUE_RUNE: case XRT_VALUE_I8: case XRT_VALUE_I16: case XRT_VALUE_I32: case XRT_VALUE_I64:
    case XRT_VALUE_U8: case XRT_VALUE_U16: case XRT_VALUE_U32: case XRT_VALUE_U64: case XRT_VALUE_F32: case XRT_VALUE_F64:
    case XRT_VALUE_FUNCTION: case XRT_VALUE_RECORD: case XRT_VALUE_TUPLE: case XRT_VALUE_SUM: case XRT_VALUE_NULLABLE:
    case XRT_VALUE_FIXED_INT: return true;
    default: break;
    }
    return shape->size == sizeof(XrtManagedHeader *) && shape->owned_count == 1 && !shape->owned_offsets[0] &&
        !xrt_value_kind_has_fields(shape->kind);
}
/* OWNER is an object of a handle kind. */
XR_FUNC bool xrt_value_handle_matches(const XrtManagedHeader *owner, XrtValueKind);
/* This describes, but does not acquire, a reference. RuntimeTypePlan takes its
 * own reference when it receives the lease; ValuePlan never owns that plan. */
XR_FUNC XrtManagedLease xrt_value_plan_lease(XrtValuePlan *);

/* Each protected slot has an immutable element kind and a distinct provider
 * identity. Claims pin its actual payload through return or unwind. */
typedef struct XrtProtectedI64Read { XrtManagedHeader *owner; const int64_t *value; } XrtProtectedI64Read;
typedef struct XrtProtectedI64Write { XrtManagedHeader *owner; int64_t *value; } XrtProtectedI64Write;
XR_FUNC XrtManagedStatus xrt_protected_i64_create(XrtManagedOps *, int64_t initial, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_protected_i64_begin_read(XrtManagedHeader *, XrtProtectedI64Read *empty);
XR_FUNC void xrt_protected_i64_end_read(XrtProtectedI64Read *);
XR_FUNC XrtManagedStatus xrt_protected_i64_begin_write(XrtManagedHeader *, XrtProtectedI64Write *empty);
XR_FUNC void xrt_protected_i64_end_write(XrtProtectedI64Write *);
XR_FUNC XrtManagedStatus xrt_protected_owner_create(XrtManagedOps *, XrtValueKind,
    XrtManagedHeader *borrowed_initial, XrtManagedHeader **empty);
/* On success the caller owns one reference acquired while the reader held its claim. */
XR_FUNC XrtManagedStatus xrt_protected_owner_snapshot(XrtManagedHeader *, XrtValueKind, XrtManagedHeader **empty);

/* Fixed-size object backing for an inline payload that follows its Header at
 * the payload's own alignment, see xrt_class_payload_offset.
 * Shifted offsets borrow scratch through binding, then belong to Ops. */
XR_FUNC XrtManagedStatus xrt_inline_payload_backing_bind(XrtBillingOwner *,
    const XrtValuePlanSpec *, size_t *shifted_offsets, XrtManagedLease, XrtManagedOps **empty);
XR_FUNC XrtManagedStatus xrt_class_backing_bind(XrtBillingOwner *,
    const XrtValuePlan *class_plan, XrtManagedOps **empty);
/* The complete row borrows its input owners and its storage stays live and
 * unchanged through synchronous allocator callbacks. The new instance is
 * returned through the true-empty output, which stays empty on failure. */
XR_FUNC XrtManagedStatus xrt_class_create(XrtManagedOps *, const void *row, XrtManagedHeader **empty);
XR_FUNC bool xrt_class_shared_backing(const XrtManagedHeader *);
/* The bindings a Context owns, if the owner is one. */
XR_FUNC bool xrt_class_context_chain(const XrtManagedHeader *, int64_t *chain);
XR_FUNC uint32_t xrt_class_net_backing_storage(const XrtManagedHeader *);
XR_FUNC bool xrt_class_backing_matches(const XrtManagedHeader *, const XrtValuePlan *expected);
XR_FUNC bool xrt_class_ops_match(const XrtManagedOps *, const XrtValuePlan *expected);
XR_FUNC bool xrt_class_backing_storage(const XrtManagedHeader *, uint32_t native_id);
XR_FUNC XrtManagedStatus xrt_tls_context_bind(XrtBillingOwner *, const XrtValuePlan *, XrtManagedOps **);
XR_FUNC bool xrt_class_backing_assignable(const XrtManagedHeader *, const XrtValuePlan *expected);
/* The field row follows the header at the row's own alignment. A subclass can
 * raise that alignment, so the place of a field depends on the instance. */
static inline size_t xrt_class_payload_offset(size_t row_alignment) {
    return (sizeof(XrtManagedHeader) + row_alignment - 1) & ~(row_alignment - 1);
}
XR_FUNC unsigned char *xrt_class_payload(const XrtManagedHeader *instance);
/* One field of a live instance, reached through its class or an ancestor. The
 * caller owns the instance through the call. A borrow is good until the field
 * is next taken or written. A take moves the value out and leaves zero bytes,
 * which own nothing; the checker keeps every other way to the field out until
 * it is written again. A write copies its borrowed value, which lies outside
 * the field, and releases what the field held. A give moves the one owner in a
 * home into the field instead, and leaves the home empty. */
XR_FUNC const void *xrt_class_field_borrow(const XrtManagedHeader *, const XrtValuePlan *expected, size_t index);
XR_FUNC void xrt_class_field_take(XrtManagedHeader *, const XrtValuePlan *expected, size_t index, void *empty);
XR_FUNC void xrt_class_field_give(XrtManagedHeader *, const XrtValuePlan *expected, size_t index,
    XrtManagedHeader **home);
XR_FUNC XrtManagedStatus xrt_class_field_write(XrtManagedHeader *, const XrtValuePlan *expected, size_t index,
    const void *value);

/* Read the tag width of an admitted sum plan from its aligned storage. */
XR_FUNC uint32_t xrt_value_sum_tag(const XrtValuePlanSpec *, const unsigned char *);
/* The bytes hold a value of the plan: its tags are in range, and every owner is
 * of the kind that the plan names. A value whose part is lent may keep an empty
 * owner in the place of that part. */
XR_FUNC bool xrt_value_row_valid(const XrtValuePlan *, const void *, bool lent);
/* The tag of a complete sum value selects one of its variants. */
XR_FUNC bool xrt_sum_tag_valid(const XrtValuePlanSpec *, const void *);
/* The walk recurses once per nested dynamic sum; deeper plans are rejected. */
enum { XRT_VALUE_OWNER_DEPTH_LIMIT = 64 };
/* Visit one live, non-NULL owner slot. Returning false stops the walk. */
typedef bool (*XrtValueOwnerVisit)(void *context, XrtManagedHeader **owner);
/* The one owner walk. A static plan visits owned_offsets in order. A dynamic
 * sum reads its tag (a zero-width tag is variant zero) and walks only the
 * active variant's fields, each through its own plan. Every tag on the path
 * is checked before the first visit, so an out-of-range tag returns ARGUMENT
 * without visiting anything. All-zero bytes own nothing at any depth. */
XR_FUNC XrtManagedStatus xrt_value_owners_visit(const XrtValuePlan *, void *payload,
    XrtValueOwnerVisit, void *context);
XR_FUNC XrtManagedStatus xrt_value_owners_traverse(const XrtValuePlan *, void *payload,
    XrtManagedOwnerVisitor, void *context);
/* Excludes the invariant slots already described by owned_offsets. */
XR_FUNC XrtManagedStatus xrt_value_additional_owners_traverse(const XrtValuePlan *, void *payload,
    XrtManagedOwnerVisitor, void *context);
XR_FUNC XrtManagedStatus xrt_value_prepare_publication(const XrtValuePlan *, const void *,
    XrtManagedPublication *);
XR_FUNC XrtManagedStatus xrt_value_publish(const XrtValuePlan *, const void *, XrtBillingOwner *);
/* Marks the payload's value graph immortal for the marking's owner. */
XR_FUNC XrtManagedStatus xrt_value_prepare_immortal(const XrtValuePlan *, const void *, XrtManagedImmortal *);
/* A value about to outlive its execution: see xrt_managed_thaw. */
XR_FUNC XrtManagedStatus xrt_value_thaw(const XrtValuePlan *, void *);
XR_FUNC XrtManagedStatus xrt_value_thaw_json_result(const XrtValuePlan *, void *);

/* Accumulate pins from complete, stable input rows. On failure the count
 * also includes any retained prefix of the failing row. Release in row order
 * until the count reaches zero, or transfer the pins with a byte copy. */
XR_FUNC XrtManagedStatus xrt_value_pin_owners(const XrtValuePlan *, const void *, size_t *pinned);
XR_FUNC void xrt_value_unpin_prefix(const XrtValuePlan *, const void *, size_t *pinned);

/* Payload memory has the plan's size/alignment and a real active lifetime.
 * Zero is only for storage without live owners; it initializes every owned
 * pointer to true NULL. Retire live owners with drop rather than zero. Empty destinations have
 * NULL in all owned slots; other bytes may be scratch. A dynamic destination
 * is empty when the owner walk finds no owner. Copy/move reject exact
 * and partial overlap and allocate nothing. Argument rejection preserves both
 * inputs; a failed retain preserves source and leaves destination canonically
 * zero with true NULL owners.
 * Copy retains every source owner before writing any destination byte. Move
 * transfers owners and zeroes the complete source. The caller keeps source,
 * destination and plan exclusively available through the operation; READ
 * borrows and observers cannot overlap this mutation. */
XR_FUNC XrtManagedStatus xrt_value_zero(const XrtValuePlan *, void *);
XR_FUNC XrtManagedStatus xrt_value_copy_empty(const XrtValuePlan *, const void *, void *);
XR_FUNC XrtManagedStatus xrt_value_move_empty(const XrtValuePlan *, void *, void *);
/* Each owned slot is cleared before dropping its real reference. A cleanup
 * callback can observe NULL retired siblings and still-live unvisited siblings,
 * never a freed sibling still installed in a slot. It must not mutate this
 * payload or retire its borrowed plan. Payload bytes finish empty. A dynamic
 * plan keeps its tags until every owner is dropped; an out-of-range tag is a
 * broken invariant and stops the process, since drop cannot report it. */
XR_FUNC void xrt_value_drop(const XrtValuePlan *, void *);
/* A frame's value_drop: the frame stores plans as opaque pointers. */
XR_FUNC void xrt_value_home_drop(const void *plan, void *home);
#endif // XNATIVE_VALUE_PLAN_H
