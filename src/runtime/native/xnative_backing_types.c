/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_backing_types.c - Failure-atomic cold binding of fixed storage plans
 *
 * KEY CONCEPT:
 *   Hot factories receive stable typed descriptors instead of arbitrary Ops.
 */
#include "xnative_array_backing.h"
#include "xnative_map_backing.h"
#include "xnative_set_backing.h"
#include "xnative_status.h"
#include "xnative_value_plan.h"
#include "base/xchecks.h"
#include <stdalign.h>

/* Builtin backing producer identities live for the process. These callbacks
 * certify the immutable family separately from its shared physical stride. */
static const XrtBackingArrayKind array_plan_families[] = {
    XRT_BACKING_ARRAY_I64, XRT_BACKING_ARRAY_STRING, XRT_BACKING_ARRAY_U8, XRT_BACKING_ARRAY_U64,
    XRT_BACKING_ARRAY_F64, XRT_BACKING_ARRAY_BOOL, XRT_BACKING_ARRAY_U32, XRT_BACKING_ARRAY_RUNE
};
_Static_assert(sizeof(array_plan_families) / sizeof(*array_plan_families) == XRT_BACKING_ARRAY_COUNT,
    "every scalar Array producer has an identity");
static const uint8_t string_producer = 0;
static const uint8_t map_string_producer = 1;
static const uint8_t map_scalar_producer = 2;
static const uint8_t map_bool_producer = 3;
static const uint8_t map_f64_producer = 4;
static bool backing_producer_retain(void *producer) { return producer != NULL; }
static void backing_producer_drop(void *producer) { (void)producer; }
static const void *backing_producer(const XrtManagedHeader *owner) {
    const XrtRuntimeTypeSpec *spec = xrt_managed_producer_spec(owner, backing_producer_retain, backing_producer_drop);
    return spec ? spec->code.context : NULL;
}
XR_FUNCDEF bool xrt_backing_string_matches(const XrtManagedHeader *owner) {
    if (backing_producer(owner) != &string_producer) return false;
    const XrtStringBacking *string = (const XrtStringBacking *)owner;
    return string->capacity && string->capacity <= SIZE_MAX - sizeof(*string) &&
        string->length < string->capacity && string->runes <= string->length && !string->bytes[string->length];
}
XR_FUNCDEF bool xrt_backing_array_matches(const XrtManagedHeader *owner, XrtBackingArrayKind family) {
    return (unsigned)family < XRT_BACKING_ARRAY_COUNT &&
        backing_producer(owner) == &array_plan_families[family];
}

static const size_t map_key_offset = offsetof(XrtMapBackingRow,key);
static const XrtRuntimeTypeSpec map_i64_spec = {
    .fixed_size=sizeof(XrtMapBacking), .alignment=alignof(XrtMapBacking),
    .capacity_offset=offsetof(XrtMapBacking,capacity), .stride=sizeof(XrtMapBackingRow),
    .tail_child_offsets=&map_key_offset, .tail_child_count=1,
    .code={(void *)&map_scalar_producer, backing_producer_retain, backing_producer_drop}
};
static const XrtRuntimeTypeSpec set_i64_spec = {
    .fixed_size=sizeof(XrtSetBacking), .alignment=alignof(XrtSetBacking),
    .capacity_offset=offsetof(XrtSetBacking,capacity), .stride=sizeof(XrtSetBackingRow)
};
XR_FUNCDEF bool xrt_backing_collection_matches(const XrtManagedHeader *owner, XrtValueKind kind) {
    if (kind == XRT_VALUE_MAP_STRING_I64) return xrt_managed_layout_matches_static(owner,&map_i64_spec);
    if (kind == XRT_VALUE_MAP_STRING_BOOL) return backing_producer(owner) == &map_bool_producer;
    if (kind == XRT_VALUE_MAP_STRING_F64) return backing_producer(owner) == &map_f64_producer;
    if (kind == XRT_VALUE_MAP_STRING_STRING) return xrt_map_string_value_matches(owner);
    if (kind == XRT_VALUE_SET_I64) return xrt_managed_layout_matches_static(owner,&set_i64_spec);
    return xrt_backing_array_matches(owner,xrt_backing_array_kind_from_value(kind));
}

XR_UNUSED static bool backing_types_empty(const XrtBackingTypes *types) {
    if (!types || types->string || types->map || types->set) return false;
    for (size_t i = 0; i < XRT_BACKING_ARRAY_COUNT; ++i)
        if (types->arrays[i]) return false;
    return true;
}
static XrtManagedStatus backing_bind(XrtBillingOwner *billing, XrtRuntimeTypeSpec spec,
    size_t length_offset, XrtManagedOps **output) {
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_value(billing, &spec, length_offset, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, plan, output);
    xrt_runtime_type_plan_drop(plan);
    return status;
}
XR_FUNCDEF bool xrt_map_string_value_matches(const XrtManagedHeader *owner) {
    return backing_producer(owner) == &map_string_producer;
}
XR_FUNCDEF bool xrt_map_scalar_ops_match(const XrtManagedOps *ops) {
    const XrtRuntimeTypeSpec *spec = NULL;
    return (spec = xrt_managed_ops_producer_spec(ops, backing_producer_retain, backing_producer_drop)) != NULL && spec->code.context == &map_scalar_producer;
}
XR_FUNCDEF XrtManagedStatus xrt_map_bool_value_ops(XrtBillingOwner *billing, XrtManagedOps **output) {
    XRT_PROVEN(billing && output && !*output, "a Map value factory binds into an empty output");
    XrtRuntimeTypeSpec spec = map_i64_spec;
    spec.code.context = (void *)&map_bool_producer;
    return backing_bind(billing, spec, SIZE_MAX, output);
}
XR_FUNCDEF bool xrt_map_bool_ops_match(const XrtManagedOps *ops) {
    const XrtRuntimeTypeSpec *spec = NULL;
    return (spec = xrt_managed_ops_producer_spec(ops, backing_producer_retain, backing_producer_drop)) != NULL && spec->code.context == &map_bool_producer;
}
XR_FUNCDEF XrtManagedStatus xrt_map_f64_value_ops(XrtBillingOwner *billing, XrtManagedOps **output) {
    XRT_PROVEN(billing && output && !*output, "a Map value factory binds into an empty output");
    XrtRuntimeTypeSpec spec = map_i64_spec;
    spec.code.context = (void *)&map_f64_producer;
    return backing_bind(billing, spec, SIZE_MAX, output);
}
XR_FUNCDEF bool xrt_map_f64_ops_match(const XrtManagedOps *ops) {
    const XrtRuntimeTypeSpec *spec = NULL;
    return (spec = xrt_managed_ops_producer_spec(ops, backing_producer_retain, backing_producer_drop)) != NULL && spec->code.context == &map_f64_producer;
}
XR_FUNCDEF bool xrt_map_string_ops_match(const XrtManagedOps *ops) {
    const XrtRuntimeTypeSpec *spec = xrt_managed_ops_producer_spec(ops, backing_producer_retain, backing_producer_drop);
    return spec && spec->code.context == &map_string_producer;
}
static XrtManagedStatus map_owned_ops(XrtBillingOwner *billing, XrtManagedLease identity, XrtManagedOps **output) {
    XRT_PROVEN(billing && output && !*output, "a Map value factory binds into an empty output");
    size_t owners[] = {offsetof(XrtMapBackingRow, key), offsetof(XrtMapBackingRow, value_owner)};
    XrtRuntimeTypeSpec spec = {
        .fixed_size = sizeof(XrtMapBacking), .alignment = alignof(XrtMapBacking),
        .capacity_offset = offsetof(XrtMapBacking, capacity), .stride = sizeof(XrtMapBackingRow),
        .tail_child_offsets = owners, .tail_child_count = 2,
        .code = identity
    };
    return backing_bind(billing, spec, SIZE_MAX, output);
}

XR_FUNCDEF XrtManagedStatus xrt_map_string_value_ops(XrtBillingOwner *billing, XrtManagedOps **output) {
    XrtManagedLease identity = {(void *)&map_string_producer, backing_producer_retain, backing_producer_drop};
    return map_owned_ops(billing, identity, output);
}
static bool map_json_plan_retain(void *plan) {
    XrtValuePlanSpec shape;
    return xrt_value_plan_view(plan, &shape) == XRT_MANAGED_OK && shape.json_scalar && xrt_value_plan_retain(plan);
}
static void map_json_plan_drop(void *plan) { xrt_value_plan_drop(plan); }

static bool map_owned_tail(const XrtRuntimeTypeSpec *spec) {
    return spec->fixed_size == sizeof(XrtMapBacking) && spec->stride == sizeof(XrtMapBackingRow) &&
        spec->capacity_offset == offsetof(XrtMapBacking, capacity) && spec->tail_child_count == 2;
}

XR_FUNCDEF XrtManagedStatus xrt_map_json_value_ops(XrtBillingOwner *billing,
    const XrtValuePlan *value, XrtManagedOps **output) {
    XrtValuePlanSpec shape;
    XRT_PROVEN(xrt_value_plan_view(value, &shape) == XRT_MANAGED_OK && shape.json_scalar,
        "a JSON Map stores JSON scalar values");
    (void)shape;
    XrtManagedLease identity = {(void *)value, map_json_plan_retain, map_json_plan_drop};
    return map_owned_ops(billing, identity, output);
}
XR_FUNCDEF const XrtValuePlan *xrt_map_json_ops_plan(const XrtManagedOps *ops) {
    const XrtRuntimeTypeSpec *spec = NULL;
    if ((spec = xrt_managed_ops_producer_spec(ops, map_json_plan_retain, map_json_plan_drop)) == NULL ||
        !map_owned_tail(spec)) return NULL;
    return spec->code.context;
}
XR_FUNCDEF const XrtValuePlan *xrt_map_json_value_plan(const XrtManagedHeader *owner) {
    const XrtRuntimeTypeSpec *spec = NULL;
    return (spec = xrt_managed_producer_spec(owner, map_json_plan_retain, map_json_plan_drop)) != NULL && map_owned_tail(spec) ? spec->code.context : NULL;
}
XR_FUNCDEF bool xrt_map_json_value_matches(const XrtManagedHeader *owner, const XrtValuePlan *value) {
    return value && xrt_map_json_value_plan(owner) == value;
}

static bool map_record_plan_retain(void *plan) {
    XrtValuePlanSpec shape;
    return xrt_value_plan_fixed_record(plan, &shape) && xrt_value_plan_retain(plan);
}
static void map_record_plan_drop(void *plan) { xrt_value_plan_drop(plan); }

XR_FUNCDEF XrtManagedStatus xrt_map_record_value_ops(XrtBillingOwner *billing,
    const XrtValuePlan *value, XrtManagedOps **output) {
    XrtValuePlanSpec shape;
    XRT_PROVEN(xrt_value_plan_fixed_record(value, &shape), "a record Map stores fixed records");
    (void)shape;
    if (!xrt_value_plan_retain((XrtValuePlan *)value)) return XRT_MANAGED_REFCOUNT;
    XrtManagedLease identity = {(void *)value, map_record_plan_retain, map_record_plan_drop};
    XrtManagedStatus status = map_owned_ops(billing, identity, output);
    map_record_plan_drop((void *)value);
    return status;
}
XR_FUNCDEF const XrtValuePlan *xrt_map_record_ops_plan(const XrtManagedOps *ops) {
    const XrtRuntimeTypeSpec *spec = NULL;
    return (spec = xrt_managed_ops_producer_spec(ops, map_record_plan_retain, map_record_plan_drop)) != NULL && map_owned_tail(spec) ? spec->code.context : NULL;
}
XR_FUNCDEF const XrtValuePlan *xrt_map_record_value_plan(const XrtManagedHeader *owner) {
    const XrtRuntimeTypeSpec *spec = NULL;
    return (spec = xrt_managed_producer_spec(owner, map_record_plan_retain, map_record_plan_drop)) != NULL && map_owned_tail(spec) ? spec->code.context : NULL;
}

XR_FUNCDEF void xrt_backing_types_drop(XrtBackingTypes *types) {
    if (!types) return;
    XrtBackingTypes owned = *types;
    *types = (XrtBackingTypes){0};
    xrt_managed_ops_drop(owned.set);
    xrt_managed_ops_drop(owned.map);
    for (size_t i = XRT_BACKING_ARRAY_COUNT; i; --i) xrt_managed_ops_drop(owned.arrays[i - 1]);
    xrt_managed_ops_drop(owned.string);
}
XR_FUNCDEF XrtManagedStatus xrt_backing_types_init(XrtBillingOwner *billing, XrtBackingTypes *output) {
    XRT_PROVEN(billing && backing_types_empty(output), "backing types initialize an empty set");
    XrtBackingTypes types = {0};
    XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(XrtStringBacking), .alignment=alignof(XrtStringBacking),
        .capacity_offset=offsetof(XrtStringBacking, capacity), .stride=1,
        .code={(void *)&string_producer, backing_producer_retain, backing_producer_drop}};
    XrtManagedStatus status = backing_bind(billing, spec, SIZE_MAX, &types.string);
    size_t tail = 0;
    for (size_t i = 0; status == XRT_MANAGED_OK && i < XRT_BACKING_ARRAY_COUNT; ++i) {
        spec = (XrtRuntimeTypeSpec){.fixed_size=sizeof(XrtArrayBacking), .alignment=alignof(XrtArrayBacking),
            .capacity_offset=offsetof(XrtArrayBacking, capacity), .stride=xrt_backing_array_stride((XrtBackingArrayKind)i),
            .tail_child_offsets=i == XRT_BACKING_ARRAY_STRING ? &tail : NULL,
            .tail_child_count=i == XRT_BACKING_ARRAY_STRING ? 1 : 0,
            .code={(void *)&array_plan_families[i],backing_producer_retain,backing_producer_drop}};
        size_t length_offset = i == XRT_BACKING_ARRAY_STRING ? offsetof(XrtArrayBacking,length) : SIZE_MAX;
        status = backing_bind(billing, spec, length_offset, &types.arrays[i]);
    }
    if (status == XRT_MANAGED_OK) status = backing_bind(billing,map_i64_spec,SIZE_MAX,&types.map);
    if (status == XRT_MANAGED_OK) status = backing_bind(billing,set_i64_spec,SIZE_MAX,&types.set);
    if (status != XRT_MANAGED_OK) { xrt_backing_types_drop(&types); return status; }
    XR_CHECK(types.string && types.arrays[XRT_BACKING_ARRAY_STRING] && types.map && types.set,
        "complete setup owns every typed descriptor");
    *output = types;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_backing_slot_copy(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *borrowed) {
    XRT_PROVEN(borrowed, "a slot copy names its borrowed owner");
    // Payload constness does not freeze the live allocation's ownership counter.
    XrtManagedHeader *owned = (XrtManagedHeader *)borrowed;
    if (!xrt_managed_retain(owned)) return XRT_MANAGED_REFCOUNT;
    XrtManagedStatus status = xrt_managed_slot_adopt(frame, slot, &owned);
    xrt_managed_drop(owned);
    return status;
}
