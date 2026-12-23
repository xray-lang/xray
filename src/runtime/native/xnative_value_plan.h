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
    const XrtValuePlan *element; /* Cell/class payload, inline Array row or Function error. */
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
    bool record_array_rows; /* An inline value record owns a snapshot of an Array of value records. */
    bool record_enum_tags; /* Inline value row with at least one fieldless enum tag field. */
} XrtValuePlanSpec;

/* A zero owned_count alone does not mean plain bytes: a dynamic plan reports
 * zero static owners. Every byte-copy or POD decision asks this instead. */
static inline bool xrt_value_spec_owner_free(const XrtValuePlanSpec *spec) {
    return !spec->owned_count && !spec->dynamic_owners;
}
XR_FUNC bool xrt_value_spec_optional_i64(const XrtValuePlanSpec *);
/* Fields supported by the ordinary typed business-error landing. */
static inline bool xrt_value_plain_error_field(XrtValueKind kind) {
    return kind >= XRT_VALUE_BOOL && kind <= XRT_VALUE_STRING && kind != XRT_VALUE_RUNE;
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
/* Constructors below assume a row this predicate admits. Ask first for a row
 * that no one has checked: borrowed bytecode, or a type a program declares.
 * Null field types name the reciprocal array, if supplied. */
XR_FUNC bool xrt_value_plan_admits(const XrtValuePlanSpec *, const XrtValuePlanSpec *array);
XR_FUNC XrtManagedStatus xrt_value_plan_new(XrtBillingOwner *, const XrtValuePlanSpec *, XrtValuePlan **empty);
/* Null field plans denote the same Array<sum> handle in this constructor.
 * Both outputs receive an owned reference to the verified plan group. */
XR_FUNC XrtManagedStatus xrt_value_plan_recursive_array_sum_new(XrtBillingOwner *,
    const XrtValuePlanSpec *sum, const XrtValuePlanSpec *array, XrtValuePlan **empty_sum, XrtValuePlan **empty_array);
XR_FUNC bool xrt_value_plan_is_recursive_array_sum(const XrtValuePlan *);

XR_FUNC bool xrt_value_plan_retain(XrtValuePlan *);
XR_FUNC void xrt_value_plan_drop(XrtValuePlan *);
/* All returned slices and dependency pointers borrow the retained plan. */
XR_FUNC bool xrt_value_plan_bind_native_entry(XrtValuePlan *, const void *);
XR_FUNC bool xrt_value_plan_matches_native_entry(const XrtValuePlan *, const void *);
XR_FUNC XrtManagedStatus xrt_value_plan_view(const XrtValuePlan *, XrtValuePlanSpec *);
XR_FUNC bool xrt_value_plan_has_local_channel(const XrtValuePlan *);
/* Ordinary record plans with fixed ownership may back an immutable row box. */
XR_FUNC bool xrt_value_plan_fixed_record(const XrtValuePlan *, XrtValuePlanSpec *);

static inline bool xrt_value_path_segment_kinds(XrtValueKind first, XrtValueKind second) {
    return first == XRT_VALUE_I64 && second == XRT_VALUE_STRING;
}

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

static inline bool xrt_value_kind_is_nested_array_leaf(XrtValueKind kind) {
    return kind == XRT_VALUE_ARRAY_U8 || kind == XRT_VALUE_ARRAY_I64 || kind == XRT_VALUE_ARRAY_BOOL ||
        kind == XRT_VALUE_ARRAY_F64 || kind == XRT_VALUE_ARRAY_STRING;
}

static inline bool xrt_value_kind_is_nullable_array_payload(XrtValueKind kind) {
    return kind == XRT_VALUE_I64 || kind == XRT_VALUE_BOOL ||
        kind == XRT_VALUE_F64 || kind == XRT_VALUE_STRING;
}

static inline XrtValueKind xrt_value_plan_nullable_array_payload(const XrtValuePlanSpec *shape) {
    XrtValuePlanSpec payload;
    return shape->kind == XRT_VALUE_NULLABLE && shape->nullable.element &&
        xrt_value_plan_view(shape->nullable.element, &payload) == XRT_MANAGED_OK &&
        xrt_value_kind_is_nullable_array_payload(payload.kind) ? payload.kind : XRT_VALUE_KIND_COUNT;
}

static inline bool xrt_value_plan_nested_array_element(const XrtValuePlanSpec *shape) {
    XrtValuePlanSpec inner;
    for (;;) {
        if (shape->size != sizeof(XrtManagedHeader *) || shape->alignment != _Alignof(XrtManagedHeader *) ||
            shape->owned_count != 1 || !shape->owned_offsets || shape->owned_offsets[0]) return false;
        if (xrt_value_kind_is_nested_array_leaf(shape->kind)) return !shape->element;
        if (shape->kind != XRT_VALUE_ARRAY_INLINE || !shape->element ||
            xrt_value_plan_view(shape->element, &inner) != XRT_MANAGED_OK) return false;
        if (xrt_value_plan_nullable_array_payload(&inner) != XRT_VALUE_KIND_COUNT) return true;
        shape = &inner;
    }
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
    if (xrt_value_kind_is_scalar_map(children[1].kind) || xrt_value_json_scalar_array_kind(children[1].kind))
        return !children[1].element;
    if (children[1].kind == XRT_VALUE_MAP_STRING_RECORD)
        return xrt_value_plan_fixed_record(children[1].element, &item);
    if (children[1].kind != XRT_VALUE_ARRAY_INLINE && children[1].kind != XRT_VALUE_MAP_STRING_JSON_SCALAR)
        return false;
    if (xrt_value_plan_view(children[1].element, &item) != XRT_MANAGED_OK) return false;
    return (item.json_scalar && item.sum.variant_count == XR_XIR_JSON_ARM_COUNT) ||
        (children[1].kind == XRT_VALUE_ARRAY_INLINE && xrt_value_plan_nested_array_element(&item));
}

static inline bool xrt_value_plan_path_segment(const XrtValuePlanSpec *shape) {
    if (shape->kind != XRT_VALUE_SUM || shape->field_count != 2 || !shape->fields || shape->sum.variant_count != 2 ||
        !shape->sum.variants || shape->sum.tag_offset || shape->sum.tag_size != 1) return false;
    XrtValuePlanSpec types[2];
    for (size_t i = 0; i < 2; ++i) {
        const XrtValueSlotSpec *field = &shape->fields[i];
        if (shape->sum.variants[i].field_begin != i || shape->sum.variants[i].field_count != 1 ||
            field->name_length || field->flags || xrt_value_plan_view(field->type, &types[i]) != XRT_MANAGED_OK)
            return false;
    }
    return xrt_value_path_segment_kinds(types[0].kind, types[1].kind);
}

static inline bool xrt_value_array_sum_field(XrtValueKind kind) {
    return kind == XRT_VALUE_BOOL || (kind >= XRT_VALUE_I8 && kind <= XRT_VALUE_STRING) ||
        xrt_value_kind_is_scalar_array(kind);
}
static inline bool xrt_value_plan_array_sum(const XrtValuePlanSpec *spec, bool array_row) {
    if (spec->kind != XRT_VALUE_SUM || spec->owned_count || !spec->field_count) return false;
    bool dynamic = false;
    for (size_t f = 0; f < spec->field_count; ++f) {
        XrtValuePlanSpec child;
        if (xrt_value_plan_view(spec->fields[f].type, &child) != XRT_MANAGED_OK) return false;
        bool class_leaf = array_row && child.kind == XRT_VALUE_CLASS && !child.class_storage &&
            !xrt_value_plan_has_local_channel(spec->fields[f].type);
        if (!class_leaf && !xrt_value_array_sum_field(child.kind)) return false;
        dynamic |= class_leaf || child.kind == XRT_VALUE_STRING || xrt_value_kind_is_scalar_array(child.kind);
    }
    return spec->dynamic_owners == dynamic;
}

/* One unit success, one erased error owner, and cancellation. Keep this
 * physical row out of the general enum field and mutable Array policies. */
static inline bool xrt_value_unit_result_layout(size_t size, size_t alignment, size_t tag, size_t tag_size,
    size_t payload, const XrtValueSumVariantSpec *variants) {
    size_t align = _Alignof(XrtManagedHeader *);
    if (tag || tag_size != 1 || payload != align || alignment != align ||
        size != xrt_value_sum_size(align + sizeof(XrtManagedHeader *), align)) return false;
    for (size_t n = 0; n < XR_XIR_TASK_RESULT_COUNT; ++n)
        if (variants[n].field_begin != (size_t)(n > XR_XIR_TASK_RESULT_ERROR) ||
            variants[n].field_count != (size_t)(n == XR_XIR_TASK_RESULT_ERROR)) return false;
    return true;
}
static inline bool xrt_value_plan_unit_result(const XrtValuePlanSpec *row) {
    if (row->kind != XRT_VALUE_SUM || row->json_scalar || row->owned_count || !row->dynamic_owners ||
        row->field_count != 1 || !row->fields || row->sum.variant_count != XR_XIR_TASK_RESULT_COUNT ||
        !row->sum.variants || !xrt_value_unit_result_layout(row->size, row->alignment, row->sum.tag_offset,
            row->sum.tag_size, row->sum.payload_offset, row->sum.variants)) return false;
    XrtValuePlanSpec child;
    const XrtValueSlotSpec *slot = row->fields;
    return !slot->flags && !slot->name_length && slot->offset == row->sum.payload_offset &&
        xrt_value_plan_view(slot->type, &child) == XRT_MANAGED_OK && child.kind == XRT_VALUE_ERASED_ERROR;
}

/* The admitted sums have an exact active-arm owner plan. */
static inline bool xrt_value_plan_inline_array_element(const XrtValuePlanSpec *shape) {
    return xrt_value_inline_array_element_supported(shape->kind, shape->class_storage) ||
        (shape->kind == XRT_VALUE_SUM && (shape->json_scalar || xrt_value_plan_path_segment(shape))) ||
        xrt_value_spec_payloadless_sum(shape) || xrt_value_plan_array_sum(shape, true) || xrt_value_plan_unit_result(shape) ||
        xrt_value_plan_nested_array_element(shape) || xrt_value_plan_nullable_array_payload(shape) != XRT_VALUE_KIND_COUNT;
}
static inline bool xrt_value_plan_json_capture(const XrtValuePlanSpec *shape) {
    return shape->kind == XRT_VALUE_SUM && shape->json_scalar && shape->dynamic_owners &&
        shape->sum.variant_count == XR_XIR_JSON_ARM_COUNT;
}
/* What an environment can keep: a scalar word, one counted reference, a
 * function value or a JSON value. */
static inline bool xrt_value_plan_capture(const XrtValuePlanSpec *shape) {
    switch (shape->kind) {
    case XRT_VALUE_BOOL: case XRT_VALUE_I64: case XRT_VALUE_U8: case XRT_VALUE_U64: case XRT_VALUE_F64:
    case XRT_VALUE_FUNCTION: return true;
    case XRT_VALUE_NULLABLE: case XRT_VALUE_ERASED_ERROR: return false;
    default: break;
    }
    if (xrt_value_kind_is_iterator(shape->kind)) return false;
    if (shape->kind == XRT_VALUE_SUM) return xrt_value_plan_json_capture(shape);
    return shape->size == sizeof(XrtManagedHeader *) && shape->owned_count == 1 && !shape->owned_offsets[0] &&
        !xrt_value_kind_has_fields(shape->kind);
}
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

/* Fixed-size object backing for an inline payload following its Header.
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
typedef struct XrtPlanI64ClassFields {
    unsigned char *lifecycle;
    XrtManagedHeader **states;
    XrtManagedHeader *empty;
    bool *states_busy;
} XrtPlanI64ClassFields;
/* The exact sealed class and its physical field offsets must agree with the
 * compiler's authorized Plan carrier. Its ordinary Class is executor-confined. */
XR_FUNC XrtManagedStatus xrt_plan_i64_class_fields(XrtManagedHeader *, const XrtValuePlan *,
    uint32_t lifecycle, uint32_t states, uint32_t empty, XrtPlanI64ClassFields *output);
static inline bool xrt_class_scalar_field_supported(XrtValueKind kind) {
    return kind == XRT_VALUE_BOOL || kind == XRT_VALUE_I64 || kind == XRT_VALUE_F64;
}
/* The live owner and declared nominal plan must remain live through a field
 * borrow. A caller taking an independent value copies it before dropping the
 * class, using the returned field plan. A writable scalar is read before
 * another operation can mutate the same field. */
XR_FUNC XrtManagedStatus xrt_class_field_borrow(const XrtManagedHeader *,
    const XrtValuePlan *expected, size_t index, const XrtValuePlan **empty_type,
    const void **empty_payload);
XR_FUNC XrtManagedStatus xrt_class_scalar_field_write(XrtManagedHeader *,
    const XrtValuePlan *expected, size_t index, const void *bytes, size_t size);
struct XrtClassFieldAccess;
typedef struct XrtClassI64Borrow {
    XrtManagedHeader *owner;
    int64_t *field;
    bool *busy;
} XrtClassI64Borrow;
/* A successful acquisition pins the confined owner until the same nonescaping
 * invocation returns or unwinds. Its activation owns exactly one release. */
XR_FUNC XrtManagedStatus xrt_class_i64_borrow_begin(const struct XrtClassFieldAccess *, XrtClassI64Borrow *empty);
XR_FUNC void xrt_class_i64_borrow_end(XrtClassI64Borrow *);
typedef XrtManagedStatus (*XrtClassI64Edit)(void *context, int64_t *field);
/* The callback receives the live slot of an executor-confined ordinary Class.
 * It must return normally without suspending or retaining the slot pointer.
 * Completed writes survive a failure result. */
XR_FUNC XrtManagedStatus xrt_class_edit_i64_field(const struct XrtClassFieldAccess *,
    XrtClassI64Edit, void *context);
XR_FUNC XrtManagedStatus xrt_class_optional_reference_copy(const struct XrtClassFieldAccess *, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_class_reference_field_clear(const struct XrtClassFieldAccess *);
XR_FUNC XrtManagedStatus xrt_class_reference_field_copy(const struct XrtClassFieldAccess *,
    XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_class_string_field_borrow(const XrtManagedHeader *,
    const XrtValuePlan *expected, size_t index, const XrtManagedHeader **empty);
/* A NULL present selects String; otherwise the field is Nullable<String> and
 * *present receives its tag. The true-empty output receives a new reference,
 * and stays NULL for an absent value. */
XR_FUNC XrtManagedStatus xrt_class_string_field_copy(const struct XrtClassFieldAccess *,
    uint8_t *present, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_class_string_field_replace(const struct XrtClassFieldAccess *,
    const XrtManagedHeader *incoming, uint8_t present, bool nullable);

/* Read the tag width of an admitted sum plan from its aligned storage. */
XR_FUNC uint32_t xrt_value_sum_tag(const XrtValuePlanSpec *, const unsigned char *);
/* The caller supplies a bound payloadless sum plan and its complete bytes. */
XR_FUNC bool xrt_payloadless_sum_tag_valid(const XrtValuePlanSpec *, const void *);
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
