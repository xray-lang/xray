/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_value_layout.c - Natural C layouts and independent metered receiving plans
 */
#include "../native_runtime/proven_rejection.h"
#include "lir/xlir_value_layout.h"
#include "../native_runtime/slot_support.h"
#include "lir/xlir_value_image.h"
#include "runtime/native/xnative_host_nullable.h"
#include "runtime/native/xnative_value_image.h"
#include "runtime/native/xnative_map_backing.h"
#include "runtime/native/xnative_hash_table.h"
#include "lir/xlir_internal.h"
#include "lir_recursive_type_fixture.h"
#include "lir/xlir_verify.h"
#include "lir/xlir_builtin_admission.h"
#include "shared/xr_value_format_core.h"
#include "shared/xnative_declaration.h"
#include "runtime/native/xnative_string_backing.h"
#include "xray_native_function.h"
#include "xray_native_array_slice.h"
#include "base/xmax_align.h"
#include "base/xmalloc.h"
#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define LIR(c) CHECK((c) == XR_LIR_OK)
#define MANAGED(c) CHECK((c) == XRT_MANAGED_OK)
#define LAYOUT(c) CHECK((c) == XR_LIR_VALUE_LAYOUT_OK)
typedef struct Audit { _Atomic(size_t) leases, bytes, blocks, final; } Audit;
typedef struct Owner { Audit audit; XrtBillingOwner *billing; } Owner;
static bool provider_retain(void *context) { atomic_fetch_add(&((Audit *)context)->leases, 1); return true; }
static void provider_drop(void *context) {
    Audit *audit = context;
    size_t previous = atomic_fetch_sub(&audit->leases, 1); CHECK(previous);
    if (previous == 1) { CHECK(!atomic_load(&audit->bytes) && !atomic_load(&audit->blocks)); atomic_fetch_add(&audit->final, 1); }
}
static void *provider_allocate(void *context, size_t bytes) {
    Audit *audit = context;
    void *memory = xr_malloc(bytes);
    if (memory) { atomic_fetch_add(&audit->bytes, bytes); atomic_fetch_add(&audit->blocks, 1); }
    return memory;
}
static void provider_free(void *context, void *memory, size_t bytes) {
    Audit *audit = context;
    CHECK(atomic_fetch_sub(&audit->bytes, bytes) >= bytes && atomic_fetch_sub(&audit->blocks, 1));
    xr_free(memory);
}
static void owner_new(Owner *owner, size_t limit) {
    *owner = (Owner){0}; atomic_init(&owner->audit.leases, 1);
    XrtManagedAllocator provider = {&owner->audit, provider_allocate, provider_free,
        {&owner->audit, provider_retain, provider_drop}};
    MANAGED(xrt_billing_owner_new(&provider, limit, &owner->billing));
}
static void owner_drop(Owner *owner) { xrt_billing_owner_drop(owner->billing); provider_drop(&owner->audit); }
typedef struct Types {
    XrLirModule *module;
    XrLirType inner, optional_inner, outer, optional_outer, optional_string, nested_string;
    XrLirType fixed, tuple, optional_fixed, optional_tuple, optional_i64, optional_unit;
    XrLirType function, cell, empty, optional_empty, pod, optional_pod;
} Types;
static Types types_new(void) {
    Types t = {0};
    LIR(xr_lir_module_create(NULL, &t.module));
    LIR(xr_lir_nullable_type(t.module, XR_LIR_STRING, &t.optional_string));
    LIR(xr_lir_nullable_type(t.module, t.optional_string, &t.nested_string));
    char first_name[] = "a", second_name[] = "b";
    XrLirRecordField inner[] = {{first_name, 1, XR_LIR_I1, 0, 0}, {second_name, 1, XR_LIR_STRING, 0, 0}};
    LIR(xr_lir_record_type(t.module,
        &(XrLirRecordIdentity){.module="tests.lir.value_layout", .module_length=sizeof("tests.lir.value_layout")-1,
            .name="Inner", .name_length=sizeof("Inner")-1},
        inner, 2, &t.inner));
    first_name[0] = second_name[0] = 'x';
    LIR(xr_lir_nullable_type(t.module, t.inner, &t.optional_inner));
    XrLirRecordField outer[] = {{"first", 5, t.inner, 0, 0}, {"maybe", 5, t.optional_inner, 0, 0}, {"tail", 4, XR_LIR_I64, 0, 0}};
    LIR(xr_lir_record_type(t.module,
        &(XrLirRecordIdentity){.module="tests.lir.value_layout", .module_length=sizeof("tests.lir.value_layout")-1,
            .name="Outer", .name_length=sizeof("Outer")-1},
        outer, 3, &t.outer));
    LIR(xr_lir_nullable_type(t.module, t.outer, &t.optional_outer));
    XrLirType optional_bool, optional_f64, nested_i64;
    LIR(xr_lir_nullable_type(t.module, XR_LIR_I1, &optional_bool));
    LIR(xr_lir_nullable_type(t.module, XR_LIR_F64, &optional_f64));
    LIR(xr_lir_nullable_type(t.module, XR_LIR_I64, &t.optional_i64));
    LIR(xr_lir_nullable_type(t.module, t.optional_i64, &nested_i64));
    XrLirRecordField pod[] = {{"a", 1, XR_LIR_I1, 0, 0}, {"b", 1, XR_LIR_F64, 0, 0}, {"c", 1, XR_LIR_I64, 0, 0},
        {"d", 1, optional_bool, 0, 0}, {"e", 1, optional_f64, 0, 0}, {"f", 1, nested_i64, 0, 0},
        {"g", 1, t.optional_i64, XR_LIR_RECORD_MUTABLE, 0}};
    LIR(xr_lir_record_type(t.module,
        &(XrLirRecordIdentity){.module="tests.lir.value_layout", .module_length=sizeof("tests.lir.value_layout")-1,
            .name="Pod", .name_length=sizeof("Pod")-1},
        pod, sizeof(pod) / sizeof(*pod), &t.pod));
    LIR(xr_lir_nullable_type(t.module, t.pod, &t.optional_pod));
    LIR(xr_lir_fixed_array_type(t.module, XR_LIR_U8, 17, &t.fixed));
    LIR(xr_lir_tuple_i64_type(t.module, 3, &t.tuple));
    LIR(xr_lir_nullable_type(t.module, t.fixed, &t.optional_fixed));
    LIR(xr_lir_nullable_type(t.module, t.tuple, &t.optional_tuple));
    LIR(xr_lir_nullable_type(t.module, XR_LIR_UNIT, &t.optional_unit));
    XrLirCallableType signature = {.result=XR_LIR_UNIT};
    LIR(xr_lir_callable_type(t.module, &signature, &t.function));
    LIR(xr_lir_cell_type(t.module, (XrLirCellType){XR_LIR_I64, 0}, &t.cell));
    LIR(xr_lir_record_type(t.module,
        &(XrLirRecordIdentity){.module="tests.lir.value_layout", .module_length=sizeof("tests.lir.value_layout")-1,
            .name="Empty", .name_length=sizeof("Empty")-1},
        NULL, 0, &t.empty));
    LIR(xr_lir_nullable_type(t.module, t.empty, &t.optional_empty));
    LIR(xr_lir_module_finish(t.module, NULL));
    return t;
}
typedef struct Inner { bool a; XrtManagedHeader *b; } Inner;
typedef struct OptionalInner { uint8_t tag; Inner payload; } OptionalInner;
typedef struct Outer { Inner first; OptionalInner maybe; int64_t tail; } Outer;
typedef struct OptionalOuter { uint8_t tag; Outer payload; } OptionalOuter;
typedef struct OptionalString { uint8_t tag; XrtManagedHeader *payload; } OptionalString;
typedef struct OptionalFixed { uint8_t tag; uint8_t payload[17]; } OptionalFixed;
typedef struct OptionalTuple { uint8_t tag; int64_t payload[3]; } OptionalTuple;
typedef struct OptionalBool { uint8_t tag; bool payload; } OptionalBool;
typedef struct OptionalF64 { uint8_t tag; double payload; } OptionalF64;
typedef struct OptionalI64 { uint8_t tag; int64_t payload; } OptionalI64;
typedef struct NestedI64 { uint8_t tag; OptionalI64 payload; } NestedI64;
typedef struct Pod { bool a; double b; int64_t c; OptionalBool d; OptionalF64 e; NestedI64 f; OptionalI64 g; } Pod;
typedef struct OptionalPod { uint8_t tag; Pod payload; } OptionalPod;
typedef struct Empty { uint8_t storage; } Empty;
typedef struct OptionalEmpty { uint8_t tag; Empty payload; } OptionalEmpty;
static const XrtValuePlan *get(const XrLirValueLayouts *set, XrLirType type) {
    const XrtValuePlan *plan = NULL;
    LAYOUT(xr_lir_value_layouts_get(set, (XrLirValueLayoutKey){type, 0,0}, &plan));
    return plan;
}
static XrtValuePlanSpec view(const XrtValuePlan *plan) {
    XrtValuePlanSpec spec;
    MANAGED(xrt_value_plan_view(plan, &spec));
    return spec;
}
static void natural_layouts(void) {
    Types t = types_new(); Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayoutKey roots[] = {{t.optional_outer, 0,0}, {t.optional_string, 0,0}, {t.nested_string, 0,0},
        {t.optional_fixed, 0,0}, {t.optional_tuple, 0,0}, {t.optional_i64, 0,0}, {t.optional_unit, 0,0}, {t.optional_pod, 0,0}, {t.optional_empty, 0,0},
        {XR_LIR_ARRAY, XR_LIR_I64,0}, {XR_LIR_ARRAY, XR_LIR_STRING,0}, {XR_LIR_ARRAY, XR_LIR_U8,0}, {XR_LIR_ARRAY, XR_LIR_U64,0},
        {XR_LIR_MAP_STRING_I64, 0,0}, {XR_LIR_I8, 0,0}, {XR_LIR_I16, 0,0}, {XR_LIR_I32, 0,0},
        {XR_LIR_U8, 0,0}, {XR_LIR_U16, 0,0}, {XR_LIR_U32, 0,0}, {XR_LIR_U64, 0,0}, {XR_LIR_F32, 0,0}, {XR_LIR_F64, 0,0}};
    XrLirValueLayouts *set = NULL;
    LAYOUT(xr_lir_value_layouts_create(t.module, roots, sizeof(roots) / sizeof(*roots), owner.billing, &set));
    XrtValuePlanSpec inner = view(get(set, t.inner)), outer = view(get(set, t.outer));
    CHECK(inner.kind == XRT_VALUE_RECORD && inner.size == sizeof(Inner) && inner.alignment == alignof(Inner));
    CHECK(inner.fields[0].offset == offsetof(Inner, a) && inner.fields[1].offset == offsetof(Inner, b));
    CHECK(inner.fields[0].name_length == 1 && inner.fields[0].name[0] == 'a' && inner.fields[1].name[0] == 'b');
    CHECK(inner.owned_count == 1 && inner.owned_offsets[0] == offsetof(Inner, b));
    CHECK(outer.size == sizeof(Outer) && outer.alignment == alignof(Outer) && outer.field_count == 3);
    CHECK(outer.fields[1].offset == offsetof(Outer, maybe) && outer.fields[2].offset == offsetof(Outer, tail));
    CHECK(outer.owned_count == 2 && outer.owned_offsets[0] == offsetof(Outer, first) + offsetof(Inner, b));
    CHECK(outer.owned_offsets[1] == offsetof(Outer, maybe) + offsetof(OptionalInner, payload) + offsetof(Inner, b));
    XrtValuePlanSpec optional = view(get(set, t.optional_outer));
    CHECK(optional.size == sizeof(OptionalOuter) && optional.nullable.payload_offset == offsetof(OptionalOuter, payload));
    CHECK(optional.owned_offsets[1] == offsetof(OptionalOuter, payload) + outer.owned_offsets[1]);
    optional = view(get(set, t.optional_string));
    CHECK(optional.size == sizeof(OptionalString) && optional.nullable.payload_offset == offsetof(OptionalString, payload));
    CHECK(optional.owned_offsets[0] == offsetof(OptionalString, payload));
    optional = view(get(set, t.optional_fixed)); CHECK(optional.size == sizeof(OptionalFixed) && optional.nullable.payload_offset == 1);
    optional = view(get(set, t.optional_tuple)); CHECK(optional.size == sizeof(OptionalTuple) && optional.nullable.payload_offset == 8);
    optional = view(get(set, t.optional_unit)); CHECK(optional.size == 1 && optional.alignment == 1 && !optional.owned_count);
    XrtValuePlanSpec pod = view(get(set, t.pod));
    CHECK(pod.size == sizeof(Pod) && pod.alignment == alignof(Pod) && !pod.owned_count && pod.record_scalar_optionals);
    CHECK(pod.fields[1].offset == offsetof(Pod, b) && pod.fields[2].offset == offsetof(Pod, c));
    CHECK(pod.fields[3].offset == offsetof(Pod, d) && pod.fields[4].offset == offsetof(Pod, e));
    CHECK(pod.fields[5].offset == offsetof(Pod, f) && pod.fields[6].offset == offsetof(Pod, g));
    optional = view(get(set, t.optional_pod));
    CHECK(optional.size == sizeof(OptionalPod) && optional.nullable.payload_offset == offsetof(OptionalPod, payload) && !optional.owned_count);
    CHECK(view(get(set, t.fixed)).count == 17);
    XrtValuePlanSpec tuple = view(get(set, t.tuple));
    CHECK(tuple.kind == XRT_VALUE_TUPLE && tuple.field_count == 3 && !tuple.owned_count);
    for (size_t i = 0; i < tuple.field_count; ++i)
        CHECK(!tuple.fields[i].name && !tuple.fields[i].name_length && tuple.fields[i].offset == i * sizeof(int64_t));
    XrtValuePlanSpec empty = view(get(set, t.empty));
    CHECK(empty.size == sizeof(Empty) && empty.alignment == alignof(Empty) && !empty.field_count && !empty.owned_count);
    optional = view(get(set, t.optional_empty));
    CHECK(optional.size == sizeof(OptionalEmpty) && optional.nullable.payload_offset == offsetof(OptionalEmpty, payload) && !optional.owned_count);
    const XrtValuePlan *seen[128]; size_t count = xr_lir_value_layouts_count(set);
    CHECK(count > 20 && count < 128);
    for (size_t i = 0; i < count; ++i) {
        XrLirValueLayoutKey key; const XrtValuePlan *plan;
        LAYOUT(xr_lir_value_layouts_at(set, i, &key, &plan)); seen[i] = plan;
        XrtValuePlanSpec spec = view(plan);
        for (size_t f = 0; f < spec.field_count + (spec.nullable.element != NULL); ++f) {
            const XrtValuePlan *child = f < spec.field_count ? spec.fields[f].type : spec.nullable.element;
            size_t before = 0; while (before < i && seen[before] != child) ++before;
            CHECK(before < i);
        }
        if (key.type == XR_LIR_ARRAY) {
            XrtValueKind expected = key.array_element == XR_LIR_I64 ? XRT_VALUE_ARRAY_I64 : key.array_element == XR_LIR_STRING ?
                XRT_VALUE_ARRAY_STRING : key.array_element == XR_LIR_U8 ? XRT_VALUE_ARRAY_U8 : XRT_VALUE_ARRAY_U64;
            CHECK(spec.size == sizeof(XrtManagedHeader *) && spec.owned_count == 1 && spec.kind == expected);
        }
    }
    const XrLirOwnershipTypeFact *facts = NULL; uint32_t fact_count = 0;
    LAYOUT(xr_lir_value_layouts_ownership(set, &facts, &fact_count)); CHECK(facts && fact_count > 6);
    bool pod_fact = false, record_fact = false, tuple_fact = false;
    for (uint32_t i = 0; i < fact_count; ++i) {
        XrtValuePlanSpec spec = view(get(set, facts[i].type));
        CHECK((!i || facts[i - 1].type < facts[i].type) &&
            (xrt_value_kind_has_fields(spec.kind) || spec.kind == XRT_VALUE_NULLABLE) &&
            facts[i].has_owned == (spec.owned_count != 0));
        if (facts[i].type == t.optional_pod) pod_fact = !facts[i].has_owned;
        if (facts[i].type == t.optional_outer) record_fact = facts[i].has_owned;
        if (facts[i].type == t.tuple) tuple_fact = !facts[i].has_owned;
    }
    CHECK(pod_fact && record_fact && tuple_fact);
    XrLirTypeLayout old;
    LIR(xr_lir_type_layout(t.module, t.outer, &old)); CHECK(old.size == 8 && outer.size != old.size);
    xr_lir_module_destroy(t.module); xr_lir_value_layouts_destroy(set); owner_drop(&owner);
    CHECK(atomic_load(&owner.audit.final) == 1);
}
typedef struct FixedRow { int64_t id; XrtManagedHeader *title; int64_t views; } FixedRow;
static void fixed_row_owners(Owner *owner, const XrtValuePlan *plan) {
    XrtBackingTypes types = {0}; XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(owner->billing, &types));
    MANAGED(xrt_managed_root_new(owner->billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 1, &frame));
    MANAGED(SLOT_INTO(frame, 0, xrt_string_backing_create(&types, "held", 4, 0, &slot_out)));
    XrtManagedHeader *title = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &title));
    const FixedRow borrowed[2] = {{1, title, 7}, {2, title, 13}};
    FixedRow copy[2] = {0}, moved[2] = {0};
    MANAGED(xrt_value_copy_empty(plan, borrowed, copy));
    CHECK(xr_signed_rc_read(&title->references) == 3);
    MANAGED(xrt_value_move_empty(plan, copy, moved));
    CHECK(!copy[0].title && !copy[1].title && xr_signed_rc_read(&title->references) == 3);
    MANAGED(xrt_managed_root_destroy(&root));
    CHECK(xr_signed_rc_read(&title->references) == 2 && moved[0].title == title && moved[1].title == title);
    CHECK(moved[0].views == 7 && moved[1].id == 2 && !memcmp(((const XrtStringBacking *)title)->bytes, "held", 4));
    xrt_value_drop(plan, moved);
    CHECK(!moved[0].title && !moved[1].title);
    xrt_backing_types_drop(&types);
}
static void fixed_record_layouts(void) {
    XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    XrLirType row = 0, fixed = 0, again = 0, longer = 0, integers = 0;
    const XrLirRecordField fields[] = {{"id", 2, XR_LIR_I64, 0, 0}, {"title", 5, XR_LIR_STRING, 0, 0},
        {"views", 5, XR_LIR_I64, 0, 0}};
    LIR(xr_lir_record_type(module, &(XrLirRecordIdentity){.module="rows", .module_length=4,
        .name="Row", .name_length=3}, fields, 3, &row));
    LIR(xr_lir_fixed_array_type(module, row, 2, &fixed));
    LIR(xr_lir_fixed_array_type(module, row, 2, &again));
    LIR(xr_lir_fixed_array_type(module, row, 3, &longer));
    LIR(xr_lir_fixed_array_type(module, XR_LIR_I64, 2, &integers));
    XrLirType slice = 0;
    LIR(xr_lir_slice_type(module, row, &slice));
    LIR(xr_lir_module_finish(module, NULL));
    XrLirTypeView shape;
    LIR(xr_lir_type_view(module, fixed, &shape));
    CHECK(shape.kind == XR_LIR_TYPE_FIXED_ARRAY && shape.count == 2 && shape.element == row);
    CHECK(again == fixed && longer != fixed && xr_lir_inline_aggregate_type(module, fixed));
    CHECK(xr_lir_block_owner_type(module, fixed) && !xr_lir_block_owner_type(module, integers));
    CHECK(!xr_lir_inline_aggregate_type(module, integers));
    XrLirScalarPart part;
    CHECK(xr_lir_type_scalar(module, fixed, 0, &part) == XR_LIR_INVALID_ARGUMENT);
    LIR(xr_lir_type_scalar(module, integers, 1, &part));
    CHECK(part.type == XR_LIR_I64 && part.offset == sizeof(int64_t));
    Owner owner; owner_new(&owner, SIZE_MAX);
    const XrLirValueLayoutKey roots[] = {{fixed,0,0}, {integers,0,0}, {longer,0,0}, {slice,0,0}};
    XrLirValueLayouts *set = NULL;
    LAYOUT(xr_lir_value_layouts_create(module, roots, 4, owner.billing, &set));
    const XrtValuePlanSpec window = view(get(set, slice));
    CHECK(window.kind == XRT_VALUE_SLICE_RECORD && window.element == get(set, row));
    CHECK(!window.dynamic_owners && !window.owned_count);
    const XrtValuePlan *plan = NULL;
    uint32_t id = 0;
    LAYOUT(xr_lir_value_layouts_lookup(set, roots[0], &plan, &id));
    const XrtValuePlanSpec value = view(plan), lanes = view(get(set, integers));
    CHECK(lanes.kind == XRT_VALUE_FIXED_INT && lanes.count == 2 && lanes.element == get(set, XR_LIR_I64));
    CHECK(value.kind == XRT_VALUE_TUPLE && !value.count && !value.element && value.field_count == 2);
    CHECK(value.size == sizeof(FixedRow[2]) && value.alignment == alignof(FixedRow));
    CHECK(!value.dynamic_owners && value.owned_count == 2 && view(get(set, longer)).owned_count == 3);
    for (size_t i = 0; i < 2; ++i) {
        CHECK(value.fields[i].type == get(set, row) && value.fields[i].offset == i * sizeof(FixedRow));
        CHECK(!value.fields[i].name_length && value.owned_offsets[i] == i * sizeof(FixedRow) + offsetof(FixedRow, title));
    }
    const XrLirOwnershipTypeFact *facts = NULL; uint32_t count = 0;
    LAYOUT(xr_lir_value_layouts_ownership(set, &facts, &count));
    bool owned = false;
    for (uint32_t i = 0; i < count; ++i) if (facts[i].type == fixed) owned = facts[i].has_owned;
    CHECK(owned);
    XrLirOwnershipPlan *ownership = NULL;
    const XrLirOwnershipTypeFact invalid = {.type=integers, .has_owned=true};
    CHECK(xr_lir_ownership_plan_create(&(XrLirOwnershipRequest){module, &invalid, 1}, &ownership, NULL) ==
        XR_LIR_INVALID_ARGUMENT && !ownership);
    LIR(xr_lir_ownership_plan_create(&(XrLirOwnershipRequest){module, facts, count}, &ownership, NULL));
    xr_lir_ownership_plan_destroy(ownership);
    XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_image_create(set, owner.billing, &image));
    xr_lir_value_layouts_destroy(set);
    xr_lir_module_destroy(module);
    XrtValueImagePlans *bound = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, xr_lir_value_image_view(image), (XrtManagedLease){0}, &bound));
    xr_lir_value_image_destroy(image);
    plan = NULL;
    MANAGED(xrt_value_image_get(bound, id, &plan));
    fixed_row_owners(&owner, plan);
    xrt_value_image_drop(&bound);
    owner_drop(&owner);
    CHECK(atomic_load(&owner.audit.final) == 1);
}
static void fixed_record_boundaries(void) {
    const XrLirRecordField field = {"n", 1, XR_LIR_I64, 0, 0};
    const XrLirRecordArgument argument = {.type=XR_LIR_I64};
    const XrLirRecordIdentity plain = {.module="rows", .module_length=4, .name="Plain", .name_length=5};
    const XrLirRecordIdentity generic = {.module="rows", .module_length=4, .name="Generic", .name_length=7,
        .arguments=&argument, .argument_count=1};
    for (unsigned i = 0; i < 5; ++i) {
        XrLirModule *module = NULL;
        LIR(xr_lir_module_create(NULL, &module));
        XrLirType element = 0, result = XR_LIR_UNIT;
        if (i == 0) LIR(xr_lir_record_type(module, &generic, &field, 1, &element));
        else if (i == 1) LIR(xr_lir_tuple_i64_type(module, 2, &element));
        else if (i == 2) {
            XrLirType object = 0;
            LIR(xr_lir_internal_named_class_type(module, &plain, &field, 1, 0, &object));
            CHECK(xr_lir_class_payload(module, object, &element));
        } else LIR(xr_lir_record_type(module, &plain, &field, 1, &element));
        uint32_t length = i == 3 ? 0 : i == 4 ? 65536 : 2;
        CHECK(xr_lir_fixed_array_type(module, element, length, &result) == XR_LIR_INVALID_ARGUMENT);
        CHECK(result == XR_LIR_UNIT);
        xr_lir_module_destroy(module);
    }
    XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    XrLirType element = 0, fixed = 0;
    LIR(xr_lir_record_type(module, &plain, &field, 1, &element));
    LIR(xr_lir_fixed_array_type(module, element, 65535, &fixed));
    LIR(xr_lir_module_finish(module, NULL));
    CHECK(xr_lir_inline_aggregate_type(module, fixed) && !xr_lir_block_owner_type(module, fixed));
    xr_lir_module_destroy(module);
}
static void creator_retirement(void) {
    Types t = types_new(); Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayoutKey key = {t.outer, 0,0}; XrLirValueLayouts *set = NULL;
    LAYOUT(xr_lir_value_layouts_create(t.module, &key, 1, owner.billing, &set));
    XrtValuePlan *plan = (XrtValuePlan *)get(set, t.outer); CHECK(xrt_value_plan_retain(plan));
    XrtBackingTypes types = {0}; XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(owner.billing, &types)); MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 1, &frame));
    MANAGED(SLOT_INTO(frame, 0, xrt_string_backing_create(&types, "live", 4, 0, &slot_out)));
    XrtManagedHeader *header = NULL; MANAGED(xrt_managed_slot_borrow(frame, 0, &header));
    CHECK(xrt_managed_retain(header) && xrt_managed_retain(header));
    Outer source = {.first={true, header}, .maybe={1, {false, header}}, .tail=42};
    xr_lir_module_destroy(t.module); xr_lir_value_layouts_destroy(set);
    MANAGED(xrt_managed_root_destroy(&root)); xrt_backing_types_drop(&types); owner_drop(&owner);
    CHECK(!atomic_load(&owner.audit.final) && xr_signed_rc_read(&header->references) == 2);
    XrtValuePlanSpec spec = view(plan); CHECK(spec.fields[0].name_length == 5 && !memcmp(spec.fields[0].name, "first", 5));
    Outer destination;
    MANAGED(xrt_value_zero(plan, &destination));
    MANAGED(xrt_value_copy_empty(plan, &source, &destination)); CHECK(xr_signed_rc_read(&header->references) == 4);
    xrt_value_drop(plan, &source); CHECK(xr_signed_rc_read(&header->references) == 2);
    CHECK(destination.tail == 42 && ((const XrtStringBacking *)destination.maybe.payload.b)->length == 4 &&
        !memcmp(((const XrtStringBacking *)destination.first.b)->bytes, "live", 4));
    xrt_value_drop(plan, &destination); xrt_value_plan_drop(plan);
    CHECK(atomic_load(&owner.audit.final) == 1);
}
static void failures_and_boundaries(void) {
    Types t = types_new(); Owner owner; owner_new(&owner, SIZE_MAX);
    XrtBillingStats baseline = xrt_billing_owner_stats(owner.billing);
    XrLirValueLayoutKey key = {t.optional_outer, 0,0}; XrLirValueLayouts *set = NULL;
    LAYOUT(xr_lir_value_layouts_create(t.module, &key, 1, owner.billing, &set));
    size_t allocations = xrt_billing_owner_stats(owner.billing).allocations - baseline.allocations;
    xr_lir_value_layouts_destroy(set); set = NULL;
    for (size_t allowed = 0; allowed < allocations; ++allowed) {
        xrt_billing_owner_fail_after(owner.billing, allowed);
        CHECK(xr_lir_value_layouts_create(t.module, &key, 1, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_OOM && !set);
        XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
        CHECK(after.bytes == baseline.bytes && after.blocks == baseline.blocks);
    }
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    const XrLirType unsupported[] = {XR_LIR_STATE, XR_LIR_STATE_REF, XR_LIR_PTR};
    for (size_t i = 0; i < sizeof(unsupported) / sizeof(*unsupported); ++i) {
        key.type = unsupported[i];
        CHECK(xr_lir_value_layouts_create(t.module, &key, 1, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_UNSUPPORTED && !set);
    }
    key = (XrLirValueLayoutKey){XR_LIR_ARRAY, XR_LIR_PTR,0};
    CHECK(xr_lir_value_layouts_create(t.module, &key, 1, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_UNSUPPORTED && !set);
    key = (XrLirValueLayoutKey){XR_LIR_I64, XR_LIR_I64,0};
    CHECK(xr_lir_value_layouts_create(t.module, &key, 1, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_ARGUMENT && !set);
    key = (XrLirValueLayoutKey){t.optional_inner, 0,0};
    XrLirTypeData *row = &t.module->types[t.optional_inner - XR_LIR_TYPE_COUNT];
    XrLirType saved = row->shape.element; row->shape.element = t.optional_inner;
    CHECK(xr_lir_value_layouts_create(t.module, &key, 1, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_ARGUMENT && !set);
    row->shape.element = saved;
    key = (XrLirValueLayoutKey){XR_LIR_I64, 0,0};
    LAYOUT(xr_lir_value_layouts_create(t.module, &key, 1, owner.billing, &set));
    const XrtValuePlan *unchanged = get(set, XR_LIR_I64); XrLirValueLayoutKey unchanged_key = key;
    const XrLirOwnershipTypeFact *facts = NULL; uint32_t fact_count = UINT32_MAX;
    LAYOUT(xr_lir_value_layouts_ownership(set, &facts, &fact_count)); CHECK(!facts && !fact_count);
    CHECK(xr_lir_value_layouts_at(set, SIZE_MAX, &key, &unchanged) == XR_LIR_VALUE_LAYOUT_ARGUMENT);
    CHECK(key.type == unchanged_key.type && unchanged == get(set, XR_LIR_I64));
    xr_lir_value_layouts_destroy(set); set = NULL;
    xrt_billing_owner_close(owner.billing);
    CHECK(xr_lir_value_layouts_create(t.module, &key, 1, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_CLOSED && !set);
    owner_drop(&owner); CHECK(atomic_load(&owner.audit.final) == 1);
    owner_new(&owner, 1024);
    CHECK(xr_lir_value_layouts_create(t.module, &key, 1, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_LIMIT && !set);
    owner_drop(&owner); CHECK(atomic_load(&owner.audit.final) == 1);
    xr_lir_module_destroy(t.module);
    printf("Value layout allocation rollback sites: %zu\n", allocations);
}
static void inline_overflow(void) {
    XrLirModule *module = NULL; LIR(xr_lir_module_create(NULL, &module));
    XrLirType type = XR_LIR_I64;
    for (unsigned i = 0; i < 64; ++i) {
        char name[32];
        int length = snprintf(name, sizeof(name), "OverflowLevel%u", i);
        CHECK(length > 0 && (size_t)length < sizeof(name));
        XrLirRecordField fields[] = {{"a", 1, type, 0, 0}, {"b", 1, type, 0, 0}};
        LIR(xr_lir_record_type(module,
            &(XrLirRecordIdentity){.module="tests.lir.value_layout",
                .module_length=sizeof("tests.lir.value_layout")-1, .name=name, .name_length=(uint32_t)length},
            fields, 2, &type));
    }
    LIR(xr_lir_module_finish(module, NULL));
    Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayoutKey key = {type, 0,0}; XrLirValueLayouts *set = NULL;
    CHECK(xr_lir_value_layouts_create(module, &key, 1, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_OVERFLOW && !set);
    owner_drop(&owner); CHECK(atomic_load(&owner.audit.final) == 1); xr_lir_module_destroy(module);
}
static void reject_layout(Owner *owner, const XrtValuePlanSpec *spec) {
    CHECK(!xrt_value_plan_admits(spec));
    XrtValuePlan *empty = NULL;
    REJECT_PROVEN("a value plan spec describes one valid layout",
        xrt_value_plan_new(owner->billing, spec, &empty));
}

static void callable_layouts(void) {
    XrLirModule *module = NULL; LIR(xr_lir_module_create(NULL, &module));
    XrLirType callback = 0, c_callback = 0, record = 0, optional = 0, outer = 0, array_result = 0, unit = 0, cell_ref = 0;
    XrLirCallableParameter input = {.type=XR_LIR_I64, .mode=XR_PARAM_READ};
    XrLirCallableType signature = {.parameters=&input, .parameter_count=1, .result=XR_LIR_I64,
        .flags=XR_LIR_CALLABLE_NO_SUSPEND};
    LIR(xr_lir_callable_type(module, &signature, &callback));
    signature.flags |= XR_LIR_CALLABLE_C_ABI;
    LIR(xr_lir_callable_type(module, &signature, &c_callback));
    XrLirRecordField fields[] = {{"name",4,XR_LIR_STRING, 0, 0}, {"score",5,XR_LIR_I64, 0, 0}};
    LIR(xr_lir_record_type(module,
        &(XrLirRecordIdentity){.module="tests.lir.value_layout", .module_length=sizeof("tests.lir.value_layout")-1,
            .name="CallableRecord", .name_length=sizeof("CallableRecord")-1},
        fields, 2, &record));
    LIR(xr_lir_nullable_type(module, record, &optional));
    XrLirCallableParameter parameters[] = {
        {callback,0,XR_PARAM_READ,true}, {c_callback,0,XR_PARAM_READ,false},
        {XR_LIR_ARRAY,XR_LIR_STRING,XR_PARAM_MOVE,false}, {XR_LIR_ARRAY,XR_LIR_I64,XR_PARAM_READ,false},
        {XR_LIR_ARRAY,XR_LIR_U8,XR_PARAM_READ,false}, {XR_LIR_ARRAY,XR_LIR_U64,XR_PARAM_READ,false},
        {record,0,XR_PARAM_READ,false}, {optional,0,XR_PARAM_READ,false}};
    signature = (XrLirCallableType){.parameters=parameters, .parameter_count=8, .result=callback};
    LIR(xr_lir_callable_type(module, &signature, &outer));
    signature = (XrLirCallableType){.result=XR_LIR_ARRAY,.result_element=XR_LIR_STRING};
    LIR(xr_lir_callable_type(module, &signature, &array_result));
    signature = (XrLirCallableType){.result=XR_LIR_UNIT};
    LIR(xr_lir_callable_type(module, &signature, &unit));
    input = (XrLirCallableParameter){.type=XR_LIR_I64_CELL,.mode=XR_PARAM_REF};
    signature = (XrLirCallableType){.parameters=&input,.parameter_count=1,.result=XR_LIR_UNIT};
    LIR(xr_lir_callable_type(module, &signature, &cell_ref));
    XrLirType integer_ref = 0;
    input.type = XR_LIR_I64_REF;
    signature.result = XR_LIR_I64;
    LIR(xr_lir_callable_type(module, &signature, &integer_ref));
    XrLirType boolean_ref = 0;
    signature.result = XR_LIR_I1;
    LIR(xr_lir_callable_type(module, &signature, &boolean_ref));
    CHECK(integer_ref != boolean_ref);
    memset(parameters, 0xa5, sizeof(parameters)); memset(&input, 0xa5, sizeof(input));
    LIR(xr_lir_module_finish(module, NULL));
    Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayoutKey roots[] = {{outer,0,0},{array_result,0,0},{unit,0,0},{integer_ref,0,0},{boolean_ref,0,0}};
    const size_t root_count = sizeof(roots) / sizeof(roots[0]);
    XrLirValueLayouts *set = NULL;
    XrtBillingStats baseline = xrt_billing_owner_stats(owner.billing);
    LAYOUT(xr_lir_value_layouts_create(module, roots, root_count, owner.billing, &set));
    size_t allocations = xrt_billing_owner_stats(owner.billing).allocations - baseline.allocations;
    const XrtValuePlan *plan = get(set, outer); XrtValuePlanSpec spec = view(plan);
    CHECK(spec.kind == XRT_VALUE_FUNCTION && spec.size == sizeof(XrtFunction) && spec.alignment == alignof(XrtFunction));
    CHECK(spec.owned_count == 1 && spec.owned_offsets[0] == offsetof(XrtFunction, owner));
    CHECK(spec.signature.parameter_count == 8 && !spec.signature.flags && !spec.signature.throws);
    CHECK(spec.signature.result == get(set, callback));
    CHECK(spec.signature.parameters[0].type == get(set, callback) && spec.signature.parameters[0].escaping);
    CHECK(spec.signature.parameters[1].type == get(set, c_callback) && !spec.signature.parameters[1].escaping);
    CHECK(spec.signature.parameters[2].mode == XR_PARAM_MOVE && spec.signature.parameters[3].mode == XR_PARAM_READ);
    for (size_t i = 0; i < spec.signature.parameter_count; ++i)
        CHECK(!spec.signature.parameters[i].name && !spec.signature.parameters[i].name_length);
    const XrtValueKind arrays[] = {XRT_VALUE_ARRAY_STRING,XRT_VALUE_ARRAY_I64,XRT_VALUE_ARRAY_U8,XRT_VALUE_ARRAY_U64};
    for (size_t i = 0; i < 4; ++i) CHECK(view(spec.signature.parameters[i + 2].type).kind == arrays[i]);
    CHECK(view(spec.signature.parameters[6].type).kind == XRT_VALUE_RECORD &&
        view(spec.signature.parameters[7].type).kind == XRT_VALUE_NULLABLE);
    CHECK(view(get(set, callback)).signature.flags == XRT_VALUE_NO_SUSPEND);
    CHECK(view(get(set, c_callback)).signature.flags == (XRT_VALUE_NO_SUSPEND | XRT_VALUE_C_ABI));
    CHECK(view(view(get(set, array_result)).signature.result).kind == XRT_VALUE_ARRAY_STRING);
    XrtValuePlanSpec reference = view(get(set, integer_ref));
    CHECK(reference.signature.parameter_count == 1 && reference.signature.parameters[0].mode == XR_PARAM_REF &&
        !reference.signature.parameters[0].escaping && reference.signature.parameters[0].type == get(set, XR_LIR_I64) &&
        reference.signature.result == get(set, XR_LIR_I64));
    reference = view(get(set, boolean_ref));
    CHECK(reference.signature.parameter_count == 1 && reference.signature.parameters[0].mode == XR_PARAM_REF &&
        !reference.signature.parameters[0].escaping && reference.signature.parameters[0].type == get(set, XR_LIR_I64) &&
        reference.signature.result == get(set, XR_LIR_I1));
    CHECK(xrt_value_plan_admits(&reference));
    reference.signature.flags |= XRT_VALUE_C_ABI;
    reject_layout(&owner, &reference);
    reference.signature.flags = 0;
    reference.signature.result = view(get(set, unit)).signature.result;
    reject_layout(&owner, &reference);
    XrtValuePlanSpec empty = view(get(set, unit));
    CHECK(!empty.signature.parameter_count && !empty.signature.parameters && view(empty.signature.result).kind == XRT_VALUE_UNIT);
    const XrtValuePlan *seen[32]; size_t count = xr_lir_value_layouts_count(set); CHECK(count <= 32);
    for (size_t i = 0; i < count; ++i) {
        XrLirValueLayoutKey key; const XrtValuePlan *current;
        LAYOUT(xr_lir_value_layouts_at(set, i, &key, &current)); seen[i] = current;
        XrtValuePlanSpec row = view(current);
        if (row.kind != XRT_VALUE_FUNCTION) continue;
        for (size_t p = 0; p <= row.signature.parameter_count; ++p) {
            const XrtValuePlan *child = p == row.signature.parameter_count ? row.signature.result : row.signature.parameters[p].type;
            size_t before = 0; while (before < i && seen[before] != child) ++before;
            CHECK(before < i);
        }
    }
    CHECK(xrt_value_plan_retain((XrtValuePlan *)plan));
    xr_lir_value_layouts_destroy(set); set = NULL;
    XrtBillingStats held = xrt_billing_owner_stats(owner.billing);
    for (size_t allowed = 0; allowed < allocations; ++allowed) {
        xrt_billing_owner_fail_after(owner.billing, allowed);
        CHECK(xr_lir_value_layouts_create(module, roots, root_count, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_OOM && !set);
        XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
        CHECK(after.bytes == held.bytes && after.blocks == held.blocks);
    }
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    XrLirValueLayoutKey rejected = {cell_ref,0,0};
    CHECK(xr_lir_value_layouts_create(module, &rejected, 1, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_UNSUPPORTED && !set);
    xr_lir_module_destroy(module);
    spec = view(plan);
    CHECK(spec.signature.parameter_count == 8 && view(spec.signature.result).signature.flags == XRT_VALUE_NO_SUSPEND);
    static const unsigned char entry = 0;
    int64_t environment = 42;
    XrtFunction borrowed = {&entry,(uintptr_t)&environment,NULL}, copied = {0};
    size_t calls = xrt_billing_owner_stats(owner.billing).allocations;
    MANAGED(xrt_value_copy_empty(plan, &borrowed, &copied));
    CHECK(copied.entry == &entry && copied.environment == (uintptr_t)&environment && !copied.owner);
    xrt_value_drop(plan, &copied);
    CHECK(!copied.entry && !copied.environment && !copied.owner && environment == 42);
    CHECK(xrt_billing_owner_stats(owner.billing).allocations == calls);
    owner_drop(&owner); CHECK(!atomic_load(&owner.audit.final));
    xrt_value_plan_drop((XrtValuePlan *)plan); CHECK(atomic_load(&owner.audit.final) == 1);
    printf("callable signatures: exact contracts, independent dependencies and %zu allocation rollback sites passed\n", allocations);
}
static void slice_builtin_admission(XrLirModule *module) {
    CHECK(lir_module_has_builtin_abi(module)); bool checked = false;
    for (uint32_t n = 0; n < module->intrinsic_count; ++n) {
        XrLirSliceIntrinsic slice;
        if (xr_lir_slice_intrinsic_view(module, module->intrinsics[n].id, &slice) != XR_LIR_OK) continue;
        uint32_t operation = module->intrinsics[n].operation; module->intrinsics[n].operation = 0;
        CHECK(!lir_module_has_builtin_abi(module)); module->intrinsics[n].operation = operation;
        checked = true; break;
    }
    CHECK(checked && lir_module_has_builtin_abi(module));
    XrLirModule *generic = NULL; LIR(xr_lir_module_create(NULL, &generic)); XrLirType fixed = 0;
    LIR(xr_lir_fixed_array_type(generic, XR_LIR_U8, 4, &fixed));
    XrLirIntrinsic entry = {.id=777,.parameters=&fixed,.parameter_count=1,.result=XR_LIR_I64,.scalar_sync=true};
    XrLirRegistry registry = {&entry,1}; LIR(xr_lir_set_registry(generic, &registry));
    LIR(xr_lir_module_finish(generic, NULL)); CHECK(!lir_module_has_builtin_abi(generic));
    xr_lir_module_destroy(generic);
}
static void cell_layouts(void) {
    XrLirModule *module = NULL; LIR(xr_lir_module_create(NULL,&module));
    XrLirType cells[3] = {0}, callable = 0;
    const XrLirType payloads[] = {XR_LIR_I64,XR_LIR_MAP_STRING_I64,XR_LIR_STRING};
    for (size_t n = 0; n < 3; ++n) LIR(xr_lir_cell_type(module,(XrLirCellType){payloads[n],0},&cells[n]));
    LIR(xr_lir_callable_type(module,&(XrLirCallableType){.result=XR_LIR_I64},&callable));
    XrLirFunction target = {0};
    LIR(xr_lir_declare_function(module,&(XrLirFunctionSpec){.name="cells",.name_length=5,
        .parameters=cells,.parameter_count=2,.result=XR_LIR_I64},&target));
    LIR(xr_lir_set_closure_target(module,target,(XrLirClosureTarget){.callable=callable, .capture_count=2}));
    LIR(xr_lir_define_function(module,target));
    XrLirBlock entry = {0}; XrLirValue input = {0}, result = {0};
    LIR(xr_lir_add_block(module,target,NULL,0,&entry)); LIR(xr_lir_set_entry(module,target,entry));
    LIR(xr_lir_function_parameter(module,target,0,&input));
    LIR(xr_lir_emit_value(module,entry,&(XrLirInstruction){.op=XR_LIR_CELL_READ,.type=XR_LIR_I64,
        .operands=&input,.operand_count=1},&result));
    LIR(xr_lir_set_terminator(module,entry,&(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,
        .operands=&result,.operand_count=1}));
    LIR(xr_lir_module_finish(module,NULL));
    Owner owner; owner_new(&owner,SIZE_MAX);
    XrLirValueLayoutKey roots[] = {{cells[0],0,0},{cells[1],0,0},{callable,0,target.id}};
    XrLirValueLayouts *set = NULL;
    XrtBillingStats baseline = xrt_billing_owner_stats(owner.billing);
    LAYOUT(xr_lir_value_layouts_create(module,roots,3,owner.billing,&set));
    size_t allocations = xrt_billing_owner_stats(owner.billing).allocations - baseline.allocations;
    for (size_t n = 0; n < 2; ++n) {
        XrtValuePlanSpec spec = view(get(set,cells[n]));
        CHECK(spec.kind == XRT_VALUE_CELL && spec.size == sizeof(void *) && spec.alignment == alignof(void *));
        CHECK(spec.owned_count == 1 && !spec.owned_offsets[0] && spec.element == get(set,payloads[n]));
    }
    const XrLirOwnershipTypeFact *facts = NULL; uint32_t count = 0;
    LAYOUT(xr_lir_value_layouts_ownership(set,&facts,&count));
    CHECK(count == 2 && facts[0].type == cells[0] && facts[1].type == cells[1] && facts[0].has_owned && facts[1].has_owned);
    const XrtValuePlan *environment = NULL;
    LAYOUT(xr_lir_value_layouts_get(set,roots[2],&environment));
    XrtValuePlanSpec env = view(environment);
    CHECK(env.kind == XRT_VALUE_ENVIRONMENT && env.capture_count == 2 && env.owned_count == 2 &&
        env.captures[0].type == get(set,cells[0]) && env.captures[1].type == get(set,cells[1]) &&
        env.captures[0].offset == 0 && env.captures[1].offset == sizeof(void *) &&
        env.owned_offsets[0] == 0 && env.owned_offsets[1] == sizeof(void *));
    CHECK(xrt_value_plan_retain((XrtValuePlan *)environment));
    xr_lir_value_layouts_destroy(set); set = NULL;
    baseline = xrt_billing_owner_stats(owner.billing);
    for (size_t point = 0; point < allocations; ++point) {
        xrt_billing_owner_fail_after(owner.billing,point);
        CHECK(xr_lir_value_layouts_create(module,roots,3,owner.billing,&set) == XR_LIR_VALUE_LAYOUT_OOM && !set);
        XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
        CHECK(after.bytes == baseline.bytes && after.blocks == baseline.blocks);
    }
    xrt_billing_owner_fail_after(owner.billing,SIZE_MAX);
    XrLirValueLayoutKey rejected = {cells[2],0,0};
    CHECK(xr_lir_value_layouts_create(module,&rejected,1,owner.billing,&set) == XR_LIR_VALUE_LAYOUT_UNSUPPORTED && !set);
    xr_lir_module_destroy(module); owner_drop(&owner); CHECK(!atomic_load(&owner.audit.final));
    env = view(environment); CHECK(env.capture_count == 2 && view(env.captures[1].type).kind == XRT_VALUE_CELL &&
        view(view(env.captures[1].type).element).kind == XRT_VALUE_MAP_STRING_I64);
    xrt_value_plan_drop((XrtValuePlan *)environment); CHECK(atomic_load(&owner.audit.final) == 1);
}
static void slice_layouts(void) {
    XrLirModule *module = NULL, *received = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    XrLirType slices[2] = {0}, imported = 0;
    LIR(xr_lir_slice_type(module, XR_LIR_I64, &slices[0]));
    LIR(xr_lir_slice_type(module, XR_LIR_U8, &slices[1]));
    LIR(xr_lir_module_create(NULL, &received));
    LIR(xr_lir_import_type(received, module, slices[1], &imported));
    XrLirTypeView shape; LIR(xr_lir_type_view(received, imported, &shape));
    CHECK(shape.kind == XR_LIR_TYPE_SLICE && shape.element == XR_LIR_U8 && !shape.count);
    XrLirType rejected_optional = 0;
    CHECK(xr_lir_nullable_type(received, imported, &rejected_optional) == XR_LIR_INVALID_ARGUMENT && !rejected_optional);
    LIR(xr_lir_slice_catalog_install(module));
    for (uint32_t family = 0; family < 2; ++family) {
        XrLirType element = family ? XR_LIR_U8 : XR_LIR_I64;
        for (uint32_t role = XR_LIR_SLICE_OP_NEW; role < XR_LIR_SLICE_OP_CLEANUP; ++role) {
            uint32_t id = 0; XrLirSliceIntrinsic projection;
            XrLirType binding = role == XR_LIR_SLICE_OP_NEW ? XR_LIR_ARRAY_CELL : XR_LIR_TYPE_INVALID;
            LIR(xr_lir_slice_operation(module, (XrLirSliceOperation)role, element, binding, &id));
            LIR(xr_lir_slice_intrinsic_view(module, id, &projection));
            CHECK(projection.id == id && projection.operation == (XrLirSliceOperation)role &&
                projection.element == element && projection.binding_type == binding);
            const XrLirIntrinsic *entry = xr_lir_internal_slice_intrinsic(module, id);
            CHECK(entry && entry->parameters[0] == (binding ? binding : slices[family]));
        }
        uint32_t id = 0;
        LIR(xr_lir_slice_operation(module, XR_LIR_SLICE_OP_NEW, element, XR_LIR_ARRAY_REF, &id));
        LIR(xr_lir_slice_operation(module, XR_LIR_SLICE_OP_NEW, element, XR_LIR_STATE_REF, &id));
        XrLirSliceIntrinsic state_read;
        LIR(xr_lir_slice_intrinsic_view(module, id, &state_read));
        CHECK(state_read.operation == XR_LIR_SLICE_OP_NEW && state_read.binding_type == XR_LIR_STATE_REF &&
            state_read.element == element);
    }
    uint32_t unchanged = 99;
    CHECK(xr_lir_slice_operation(module, XR_LIR_SLICE_OP_CLEANUP, XR_LIR_I64, 0, &unchanged) == XR_LIR_UNSUPPORTED && unchanged == 99);
    CHECK(xr_lir_slice_operation(module, XR_LIR_SLICE_OP_GET, XR_LIR_F64, 0, &unchanged) == XR_LIR_UNSUPPORTED && unchanged == 99);
    LIR(xr_lir_module_finish(module, NULL));
    slice_builtin_admission(module);
    Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayoutKey roots[] = {{slices[0],0,0}, {slices[1],0,0}};
    XrLirValueLayouts *set = NULL;
    size_t before = xrt_billing_owner_stats(owner.billing).allocations;
    LAYOUT(xr_lir_value_layouts_create(module, roots, 2, owner.billing, &set));
    size_t allocations = xrt_billing_owner_stats(owner.billing).allocations - before;
    const XrtValuePlan *plan = get(set, slices[0]);
    XrtValuePlanSpec spec = view(plan);
    CHECK(spec.kind == XRT_VALUE_SLICE_I64 && spec.size == sizeof(XrtReadonlyArraySlice) &&
        spec.alignment == alignof(XrtReadonlyArraySlice) && !spec.owned_count && !spec.element);
    CHECK(view(get(set, slices[1])).kind == XRT_VALUE_SLICE_U8);
    CHECK(xrt_value_plan_retain((XrtValuePlan *)plan));
    xr_lir_value_layouts_destroy(set); set = NULL;
    XrtBillingStats baseline = xrt_billing_owner_stats(owner.billing);
    for (size_t allowed = 0; allowed < allocations; ++allowed) {
        xrt_billing_owner_fail_after(owner.billing, allowed);
        CHECK(xr_lir_value_layouts_create(module, roots, 2, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_OOM && !set);
        XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
        CHECK(after.bytes == baseline.bytes && after.blocks == baseline.blocks);
    }
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    xr_lir_module_destroy(module); xr_lir_module_destroy(received);
    owner_drop(&owner); CHECK(!atomic_load(&owner.audit.final));
    CHECK(view(plan).size == sizeof(XrtReadonlyArraySlice) && !view(plan).owned_count);
    xrt_value_plan_drop((XrtValuePlan *)plan); CHECK(atomic_load(&owner.audit.final) == 1);
}
static void error_cell_layout(void) {
    const XrLirRecordArgument argument = {.type=XR_LIR_ERASED_ERROR};
    const XrLirRecordIdentity identity = {.module="closures", .module_length=8, .name="Variable", .name_length=8,
        .arguments=&argument, .argument_count=1};
    const struct { bool object; uint32_t flags; XrLirType element; XrLirStatus expected; } cases[] = {
        {true, 0, 0, XR_LIR_INVALID_ARGUMENT},
        {false, XR_LIR_RECORD_MUTABLE, 0, XR_LIR_INVALID_ARGUMENT},
        {true, XR_LIR_RECORD_MUTABLE, XR_LIR_I64, XR_LIR_INVALID_ARGUMENT},
        {true, XR_LIR_RECORD_MUTABLE, 0, XR_LIR_OK}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrLirModule *module = NULL;
        LIR(xr_lir_module_create(NULL, &module));
        XrLirType type = 0;
        const XrLirRecordField field = {.name="value", .name_length=5, .type=XR_LIR_ERASED_ERROR,
            .flags=cases[i].flags, .array_element=cases[i].element};
        XrLirStatus status = cases[i].object ?
            xr_lir_internal_named_class_type(module, &identity, &field, 1, 0, &type) :
            xr_lir_record_type(module, &identity, &field, 1, &type);
        CHECK(status == cases[i].expected);
        if (status == XR_LIR_OK) {
            LIR(xr_lir_module_finish(module, NULL));
            XrLirType payload = 0;
            CHECK(xr_lir_class_payload(module, type, &payload) && !xr_lir_inline_aggregate_type(module, payload));
        }
        xr_lir_module_destroy(module);
    }
}

static void error_tuple_layout(void) {
    typedef struct Row { XrtManagedHeader *first; int64_t code; XrtManagedHeader *last; } Row;
    XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    const XrLirRecordField fields[] = {
        {.type=XR_LIR_ERASED_ERROR}, {.type=XR_LIR_I64}, {.type=XR_LIR_ERASED_ERROR}
    };
    XrLirType tuple = XR_LIR_TYPE_INVALID;
    const XrLirRecordField malformed = {.type=XR_LIR_ERASED_ERROR, .array_element=XR_LIR_I64};
    CHECK(xr_lir_tuple_type(module, &malformed, 1, &tuple) == XR_LIR_INVALID_ARGUMENT && !tuple);
    xr_lir_module_destroy(module); module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_tuple_type(module, fields, 3, &tuple));
    LIR(xr_lir_module_finish(module, NULL));
    CHECK(xr_lir_boxed_type(module, tuple) && xr_lir_block_owner_type(module, tuple));

    Owner owner; owner_new(&owner, SIZE_MAX);
    const XrLirValueLayoutKey root = {tuple, 0, 0};
    XrLirValueLayouts *set = NULL;
    const size_t before = xrt_billing_owner_stats(owner.billing).allocations;
    LAYOUT(xr_lir_value_layouts_create(module, &root, 1, owner.billing, &set));
    const size_t allocations = xrt_billing_owner_stats(owner.billing).allocations - before;
    const XrtValuePlanSpec row = view(get(set, tuple));
    CHECK(row.kind == XRT_VALUE_TUPLE && row.field_count == 3 &&
        row.size == sizeof(Row) && row.alignment == alignof(Row));
    CHECK(row.fields[0].type == row.fields[2].type && view(row.fields[0].type).kind == XRT_VALUE_ERASED_ERROR);
    CHECK(!row.dynamic_owners && row.owned_count == 2 && row.owned_offsets[0] == offsetof(Row, first) &&
        row.owned_offsets[1] == offsetof(Row, last));

    XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_image_create(set, owner.billing, &image));
    XrtValueImage raw = *xr_lir_value_image_view(image);
    MANAGED(xrt_value_image_admit(owner.billing, &raw));
    size_t offsets[3];
    CHECK(raw.owned_count == 3);
    memcpy(offsets, raw.owned_offsets, sizeof(offsets));
    for (uint32_t i = 0; i < raw.type_count; ++i)
        if (raw.types[i].kind == XRT_VALUE_TUPLE)
            offsets[raw.types[i].first_owned + 1] = offsetof(Row, code);
    raw.owned_offsets = offsets;
    CHECK(xrt_value_image_admit(owner.billing, &raw) == XRT_MANAGED_ARGUMENT);
    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(set); set = NULL;
    const XrtBillingStats baseline = xrt_billing_owner_stats(owner.billing);
    for (size_t allowed = 0; allowed < allocations; ++allowed) {
        xrt_billing_owner_fail_after(owner.billing, allowed);
        CHECK(xr_lir_value_layouts_create(module, &root, 1, owner.billing, &set) == XR_LIR_VALUE_LAYOUT_OOM && !set);
        const XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
        CHECK(after.bytes == baseline.bytes && after.blocks == baseline.blocks);
    }
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(atomic_load(&owner.audit.final) == 1);
}
static void inline_array_layouts(void) {
    XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL,&module));
    const XrLirRecordField int_fields[] = {{.type=XR_LIR_STRING},{.type=XR_LIR_I64}};
    const XrLirRecordField float_fields[] = {{.type=XR_LIR_STRING},{.type=XR_LIR_F64}};
    XrLirType integers = 0, floats = 0;
    LIR(xr_lir_tuple_type(module,int_fields,2,&integers));
    LIR(xr_lir_tuple_type(module,float_fields,2,&floats));
    LIR(xr_lir_require_inline_array_element(module,floats));
    LIR(xr_lir_require_inline_array_element(module,integers));
    LIR(xr_lir_array_catalog_install(module));
    uint32_t integer_new = 0, float_new = 0;
    LIR(xr_lir_array_operation(module,integers,XR_LIR_ARRAY_OP_NEW,&integer_new));
    LIR(xr_lir_array_operation(module,floats,XR_LIR_ARRAY_OP_NEW,&float_new));
    CHECK(integer_new != float_new);
    uint32_t integer_set = 0, float_set = 0;
    LIR(xr_lir_array_operation(module,integers,XR_LIR_ARRAY_OP_SET,&integer_set));
    LIR(xr_lir_array_operation(module,floats,XR_LIR_ARRAY_OP_SET,&float_set));
    CHECK(integer_set != float_set);
    LIR(xr_lir_module_finish(module,NULL));

    Owner owner; owner_new(&owner,SIZE_MAX);
    const XrLirValueLayoutKey roots[] = {{XR_LIR_ARRAY,integers,0},{XR_LIR_ARRAY,floats,0}};
    XrLirValueLayouts *layouts = NULL;
    LAYOUT(xr_lir_value_layouts_create(module,roots,2,owner.billing,&layouts));
    const XrtValuePlan *integer_array = NULL, *float_array = NULL;
    uint32_t integer_id = 0, float_id = 0;
    LAYOUT(xr_lir_value_layouts_lookup(layouts,roots[0],&integer_array,&integer_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts,roots[1],&float_array,&float_id));
    CHECK(integer_id != float_id);
    const XrtValuePlanSpec a = view(integer_array), b = view(float_array);
    CHECK(a.kind == XRT_VALUE_ARRAY_INLINE && b.kind == a.kind &&
        a.owned_count == 1 && b.owned_count == 1 && a.size == sizeof(void *) && b.size == a.size);
    CHECK(a.element == get(layouts,integers) && b.element == get(layouts,floats) && a.element != b.element);
    CHECK(view(a.element).owned_count == 1 && view(b.element).owned_count == 1);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(atomic_load(&owner.audit.final) == 1);
}
/* LIR names an error field's type by its LIR key; a layout set holding the
 * error sum rewrites each key to its own one-based image type id. */
static void error_metadata_rewrite(void) {
    Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirModule *m = NULL; LIR(xr_lir_module_create(NULL, &m));
    XrLirRecordIdentity identity = {.module="fixture", .module_length=7, .name="ProbeErr", .name_length=8};
    XrLirRecordField fields[] = {{"code", 4, XR_LIR_I64, 0, 0}, {"flag", 4, XR_LIR_I1, 0, 0}};
    XrLirSumVariant variants[] = {{.name="Missing", .name_length=7}, {.name="Bad", .name_length=3, .field_count=2}};
    XrLirType error = 0;
    LIR(xr_lir_error_sum_type(m, &identity, fields, 2, variants, 2, &error));
    XrLirLiteral literal = {0};
    LIR(xr_lir_error_literal(m, error, &literal));
    LIR(xr_lir_module_finish(m, NULL));
    const uint8_t *bytes = NULL; size_t length = 0;
    LIR(xr_lir_literal_view(m, literal, &bytes, &length));
    /* Header 12, four record words, two names, two variants with their counts:
     * the first field entry starts at byte 77. A key of two words becomes an
     * id and an offset. The record gains the size and the id of the sum. */
    enum { FIRST_FIELD = 77, ADDED = 8 };
    CHECK(length > FIRST_FIELD + 16 && xr_error_metadata_u32(bytes) == XR_ERROR_METADATA_VERSION &&
        xr_error_metadata_u32(bytes + 4) == XR_ERROR_METADATA_LIR_KEYS &&
        xr_error_metadata_u32(bytes + 8) == XR_ERROR_METADATA_ENUM &&
        xr_error_metadata_u32(bytes + FIRST_FIELD) == XR_LIR_I64 && !xr_error_metadata_u32(bytes + FIRST_FIELD + 4) &&
        xr_error_metadata_u32(bytes + FIRST_FIELD + 16) == XR_LIR_I1);
    XrLirValueLayouts *set = NULL, *narrow = NULL;
    LAYOUT(xr_lir_value_layouts_create(m, &(XrLirValueLayoutKey){error, 0, 0}, 1, owner.billing, &set));
    const XrtValuePlan *plan = NULL, *sum = NULL;
    uint32_t error_id = 0, i64_id = 0, bool_id = 0;
    LAYOUT(xr_lir_value_layouts_lookup(set, (XrLirValueLayoutKey){error, 0, 0}, &sum, &error_id));
    LAYOUT(xr_lir_value_layouts_lookup(set, (XrLirValueLayoutKey){XR_LIR_I64, 0, 0}, &plan, &i64_id));
    LAYOUT(xr_lir_value_layouts_lookup(set, (XrLirValueLayoutKey){XR_LIR_I1, 0, 0}, &plan, &bool_id));
    size_t written = 0, unchanged = 7;
    LAYOUT(xr_lir_error_metadata_resolve(set, bytes, length, NULL, 0, &written));
    CHECK(written == length + ADDED);
    uint8_t *resolved = xr_malloc(written);
    CHECK(resolved);
    memset(resolved, 0xa5, written);
    CHECK(xr_lir_error_metadata_resolve(set, bytes, length, resolved, written - 1, &unchanged) ==
        XR_LIR_VALUE_LAYOUT_OVERFLOW && unchanged == 7 && resolved[0] == 0xa5);
    LAYOUT(xr_lir_error_metadata_resolve(set, bytes, length, resolved, written, &written));
    CHECK(xr_error_metadata_u32(resolved + 4) == XR_ERROR_METADATA_IMAGE_IDS && !memcmp(resolved, bytes, 4) &&
        !memcmp(resolved + 8, bytes + 8, 8) && xr_error_metadata_u32(resolved + 16) == view(sum).size &&
        xr_error_metadata_u32(resolved + 20) == error_id && !memcmp(resolved + 24, bytes + 16, FIRST_FIELD - 16) &&
        xr_error_metadata_u32(resolved + FIRST_FIELD + ADDED) == i64_id &&
        xr_error_metadata_u32(resolved + FIRST_FIELD + ADDED + 4) == view(sum).fields[0].offset &&
        xr_error_metadata_u32(resolved + FIRST_FIELD + ADDED + 16) == bool_id &&
        xr_error_metadata_u32(resolved + FIRST_FIELD + ADDED + 20) == view(sum).fields[1].offset);
    /* The image form, a truncated literal and a set without the field types
     * all fail closed. */
    CHECK(xr_lir_error_metadata_resolve(set, resolved, written, NULL, 0, &unchanged) == XR_LIR_VALUE_LAYOUT_ARGUMENT);
    CHECK(xr_lir_error_metadata_resolve(set, bytes, length - 1, NULL, 0, &unchanged) == XR_LIR_VALUE_LAYOUT_ARGUMENT);
    LAYOUT(xr_lir_value_layouts_create(m, &(XrLirValueLayoutKey){XR_LIR_STRING, 0, 0}, 1, owner.billing, &narrow));
    CHECK(xr_lir_error_metadata_resolve(narrow, bytes, length, NULL, 0, &unchanged) == XR_LIR_VALUE_LAYOUT_UNSUPPORTED &&
        unchanged == 7);
    xr_free(resolved);
    xr_lir_value_layouts_destroy(narrow); xr_lir_value_layouts_destroy(set);
    xr_lir_module_destroy(m); owner_drop(&owner);
    puts("error metadata: LIR keys rewrite to image ids and fail closed outside the set passed");
}
static void throwing_callable_layouts(void) {
    XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    XrLirRecordIdentity identity = {.module="fixture", .module_length=7, .name="Report", .name_length=6};
    const XrLirRecordField field = {.name="text", .name_length=4, .type=XR_LIR_STRING};
    XrLirType record = 0;
    LIR(xr_lir_record_type(module, &identity, &field, 1, &record));
    const XrLirSumVariant variants[] = {{.name="Missing", .name_length=7}, {.name="Bad", .name_length=3}};
    XrLirType errors[2] = {0}, callables[2] = {0};
    const char *names[] = {"ParseError", "OtherError"};
    for (size_t i = 0; i < 2; ++i) {
        identity.name = names[i];
        identity.name_length = 10;
        LIR(xr_lir_error_sum_type(module, &identity, NULL, 0, variants, 2, &errors[i]));
        LIR(xr_lir_callable_type(module, &(XrLirCallableType){.result=record,
            .throws=true, .error_type=errors[i]}, &callables[i]));
    }
    LIR(xr_lir_module_finish(module, NULL));
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    const XrLirValueLayoutKey roots[] = {{callables[0],0,0},{callables[1],0,0}};
    XrLirValueLayouts *set = NULL;
    XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_layouts_create(module, roots, 2, owner.billing, &set));
    LAYOUT(xr_lir_value_image_create(set, owner.billing, &image));
    const XrtValueImage *rows = xr_lir_value_image_view(image);
    uint32_t error_ids[2] = {0}, callable_ids[2] = {0};
    const XrtValuePlan *plan = NULL;
    for (size_t i = 0; i < 2; ++i) {
        LAYOUT(xr_lir_value_layouts_lookup(set, (XrLirValueLayoutKey){errors[i],0,0}, &plan, &error_ids[i]));
        LAYOUT(xr_lir_value_layouts_lookup(set, roots[i], &plan, &callable_ids[i]));
        CHECK(rows->types[callable_ids[i] - 1].element == error_ids[i]);
    }
    CHECK(error_ids[0] != error_ids[1]);
    xr_lir_value_layouts_destroy(set);
    xr_lir_module_destroy(module);
    XrtValueImagePlans *bound = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, rows, (XrtManagedLease){0}, &bound));
    for (size_t i = 0; i < 2; ++i) {
        const XrtValuePlan *callable = NULL, *error = NULL;
        MANAGED(xrt_value_image_get(bound, callable_ids[i], &callable));
        MANAGED(xrt_value_image_get(bound, error_ids[i], &error));
        const XrtValuePlanSpec signature = view(callable);
        CHECK(signature.signature.throws && signature.element == error);
        CHECK(xrt_value_plan_admits(&signature) && view(signature.signature.result).kind == XRT_VALUE_RECORD);
        XrtValuePlanSpec invalid = signature;
        invalid.element = NULL;
        reject_layout(&owner, &invalid);
        invalid.element = signature.signature.result;
        reject_layout(&owner, &invalid);
    }
    xrt_value_image_drop(&bound);
    xr_lir_value_image_destroy(image);
    owner_drop(&owner);
    CHECK(atomic_load(&owner.audit.final) == 1);
}

/* class Button { press: (fn(i64, move Button) -> Button)?; n: i64 } and
 * class Wide extends Button { }. The function names the class that holds it, so
 * the rows of both are one group, in which a parent comes before its class. */
static void signature_names_its_holder(void) {
    XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    const XrLirRecordIdentity button = {.module="fixture", .module_length=7, .name="Button", .name_length=6};
    const XrLirRecordIdentity wide = {.module="fixture", .module_length=7, .name="Wide", .name_length=4};
    XrLirRecordField fields[] = {{.name="press", .name_length=5}, {.name="n", .name_length=1}};
    XrLirType owner = 0, derived = 0, callable = 0, record = 0;
    LIR(xr_lir_internal_declare_recursive_class(module, &button, fields, 2, 0, &owner));
    LIR(xr_lir_internal_declare_recursive_class(module, &wide, fields, 2, owner, &derived));
    const XrLirCallableParameter parameters[] = {{.type=XR_LIR_I64}, {.type=derived, .mode=XR_PARAM_MOVE}};
    LIR(xr_lir_callable_type(module, &(XrLirCallableType){.result=owner, .parameters=parameters, .parameter_count=2},
        &callable));
    LIR(xr_lir_nullable_type(module, callable, &fields[0].type));
    fields[1].type = XR_LIR_I64;
    LIR(xr_lir_internal_define_recursive_type(module, owner, fields));
    LIR(xr_lir_internal_define_recursive_type(module, derived, fields));
    CHECK(xr_lir_class_payload(module, owner, &record));
    LIR(xr_lir_module_finish(module, NULL));

    Owner memory;
    owner_new(&memory, SIZE_MAX);
    const XrtBillingStats before = xrt_billing_owner_stats(memory.billing);
    /* The function alone brings its classes along. */
    const XrLirValueLayoutKey key = {callable, 0, 0};
    XrLirValueLayouts *set = NULL;
    LAYOUT(xr_lir_value_layouts_create(module, &key, 1, memory.billing, &set));
    const size_t allocations = xrt_billing_owner_stats(memory.billing).allocations - before.allocations;
    const XrtValuePlan *group = xrt_value_plan_group(get(set, callable));
    CHECK(group && xrt_value_plan_group(get(set, owner)) == group && xrt_value_plan_group(get(set, derived)) == group &&
        xrt_value_plan_group(get(set, record)) == group && !xrt_value_plan_group(get(set, XR_LIR_I64)));
    XrtValuePlanSpec spec = view(get(set, callable));
    CHECK(spec.signature.result == get(set, owner) && spec.signature.parameter_count == 2 &&
        spec.signature.parameters[1].type == get(set, derived) && spec.signature.parameters[1].mode == XR_PARAM_MOVE);
    spec = view(get(set, derived));
    CHECK(spec.class_parent == get(set, owner) && spec.element != get(set, record));
    CHECK(view(get(set, owner)).element == get(set, record));

    XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_image_create(set, memory.billing, &image));
    const XrtValueImage *rows = xr_lir_value_image_view(image);
    const XrtValuePlan *plan = NULL;
    uint32_t callable_id = 0, owner_id = 0, derived_id = 0, record_id = 0;
    LAYOUT(xr_lir_value_layouts_lookup(set, key, &plan, &callable_id));
    LAYOUT(xr_lir_value_layouts_lookup(set, (XrLirValueLayoutKey){owner, 0, 0}, &plan, &owner_id));
    LAYOUT(xr_lir_value_layouts_lookup(set, (XrLirValueLayoutKey){derived, 0, 0}, &plan, &derived_id));
    LAYOUT(xr_lir_value_layouts_lookup(set, (XrLirValueLayoutKey){record, 0, 0}, &plan, &record_id));
    CHECK(owner_id < derived_id && owner_id < record_id && callable_id < record_id);
    const XrtValueImageType *row = &rows->types[callable_id - 1];
    CHECK(row->result == owner_id && rows->parameters[row->first_parameter + 1].type == derived_id);
    CHECK(rows->types[owner_id - 1].element == record_id && rows->types[derived_id - 1].class_parent == owner_id);
    CHECK(row->group_last && rows->types[owner_id - 1].group_last == row->group_last &&
        rows->types[record_id - 1].group_last == row->group_last && record_id <= row->group_last);
    CHECK(xrt_value_image_ordinary_class(rows, owner_id) && xrt_value_image_ordinary_class(rows, derived_id));

    xr_lir_value_layouts_destroy(set);
    set = NULL;
    XrtValueImagePlans *bound = NULL;
    MANAGED(xrt_value_image_bind(memory.billing, rows, (XrtManagedLease){0}, &bound));
    const XrtValuePlan *held = NULL;
    plan = NULL;
    MANAGED(xrt_value_image_get(bound, callable_id, &plan));
    MANAGED(xrt_value_image_get(bound, owner_id, &held));
    CHECK(view(plan).signature.result == held && view(held).element && xrt_value_plan_group(plan) == xrt_value_plan_group(held));
    xrt_value_image_drop(&bound);
    xr_lir_value_image_destroy(image);
    XrtBillingStats after = xrt_billing_owner_stats(memory.billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    for (size_t allowed = 0; allowed < allocations; ++allowed) {
        xrt_billing_owner_fail_after(memory.billing, allowed);
        CHECK(xr_lir_value_layouts_create(module, &key, 1, memory.billing, &set) == XR_LIR_VALUE_LAYOUT_OOM && !set);
        after = xrt_billing_owner_stats(memory.billing);
        CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    }
    xrt_billing_owner_fail_after(memory.billing, SIZE_MAX);
    xr_lir_module_destroy(module);
    owner_drop(&memory);
    CHECK(atomic_load(&memory.audit.final) == 1);
}

typedef struct MapOwnerRecord {
    int64_t marker;
    XrtManagedHeader *entries;
} MapOwnerRecord;

typedef struct OptionalMapOwnerRecord {
    int64_t marker;
    XrtHostNullableOwner entries;
} OptionalMapOwnerRecord;

static void reject_map_transfers(Owner *owner, const XrtValuePlan *plan, void *source, void *empty) {
    REJECT_PROVEN("a copy reads a valid value into a separate empty home",
        xrt_value_copy_empty(plan, source, empty));
    REJECT_PROVEN("a move reads a valid value into a separate empty home",
        xrt_value_move_empty(plan, source, empty));
    REJECT_PROVEN("a published payload is a valid value", xrt_value_publish(plan, source, owner->billing));
}

/* A value whose part is lent has an empty owner in its place. It still moves
 * between homes, and only such a value may not leave its thread. */
static void move_lent_value(XrtBillingOwner *billing, const XrtValuePlan *plan, const void *source, void *empty) {
    XrtValuePlanSpec shape;
    MANAGED(xrt_value_plan_view(plan, &shape));
    _Alignas(XrMaxAlignment) unsigned char held[64];
    CHECK(shape.size <= sizeof(held));
    memcpy(held, source, shape.size);
    MANAGED(xrt_value_copy_empty(plan, source, empty));
    CHECK(!memcmp(empty, source, shape.size));
    xrt_value_drop(plan, empty);
    MANAGED(xrt_value_move_empty(plan, held, empty));
    CHECK(!memcmp(empty, source, shape.size));
    xrt_value_drop(plan, empty);
    REJECT_PROVEN("a published payload is a valid value", xrt_value_publish(plan, source, billing));
}

static void record_map_field_owners(Owner *owner, const XrtValuePlan *plan, XrtManagedHeader *exact) {
    const MapOwnerRecord source = {23, exact};
    MapOwnerRecord copy = {0}, moved = {0};
    MANAGED(xrt_value_copy_empty(plan, &source, &copy));
    CHECK(copy.marker == 23 && copy.entries == exact);
    MANAGED(xrt_value_move_empty(plan, &copy, &moved));
    CHECK(!copy.entries && moved.marker == 23 && moved.entries == exact);
    MANAGED(xrt_value_publish(plan, &moved, owner->billing));
    xrt_value_drop(plan, &moved);
}

static void record_map_owners(Owner *owner, const XrtValuePlan *plan, const XrtValuePlan *record,
    const XrtValuePlan *optional_record, const XrtValuePlan *map_union, XrtManagedOps *const tables[2]) {
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtManagedHeader *maps[2] = {0};
    MANAGED(xrt_managed_root_new(owner->billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 2, &frame));
    const XrtMapLiteral literal = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    for (size_t i = 0; i < 2; ++i) {
        MANAGED(SLOT_INTO(frame, i, xrt_hash_literal_create(tables[i], &literal, NULL, &duplicate, &slot_out)));
        MANAGED(xrt_managed_slot_borrow(frame, i, &maps[i]));
    }
    const XrtHostNullableOwner none = {0}, some = {1, maps[0]};
    XrtHostNullableOwner copy = {0}, moved = {0};
    MANAGED(xrt_value_copy_empty(plan, &none, &copy));
    CHECK(!copy.present && !copy.owner);
    MANAGED(xrt_value_copy_empty(plan, &some, &copy));
    CHECK(copy.present == 1 && copy.owner == maps[0] && xr_signed_rc_read(&maps[0]->references) == 2);
    MANAGED(xrt_value_move_empty(plan, &copy, &moved));
    CHECK(!copy.present && !copy.owner && moved.present == 1 && moved.owner == maps[0]);
    MANAGED(xrt_value_publish(plan, &moved, owner->billing));
    CHECK(xr_signed_rc_read(&maps[0]->references) == -2);
    xrt_value_drop(plan, &moved);
    const OptionalMapOwnerRecord empty_record = {17, none}, present_record = {18, some};
    OptionalMapOwnerRecord record_copy = {0}, record_moved = {0};
    MANAGED(xrt_value_copy_empty(optional_record, &empty_record, &record_copy));
    CHECK(record_copy.marker == 17 && !record_copy.entries.present && !record_copy.entries.owner);
    xrt_value_drop(optional_record, &record_copy);
    MANAGED(xrt_value_copy_empty(optional_record, &present_record, &record_copy));
    MANAGED(xrt_value_move_empty(optional_record, &record_copy, &record_moved));
    CHECK(record_moved.marker == 18 && record_moved.entries.present == 1 && record_moved.entries.owner == maps[0]);
    MANAGED(xrt_value_publish(optional_record, &record_moved, owner->billing));
    xrt_value_drop(optional_record, &record_moved);
    MapOwnerRecord peer = {37, maps[1]}, empty = {0};
    reject_map_transfers(owner, record, &peer, &empty);
    const XrtHostNullableOwner lent = {1, NULL};
    const OptionalMapOwnerRecord lent_record = {19, lent};
    move_lent_value(owner->billing, plan, &lent, &copy);
    move_lent_value(owner->billing, optional_record, &lent_record, &record_copy);
    const XrtHostNullableOwner invalid[] = {{1, maps[1]}, {0, maps[0]}, {2, maps[0]}};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        XrtHostNullableOwner input = invalid[i], output = {0};
        OptionalMapOwnerRecord wrapped = {19, input}, destination = {0};
        reject_map_transfers(owner, plan, &input, &output);
        reject_map_transfers(owner, optional_record, &wrapped, &destination);
    }
    record_map_field_owners(owner, record, maps[0]);
    typedef struct TaggedOwner { uint8_t tag; XrtManagedHeader *payload; } TaggedOwner;
    const TaggedOwner bad_arms[] = {{1, maps[1]}, {0, maps[1]}, {2, maps[0]}};
    for (size_t i = 0; i < sizeof(bad_arms) / sizeof(*bad_arms); ++i) {
        TaggedOwner source = bad_arms[i], output = {0};
        reject_map_transfers(owner, map_union, &source, &output);
    }
    TaggedOwner union_copy = {0}, union_moved = {0};
    const TaggedOwner exact = {1, maps[0]};
    MANAGED(xrt_value_copy_empty(map_union, &exact, &union_copy));
    MANAGED(xrt_value_move_empty(map_union, &union_copy, &union_moved));
    MANAGED(xrt_value_publish(map_union, &union_moved, owner->billing));
    CHECK(!union_copy.tag && !union_copy.payload && union_moved.tag == 1 && union_moved.payload == maps[0]);
    xrt_value_drop(map_union, &union_moved);
    CHECK(xr_signed_rc_read(&maps[0]->references) == -1 && xr_signed_rc_read(&maps[1]->references) == 1);
    MANAGED(xrt_managed_root_destroy(&root));
}

static void record_map_layouts(void) {
    XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    const XrLirRecordField field = {.name="text", .name_length=4, .type=XR_LIR_STRING};
    XrLirRecordIdentity identity = {.module="fixture", .module_length=7, .name_length=4};
    XrLirType records[2] = {0}, maps[2] = {0}, cells[2] = {0}, types[2] = {0};
    const char *names[] = {"Left", "Peer"};
    XrLirValueLayoutKey roots[5] = {{0}};
    for (size_t i = 0; i < 2; ++i) {
        identity.name = names[i];
        LIR(xr_lir_record_type(module, &identity, &field, 1, &records[i]));
        LIR(xr_lir_map_type(module, XR_LIR_STRING, records[i], XR_LIR_TYPE_INVALID, &maps[i]));
        LIR(xr_lir_value_ref_type(module, maps[i], &cells[i]));
        LIR(xr_lir_nullable_type(module, maps[i], &types[i]));
        CHECK(xr_lir_map_value_type(module, maps[i]) == records[i] && xr_lir_hash_key_type(module, maps[i]) == XR_LIR_STRING);
        CHECK(xr_lir_hash_ref_payload(module, cells[i]) == maps[i]);
        roots[i].type = types[i];
    }
    CHECK(maps[0] != maps[1] && records[0] != records[1]);
    XrLirRecordField container[] = {
        {.name="marker", .name_length=6, .type=XR_LIR_I64},
        {.name="entries", .name_length=7, .type=maps[0]},
    };
    identity.name = "Wrap";
    LIR(xr_lir_record_type(module, &identity, container, 2, &roots[2].type));
    identity.name = "Opts";
    container[1].type = types[0];
    LIR(xr_lir_record_type(module, &identity, container, 2, &roots[3].type));
    const XrLirRecordField arms[] = {{.type=XR_LIR_STRING}, {.type=maps[0]}};
    const XrLirSumVariant variants[] = {{.field_count=1}, {.field_begin=1,.field_count=1}};
    LIR(xr_lir_sum_type(module, arms, 2, variants, 2, &roots[4].type));
    LIR(xr_lir_map_catalog_install(module, false, false, false, false, false));
    LIR(xr_lir_module_finish(module, NULL));
    for (size_t i = 0; i < 2; ++i) {
        uint32_t operation = 0;
        LIR(xr_lir_map_operation(module, XR_LIR_MAP_OP_SET, cells[i], &operation));
        XrLirIntrinsic signature = {0};
        LIR(xr_lir_intrinsic_view(module, operation, &signature));
        XrLirType operands[] = {cells[i], XR_LIR_STRING, records[1 - i]};
        signature.parameters = operands;
        CHECK(!xr_lir_map_intrinsic_valid(module, &signature));
        operands[2] = records[i];
        CHECK(xr_lir_map_intrinsic_valid(module, &signature));
    }
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_layouts_create(module, roots, sizeof(roots) / sizeof(*roots), owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValueImage *rows = xr_lir_value_image_view(image);
    uint32_t record_ids[2] = {0}, map_ids[2] = {0}, nullable_ids[2] = {0};
    uint32_t wrapper_id = 0, optional_wrapper_id = 0, union_id = 0;
    const XrtValuePlan *plan = NULL;
    for (size_t i = 0; i < 2; ++i) {
        LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){records[i], 0, 0}, &plan, &record_ids[i]));
        LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){maps[i], 0, 0}, &plan, &map_ids[i]));
        LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[i], &plan, &nullable_ids[i]));
        const XrtValueImageType *table = &rows->types[map_ids[i] - 1];
        CHECK(table->kind == XRT_VALUE_MAP && table->element == record_ids[i] &&
            rows->types[table->key - 1].kind == XRT_VALUE_STRING);
        CHECK(rows->types[nullable_ids[i] - 1].nullable_element == map_ids[i]);
    }
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[2], &plan, &wrapper_id));
    const XrtValueImageType *wrapper = &rows->types[wrapper_id - 1];
    CHECK(wrapper->field_count == 2 && wrapper->owned_count == 1 &&
        rows->slots[wrapper->first_field + 1].type == map_ids[0]);
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[3], &plan, &optional_wrapper_id));
    wrapper = &rows->types[optional_wrapper_id - 1];
    CHECK(wrapper->field_count == 2 && wrapper->owned_count == 1 &&
        rows->slots[wrapper->first_field + 1].type == nullable_ids[0]);
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[4], &plan, &union_id));
    CHECK(xrt_value_image_collection_union(rows, union_id - 1));
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    XrtValueImagePlans *bound = NULL;
    XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    MANAGED(xrt_value_image_bind(owner.billing, rows, (XrtManagedLease){0}, &bound));
    size_t allocations = xrt_billing_owner_stats(owner.billing).allocations - before.allocations;
    XrtManagedOps *tables[2] = {0};
    const XrtValuePlan *table_plans[2] = {0};
    for (size_t i = 0; i < 2; ++i) {
        const XrtValuePlan *map = NULL, *element = NULL;
        MANAGED(xrt_value_image_get(bound, map_ids[i], &map));
        MANAGED(xrt_value_image_get(bound, record_ids[i], &element));
        MANAGED(xrt_value_image_hash(bound, map_ids[i], &tables[i]));
        CHECK(view(map).element == element && xrt_hash_ops_type(tables[i]) == map);
        table_plans[i] = map;
        const XrtValuePlanSpec fields = view(element);
        CHECK(fields.field_count == 1 && view(fields.fields[0].type).kind == XRT_VALUE_STRING);
        XrtValuePlanSpec invalid = view(map);
        CHECK(xrt_value_plan_admits(&invalid));
        invalid.element = NULL;
        reject_layout(&owner, &invalid);
        invalid = view(map);
        invalid.key = element;
        reject_layout(&owner, &invalid);
        XrtManagedOps *none = NULL;
        REJECT_PROVEN("an image id names a Map or Set type", xrt_value_image_hash(bound, record_ids[i], &none));
    }
    CHECK(tables[0] != tables[1] && !xrt_hash_types_match(table_plans[0], table_plans[1]));
    const XrtValuePlan *nullable = NULL;
    MANAGED(xrt_value_image_get(bound, nullable_ids[0], &nullable));
    XrtValuePlanSpec layout = view(nullable);
    CHECK(layout.size == sizeof(XrtHostNullableOwner) && layout.owned_count == 1 &&
        layout.owned_offsets[0] == offsetof(XrtHostNullableOwner, owner));
    const XrtValuePlan *record = NULL;
    MANAGED(xrt_value_image_get(bound, wrapper_id, &record));
    layout = view(record);
    CHECK(layout.size == sizeof(MapOwnerRecord) && layout.owned_count == 1 &&
        layout.owned_offsets[0] == offsetof(MapOwnerRecord, entries));
    const XrtValuePlan *optional_record = NULL;
    MANAGED(xrt_value_image_get(bound, optional_wrapper_id, &optional_record));
    layout = view(optional_record);
    CHECK(layout.size == sizeof(OptionalMapOwnerRecord) && layout.owned_count == 1 &&
        layout.owned_offsets[0] == offsetof(OptionalMapOwnerRecord, entries) + offsetof(XrtHostNullableOwner, owner));
    const XrtValuePlan *map_union = NULL;
    MANAGED(xrt_value_image_get(bound, union_id, &map_union));
    record_map_owners(&owner, nullable, record, optional_record, map_union, tables);
    xrt_value_image_drop(&bound);
    for (size_t allowed = 0; allowed < allocations; ++allowed) {
        xrt_billing_owner_fail_after(owner.billing, allowed);
        CHECK(xrt_value_image_bind(owner.billing, rows, (XrtManagedLease){0}, &bound) == XRT_MANAGED_OOM && !bound);
        XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
        CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    }
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    xr_lir_value_image_destroy(image);
    owner_drop(&owner);
    CHECK(atomic_load(&owner.audit.final) == 1);
}

static void protected_slot_operations(XrLirModule *module, XrLirType slot_type) {
    XrLirFunction function;
    XrLirCallableParameter ref = {.type=XR_LIR_I64_REF,.mode=XR_PARAM_REF};
    XrLirCallableType signature = {.parameters=&ref,.parameter_count=1,.result=XR_LIR_I64};
    XrLirType integer, boolean;
    LIR(xr_lir_callable_type(module, &signature, &integer));
    signature.result = XR_LIR_I1;
    LIR(xr_lir_callable_type(module, &signature, &boolean));
    const XrLirType formals[] = {XR_LIR_I64, slot_type, integer, boolean};
    const XrLirFunctionCallableParameter contracts[] = {
        {.parameter=2,.contract={.type=integer,.mode=XR_PARAM_READ}},
        {.parameter=3,.contract={.type=boolean,.mode=XR_PARAM_READ}}};
    LIR(xr_lir_declare_function(module, &(XrLirFunctionSpec){.name="slot",.name_length=4,
        .parameters=formals,.parameter_count=4,.result=XR_LIR_I64,
        .callable_parameters=contracts,.callable_parameter_count=2}, &function));
    LIR(xr_lir_define_function(module, function));
    XrLirBlock block;
    LIR(xr_lir_add_block(module, function, NULL, 0, &block));
    LIR(xr_lir_set_entry(module, function, block));
    XrLirValue initial, created, result;
    LIR(xr_lir_function_parameter(module, function, 0, &initial));
    LIR(xr_lir_emit_value(module, block, &(XrLirInstruction){.op=XR_LIR_PROTECTED_SLOT_NEW,
        .type=slot_type,.operands=&initial,.operand_count=1}, &created));
    LIR(xr_lir_emit_value(module, block, &(XrLirInstruction){.op=XR_LIR_PROTECTED_SLOT_READ,
        .type=XR_LIR_I64,.operands=&created,.operand_count=1}, &result));
    LIR(xr_lir_emit_effect(module, block, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
        .operands=&created,.operand_count=1}));
    LIR(xr_lir_set_terminator(module, block, &(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,
        .operands=&result,.operand_count=1}));
    LIR(xr_lir_verify(module, NULL));
    XrLirInstructionData *ops = module->functions[function.id-1].blocks[block.id-1].instructions;
    const uint32_t *argument = ops[1].view.operands;
    ops[1].view.operands = &initial.id;
    CHECK(xr_lir_verify(module, NULL) == XR_LIR_VERIFY_ERROR);
    ops[1].view.operands = argument;
    XrLirInstructionView snapshot = ops[1].view;
    const uint32_t invalid_call[] = {initial.id, created.id};
    ops[1].view.op = XR_LIR_PROTECTED_I64_CALL;
    ops[1].view.operand_count = 2;
    ops[1].view.operands = invalid_call;
    ops[1].view.source = (XrLirSource){.path="slot.xr", .path_length=7, .line=1, .column=1, .end_line=1, .end_column=2};
    CHECK(xr_lir_verify(module, NULL) == XR_LIR_VERIFY_ERROR);
    XrLirValue update, predicate;
    LIR(xr_lir_function_parameter(module, function, 2, &update));
    LIR(xr_lir_function_parameter(module, function, 3, &predicate));
    uint32_t call[] = {update.id, created.id};
    ops[1].view.operands = call;
    LIR(xr_lir_verify(module, NULL));
    /* Same loan, wrong result. A scalar register cannot erase this distinction. */
    call[0] = predicate.id;
    CHECK(xr_lir_verify(module, NULL) == XR_LIR_VERIFY_ERROR);
    ops[1].view = snapshot;
    ops[0].view.callee = function.id;
    CHECK(xr_lir_verify(module, NULL) == XR_LIR_VERIFY_ERROR);
    ops[0].view.callee = 0;
    LIR(xr_lir_verify(module, NULL));
}

static void opaque_storage_layout(uint32_t native_id, const char *owner, const char *name) {
    const XrLirRecordField field = {.name="field",.name_length=5,.type=XR_LIR_I64};
    enum { VALID, RECORD_WITH_FIELD, CLASS_WITH_FIELD, EXPORTED, WITH_ROLE };
    for (int example = VALID; example <= WITH_ROLE; ++example) {
        XrLirModule *module = NULL;
        LIR(xr_lir_module_create(NULL, &module));
        XrLirRecordIdentity identity = {.module=owner,.module_length=(uint32_t)strlen(owner),.name=name,
            .name_length=(uint32_t)strlen(name),.native_id=native_id};
        if (example == WITH_ROLE) identity.role = XR_LIR_TYPE_ROLE_CONTEXT;
        identity.exported = example == EXPORTED;
        XrLirType type = XR_LIR_TYPE_INVALID;
        XrLirStatus status;
        if (example == RECORD_WITH_FIELD)
            status = xr_lir_record_type(module, &identity, &field, 1, &type);
        else if (example == CLASS_WITH_FIELD)
            status = xr_lir_internal_named_class_type(module, &identity, &field, 1, 0, &type);
        else
            status = xr_lir_internal_named_class_type(module, &identity, NULL, 0, 0, &type);
        if (example == VALID) {
            LIR(status);
            CHECK(xr_lir_class_storage(module, type) == native_id);
            if (native_id == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE) protected_slot_operations(module, type);
        } else {
            CHECK(status == XR_LIR_INVALID_ARGUMENT && !type && module->type_count == 0);
        }
        xr_lir_module_destroy(module);
    }
}

/* A field of a recursive enum is replaced whole, so its physical slot keeps
 * the declared permission like any other field. */
static void recursive_class_field_permissions(void) {
    XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    const XrLirRecordIdentity node_key = {.module="test",.module_length=4,.name="Node",.name_length=4};
    const XrLirRecordIdentity tree_key = {.module="test",.module_length=4,.name="Tree",.name_length=4};
    XrLirRecordField edge = {.name="nodes",.name_length=5,.type=XR_LIR_ARRAY};
    const XrLirSumVariant arms[] = {{.name="Leaf",.name_length=4},
        {.name="Group",.name_length=5,.field_count=1}};
    XrLirType node, tree, payload;
    LIR(recursive_array_type(module, &node_key, &edge, 1, arms, 2, &node));
    const XrLirRecordField field = {.name="root",.name_length=4,.type=node,.flags=XR_LIR_RECORD_MUTABLE};
    LIR(xr_lir_internal_named_class_type(module, &tree_key, &field, 1, 0, &tree));
    LIR(xr_lir_array_catalog_install(module));
    LIR(xr_lir_module_finish(module, NULL));
    CHECK(xr_lir_class_payload(module, tree, &payload));
    const XrLirRecordField *fields = NULL;
    uint32_t count = 0;
    LIR(xr_lir_aggregate_fields(module, payload, &fields, &count));
    CHECK(count == 1 && fields[0].type == node && fields[0].flags == XR_LIR_RECORD_MUTABLE);

    Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    const XrLirValueLayoutKey key = {tree, 0, 0};
    const XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    LAYOUT(xr_lir_value_layouts_create(module, &key, 1, owner.billing, &layouts));
    const size_t allocations = xrt_billing_owner_stats(owner.billing).allocations - before.allocations;
    XrtValuePlanSpec spec = view(get(layouts, payload));
    CHECK(spec.field_count == 1 && spec.fields[0].flags == XRT_VALUE_FIELD_MUTABLE &&
        spec.fields[0].type == get(layouts, node));
    CHECK(xrt_value_plan_group(spec.fields[0].type));
    xr_lir_value_layouts_destroy(layouts);
    layouts = NULL;
    for (size_t allowed = 0; allowed < allocations; ++allowed) {
        xrt_billing_owner_fail_after(owner.billing, allowed);
        CHECK(xr_lir_value_layouts_create(module, &key, 1, owner.billing, &layouts) == XR_LIR_VALUE_LAYOUT_OOM && !layouts);
        const XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
        CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    }
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(atomic_load(&owner.audit.final) == 1);
}

int main(int argc, char **argv) {
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (argc == 2 && rejection_probe(argv[1])) {
        callable_layouts();
        throwing_callable_layouts();
        record_map_layouts();
        recursive_class_field_permissions();
        return 1;
    }
#endif
    (void)argv;
    CHECK(argc == 1);
    recursive_class_field_permissions();
    signature_names_its_holder();
    opaque_storage_layout(XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE,
        "stdlib-module-v1:module=3:net:path=10:net/net.xr", "__TlsContextStorage");
    opaque_storage_layout(XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE,
        XR_NATIVE_PROTECTED_SLOT_MODULE, XR_NATIVE_PROTECTED_SLOT_NAME);
    record_map_layouts();
    fixed_record_layouts();
    fixed_record_boundaries();
    natural_layouts(); creator_retirement(); failures_and_boundaries(); inline_overflow(); callable_layouts();
    slice_layouts(); cell_layouts(); inline_array_layouts(); error_cell_layout(); error_tuple_layout();
    error_metadata_rewrite(); throwing_callable_layouts();
    puts("Admitted LIR value layouts: natural offsets, independent plans, billed rollback and real inline owners passed");
    return 0;
}
