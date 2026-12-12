/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_value_image.c - Owned raw images and independent physical bindings
 */
#include "lir/xlir_array.h"
#include "lir/xlir_builder.h"
#include "lir/xlir_internal.h"
#include "lir/xlir_value_image.h"
#include "runtime/native/xnative_value_image.h"
#include "runtime/native/xnative_class_array.h"
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_string_backing.h"
#include "runtime/native/xnative_map_backing.h"
#include "runtime/native/xnative_execution.h"
#include "xray_native_values.h"
#include "base/xmalloc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define LIR(c) CHECK((c) == XR_LIR_OK)
#define MANAGED(c) CHECK((c) == XRT_MANAGED_OK)
#define LAYOUT(c) CHECK((c) == XR_LIR_VALUE_LAYOUT_OK)
static size_t enumerated;
static XrLirValueLayoutStatus counted_at(const XrLirValueLayouts *set, size_t ordinal,
    XrLirValueLayoutKey *key, const XrtValuePlan **plan) {
    ++enumerated; return xr_lir_value_layouts_at(set, ordinal, key, plan);
}
#define xr_lir_value_layouts_at counted_at
#include "lir/xlir_value_image.c"
#undef xr_lir_value_layouts_at

typedef struct Audit {
    size_t leases, bytes, blocks, final, allocations;
    XrLirValueImage **pending_output; void *first_metadata;
} Audit;
typedef struct Owner { Audit audit; XrtBillingOwner *billing; } Owner;
static bool provider_retain(void *context) { ++((Audit *)context)->leases; return true; }
static void provider_drop(void *context) {
    Audit *audit = context; CHECK(audit->leases);
    if (!--audit->leases) { CHECK(!audit->bytes && !audit->blocks); ++audit->final; }
}
static void *provider_allocate(void *context, size_t bytes) {
    Audit *audit = context; void *memory = xr_malloc(bytes);
    if (memory) {
        audit->bytes += bytes; ++audit->blocks; ++audit->allocations;
        if (audit->pending_output && audit->allocations == 2) audit->first_metadata = memory;
    }
    return memory;
}
static void provider_free(void *context, void *memory, size_t bytes) {
    Audit *audit = context; CHECK(audit->bytes >= bytes && audit->blocks);
    if (memory == audit->first_metadata) { CHECK(audit->pending_output && !*audit->pending_output); audit->first_metadata = NULL; }
    audit->bytes -= bytes; --audit->blocks; xr_free(memory);
}
static void owner_new(Owner *owner, size_t limit) {
    *owner = (Owner){.audit={.leases=1}};
    XrtManagedAllocator provider = {&owner->audit, provider_allocate, provider_free,
        {&owner->audit, provider_retain, provider_drop}};
    MANAGED(xrt_billing_owner_new(&provider, limit, &owner->billing));
}
static void owner_drop(Owner *owner) { xrt_billing_owner_drop(owner->billing); provider_drop(&owner->audit); }
typedef struct Fixture {
    XrtBillingOwner *billing;
    XrLirValueLayouts *layouts;
    XrLirType record, optional_record, empty;
} Fixture;
static Fixture fixture_new(void) {
    Fixture f = {0}; XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL, &module)); MANAGED(xrt_billing_owner_new(NULL, SIZE_MAX, &f.billing));
    XrLirType optional, fixed, tuple, optional_fixed, optional_tuple, optional_unit, optional_empty, pod, optional_pod;
    LIR(xr_lir_nullable_type(module, XR_LIR_STRING, &optional));
    char name[] = "label";
    XrLirRecordField fields[] = {{"active",6,XR_LIR_I1, 0, 0}, {name,5,XR_LIR_STRING, 0, 0}, {"maybe",5,optional, 0, 0}};
    LIR(xr_lir_record_type(module,
        &(XrLirRecordIdentity){.module="tests.lir.value_image", .module_length=sizeof("tests.lir.value_image")-1,
            .name="ImageRecord", .name_length=sizeof("ImageRecord")-1},
        fields, 3, &f.record)); name[0] = 'x';
    LIR(xr_lir_nullable_type(module, f.record, &f.optional_record));
    LIR(xr_lir_record_type(module,
        &(XrLirRecordIdentity){.module="tests.lir.value_image", .module_length=sizeof("tests.lir.value_image")-1,
            .name="EmptyRecord", .name_length=sizeof("EmptyRecord")-1},
        NULL, 0, &f.empty)); LIR(xr_lir_nullable_type(module, f.empty, &optional_empty));
    XrLirRecordField field = {"score",5,XR_LIR_I64, 0, 0}; LIR(xr_lir_record_type(module,
        &(XrLirRecordIdentity){.module="tests.lir.value_image", .module_length=sizeof("tests.lir.value_image")-1,
            .name="PodRecord", .name_length=sizeof("PodRecord")-1},
        &field, 1, &pod));
    LIR(xr_lir_nullable_type(module, pod, &optional_pod));
    LIR(xr_lir_fixed_array_type(module, XR_LIR_U8, 13, &fixed)); LIR(xr_lir_tuple_i64_type(module, 3, &tuple));
    LIR(xr_lir_nullable_type(module, fixed, &optional_fixed)); LIR(xr_lir_nullable_type(module, tuple, &optional_tuple));
    LIR(xr_lir_nullable_type(module, XR_LIR_UNIT, &optional_unit)); LIR(xr_lir_module_finish(module, NULL));
    XrLirValueLayoutKey roots[] = {{f.optional_record,0,0},{optional_empty,0,0},{optional_pod,0,0},{optional_fixed,0,0},{optional_tuple,0,0},
        {optional_unit,0,0},{XR_LIR_ARRAY,XR_LIR_I64,0},{XR_LIR_ARRAY,XR_LIR_STRING,0},{XR_LIR_ARRAY,XR_LIR_U8,0},{XR_LIR_ARRAY,XR_LIR_U64,0},
        {XR_LIR_MAP_STRING_I64,0,0},{XR_LIR_I8,0,0},{XR_LIR_I16,0,0},{XR_LIR_I32,0,0},{XR_LIR_U8,0,0},{XR_LIR_U16,0,0},{XR_LIR_U32,0,0},{XR_LIR_U64,0,0},
        {XR_LIR_F32,0,0},{XR_LIR_F64,0,0}};
    LAYOUT(xr_lir_value_layouts_create(module, roots, sizeof(roots)/sizeof(*roots), f.billing, &f.layouts));
    xr_lir_module_destroy(module); xrt_billing_owner_close(f.billing);
    return f;
}
static void fixture_drop(Fixture *f) {
    xr_lir_value_layouts_destroy(f->layouts); CHECK(xrt_billing_owner_stats(f->billing).blocks == 1);
    xrt_billing_owner_drop(f->billing);
}
typedef struct OptionalString { uint8_t tag; XrtManagedHeader *payload; } OptionalString;
typedef struct Record { bool active; XrtManagedHeader *label; OptionalString maybe; } Record;
typedef struct OptionalRecord { uint8_t tag; Record payload; } OptionalRecord;
static void copied_names_and_real_values(void) {
    Fixture f = fixture_new(); Owner raw, receiving; owner_new(&raw, SIZE_MAX); owner_new(&receiving, SIZE_MAX);
    XrLirValueImage *image = NULL; enumerated = 0; raw.audit.pending_output = &image;
    LAYOUT(xr_lir_value_image_create(f.layouts, raw.billing, &image)); CHECK(image);
    const XrtValueImage *view = xr_lir_value_image_view(image);
    CHECK(enumerated == xr_lir_value_layouts_count(f.layouts) && enumerated == view->type_count);
    CHECK(xrt_billing_owner_stats(raw.billing).blocks == 2);
    owner_drop(&raw); CHECK(!raw.audit.final);
    XrtValueImagePlans *bound = NULL;
    MANAGED(xrt_value_image_bind(receiving.billing, view, (XrtManagedLease){0}, &bound));
    CHECK(xrt_value_image_count(bound) == view->type_count);
    uint32_t record_id = 0, optional_id = 0; unsigned arrays = 0; bool map = false;
    for (uint32_t id = 1; id <= view->type_count; ++id) {
        XrLirValueLayoutKey key; const XrtValuePlan *source = NULL, *target = NULL; XrtValuePlanSpec a, b;
        LAYOUT(xr_lir_value_layouts_at(f.layouts, id - 1, &key, &source)); MANAGED(xrt_value_plan_view(source, &a));
        MANAGED(xrt_value_image_get(bound, id, &target)); MANAGED(xrt_value_plan_view(target, &b));
        const XrtValueImageType *type = &view->types[id - 1];
        CHECK(type->kind == a.kind && type->size == a.size && type->alignment == a.alignment && type->count == a.count);
        CHECK(b.kind == a.kind && b.size == a.size && b.alignment == a.alignment && b.count == a.count && b.owned_count == a.owned_count);
        for (size_t n = 0; n < a.owned_count; ++n)
            CHECK(view->owned_offsets[type->first_owned + n] == a.owned_offsets[n] && b.owned_offsets[n] == a.owned_offsets[n]);
        for (size_t field = 0; field < a.field_count; ++field) {
            CHECK(b.fields[field].offset == a.fields[field].offset && b.fields[field].name_length == a.fields[field].name_length);
            if (a.kind == XRT_VALUE_TUPLE) {
                CHECK(!a.fields[field].name_length && !a.fields[field].name && !b.fields[field].name);
            } else {
                CHECK(a.fields[field].name_length && a.fields[field].name && b.fields[field].name);
                CHECK(!memcmp(b.fields[field].name, a.fields[field].name, a.fields[field].name_length));
            }
            CHECK(view->slots[type->first_field + field].type < id);
        }
        if (key.type == f.record) record_id = id;
        if (key.type == f.optional_record) optional_id = id;
        if (key.type == XR_LIR_ARRAY) arrays |= 1u << (a.kind - XRT_VALUE_ARRAY_I64);
        map |= a.kind == XRT_VALUE_MAP_STRING_I64;
        if (key.type == f.empty) CHECK(type->size == 1 && !type->owned_count && !type->field_count);
    }
    CHECK(record_id && optional_id && arrays == 15 && map);
    const XrtValuePlan *borrowed = NULL; MANAGED(xrt_value_image_get(bound, optional_id, &borrowed));
    XrtValuePlan *plan = (XrtValuePlan *)borrowed; CHECK(xrt_value_plan_retain(plan));
    CHECK(xrt_value_image_get(bound, 0, &borrowed) == XRT_MANAGED_ARGUMENT);
    fixture_drop(&f); xr_lir_value_image_destroy(image); CHECK(raw.audit.final == 1);
    xrt_value_image_drop(&bound); CHECK(!bound);
    XrtValuePlanSpec spec, child; MANAGED(xrt_value_plan_view(plan, &spec));
    MANAGED(xrt_value_plan_view(spec.nullable.element, &child));
    CHECK(spec.size == sizeof(OptionalRecord) && child.size == sizeof(Record) && child.owned_count == 2);
    CHECK(child.fields[1].name_length == 5 && !memcmp(child.fields[1].name, "label", 5));
    XrtBackingTypes types = {0}; XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(receiving.billing, &types)); MANAGED(xrt_managed_root_new(receiving.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 1, &frame)); MANAGED(xrt_string_backing_create(frame, 0, &types, "owned", 5, 0));
    XrtManagedHeader *header = NULL; MANAGED(xrt_managed_slot_borrow(frame, 0, &header));
    CHECK(xrt_managed_retain(header) && xrt_managed_retain(header));
    OptionalRecord source = {1, {true, header, {1, header}}}, destination;
    MANAGED(xrt_managed_root_destroy(&root)); xrt_backing_types_drop(&types); owner_drop(&receiving);
    CHECK(!receiving.audit.final && xr_signed_rc_read(&header->references) == 2);
    MANAGED(xrt_value_zero(plan, &destination)); MANAGED(xrt_value_copy_empty(plan, &source, &destination));
    CHECK(xr_signed_rc_read(&header->references) == 4); xrt_value_drop(plan, &source);
    CHECK(destination.tag && destination.payload.active && destination.payload.maybe.tag &&
        ((const XrtStringBacking *)destination.payload.label)->length == 5);
    xrt_value_drop(plan, &destination); xrt_value_plan_drop(plan); CHECK(receiving.audit.final == 1);
}
static void failures_and_empty(void) {
    Fixture f = fixture_new(); Owner raw; owner_new(&raw, SIZE_MAX);
    XrtBillingStats before = xrt_billing_owner_stats(raw.billing); XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_image_create(f.layouts, raw.billing, &image));
    size_t allocations = xrt_billing_owner_stats(raw.billing).allocations - before.allocations;
    CHECK(allocations == 2); XrLirValueImage *preserved = image;
    CHECK(xr_lir_value_image_create(f.layouts, raw.billing, &image) == XR_LIR_VALUE_LAYOUT_ARGUMENT && image == preserved);
    xr_lir_value_image_destroy(image); image = NULL;
    for (size_t allowed = 0; allowed < allocations; ++allowed) {
        xrt_billing_owner_fail_after(raw.billing, allowed);
        CHECK(xr_lir_value_image_create(f.layouts, raw.billing, &image) == XR_LIR_VALUE_LAYOUT_OOM && !image);
        XrtBillingStats after = xrt_billing_owner_stats(raw.billing);
        CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    }
    xrt_billing_owner_fail_after(raw.billing, SIZE_MAX); xrt_billing_owner_close(raw.billing);
    CHECK(xr_lir_value_image_create(f.layouts, raw.billing, &image) == XR_LIR_VALUE_LAYOUT_CLOSED && !image);
    owner_drop(&raw); CHECK(raw.audit.final == 1);
    owner_new(&raw, 1024);
    CHECK(xr_lir_value_image_create(f.layouts, raw.billing, &image) == XR_LIR_VALUE_LAYOUT_LIMIT && !image);
    owner_drop(&raw); CHECK(raw.audit.final == 1); fixture_drop(&f);
    XrLirModule *module = NULL; XrtBillingOwner *billing = NULL; XrLirValueLayouts *empty = NULL;
    LIR(xr_lir_module_create(NULL, &module)); LIR(xr_lir_module_finish(module, NULL));
    MANAGED(xrt_billing_owner_new(NULL, SIZE_MAX, &billing)); LAYOUT(xr_lir_value_layouts_create(module, NULL, 0, billing, &empty));
    xr_lir_module_destroy(module); xrt_billing_owner_close(billing); before = xrt_billing_owner_stats(billing);
    LAYOUT(xr_lir_value_image_create(empty, billing, &image)); CHECK(!image);
    const XrtValueImage *view = xr_lir_value_image_view(NULL); CHECK(!view->type_count && !view->types && !view->name_bytes);
    XrtValueImagePlans *bound = NULL; MANAGED(xrt_value_image_bind(billing, view, (XrtManagedLease){0}, &bound)); CHECK(!bound);
    CHECK(!xrt_value_image_count(bound));
    CHECK(xrt_billing_owner_stats(billing).allocations == before.allocations);
    xr_lir_value_layouts_destroy(empty); xrt_billing_owner_drop(billing);
}
static void deep_single_inventory(void) {
    XrLirModule *module = NULL; XrtBillingOwner *billing = NULL; XrLirValueLayouts *layouts = NULL;
    LIR(xr_lir_module_create(NULL, &module)); XrLirType type = XR_LIR_STRING;
    for (unsigned i = 0; i < 512; ++i) LIR(xr_lir_nullable_type(module, type, &type));
    LIR(xr_lir_module_finish(module, NULL)); MANAGED(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    XrLirValueLayoutKey key = {type, 0,0}; LAYOUT(xr_lir_value_layouts_create(module, &key, 1, billing, &layouts));
    XrLirValueImage *image = NULL; enumerated = 0; LAYOUT(xr_lir_value_image_create(layouts, billing, &image));
    const XrtValueImage *view = xr_lir_value_image_view(image); CHECK(enumerated == 513 && view->type_count == 513);
    for (uint32_t i = 1; i < view->type_count; ++i)
        CHECK(view->types[i].kind == XRT_VALUE_NULLABLE && view->types[i].nullable_element == i);
    xr_lir_module_destroy(module); xr_lir_value_layouts_destroy(layouts);
    XrtValueImagePlans *bound = NULL; MANAGED(xrt_value_image_bind(billing, view, (XrtManagedLease){0}, &bound));
    const XrtValuePlan *plan = NULL; MANAGED(xrt_value_image_get(bound, 513, &plan)); XrtValuePlanSpec spec;
    MANAGED(xrt_value_plan_view(plan, &spec)); CHECK(spec.owned_count == 1 && spec.size == 8u * 513u);
    xr_lir_value_image_destroy(image); xrt_value_image_drop(&bound);
    CHECK(xrt_billing_owner_stats(billing).blocks == 1); xrt_billing_owner_drop(billing);
    puts("raw value image: 513 rows use exactly 513 enumeration reads and earlier-only dependencies");
}
static void rejects_forged_display_closure(void) {
    XrtValueImageType types[] = {
        {.kind = XRT_VALUE_RECORD, .size = 1, .alignment = 1},
        {.kind = XRT_VALUE_TUPLE, .size = 1, .alignment = 1, .field_count = 1},
    };
    const XrtValueImageSlot fields[] = {{.type = 1}};
    const XrtValueImage image = {.types = types, .type_count = 2, .slots = fields, .slot_count = 1};
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrtValueImagePlans *bound = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &bound));
    xrt_value_image_drop(&bound);
    XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    types[1].flags = XRT_VALUE_INLINE_DISPLAY;
    CHECK(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT);
    CHECK(!bound && xrt_billing_owner_stats(owner.billing).allocations == before.allocations);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}
typedef struct ClassRow { int64_t id; XrtManagedHeader *name; } ClassRow;
static void class_values_follow_their_exact_owner(void) {
    static const char names[] = "idname";
    const size_t offsets[] = {0,offsetof(ClassRow,name)};
    const XrtValueImageSlot fields[] = {
        {1,0,offsetof(ClassRow,id),0,2}, {2,0,offsetof(ClassRow,name),2,4}
    };
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_I64,.size=sizeof(int64_t),.alignment=_Alignof(int64_t)},
        {.kind=XRT_VALUE_STRING,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(ClassRow),.alignment=_Alignof(ClassRow),
            .first_owned=1,.owned_count=1,.field_count=2},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=3},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=3}
    };
    XrtValueImage image = {.types=types,.type_count=5,.slots=fields,.slot_count=2,
        .owned_offsets=offsets,.owned_count=2,.names=names,.name_bytes=sizeof(names)-1};
    Owner owner; owner_new(&owner,SIZE_MAX);
    XrtValueImagePlans *bound = NULL;
    MANAGED(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&bound));
    XrtBoundClass box = {0}, unrelated = {0}, rejected = {0};
    MANAGED(xrt_value_image_class(bound,4,&box)); MANAGED(xrt_value_image_class(bound,5,&unrelated));
    CHECK(box.plan != unrelated.plan && box.ops != unrelated.ops);
    CHECK(xrt_value_image_class(bound,3,&rejected) == XRT_MANAGED_ARGUMENT);
    XrtBoundInlineArray array = {0};
    CHECK(xrt_value_image_inline_array(bound,4,&array) == XRT_MANAGED_ARGUMENT);
    XrtBackingTypes backings = {0}; XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(owner.billing,&backings));
    MANAGED(xrt_managed_root_new(owner.billing,&root));
    MANAGED(xrt_managed_frame_enter(root,2,&frame));
    MANAGED(xrt_string_backing_create(frame,0,&backings,"alive",5,0));
    XrtManagedHeader *text = NULL, *instance = NULL;
    MANAGED(xrt_managed_slot_borrow(frame,0,&text)); MANAGED(xrt_managed_slot_borrow(frame,1,&instance));
    const XrtValuePlan *field_plan = NULL; const void *field_bytes = NULL;
    CHECK(!instance && xrt_class_field_borrow(instance,box.plan,0,&field_plan,&field_bytes) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_class_create(frame,1,box.ops,NULL) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_class_create(frame,1,box.ops,&(ClassRow){42,NULL}) == XRT_MANAGED_ARGUMENT);
    ClassRow row = {42,text};
    XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    xrt_billing_owner_fail_after(owner.billing,0);
    CHECK(xrt_class_create(frame,1,box.ops,&row) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing,SIZE_MAX);
    atomic_store(&text->references,INT32_MAX);
    CHECK(xrt_class_create(frame,1,box.ops,&row) == XRT_MANAGED_REFCOUNT);
    atomic_store(&text->references,1);
    XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
    CHECK(before.blocks == after.blocks && before.bytes == after.bytes);
    MANAGED(xrt_managed_slot_borrow(frame,1,&instance)); CHECK(!instance);
    MANAGED(xrt_class_create(frame,1,box.ops,&row));
    MANAGED(xrt_managed_slot_borrow(frame,1,&instance)); CHECK(instance && xrt_managed_retain(instance));
    CHECK(xrt_class_field_borrow(instance,unrelated.plan,0,&field_plan,&field_bytes) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_class_field_borrow(instance,box.plan,2,&field_plan,&field_bytes) == XRT_MANAGED_BOUNDS);
    const XrtValuePlan *live_plan = box.plan; /* Retained by the owning Header's Ops. */
    MANAGED(xrt_managed_root_destroy(&root)); xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&bound); owner_drop(&owner); CHECK(!owner.audit.final);
    MANAGED(xrt_class_field_borrow(instance,live_plan,0,&field_plan,&field_bytes));
    CHECK(*(const int64_t *)field_bytes == 42);
    field_plan = NULL; field_bytes = NULL;
    MANAGED(xrt_class_field_borrow(instance,live_plan,1,&field_plan,&field_bytes));
    XrtManagedHeader *kept = NULL;
    MANAGED(xrt_value_copy_empty(field_plan,field_bytes,&kept));
    xrt_managed_drop(instance); CHECK(!owner.audit.final);
    const XrtStringBacking *live = (const XrtStringBacking *)kept;
    CHECK(live->length == 5 && !memcmp(live->bytes,"alive",5));
    xrt_managed_drop(kept); CHECK(owner.audit.final == 1);
}
static void class_arrays_keep_their_exact_backing(void) {
    const size_t offset = 0;
    const XrtValueImageSlot field = {.type=1,.name_length=5};
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_ARRAY_I64,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=2}
    };
    const XrtValueImage image = {.types=types,.type_count=3,.slots=&field,.slot_count=1,
        .owned_offsets=&offset,.owned_count=1,.names="items",.name_bytes=5};
    Owner owner; owner_new(&owner,SIZE_MAX);
    XrtValueImagePlans *bound=NULL, *different_program=NULL;
    MANAGED(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&bound));
    MANAGED(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&different_program));
    XrtBoundClass holder={0}, other={0};
    MANAGED(xrt_value_image_class(bound,3,&holder)); MANAGED(xrt_value_image_class(different_program,3,&other));
    XrtBackingTypes backings={0}; XrtManagedRoot *root=NULL; XrtManagedFrame *frame=NULL;
    MANAGED(xrt_backing_types_init(owner.billing,&backings));
    MANAGED(xrt_managed_root_new(owner.billing,&root)); MANAGED(xrt_managed_frame_enter(root,3,&frame));
    const int64_t data[2]={3,7}; const uint64_t unrelated[2]={3,7};
    MANAGED(xrt_array_backing_i64_create(frame,0,&backings,data,2,2));
    MANAGED(xrt_array_backing_u64_create(frame,1,&backings,unrelated,2,2));
    XrtManagedHeader *array=NULL, *wrong=NULL, *instance=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,0,&array)); MANAGED(xrt_managed_slot_borrow(frame,1,&wrong));
    XrtBillingStats before=xrt_billing_owner_stats(owner.billing);
    CHECK(xrt_class_create(frame,2,holder.ops,&wrong)==XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(owner.billing,0);
    CHECK(xrt_class_create(frame,2,holder.ops,&array)==XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing,SIZE_MAX);
    XrtBillingStats after=xrt_billing_owner_stats(owner.billing);
    CHECK(after.bytes==before.bytes && after.blocks==before.blocks && xr_signed_rc_read(&array->references)==1);
    MANAGED(xrt_managed_slot_borrow(frame,2,&instance)); CHECK(!instance);
    MANAGED(xrt_class_create(frame,2,holder.ops,&array));
    MANAGED(xrt_managed_slot_borrow(frame,2,&instance));
    const XrtValuePlan *plan=NULL;
    const void *payload=NULL;
    CHECK(xrt_class_field_borrow(instance,other.plan,0,&plan,&payload)==XRT_MANAGED_ARGUMENT);
    MANAGED(xrt_class_field_borrow(instance,holder.plan,0,&plan,&payload));
    XrtManagedHeader *kept=NULL;
    MANAGED(xrt_value_copy_empty(plan,payload,&kept)); CHECK(kept==array);
    MANAGED(xrt_managed_root_destroy(&root)); xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&bound); xrt_value_image_drop(&different_program); owner_drop(&owner);
    CHECK(!owner.audit.final);
    CHECK(((const XrtArrayBacking *)kept)->length==2);
    CHECK(!memcmp(((const XrtArrayBacking *)kept)->elements,data,sizeof(data)));
    xrt_managed_drop(kept); CHECK(owner.audit.final==1);
}
static void class_array_update_failure_preserves_the_field(bool byte_array) {
    const size_t offset=0;
    const XrtValueImageSlot field={.type=1,.flags=XRT_VALUE_FIELD_MUTABLE,.name_length=5};
    const XrtValueImageType types[]={
        {.kind=byte_array ? XRT_VALUE_ARRAY_U8 : XRT_VALUE_ARRAY_I64,
            .size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=2}
    };
    const XrtValueImage image={.types=types,.type_count=3,.slots=&field,.slot_count=1,
        .owned_offsets=&offset,.owned_count=1,.names="items",.name_bytes=5};
    Owner owner; owner_new(&owner,SIZE_MAX);
    XrtValueImagePlans *bound=NULL;
    MANAGED(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&bound));
    XrtBoundClass holder={0}; MANAGED(xrt_value_image_class(bound,3,&holder));
    XrtBackingTypes backings={0}; XrtManagedRoot *root=NULL; XrtManagedFrame *frame=NULL;
    MANAGED(xrt_backing_types_init(owner.billing,&backings));
    MANAGED(xrt_managed_root_new(owner.billing,&root)); MANAGED(xrt_managed_frame_enter(root,6,&frame));
    const int64_t item=3;
    const uint8_t byte=3;
    MANAGED(xrt_array_backing_i64_create(frame,byte_array ? 5 : 0,&backings,&item,1,1));
    MANAGED(xrt_array_backing_u8_create(frame,byte_array ? 0 : 5,&backings,&byte,1,1));
    XrtManagedHeader *old=NULL,*instance=NULL,*read=NULL,*work=NULL,*wrong=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,0,&old));
    MANAGED(xrt_managed_slot_borrow(frame,5,&wrong));
    CHECK(xrt_class_create(frame,1,holder.ops,&wrong)==XRT_MANAGED_ARGUMENT);
    MANAGED(xrt_class_create(frame,1,holder.ops,&old));
    MANAGED(xrt_managed_slot_borrow(frame,1,&instance));
    const XrtClassFieldAccess access={instance,holder.plan,0};
    MANAGED(xrt_class_array_field_copy(&access,frame,2));
    const int64_t appended = byte_array ? UINT8_MAX : -7;
    XrtBillingStats before=xrt_billing_owner_stats(owner.billing);
    CHECK(xrt_class_array_field_replace(&access,wrong)==XRT_MANAGED_ARGUMENT);
    if (byte_array) {
        CHECK(xrt_class_array_field_push(&access,frame,3,&backings,-1)==XRT_MANAGED_ARGUMENT);
        CHECK(xrt_class_array_field_push(&access,frame,3,&backings,256)==XRT_MANAGED_ARGUMENT);
        CHECK(xrt_class_array_field_set_i64(&access,frame,3,&backings,0,-7)==XRT_MANAGED_ARGUMENT);
    } else {
        CHECK(xrt_class_array_field_set_i64(&access,frame,3,&backings,-1,-7)==XRT_MANAGED_BOUNDS);
        CHECK(xrt_class_array_field_set_i64(&access,frame,3,&backings,1,-7)==XRT_MANAGED_BOUNDS);
    }
    xrt_billing_owner_fail_after(owner.billing,0);
    CHECK(xrt_class_array_field_push(&access,frame,3,&backings,appended)==XRT_MANAGED_OOM);
    if (!byte_array)
        CHECK(xrt_class_array_field_set_i64(&access,frame,3,&backings,0,-7)==XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing,SIZE_MAX);
    XrtBillingStats after=xrt_billing_owner_stats(owner.billing);
    CHECK(after.bytes==before.bytes && after.blocks==before.blocks);
    MANAGED(xrt_managed_slot_borrow(frame,3,&work)); CHECK(!work);
    MANAGED(xrt_class_array_field_copy(&access,frame,4));
    MANAGED(xrt_managed_slot_borrow(frame,4,&read)); CHECK(read==old);
    MANAGED(xrt_class_array_field_push(&access,frame,3,&backings,appended));
    MANAGED(xrt_class_array_field_copy(&access,frame,4));
    read=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,4,&read)); CHECK(read!=old);
    CHECK(((const XrtArrayBacking *)old)->length==1 && ((const XrtArrayBacking *)read)->length==2);
    const uint8_t expected_bytes[]={3,UINT8_MAX};
    const int64_t expected_i64[]={3,-7};
    CHECK(!(byte_array ? memcmp(((const XrtArrayBacking *)read)->elements,expected_bytes,sizeof(expected_bytes)) :
        memcmp(((const XrtArrayBacking *)read)->elements,expected_i64,sizeof(expected_i64))));
    MANAGED(xrt_class_array_field_replace(&access,old));
    MANAGED(xrt_class_array_field_copy(&access,frame,4));
    read=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,4,&read)); CHECK(read==old);
    if (!byte_array) {
        MANAGED(xrt_class_array_field_set_i64(&access,frame,3,&backings,0,appended));
        MANAGED(xrt_class_array_field_copy(&access,frame,4));
        read=NULL;
        MANAGED(xrt_managed_slot_borrow(frame,4,&read)); CHECK(read!=old);
        const XrtArrayBacking *changed = (const XrtArrayBacking *)read;
        CHECK(changed->length==1 && !memcmp(changed->elements,&appended,sizeof(appended)));
        CHECK(!memcmp(((const XrtArrayBacking *)old)->elements,&item,sizeof(item)));
        MANAGED(xrt_managed_slot_borrow(frame,3,&work)); CHECK(!work);
    }
    MANAGED(xrt_managed_root_destroy(&root)); xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&bound); owner_drop(&owner); CHECK(owner.audit.final==1);
}
static void class_f64_array_writes_preserve_snapshots(void) {
    const size_t offset = 0;
    const XrtValueImageSlot field = {.type=1,.flags=XRT_VALUE_FIELD_MUTABLE,.name_length=5};
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_ARRAY_F64,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=2}
    };
    const XrtValueImage image = {.types=types,.type_count=3,.slots=&field,.slot_count=1,
        .owned_offsets=&offset,.owned_count=1,.names="items",.name_bytes=5};
    Owner owner;
    owner_new(&owner,SIZE_MAX);
    XrtValueImagePlans *bound=NULL;
    XrtBoundClass holder={0};
    XrtBackingTypes backings={0};
    XrtManagedRoot *root=NULL;
    XrtManagedFrame *frame=NULL;
    MANAGED(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&bound));
    MANAGED(xrt_value_image_class(bound,3,&holder));
    MANAGED(xrt_backing_types_init(owner.billing,&backings));
    MANAGED(xrt_managed_root_new(owner.billing,&root));
    MANAGED(xrt_managed_frame_enter(root,4,&frame));
    const double initial = -0.0;
    const uint64_t payload = UINT64_C(0x7ff8000000000123);
    double value;
    memcpy(&value,&payload,sizeof(value));
    MANAGED(xrt_array_backing_f64_create(frame,0,&backings,&initial,1,1));
    XrtManagedHeader *old=NULL, *instance=NULL, *current=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,0,&old));
    MANAGED(xrt_class_create(frame,1,holder.ops,&old));
    MANAGED(xrt_managed_slot_borrow(frame,1,&instance));
    const XrtClassFieldAccess access = {instance,holder.plan,0};
    const XrtBillingStats before=xrt_billing_owner_stats(owner.billing);
    CHECK(xrt_class_array_field_set_i64(&access,frame,2,&backings,0,1)==XRT_MANAGED_ARGUMENT);
    CHECK(xrt_class_array_field_set_f64(&access,frame,2,&backings,-1,value)==XRT_MANAGED_BOUNDS);
    CHECK(xrt_class_array_field_set_f64(&access,frame,2,&backings,1,value)==XRT_MANAGED_BOUNDS);
    xrt_billing_owner_fail_after(owner.billing,0);
    CHECK(xrt_class_array_field_set_f64(&access,frame,2,&backings,0,value)==XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing,SIZE_MAX);
    const XrtBillingStats after=xrt_billing_owner_stats(owner.billing);
    CHECK(before.bytes==after.bytes && before.blocks==after.blocks);
    MANAGED(xrt_class_array_field_copy(&access,frame,3));
    MANAGED(xrt_managed_slot_borrow(frame,3,&current));
    CHECK(current==old);
    MANAGED(xrt_class_array_field_set_f64(&access,frame,2,&backings,0,value));
    MANAGED(xrt_class_array_field_copy(&access,frame,3));
    current=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,3,&current));
    CHECK(current!=old);
    CHECK(!memcmp(((const XrtArrayBacking *)current)->elements,&payload,sizeof(payload)));
    CHECK(!memcmp(((const XrtArrayBacking *)old)->elements,&initial,sizeof(initial)));
    XrtManagedHeader *work=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,2,&work));
    CHECK(!work);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&bound);
    owner_drop(&owner);
    CHECK(owner.audit.final==1);
}
static void class_string_array_set_preserves_owners(void) {
    const size_t offset = 0;
    const XrtValueImageSlot field = {.type=1,.flags=XRT_VALUE_FIELD_MUTABLE,.name_length=5};
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_ARRAY_STRING,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=2}
    };
    const XrtValueImage image = {.types=types,.type_count=3,.slots=&field,.slot_count=1,
        .owned_offsets=&offset,.owned_count=1,.names="items",.name_bytes=5};
    Owner owner; owner_new(&owner, SIZE_MAX);
    XrtValueImagePlans *bound = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &bound));
    XrtBoundClass holder = {0};
    MANAGED(xrt_value_image_class(bound, 3, &holder));

    XrtBackingTypes backings = {0};
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(owner.billing, &backings));
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 7, &frame));
    MANAGED(xrt_string_backing_create(frame, 0, &backings, "old", 3, 0));
    MANAGED(xrt_string_backing_create(frame, 1, &backings, "new", 3, 0));
    XrtManagedHeader *old_item = NULL, *incoming = NULL, *original = NULL, *instance = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &old_item));
    MANAGED(xrt_managed_slot_borrow(frame, 1, &incoming));
    XrtStringBacking *items[] = {(XrtStringBacking *)old_item};
    MANAGED(xrt_array_backing_string_create(frame, 2, &backings, items, 1, 1));
    MANAGED(xrt_managed_slot_borrow(frame, 2, &original));
    MANAGED(xrt_class_create(frame, 3, holder.ops, &original));
    MANAGED(xrt_managed_slot_borrow(frame, 3, &instance));
    const XrtClassFieldAccess access = {instance, holder.plan, 0};
    MANAGED(xrt_class_array_field_copy(&access, frame, 4));

    const XrtStringBacking *replacement = (const XrtStringBacking *)incoming;
    XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    int32_t old_refs = xr_signed_rc_read(&old_item->references);
    int32_t incoming_refs = xr_signed_rc_read(&incoming->references);
    CHECK(xrt_class_array_field_set_string(&access, frame, 5, &backings, -1, replacement) == XRT_MANAGED_BOUNDS);
    xrt_billing_owner_fail_after(owner.billing, 0);
    CHECK(xrt_class_array_field_set_string(&access, frame, 5, &backings, 0, replacement) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    CHECK(xr_signed_rc_read(&old_item->references) == old_refs &&
        xr_signed_rc_read(&incoming->references) == incoming_refs);
    MANAGED(xrt_class_array_field_copy(&access, frame, 6));
    XrtManagedHeader *current = NULL, *work = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 6, &current)); CHECK(current == original);
    MANAGED(xrt_managed_slot_borrow(frame, 5, &work)); CHECK(!work);

    MANAGED(xrt_class_array_field_set_string(&access, frame, 5, &backings, 0, replacement));
    MANAGED(xrt_class_array_field_copy(&access, frame, 6));
    current = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 6, &current)); CHECK(current != original);
    const XrtArrayBacking *snapshot = (const XrtArrayBacking *)original;
    CHECK(snapshot->length == 1 && !memcmp(snapshot->elements, &old_item, sizeof(old_item)));
    MANAGED(xrt_managed_slot_drop(frame, 6));
    MANAGED(xrt_managed_slot_drop(frame, 1));
    /* The field is the sole owner of the Array and its replacement String.
     * The live field backs this self-assignment borrow through the update. */
    MANAGED(xrt_class_array_field_set_string(&access, frame, 5, &backings, 0, replacement));
    MANAGED(xrt_class_array_field_copy(&access, frame, 6));
    XrtManagedHeader *read = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 6, &read)); CHECK(read == current);
    const XrtArrayBacking *updated = (const XrtArrayBacking *)read;
    CHECK(updated->length == 1 && !memcmp(updated->elements, &incoming, sizeof(incoming)));
    CHECK(xr_signed_rc_read(&incoming->references) == 1 && !memcmp(replacement->bytes, "new", 3));
    MANAGED(xrt_managed_slot_borrow(frame, 5, &work)); CHECK(!work);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&bound);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void derived_classes_keep_concrete_identity(void) {
    const size_t offset = 0;
    XrtValueImageType types[] = {
        {.kind=XRT_VALUE_I64,.size=8,.alignment=8},
        {.kind=XRT_VALUE_RECORD,.size=8,.alignment=8,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=8,.alignment=8,.owned_count=1,.element=2},
        {.kind=XRT_VALUE_RECORD,.size=32,.alignment=32,.first_field=1,.field_count=2},
        {.kind=XRT_VALUE_CLASS,.size=8,.alignment=8,.owned_count=1,.element=4,.class_parent=3}
    };
    XrtValueImageSlot fields[] = {{1,0,0,0,2},{1,0,0,0,2},{1,0,8,2,3}};
    const XrtValueImage image = {.types=types,.type_count=5,.slots=fields,.slot_count=3,
        .owned_offsets=&offset,.owned_count=1,.names="idage",.name_bytes=5};
    Owner owner; owner_new(&owner,SIZE_MAX);
    XrtValueImagePlans *bound=NULL;
    XrtBillingStats before=xrt_billing_owner_stats(owner.billing);
    fields[0].name_offset=2; fields[0].name_length=3;
    CHECK(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&bound)==XRT_MANAGED_ARGUMENT && !bound);
    fields[0]=(XrtValueImageSlot){.type=1,.name_length=2};
    types[4].class_parent=2;
    CHECK(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&bound)==XRT_MANAGED_ARGUMENT && !bound);
    types[4].class_parent=3;
    XrtBillingStats after=xrt_billing_owner_stats(owner.billing);
    CHECK(before.bytes==after.bytes && before.blocks==after.blocks);
    MANAGED(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&bound));
    XrtBoundClass base={0}, derived={0};
    MANAGED(xrt_value_image_class(bound,3,&base)); MANAGED(xrt_value_image_class(bound,5,&derived));
    XrtValuePlanSpec spec;
    MANAGED(xrt_value_plan_view(derived.plan,&spec)); CHECK(spec.class_parent==base.plan);
    XrtManagedRoot *root=NULL; XrtManagedFrame *frame=NULL;
    MANAGED(xrt_managed_root_new(owner.billing,&root)); MANAGED(xrt_managed_frame_enter(root,1,&frame));
    _Alignas(32) const int64_t row[4]={42,73};
    MANAGED(xrt_class_create(frame,0,derived.ops,row));
    XrtManagedHeader *instance=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,0,&instance));
    const XrtValuePlan *type=NULL;
    const void *bytes=NULL;
    MANAGED(xrt_class_field_borrow(instance,base.plan,0,&type,&bytes));
    CHECK(*(const int64_t *)bytes==42);
    const XrtValuePlan *visible_type=NULL;
    const void *visible_bytes=NULL;
    MANAGED(xrt_class_field_borrow(instance,derived.plan,0,&visible_type,&visible_bytes));
    CHECK(visible_type==type && visible_bytes==bytes);
    type=NULL; bytes=NULL;
    CHECK(xrt_class_field_borrow(instance,base.plan,1,&type,&bytes)==XRT_MANAGED_BOUNDS);
    CHECK(!type && !bytes);
    MANAGED(xrt_class_field_borrow(instance,derived.plan,1,&type,&bytes));
    CHECK(*(const int64_t *)bytes==73);
    MANAGED(xrt_managed_root_destroy(&root)); xrt_value_image_drop(&bound); owner_drop(&owner);
    CHECK(owner.audit.final==1);
}
static void nested_classes_keep_exact_owner_plans(void) {
    const size_t offset = 0;
    const XrtValueImageSlot field = {.type=2,.name_length=5};
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=1},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=3},
    };
    const XrtValueImage image = {.types=types,.type_count=4,.slots=&field,.slot_count=1,
        .owned_offsets=&offset,.owned_count=1,.names="child",.name_bytes=5};
    Owner owner; owner_new(&owner,SIZE_MAX);
    XrtValueImagePlans *bound=NULL, *different_program=NULL;
    MANAGED(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&bound));
    MANAGED(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&different_program));
    XrtBoundClass child={0}, different={0}, parent={0};
    MANAGED(xrt_value_image_class(bound,2,&child));
    MANAGED(xrt_value_image_class(different_program,2,&different));
    MANAGED(xrt_value_image_class(bound,4,&parent));
    XrtManagedRoot *root=NULL; XrtManagedFrame *frame=NULL;
    MANAGED(xrt_managed_root_new(owner.billing,&root)); MANAGED(xrt_managed_frame_enter(root,3,&frame));
    const unsigned char empty=0;
    MANAGED(xrt_class_create(frame,0,child.ops,&empty));
    MANAGED(xrt_class_create(frame,1,different.ops,&empty));
    XrtManagedHeader *expected=NULL,*wrong=NULL,*instance=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,0,&expected));
    MANAGED(xrt_managed_slot_borrow(frame,1,&wrong));
    XrtBillingStats before=xrt_billing_owner_stats(owner.billing);
    CHECK(xrt_class_create(frame,2,parent.ops,&wrong)==XRT_MANAGED_ARGUMENT);
    XrtBillingStats after=xrt_billing_owner_stats(owner.billing);
    CHECK(before.bytes==after.bytes && before.blocks==after.blocks && xr_signed_rc_read(&wrong->references)==1);
    MANAGED(xrt_managed_slot_borrow(frame,2,&instance)); CHECK(!instance);
    MANAGED(xrt_class_create(frame,2,parent.ops,&expected));
    MANAGED(xrt_managed_slot_borrow(frame,2,&instance));
    const XrtValuePlan *type=NULL;
    const void *payload=NULL;
    MANAGED(xrt_class_field_borrow(instance,parent.plan,0,&type,&payload)); CHECK(type==child.plan);
    XrtManagedHeader *kept=NULL;
    MANAGED(xrt_value_copy_empty(type,payload,&kept)); CHECK(kept==expected);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_value_image_drop(&bound); xrt_value_image_drop(&different_program); owner_drop(&owner);
    CHECK(!owner.audit.final && xrt_class_backing_matches(kept,type));
    xrt_managed_drop(kept); CHECK(owner.audit.final==1);
}
static void nested_class_owners_are_checked_before_publication(void) {
    typedef struct Pair { XrtManagedHeader *array, *text; } Pair;
    typedef struct OptionalPair { uint8_t tag; Pair payload; } OptionalPair;
    typedef struct Row { OptionalPair optional; XrtManagedHeader *required; } Row;
    const size_t offsets[] = {0,offsetof(Pair,text),
        offsetof(OptionalPair,payload)+offsetof(Pair,text),offsetof(Row,required)};
    const XrtValueImageSlot fields[] = {
        {.type=1},{.type=2,.offset=offsetof(Pair,text)},
        {.type=4},{.type=2,.offset=offsetof(Row,required)},
        {.type=5,.name_length=3}
    };
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_ARRAY_I64,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_STRING,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_TUPLE,.size=sizeof(Pair),.alignment=_Alignof(Pair),.owned_count=2,.field_count=2},
        {.kind=XRT_VALUE_NULLABLE,.size=sizeof(OptionalPair),.alignment=_Alignof(OptionalPair),
            .first_owned=1,.owned_count=2,.nullable_element=3,.nullable_payload=offsetof(OptionalPair,payload)},
        {.kind=XRT_VALUE_TUPLE,.size=sizeof(Row),.alignment=_Alignof(Row),
            .first_owned=1,.owned_count=3,.first_field=2,.field_count=2},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(Row),.alignment=_Alignof(Row),
            .first_owned=1,.owned_count=3,.first_field=4,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=6}
    };
    const XrtValueImage image = {.types=types,.type_count=7,.slots=fields,.slot_count=5,
        .owned_offsets=offsets,.owned_count=4,.names="row",.name_bytes=3};
    Owner owner; owner_new(&owner,SIZE_MAX);
    XrtValueImagePlans *bound=NULL;
    MANAGED(xrt_value_image_bind(owner.billing,&image,(XrtManagedLease){0},&bound));
    XrtBoundClass type={0};
    MANAGED(xrt_value_image_class(bound,7,&type));
    XrtBackingTypes backings={0}; XrtManagedRoot *root=NULL; XrtManagedFrame *frame=NULL;
    MANAGED(xrt_backing_types_init(owner.billing,&backings));
    MANAGED(xrt_managed_root_new(owner.billing,&root)); MANAGED(xrt_managed_frame_enter(root,4,&frame));
    const int64_t data[]={42}; const uint64_t unrelated[]={42};
    MANAGED(xrt_array_backing_i64_create(frame,0,&backings,data,1,1));
    MANAGED(xrt_array_backing_u64_create(frame,1,&backings,unrelated,1,1));
    MANAGED(xrt_string_backing_create(frame,2,&backings,"ready",5,0));
    XrtManagedHeader *array=NULL, *wrong=NULL, *text=NULL, *old=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,0,&array)); MANAGED(xrt_managed_slot_borrow(frame,1,&wrong));
    MANAGED(xrt_managed_slot_borrow(frame,2,&text));
    Row row={.required=text};
    MANAGED(xrt_class_create(frame,3,type.ops,&row)); MANAGED(xrt_managed_slot_borrow(frame,3,&old));
    XrtBillingStats before=xrt_billing_owner_stats(owner.billing);
    int32_t text_refs=xr_signed_rc_read(&text->references);
    Row rejected[]={
        {{1,{wrong,text}},text}, {{1,{array,NULL}},text}, {{1,{NULL,text}},text},
        {{0,{NULL,text}},text}, {{0,{array,NULL}},text}, {{0,{NULL,NULL}},NULL}, {{2,{NULL,NULL}},text}
    };
    for (size_t i=0;i<sizeof(rejected)/sizeof(*rejected);++i)
        CHECK(xrt_class_create(frame,3,type.ops,&rejected[i])==XRT_MANAGED_ARGUMENT);
    row.optional=(OptionalPair){1,{array,text}};
    xrt_billing_owner_fail_after(owner.billing,0);
    CHECK(xrt_class_create(frame,3,type.ops,&row)==XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing,SIZE_MAX);
    XrtBillingStats after=xrt_billing_owner_stats(owner.billing);
    CHECK(after.blocks==before.blocks && after.bytes==before.bytes);
    CHECK(xr_signed_rc_read(&array->references)==1 && xr_signed_rc_read(&text->references)==text_refs);
    XrtManagedHeader *current=NULL;
    MANAGED(xrt_managed_slot_borrow(frame,3,&current)); CHECK(current==old);
    MANAGED(xrt_class_create(frame,3,type.ops,&row));
    current=NULL; MANAGED(xrt_managed_slot_borrow(frame,3,&current)); CHECK(current);
    const XrtValuePlan *check=NULL; const void *payload=NULL;
    MANAGED(xrt_class_field_borrow(current,type.plan,0,&check,&payload));
    const Row *published=payload;
    CHECK(published->optional.tag==1 && published->optional.payload.array==array &&
        published->optional.payload.text==text && published->required==text);
    MANAGED(xrt_managed_root_destroy(&root)); xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&bound); owner_drop(&owner); CHECK(owner.audit.final==1);
}
typedef struct OptionalMap { uint8_t tag; XrtManagedHeader *payload; } OptionalMap;
typedef struct MapRecord { XrtManagedHeader *required; OptionalMap selected; } MapRecord;

static void verify_map_tuple_owners(XrtBillingOwner *billing, const XrtValuePlan *field,
    XrtManagedHeader *actual, XrtManagedHeader *wrong) {
    XrtValuePlanSpec layout;
    MANAGED(xrt_value_plan_view(field, &layout));
    const XrtValueSlotSpec slot = {.type=field};
    const XrtValuePlanSpec tuple_spec = {.kind=XRT_VALUE_TUPLE,.size=layout.size,.alignment=layout.alignment,
        .owned_count=layout.owned_count,.owned_offsets=layout.owned_offsets,.fields=&slot,.field_count=1};
    XrtValuePlan *tuple = NULL;
    MANAGED(xrt_value_plan_new(billing, &tuple_spec, &tuple));
    if (layout.kind == XRT_VALUE_NULLABLE) {
        OptionalMap source = {1, wrong}, target = {0};
        CHECK(xrt_value_copy_empty(tuple, &source, &target) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_move_empty(tuple, &source, &target) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_publish(tuple, &source, billing) == XRT_MANAGED_ARGUMENT);
        CHECK(source.tag == 1 && source.payload == wrong && !target.tag && !target.payload &&
            xr_signed_rc_read(&wrong->references) == 1);
        source.payload = actual;
        MANAGED(xrt_value_copy_empty(tuple, &source, &target));
        MANAGED(xrt_value_publish(tuple, &target, billing));
        CHECK(target.tag == 1 && target.payload == actual && xr_signed_rc_read(&actual->references) == -2);
        xrt_value_drop(tuple, &target);
    } else {
        XrtManagedHeader *wrong_source = wrong, *target = NULL;
        CHECK(xrt_value_copy_empty(tuple, &wrong_source, &target) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_move_empty(tuple, &wrong_source, &target) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_publish(tuple, &wrong_source, billing) == XRT_MANAGED_ARGUMENT);
        CHECK(wrong_source == wrong && !target && xr_signed_rc_read(&wrong->references) == 1);
        XrtManagedHeader *moved = NULL;
        MANAGED(xrt_value_copy_empty(tuple, &actual, &target));
        MANAGED(xrt_value_move_empty(tuple, &target, &moved));
        MANAGED(xrt_value_publish(tuple, &moved, billing));
        CHECK(!target && moved == actual && xr_signed_rc_read(&actual->references) == -2);
        xrt_value_drop(tuple, &moved);
    }
    CHECK(xr_signed_rc_read(&actual->references) == -1);
    xrt_value_plan_drop(tuple);
}

static void verify_readonly_map_class_owner(XrtBillingOwner *billing, XrLirType family, XrtValueKind expected,
    XrtManagedHeader *actual, XrtManagedHeader *wrong) {
    const XrLirRecordIdentity identity = {.module="tests.lir.value_image",
        .module_length=sizeof("tests.lir.value_image")-1,.name="WritableRateTable",.name_length=17};
    const int shapes = family == XR_LIR_MAP_STRING_BOOL ? 1 : 2;
    for (int wrapped = 0; wrapped < shapes; ++wrapped) {
        XrLirModule *module = NULL;
        XrLirType row, rejected = XR_LIR_TYPE_INVALID, field = family;
        LIR(xr_lir_module_create(NULL, &module));
        if (wrapped) LIR(xr_lir_nullable_type(module, field, &field));
        const XrLirRecordField mutable_map = {"rates", 5, field, XR_LIR_RECORD_MUTABLE, 0};
        LIR(xr_lir_record_type(module, &identity, &mutable_map, 1, &row));
        CHECK(xr_lir_internal_class_type(module, row, XR_LIR_TYPE_INVALID, &rejected) == XR_LIR_INVALID_ARGUMENT);
        CHECK(rejected == XR_LIR_TYPE_INVALID);
        xr_lir_module_destroy(module);
    }

    const size_t offsets[] = {0, offsetof(OptionalMap, payload), 0,
        offsetof(MapRecord, selected) + offsetof(OptionalMap, payload)};
    XrtValueImageSlot slots[] = {{.type=1,.name_length=8},
        {.type=2,.offset=offsetof(MapRecord, selected),.name_offset=8,.name_length=8}};
    const XrtValueImageType types[] = {
        {.kind=expected,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_NULLABLE,.size=sizeof(OptionalMap),.alignment=_Alignof(OptionalMap),.first_owned=1,
            .owned_count=1,.nullable_element=1,.nullable_payload=offsetof(OptionalMap, payload)},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(MapRecord),.alignment=_Alignof(MapRecord),.first_owned=2,
            .owned_count=2,.field_count=2},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=3}
    };
    const XrtValueImage image = {.types=types,.type_count=4,.slots=slots,.slot_count=2,
        .owned_offsets=offsets,.owned_count=4,.names="requiredselected",.name_bytes=16};
    XrtValueImagePlans *bound = NULL;
    for (size_t i = 0; i < 2; ++i) {
        slots[i].flags = XRT_VALUE_FIELD_MUTABLE;
        CHECK(xrt_value_image_bind(billing, &image, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT && !bound);
        slots[i].flags = 0;
    }
    MANAGED(xrt_value_image_bind(billing, &image, (XrtManagedLease){0}, &bound));
    XrtBoundClass type = {0};
    MANAGED(xrt_value_image_class(bound, 4, &type));
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_managed_root_new(billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 1, &frame));
    MapRecord value = {.required=actual};
    MANAGED(xrt_class_create(frame, 0, type.ops, &value));
    XrtManagedHeader *instance = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &instance));
    CHECK(instance && xr_signed_rc_read(&actual->references) == -2);

    XrtBillingStats before = xrt_billing_owner_stats(billing);
    const MapRecord wrong_sources[] = {
        {wrong, {0, NULL}}, {actual, {0, actual}}, {actual, {1, wrong}}, {actual, {1, NULL}}, {actual, {2, actual}}
    };
    for (size_t i = 0; i < sizeof(wrong_sources) / sizeof(*wrong_sources); ++i)
        CHECK(xrt_class_create(frame, 0, type.ops, &wrong_sources[i]) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_class_scalar_field_write(instance, type.plan, 0, &actual, sizeof(actual)) == XRT_MANAGED_ARGUMENT);
    value.selected = (OptionalMap){1, actual};
    CHECK(xrt_class_scalar_field_write(instance, type.plan, 1, &value.selected, sizeof(value.selected)) == XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_class_create(frame, 0, type.ops, &value) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    XrtManagedHeader *current = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &current));
    CHECK(current == instance && xr_signed_rc_read(&wrong->references) == 1);
    CHECK(before.blocks == after.blocks && before.bytes == after.bytes);
    const XrtValuePlan *field = NULL;
    const void *bytes = NULL;
    MANAGED(xrt_class_field_borrow(current, type.plan, 0, &field, &bytes));
    XrtValuePlanSpec shape = {0};
    MANAGED(xrt_value_plan_view(field, &shape));
    CHECK(shape.kind == expected && *(XrtManagedHeader *const *)bytes == actual &&
        xr_signed_rc_read(&actual->references) == -2);
    field = NULL; bytes = NULL;
    MANAGED(xrt_class_field_borrow(current, type.plan, 1, &field, &bytes));
    CHECK(!((const OptionalMap *)bytes)->tag && !((const OptionalMap *)bytes)->payload);

    MANAGED(xrt_class_create(frame, 0, type.ops, &value));
    current = NULL; field = NULL; bytes = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &current));
    MANAGED(xrt_class_field_borrow(current, type.plan, 1, &field, &bytes));
    OptionalMap kept = {0};
    MANAGED(xrt_value_copy_empty(field, bytes, &kept));
    CHECK(kept.tag == 1 && kept.payload == actual && xr_signed_rc_read(&actual->references) == -4);
    MANAGED(xrt_managed_root_destroy(&root));
    CHECK(xr_signed_rc_read(&actual->references) == -2);
    xrt_value_drop(field, &kept);
    CHECK(xr_signed_rc_read(&actual->references) == -1);
    xrt_value_image_drop(&bound);
}

static void verify_f64_map_record_owners(XrtBillingOwner *billing, const XrtValuePlan *record,
    const XrtValuePlan *optional, XrtManagedHeader *actual, XrtManagedHeader *wrong) {
    XrtValuePlanSpec shape, maybe;
    MANAGED(xrt_value_plan_view(record, &shape));
    MANAGED(xrt_value_plan_view(optional, &maybe));
    CHECK(shape.kind == XRT_VALUE_RECORD && shape.size == sizeof(MapRecord) &&
        shape.field_count == 2 && shape.fields[0].type == maybe.nullable.element &&
        shape.fields[1].type == optional && shape.owned_count == 2 &&
        shape.owned_offsets[0] == offsetof(MapRecord, required) &&
        shape.owned_offsets[1] == offsetof(MapRecord, selected) + offsetof(OptionalMap, payload));
    MapRecord invalid[] = {
        {wrong, {1, actual}}, {actual, {1, wrong}}, {actual, {0, actual}}, {NULL, {0, NULL}}
    };
    MapRecord target = {0};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        const MapRecord source = invalid[i];
        CHECK(xrt_value_copy_empty(record, &invalid[i], &target) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_move_empty(record, &invalid[i], &target) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_publish(record, &invalid[i], billing) == XRT_MANAGED_ARGUMENT);
        CHECK(invalid[i].required == source.required && invalid[i].selected.tag == source.selected.tag &&
            invalid[i].selected.payload == source.selected.payload && !target.required && !target.selected.tag &&
            !target.selected.payload && xr_signed_rc_read(&actual->references) == -1 &&
            xr_signed_rc_read(&wrong->references) == 1);
    }

    const MapRecord source = {actual, {1, actual}};
    MapRecord moved = {0};
    MANAGED(xrt_value_copy_empty(record, &source, &target));
    MANAGED(xrt_value_move_empty(record, &target, &moved));
    MANAGED(xrt_value_publish(record, &moved, billing));
    CHECK(!target.required && !target.selected.tag && !target.selected.payload && moved.required == actual &&
        moved.selected.tag == 1 && moved.selected.payload == actual && xr_signed_rc_read(&actual->references) == -3);
    xrt_value_drop(record, &moved);
    CHECK(xr_signed_rc_read(&actual->references) == -1);
}

static void nullable_map_keeps_its_backing_plan(XrLirType family, XrtValueKind expected) {
    typedef struct NestedOptionalMap { uint8_t tag; OptionalMap payload; } NestedOptionalMap;
    XrLirModule *module = NULL;
    XrLirType type, nested_type, record = XR_LIR_TYPE_INVALID;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_nullable_type(module, family, &type));
    LIR(xr_lir_nullable_type(module, type, &nested_type));
    if (family == XR_LIR_MAP_STRING_BOOL) {
        const XrLirRecordField field = {"flags", 5, type, 0, 0};
        const XrLirRecordIdentity identity = {.module="tests.lir.value_image",
            .module_length=sizeof("tests.lir.value_image")-1,.name="FlagSet",.name_length=7};
        LIR(xr_lir_record_type(module, &identity, &field, 1, &record));
    } else if (family == XR_LIR_MAP_STRING_F64) {
        const XrLirRecordField fields[] = {{"required", 8, family, 0, 0}, {"selected", 8, type, 0, 0}};
        const XrLirRecordIdentity identity = {.module="tests.lir.value_image",
            .module_length=sizeof("tests.lir.value_image")-1,.name="RateSet",.name_length=7};
        LIR(xr_lir_record_type(module, &identity, fields, 2, &record));
    }
    LIR(xr_lir_module_finish(module, NULL));
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueLayoutKey roots[] = {{nested_type, 0, 0}, {record, 0, 0}};
    LAYOUT(xr_lir_value_layouts_create(module, roots, record ? 2 : 1, owner.billing, &layouts));
    const XrtValuePlan *plan = NULL, *nested = NULL;
    uint32_t id = 0;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[0], &nested, &id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){type,0,0}, &plan, &id));
    XrtValuePlanSpec optional, backing;
    MANAGED(xrt_value_plan_view(plan, &optional));
    MANAGED(xrt_value_plan_view(optional.nullable.element, &backing));
    CHECK(optional.kind == XRT_VALUE_NULLABLE && optional.size == sizeof(OptionalMap) &&
        optional.nullable.payload_offset == offsetof(OptionalMap, payload) && optional.owned_count == 1 &&
        backing.kind == expected && backing.owned_count == 1);
    XrtManagedRoot *storage = NULL;
    XrtManagedFrame *frame = NULL;
    XrtBackingTypes types = {0};
    XrtManagedOps *string_map = NULL, *bool_map = NULL, *f64_map = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &storage));
    MANAGED(xrt_managed_frame_enter(storage, 4, &frame));
    MANAGED(xrt_backing_types_init(owner.billing, &types));
    MANAGED(xrt_map_string_value_ops(owner.billing, &string_map));
    MANAGED(xrt_map_backing_create(frame, 0, &types, NULL, NULL, 0));
    MANAGED(xrt_map_string_create(frame, 1, string_map, NULL, NULL, 0));
    MANAGED(xrt_map_bool_value_ops(owner.billing, &bool_map));
    const XrtMapLiteral empty = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    MANAGED(xrt_map_bool_literal_create(frame, 2, bool_map, &empty, NULL, &duplicate));
    MANAGED(xrt_map_f64_value_ops(owner.billing, &f64_map));
    MANAGED(xrt_map_f64_literal_create(frame, 3, f64_map, &empty, NULL, &duplicate));
    XrtManagedHeader *actual = NULL, *wrong = NULL, *other = NULL;
    const size_t actual_slot = family == XR_LIR_MAP_STRING_I64 ? 0 :
        family == XR_LIR_MAP_STRING_STRING ? 1 : family == XR_LIR_MAP_STRING_BOOL ? 2 : 3;
    MANAGED(xrt_managed_slot_take(frame, actual_slot, &actual));
    MANAGED(xrt_managed_slot_borrow(frame, (actual_slot + 1) % 4, &wrong));
    MANAGED(xrt_managed_slot_borrow(frame, (actual_slot + 2) % 4, &other));

    OptionalMap none = {0}, received = {0};
    MANAGED(xrt_value_copy_empty(plan, &none, &received));
    MANAGED(xrt_value_move_empty(plan, &none, &received));
    MANAGED(xrt_value_publish(plan, &received, owner.billing));
    CHECK(!none.tag && !none.payload && !received.tag && !received.payload);

    OptionalMap rejected[] = {{1, wrong}, {1, other}, {0, actual}, {2, actual}, {1, NULL}};
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); ++i) {
        const OptionalMap original = rejected[i];
        CHECK(xrt_value_copy_empty(plan, &rejected[i], &received) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_move_empty(plan, &rejected[i], &received) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_publish(plan, &rejected[i], owner.billing) == XRT_MANAGED_ARGUMENT);
        CHECK(!received.tag && !received.payload && rejected[i].tag == original.tag &&
            rejected[i].payload == original.payload);
        CHECK(xr_signed_rc_read(&actual->references) == 1 && xr_signed_rc_read(&wrong->references) == 1 &&
            xr_signed_rc_read(&other->references) == 1);
    }

    NestedOptionalMap bad_inner = {1, {1, wrong}}, nested_out = {0};
    CHECK(xrt_value_copy_empty(nested, &bad_inner, &nested_out) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_move_empty(nested, &bad_inner, &nested_out) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_publish(nested, &bad_inner, owner.billing) == XRT_MANAGED_ARGUMENT);
    CHECK(!nested_out.tag && !nested_out.payload.tag && !nested_out.payload.payload);
    CHECK(bad_inner.tag == 1 && bad_inner.payload.tag == 1 && bad_inner.payload.payload == wrong);
    CHECK(xr_signed_rc_read(&wrong->references) == 1);

    OptionalMap some = {1, actual}, moved = {0};
    MANAGED(xrt_value_copy_empty(plan, &some, &received));
    CHECK(received.tag == 1 && received.payload == actual && xr_signed_rc_read(&actual->references) == 2);
    MANAGED(xrt_value_move_empty(plan, &received, &moved));
    CHECK(!received.tag && !received.payload && moved.tag == 1 && moved.payload == actual);
    xrt_value_drop(plan, &some);
    CHECK(xr_signed_rc_read(&actual->references) == 1);
    MANAGED(xrt_value_publish(plan, &moved, owner.billing));
    if (record && family == XR_LIR_MAP_STRING_F64) {
        const XrtValuePlan *record_plan = NULL;
        LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[1], &record_plan, &id));
        verify_f64_map_record_owners(owner.billing, record_plan, plan, actual, wrong);
    } else if (record) {
        typedef struct Flags { OptionalMap flags; } Flags;
        const XrtValuePlan *record_plan = NULL;
        LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[1], &record_plan, &id));
        XrtValuePlanSpec shape;
        MANAGED(xrt_value_plan_view(record_plan, &shape));
        CHECK(shape.kind == XRT_VALUE_RECORD && shape.size == sizeof(Flags) &&
            shape.field_count == 1 && shape.fields[0].type == plan && shape.owned_count == 1 &&
            shape.owned_offsets[0] == offsetof(Flags, flags) + offsetof(OptionalMap, payload));
        Flags source = {{1, wrong}}, target = {0};
        CHECK(xrt_value_copy_empty(record_plan, &source, &target) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_move_empty(record_plan, &source, &target) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_publish(record_plan, &source, owner.billing) == XRT_MANAGED_ARGUMENT);
        CHECK(source.flags.tag == 1 && source.flags.payload == wrong &&
            !target.flags.tag && !target.flags.payload && xr_signed_rc_read(&wrong->references) == 1);

        source.flags.payload = actual;
        MANAGED(xrt_value_copy_empty(record_plan, &source, &target));
        MANAGED(xrt_value_publish(record_plan, &target, owner.billing));
        CHECK(target.flags.tag == 1 && target.flags.payload == actual &&
            xr_signed_rc_read(&actual->references) == -2);
        xrt_value_drop(record_plan, &target);
        CHECK(xr_signed_rc_read(&actual->references) == -1);
    }
    if (record) {
        verify_map_tuple_owners(owner.billing, optional.nullable.element, actual, wrong);
        verify_map_tuple_owners(owner.billing, plan, actual, wrong);
        verify_readonly_map_class_owner(owner.billing, family, expected, actual, wrong);
    }
    xrt_value_drop(plan, &moved);
    MANAGED(xrt_managed_root_destroy(&storage));
    xrt_managed_ops_drop(f64_map);
    xrt_managed_ops_drop(bool_map);
    xrt_managed_ops_drop(string_map);
    xrt_backing_types_drop(&types);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void tuple_array_keeps_exact_backing(const XrtValuePlan *plan, XrtBillingOwner *billing,
    XrtValueKind kind, XrtManagedHeader *actual, XrtManagedHeader *wrong) {
    typedef struct ArrayTuple { XrtManagedHeader *values; int64_t generation; } ArrayTuple;
    XrtValuePlanSpec tuple_shape, array_shape;
    MANAGED(xrt_value_plan_view(plan, &tuple_shape));
    CHECK(tuple_shape.kind == XRT_VALUE_TUPLE && tuple_shape.size == sizeof(ArrayTuple) &&
        tuple_shape.field_count == 2 && tuple_shape.owned_count == 1 &&
        tuple_shape.owned_offsets[0] == offsetof(ArrayTuple, values));
    MANAGED(xrt_value_plan_view(tuple_shape.fields[0].type, &array_shape));
    CHECK(array_shape.kind == kind);
    const int32_t wrong_references = xr_signed_rc_read(&wrong->references);
    ArrayTuple wrong_tuple = {wrong, 32}, unpacked = {NULL, 7};
    CHECK(xrt_value_copy_empty(plan, &wrong_tuple, &unpacked) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_move_empty(plan, &wrong_tuple, &unpacked) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_publish(plan, &wrong_tuple, billing) == XRT_MANAGED_ARGUMENT);
    CHECK(wrong_tuple.values == wrong && wrong_tuple.generation == 32 &&
        !unpacked.values && unpacked.generation == 7 && xr_signed_rc_read(&wrong->references) == wrong_references);
    const int32_t tuple_references = xr_signed_rc_read(&actual->references);
    CHECK(tuple_references > 0);
    const ArrayTuple valid_tuple = {actual, 42};
    MANAGED(xrt_value_copy_empty(plan, &valid_tuple, &unpacked));
    ArrayTuple moved_tuple = {0};
    MANAGED(xrt_value_move_empty(plan, &unpacked, &moved_tuple));
    MANAGED(xrt_value_publish(plan, &moved_tuple, billing));
    CHECK(!unpacked.values && moved_tuple.values == actual && moved_tuple.generation == 42 &&
        xr_signed_rc_read(&actual->references) == -tuple_references - 1);
    xrt_value_drop(plan, &moved_tuple);
    CHECK(xr_signed_rc_read(&actual->references) == -tuple_references);
}

static void record_arrays_keep_their_exact_backing(void) {
    typedef struct Row { XrtManagedHeader *flags, *samples; } Row;
    const XrLirRecordField fields[] = {
        {"flags", 5, XR_LIR_ARRAY, 0, XR_LIR_I1},
        {"samples", 7, XR_LIR_ARRAY, 0, XR_LIR_F64},
    };
    const XrLirRecordIdentity identity = {.module="tests.lir.value_image",
        .module_length=sizeof("tests.lir.value_image")-1,.name="Reading",.name_length=7};
    const XrLirRecordField tuple_fields[] = {
        {.type=XR_LIR_ARRAY,.array_element=XR_LIR_F64}, {.type=XR_LIR_I64},
    };
    const XrLirRecordField flag_tuple_fields[] = {
        {.type=XR_LIR_ARRAY,.array_element=XR_LIR_I1}, {.type=XR_LIR_I64},
    };
    XrLirModule *module = NULL;
    XrLirType record, tuple, flag_tuple;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_record_type(module, &identity, fields, 2, &record));
    LIR(xr_lir_tuple_type(module, tuple_fields, 2, &tuple));
    LIR(xr_lir_tuple_type(module, flag_tuple_fields, 2, &flag_tuple));
    LIR(xr_lir_module_finish(module, NULL));
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    const XrLirValueLayoutKey keys[] = {{record, 0, 0}, {tuple, 0, 0}, {flag_tuple, 0, 0}};
    LAYOUT(xr_lir_value_layouts_create(module, keys, 3, owner.billing, &layouts));
    const XrtValuePlan *plan = NULL, *tuple_plan = NULL, *flag_tuple_plan = NULL;
    uint32_t id;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, keys[0], &plan, &id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, keys[1], &tuple_plan, &id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, keys[2], &flag_tuple_plan, &id));
    XrtValuePlanSpec spec;
    MANAGED(xrt_value_plan_view(plan, &spec));
    CHECK(spec.size == sizeof(Row) && spec.owned_count == 2 &&
        spec.owned_offsets[0] == offsetof(Row, flags) && spec.owned_offsets[1] == offsetof(Row, samples));

    XrtBackingTypes backings = {0};
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(owner.billing, &backings));
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 3, &frame));
    MANAGED(xrt_array_backing_bool_create(frame, 0, &backings, NULL, 0, 0));
    MANAGED(xrt_array_backing_f64_create(frame, 1, &backings, NULL, 0, 0));
    Row valid = {0}, target = {0};
    MANAGED(xrt_managed_slot_take(frame, 0, &valid.flags));
    MANAGED(xrt_managed_slot_take(frame, 1, &valid.samples));
    Row wrong = {valid.samples, valid.flags};
    CHECK(xrt_value_copy_empty(plan, &wrong, &target) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_move_empty(plan, &wrong, &target) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_publish(plan, &wrong, owner.billing) == XRT_MANAGED_ARGUMENT);
    CHECK(!target.flags && !target.samples && wrong.flags == valid.samples && wrong.samples == valid.flags);
    CHECK(xr_signed_rc_read(&valid.flags->references) == 1 && xr_signed_rc_read(&valid.samples->references) == 1);
    MANAGED(xrt_value_copy_empty(plan, &valid, &target));
    CHECK(target.flags == valid.flags && target.samples == valid.samples);
    xrt_value_drop(plan, &target);

    XrtManagedOps *array_ops = NULL;
    MANAGED(xrt_array_backing_inline_bind(owner.billing, plan, &array_ops));
    MANAGED(xrt_array_backing_inline_create(frame, 0, array_ops, &valid, 1, 4));
    XrtPlace binding = {.frame=frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    XrtManagedHeader *initial = NULL, *pending = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &initial));
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 1, array_ops, plan, &wrong) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 0, array_ops, plan, &valid) != XRT_MANAGED_OK);
    int32_t samples_before = xr_signed_rc_read(&valid.samples->references);
    atomic_store_explicit(&valid.samples->references, INT32_MAX, memory_order_relaxed);
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 1, array_ops, plan, &valid) == XRT_MANAGED_REFCOUNT);
    atomic_store_explicit(&valid.samples->references, samples_before, memory_order_relaxed);
    CHECK(xr_signed_rc_read(&valid.flags->references) == 2 && ((XrtArrayBacking *)initial)->length == 1);
    MANAGED(xrt_managed_slot_borrow(frame, 1, &pending)); CHECK(!pending);
    MANAGED(xrt_array_backing_inline_aggregate_append(binding, frame, 1, array_ops, plan, &valid));
    CHECK(xr_signed_rc_read(&valid.flags->references) == 3 && ((XrtArrayBacking *)initial)->length == 2);

    CHECK(xrt_managed_retain(initial));
    XrtManagedHeader *alias = initial;
    MANAGED(xrt_managed_slot_adopt(frame, 2, &alias)); CHECK(!alias);
    XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    xrt_billing_owner_fail_after(owner.billing, 0);
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 1, array_ops, plan, &valid) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    atomic_store_explicit(&valid.samples->references, INT32_MAX, memory_order_relaxed);
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 1, array_ops, plan, &valid) == XRT_MANAGED_REFCOUNT);
    atomic_store_explicit(&valid.samples->references, samples_before + 1, memory_order_relaxed);
    XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks && xr_signed_rc_read(&valid.flags->references) == 3);
    XrtManagedHeader *published = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &published)); CHECK(published == initial);
    MANAGED(xrt_managed_slot_borrow(frame, 1, &pending)); CHECK(!pending);
    MANAGED(xrt_array_backing_inline_aggregate_append(binding, frame, 1, array_ops, plan, &valid));
    published = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &published)); CHECK(published != initial);
    CHECK(((XrtArrayBacking *)published)->length == 3 && ((XrtArrayBacking *)initial)->length == 2);
    const void *last = NULL;
    MANAGED(xrt_array_backing_inline_at((XrtArrayBacking *)published, plan, 2, &last));
    CHECK(((const Row *)last)->flags == valid.flags && ((const Row *)last)->samples == valid.samples);

    tuple_array_keeps_exact_backing(tuple_plan, owner.billing, XRT_VALUE_ARRAY_F64, valid.samples, valid.flags);
    tuple_array_keeps_exact_backing(flag_tuple_plan, owner.billing, XRT_VALUE_ARRAY_BOOL, valid.flags, valid.samples);

    xrt_value_drop(plan, &valid);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_managed_ops_drop(array_ops);
    xrt_backing_types_drop(&backings);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void scalar_sum_arrays_reject_invalid_rows_and_preserve_aliases(void) {
    typedef struct Row {
        uint8_t tag;
        struct { int64_t value; uint8_t active; } payload;
    } Row;
    const XrLirRecordField fields[] = {{.type=XR_LIR_I64}, {.type=XR_LIR_I1}};
    const XrLirSumVariant variants[] = {{.field_count=2}, {.field_begin=2}};
    XrLirModule *module = NULL;
    XrLirType sum;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_sum_type(module, fields, 2, variants, 2, &sum));
    LIR(xr_lir_require_inline_array_element(module, sum));
    LIR(xr_lir_array_catalog_install(module));
    LIR(xr_lir_module_finish(module, NULL));
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    const XrLirValueLayoutKey key = {sum, 0, 0};
    LAYOUT(xr_lir_value_layouts_create(module, &key, 1, owner.billing, &layouts));
    const XrtValuePlan *plan = NULL;
    uint32_t id = 0;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, key, &plan, &id));
    XrtValuePlanSpec spec;
    MANAGED(xrt_value_plan_view(plan, &spec));
    CHECK(xrt_value_spec_owner_free(&spec) && spec.size == sizeof(Row) && spec.alignment == _Alignof(Row) &&
        spec.fields[0].offset == offsetof(Row, payload.value) && spec.fields[1].offset == offsetof(Row, payload.active));
    XrtManagedOps *ops = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_array_backing_inline_bind(owner.billing, plan, &ops));
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 3, &frame));

    const Row initial = {.payload={19, 1}}, next = {.tag=1};
    const Row bad_tag = {.tag=2}, bad_bool = {.payload={19, 2}};
    XrtBillingStats empty = xrt_billing_owner_stats(owner.billing);
    CHECK(xrt_array_backing_inline_create(frame, 0, ops, &bad_tag, 1, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_array_backing_inline_create(frame, 0, ops, &bad_bool, 1, 1) == XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(owner.billing, 0);
    CHECK(xrt_array_backing_inline_create(frame, 0, ops, &initial, 1, 1) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    XrtManagedHeader *pending = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &pending)); CHECK(!pending);
    CHECK(xrt_billing_owner_stats(owner.billing).bytes == empty.bytes);
    MANAGED(xrt_array_backing_inline_create(frame, 0, ops, &initial, 1, 1));

    XrtManagedHeader *first = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &first)); CHECK(xrt_managed_retain(first));
    XrtManagedHeader *alias = first;
    MANAGED(xrt_managed_slot_adopt(frame, 2, &alias)); CHECK(!alias);
    XrtPlace binding = {.frame=frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 1, ops, plan, &bad_tag) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 1, ops, plan, &bad_bool) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_array_backing_inline_aggregate_set(binding, binding.frame, 1, ops, plan, 0, &bad_tag) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_array_backing_inline_aggregate_set(binding, binding.frame, 1, ops, plan, 0, &bad_bool) == XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(owner.billing, 0);
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 1, ops, plan, &next) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    XrtManagedHeader *published = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &published)); CHECK(published == first);
    MANAGED(xrt_managed_slot_borrow(frame, 1, &pending)); CHECK(!pending);
    CHECK(((XrtArrayBacking *)first)->length == 1);
    MANAGED(xrt_array_backing_inline_aggregate_append(binding, frame, 1, ops, plan, &next));
    published = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &published)); CHECK(published != first);
    CHECK(((XrtArrayBacking *)first)->length == 1 && ((XrtArrayBacking *)published)->length == 2);
    const void *row = NULL;
    MANAGED(xrt_array_backing_inline_at((XrtArrayBacking *)published, plan, 0, &row));
    CHECK(((const Row *)row)->tag == 0 && ((const Row *)row)->payload.value == 19 && ((const Row *)row)->payload.active == 1);
    row = NULL;
    MANAGED(xrt_array_backing_inline_at((XrtArrayBacking *)published, plan, 1, &row));
    CHECK(((const Row *)row)->tag == 1);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_managed_ops_drop(ops);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void recursive_sum_import_rebinds_its_array_keys(void) {
    typedef struct Node { uint8_t tag; XrtManagedHeader *payload; } Node;
    XrLirModule *source = NULL, *target = NULL;
    LIR(xr_lir_module_create(NULL, &source));
    LIR(xr_lir_module_create(NULL, &target));
    XrLirRecordIdentity identity = {.module="image.test",.module_length=10,.name="Attribute",.name_length=9};
    const XrLirRecordField class_field = {.name="amount",.name_length=6,.type=XR_LIR_I64};
    XrLirType attribute = XR_LIR_TYPE_INVALID;
    LIR(xr_lir_internal_named_class_type(source, &identity, &class_field, 1, XR_LIR_TYPE_INVALID, &attribute));
    LIR(xr_lir_require_inline_array_element(source, attribute));
    identity.name = "Node";
    identity.name_length = 4;
    XrLirRecordField fields[] = {{.name="attributes",.name_length=10,.type=XR_LIR_ARRAY,.array_element=attribute},
        {.name="children",.name_length=8,.type=XR_LIR_ARRAY}};
    const XrLirSumVariant variants[] = {{.name="Leaf",.name_length=4,.field_count=1},
        {.name="Branch",.name_length=6,.field_begin=1,.field_count=1}};
    XrLirType original = XR_LIR_TYPE_INVALID, shift = XR_LIR_TYPE_INVALID;
    LIR(xr_lir_internal_recursive_array_sum(source, &identity, fields, 2, variants, 2, &original));
    LIR(xr_lir_array_catalog_install(source));
    LIR(xr_lir_module_finish(source, NULL));
    LIR(xr_lir_tuple_i64_type(target, 2, &shift));
    XrLirType received = XR_LIR_TYPE_INVALID, duplicate = XR_LIR_TYPE_INVALID;
    LIR(xr_lir_import_type(target, source, original, &received));
    LIR(xr_lir_import_type(target, source, original, &duplicate));
    CHECK(received != original && received == duplicate);
    xr_lir_module_destroy(source);
    LIR(xr_lir_array_catalog_install(target));
    LIR(xr_lir_module_finish(target, NULL));
    const XrLirRecordField *received_fields = NULL;
    const XrLirSumVariant *received_variants = NULL;
    uint32_t field_count = 0, variant_count = 0;
    CHECK(xr_lir_sum_variants(target, received, &received_fields, &field_count, &received_variants, &variant_count));
    CHECK(field_count == 2 && variant_count == 2 && received_fields[1].array_element == received);
    XrLirType received_attribute = received_fields[0].array_element;
    CHECK(received_attribute != attribute && xr_lir_class_reference_array_element(target, received_attribute));
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    const XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_layouts_create(target, &(XrLirValueLayoutKey){received,0,0}, 1, owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValuePlan *plan = NULL;
    uint32_t sum_id = 0, array_id = 0, class_array_id = 0, class_id = 0;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){received,0,0}, &plan, &sum_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){XR_LIR_ARRAY,received,0}, &plan, &array_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){XR_LIR_ARRAY,received_attribute,0},
        &plan, &class_array_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){received_attribute,0,0}, &plan, &class_id));
    const XrtValueImage *raw = xr_lir_value_image_view(image);
    CHECK(class_id < class_array_id && class_array_id < array_id && array_id + 1 == sum_id &&
        xrt_value_image_recursive_array_pair(raw, array_id - 1));
    XrtValueImagePlans *plans = NULL, *foreign = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, raw, (XrtManagedLease){0}, &plans));
    MANAGED(xrt_value_image_bind(owner.billing, raw, (XrtManagedLease){0}, &foreign));
    XrtBoundInlineArray array = {0}, local_classes = {0}, foreign_classes = {0};
    XrtBoundClass local_class = {0};
    MANAGED(xrt_value_image_inline_array(plans, array_id, &array));
    MANAGED(xrt_value_image_inline_array(plans, class_array_id, &local_classes));
    MANAGED(xrt_value_image_inline_array(foreign, class_array_id, &foreign_classes));
    MANAGED(xrt_value_image_class(plans, class_id, &local_class));
    CHECK(xrt_value_plan_is_recursive_array_sum(array.element));
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 4, &frame));
    const int64_t amount = 17;
    MANAGED(xrt_class_create(frame, 0, local_class.ops, &amount));
    XrtManagedHeader *object = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &object));
    MANAGED(xrt_array_backing_inline_create(frame, 1, local_classes.ops, &object, 1, 1));
    MANAGED(xrt_array_backing_inline_create(frame, 2, foreign_classes.ops, NULL, 0, 0));
    Node local = {0}, wrong = {0}, empty = {0};
    MANAGED(xrt_managed_slot_borrow(frame, 1, &local.payload));
    MANAGED(xrt_managed_slot_borrow(frame, 2, &wrong.payload));
    CHECK(xrt_value_copy_empty(array.element, &wrong, &empty) == XRT_MANAGED_ARGUMENT && !empty.payload);
    CHECK(xrt_array_backing_inline_create(frame, 3, array.ops, &wrong, 1, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(xr_signed_rc_read(&wrong.payload->references) == 1);
    MANAGED(xrt_array_backing_inline_create(frame, 3, array.ops, &local, 1, 1));
    XrtManagedHeader *retained = NULL;
    MANAGED(xrt_managed_slot_take(frame, 3, &retained));
    xrt_value_image_drop(&plans);
    xrt_value_image_drop(&foreign);
    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(target);
    MANAGED(xrt_managed_root_destroy(&root));
    const XrtValuePlan *sum = xrt_array_backing_inline_element(retained);
    const void *row = NULL, *class_row = NULL, *value = NULL;
    const XrtValuePlan *field = NULL;
    MANAGED(xrt_array_backing_inline_at((XrtArrayBacking *)retained, sum, 0, &row));
    const Node *node = row;
    CHECK(node->tag == 0 && node->payload == local.payload);
    const XrtValuePlan *item = xrt_array_backing_inline_element(node->payload);
    MANAGED(xrt_array_backing_inline_at((XrtArrayBacking *)node->payload, item, 0, &class_row));
    MANAGED(xrt_class_field_borrow(*(XrtManagedHeader *const *)class_row, item, 0, &field, &value));
    CHECK(*(const int64_t *)value == amount);
    xrt_managed_drop(retained);
    const XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void recursive_array_sum_keeps_its_finite_backing_groups(void) {
    typedef struct Node {
        uint8_t tag;
        union { int64_t leaf; XrtManagedHeader *children; } value;
    } Node;
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    const size_t owner_offset = 0;
    XrtValueImageSlot slots[] = {{.type=1,.offset=offsetof(Node,value)}, {.type=2,.offset=offsetof(Node,value)}};
    const XrtValueImageVariant arms[] = {{0,1},{1,1}};
    XrtValueImageType types[] = {
        {.kind=XRT_VALUE_I64,.size=sizeof(int64_t),.alignment=_Alignof(int64_t)},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(XrtManagedHeader *),.alignment=_Alignof(XrtManagedHeader *),
            .owned_count=1,.element=3},
        {.kind=XRT_VALUE_SUM,.size=sizeof(Node),.alignment=_Alignof(Node),.dynamic_owners=1,
            .field_count=2,.sum_tag_size=1,.sum_payload=offsetof(Node,value),.variant_count=2},
    };
    const XrtValueImage image = {.types=types,.type_count=3,.slots=slots,.slot_count=2,
        .owned_offsets=&owner_offset,.owned_count=1,.variants=arms,.variant_count=2};
    XrtBillingStats baseline = xrt_billing_owner_stats(owner.billing);
    XrtValueImagePlans *received = NULL, *foreign_plans = NULL;
    slots[1].type = 3;
    CHECK(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &received) == XRT_MANAGED_ARGUMENT);
    slots[1].type = 1;
    CHECK(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &received) == XRT_MANAGED_ARGUMENT);
    slots[1].type = 2;
    types[2].sum_payload = 0;
    CHECK(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &received) == XRT_MANAGED_ARGUMENT);
    types[2].sum_payload = offsetof(Node,value);
    CHECK(!received && xrt_billing_owner_stats(owner.billing).bytes == baseline.bytes);
    for (size_t fail = 0;; ++fail) {
        xrt_billing_owner_fail_after(owner.billing, fail);
        XrtManagedStatus status = xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &received);
        xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
        if (status == XRT_MANAGED_OK) break;
        CHECK(status == XRT_MANAGED_OOM && !received && fail < 32);
        XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
        CHECK(after.blocks == baseline.blocks && after.bytes == baseline.bytes);
    }
    MANAGED(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &foreign_plans));
    XrtBoundInlineArray local = {0}, foreign_type = {0};
    MANAGED(xrt_value_image_inline_array(received, 2, &local));
    MANAGED(xrt_value_image_inline_array(foreign_plans, 2, &foreign_type));
    const XrtValuePlan *sum = local.element;
    XrtManagedOps *ops = local.ops;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 3, &frame));
    const Node leaf = {.value.leaf=42};
    MANAGED(xrt_array_backing_inline_create(frame, 0, ops, &leaf, 1, 4));
    MANAGED(xrt_array_backing_inline_create(frame, 2, foreign_type.ops, &leaf, 1, 1));
    XrtManagedHeader *original = NULL, *foreign = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &original));
    MANAGED(xrt_managed_slot_borrow(frame, 2, &foreign));
    const Node wrong = {.tag=1,.value.children=foreign};
    const Node self = {.tag=1,.value.children=original};
    Node refused = {0};
    CHECK(xrt_value_copy_empty(sum, &wrong, &refused) == XRT_MANAGED_ARGUMENT);
    XrtPlace place = {.frame=frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    CHECK(xrt_array_backing_inline_aggregate_append(place, frame, 1, ops, sum, &wrong) == XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(owner.billing, 0);
    CHECK(xrt_array_backing_inline_aggregate_append(place, frame, 1, ops, sum, &self) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    XrtManagedHeader *same = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &same));
    CHECK(same == original && ((XrtArrayBacking *)same)->length == 1);
    MANAGED(xrt_array_backing_inline_aggregate_append(place, frame, 1, ops, sum, &self));
    XrtManagedHeader *kept = NULL;
    MANAGED(xrt_managed_slot_take(frame, 0, &kept));
    CHECK(kept != original && ((XrtArrayBacking *)kept)->length == 2 && ((XrtArrayBacking *)original)->length == 1);
    xrt_value_image_drop(&received);
    xrt_value_image_drop(&foreign_plans);
    MANAGED(xrt_managed_root_destroy(&root));
    const XrtValuePlan *retained = xrt_array_backing_inline_element(kept);
    XrtValuePlanSpec sum_view, array_view;
    MANAGED(xrt_value_plan_view(retained, &sum_view));
    MANAGED(xrt_value_plan_view(sum_view.fields[1].type, &array_view));
    CHECK(array_view.element == retained && xrt_value_plan_is_recursive_array_sum(retained));
    const void *row = NULL, *nested_leaf = NULL;
    MANAGED(xrt_array_backing_inline_at((XrtArrayBacking *)kept, retained, 1, &row));
    const Node *branch = row;
    CHECK(branch->tag == 1 && branch->value.children == original);
    MANAGED(xrt_array_backing_inline_at((XrtArrayBacking *)branch->value.children, retained, 0, &nested_leaf));
    CHECK(((const Node *)nested_leaf)->tag == 0 && ((const Node *)nested_leaf)->value.leaf == 42);
    XrtValuePlan *array_lease = (XrtValuePlan *)sum_view.fields[1].type;
    CHECK(xrt_value_plan_retain(array_lease));
    xrt_managed_drop(kept);
    MANAGED(xrt_value_plan_view(array_lease, &array_view));
    MANAGED(xrt_value_plan_view(array_view.element, &sum_view));
    CHECK(sum_view.fields[1].type == array_lease);
    xrt_value_plan_drop(array_lease);
    XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
    CHECK(after.blocks == baseline.blocks && after.bytes == baseline.bytes);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void array_sum_keeps_exact_class_leaves(bool recursive) {
    typedef struct Node { uint8_t tag; XrtManagedHeader *payload; } Node;
    const size_t owner_offset = 0;
    XrtValueImageSlot slots[] = {
        {.type=1,.name_length=6}, {.type=3,.offset=offsetof(Node,payload)}, {.type=4,.offset=offsetof(Node,payload)},
    };
    const XrtValueImageVariant arms[] = {{0,1},{1,1}};
    XrtValueImageType types[] = {
        {.kind=XRT_VALUE_I64,.size=sizeof(int64_t),.alignment=_Alignof(int64_t)},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(int64_t),.alignment=_Alignof(int64_t),.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(XrtManagedHeader *),.alignment=_Alignof(XrtManagedHeader *),
            .owned_count=1,.element=2},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(XrtManagedHeader *),.alignment=_Alignof(XrtManagedHeader *),
            .owned_count=1,.element=5},
        {.kind=XRT_VALUE_SUM,.size=sizeof(Node),.alignment=_Alignof(Node),.dynamic_owners=1,
            .first_field=1,.field_count=2,.sum_tag_size=1,.sum_payload=offsetof(Node,payload),.variant_count=2},
    };
    uint32_t array_id = 4;
    if (!recursive) {
        XrtValueImageType sum_type = types[4];
        types[4] = types[3];
        types[4].element = 4;
        types[3] = sum_type;
        slots[2].type = 1;
        array_id = 5;
    }
    const XrtValueImage image = {.types=types,.type_count=5,.slots=slots,.slot_count=3,.names="amount",.name_bytes=6,
        .owned_offsets=&owner_offset,.owned_count=1,.variants=arms,.variant_count=2};
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    const XrtBillingStats baseline = xrt_billing_owner_stats(owner.billing);
    XrtValueImagePlans *bound = NULL, *foreign = NULL;
    types[2].element = 0;
    CHECK(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT);
    types[2].element = 2;
    slots[0].type = 5;
    CHECK(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT);
    slots[0].type = 1;
    CHECK(!bound && xrt_billing_owner_stats(owner.billing).bytes == baseline.bytes);
    MANAGED(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &bound));
    MANAGED(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &foreign));
    XrtBoundClass local_class = {0}, foreign_class = {0};
    XrtBoundInlineArray array = {0};
    MANAGED(xrt_value_image_class(bound, 3, &local_class));
    MANAGED(xrt_value_image_class(foreign, 3, &foreign_class));
    MANAGED(xrt_value_image_inline_array(bound, array_id, &array));
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 4, &frame));
    const int64_t amount = 52;
    MANAGED(xrt_class_create(frame, 0, local_class.ops, &amount));
    MANAGED(xrt_class_create(frame, 1, foreign_class.ops, &amount));
    Node local = {0}, wrong = {0}, refused = {0};
    MANAGED(xrt_managed_slot_borrow(frame, 0, &local.payload));
    MANAGED(xrt_managed_slot_borrow(frame, 1, &wrong.payload));
    CHECK(xrt_array_backing_inline_create(frame, 2, array.ops, &wrong, 1, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_copy_empty(array.element, &wrong, &refused) == XRT_MANAGED_ARGUMENT && !refused.payload);
    MANAGED(xrt_array_backing_inline_create(frame, 2, array.ops, &local, 1, 1));
    XrtPlace place = {.frame=frame,.slot=2,.nulls=XRT_PLACE_NONNULL};
    CHECK(xrt_array_backing_inline_aggregate_append(place, frame, 3, array.ops, array.element, &wrong) ==
        XRT_MANAGED_ARGUMENT);
    CHECK(xrt_array_backing_inline_aggregate_set(place, place.frame, 3, array.ops, array.element, 0, &wrong) ==
        XRT_MANAGED_ARGUMENT);
    if (recursive) {
        CHECK(xrt_array_backing_inline_aggregate_set(place, place.frame, 3, array.ops, array.element, 0, &local) ==
            XRT_MANAGED_ARGUMENT);
    } else {
        CHECK(xrt_array_backing_inline_aggregate_set(place, place.frame, 3, array.ops, array.element, 1, &local) ==
            XRT_MANAGED_BOUNDS);
        xrt_billing_owner_fail_after(owner.billing, 0);
        CHECK(xrt_array_backing_inline_aggregate_set(place, place.frame, 3, array.ops, array.element, 0, &local) ==
            XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
        atomic_store_explicit(&local.payload->references, INT32_MAX, memory_order_relaxed);
        CHECK(xrt_array_backing_inline_aggregate_set(place, place.frame, 3, array.ops, array.element, 0, &local) ==
            XRT_MANAGED_REFCOUNT);
        atomic_store_explicit(&local.payload->references, 2, memory_order_relaxed);
        XrtManagedHeader *pending = NULL;
        MANAGED(xrt_managed_slot_borrow(frame, 3, &pending)); CHECK(!pending);
        Node scalar = {.tag=1};
        MANAGED(xrt_array_backing_inline_aggregate_set(place, place.frame, 3, array.ops, array.element, 0, &scalar));
        CHECK(xr_signed_rc_read(&local.payload->references) == 1);
        MANAGED(xrt_array_backing_inline_aggregate_set(place, place.frame, 3, array.ops, array.element, 0, &local));
    }
    xrt_billing_owner_fail_after(owner.billing, 0);
    CHECK(xrt_array_backing_inline_aggregate_append(place, frame, 3, array.ops, array.element, &local) ==
        XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    CHECK(xr_signed_rc_read(&local.payload->references) == 2 && xr_signed_rc_read(&wrong.payload->references) == 1);
    MANAGED(xrt_array_backing_inline_aggregate_append(place, frame, 3, array.ops, array.element, &local));
    XrtManagedHeader *kept = NULL;
    MANAGED(xrt_managed_slot_take(frame, 2, &kept));
    xrt_value_image_drop(&bound);
    xrt_value_image_drop(&foreign);
    MANAGED(xrt_managed_root_destroy(&root));
    const XrtValuePlan *retained = xrt_array_backing_inline_element(kept);
    XrtValuePlanSpec sum;
    MANAGED(xrt_value_plan_view(retained, &sum));
    const void *row = NULL, *value = NULL;
    const XrtValuePlan *field = NULL;
    CHECK(((XrtArrayBacking *)kept)->length == 2 && sum.fields[0].type == local_class.plan);
    MANAGED(xrt_array_backing_inline_at((XrtArrayBacking *)kept, retained, 1, &row));
    CHECK(((const Node *)row)->tag == 0 && ((const Node *)row)->payload == local.payload);
    MANAGED(xrt_class_field_borrow(((const Node *)row)->payload, sum.fields[0].type, 0, &field, &value));
    CHECK(*(const int64_t *)value == amount);
    xrt_managed_drop(kept);
    const XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
    CHECK(after.blocks == baseline.blocks && after.bytes == baseline.bytes);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void class_recursive_nullable_replaces_the_exact_owned_arm(void) {
    typedef struct Node { uint8_t tag; XrtManagedHeader *children; } Node;
    typedef struct Optional { uint8_t present; Node value; } Optional;
    const XrLirRecordIdentity node_key = {.module="image.test",.module_length=10,.name="Node",.name_length=4};
    const XrLirRecordIdentity holder_key = {.module="image.test",.module_length=10,.name="Holder",.name_length=6};
    XrLirRecordField fields[] = {{.name="text",.name_length=4,.type=XR_LIR_STRING},
        {.name="children",.name_length=8,.type=XR_LIR_ARRAY}};
    const XrLirSumVariant arms[] = {{.name="Empty",.name_length=5},
        {.name="Label",.name_length=5,.field_count=1},
        {.name="Branch",.name_length=6,.field_begin=1,.field_count=1}};
    XrLirModule *module = NULL;
    XrLirType node, nullable, holder;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_internal_recursive_array_sum(module, &node_key, fields, 2, arms, 3, &node));
    LIR(xr_lir_nullable_type(module, node, &nullable));
    const XrLirRecordField item = {.name="item",.name_length=4,.type=nullable,.flags=XR_LIR_RECORD_MUTABLE};
    LIR(xr_lir_internal_named_class_type(module, &holder_key, &item, 1, XR_LIR_TYPE_INVALID, &holder));
    LIR(xr_lir_array_catalog_install(module));
    LIR(xr_lir_module_finish(module, NULL));
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    const XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_layouts_create(module, &(XrLirValueLayoutKey){holder,0,0}, 1, owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValuePlan *plan = NULL;
    uint32_t holder_id = 0, array_id = 0, optional_id = 0;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){holder,0,0}, &plan, &holder_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){XR_LIR_ARRAY,node,0}, &plan, &array_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){nullable,0,0}, &plan, &optional_id));
    const XrtValueImage *raw = xr_lir_value_image_view(image);
    CHECK(xrt_value_image_recursive_array_pair(raw, array_id - 1));
    CHECK(xrt_value_image_class_optional_enum(raw, &raw->types[optional_id - 1]));
    XrtValueImagePlans *bound = NULL, *foreign = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, raw, (XrtManagedLease){0}, &bound));
    MANAGED(xrt_value_image_bind(owner.billing, raw, (XrtManagedLease){0}, &foreign));
    XrtBoundClass type = {0};
    XrtBoundInlineArray local = {0}, wrong = {0};
    MANAGED(xrt_value_image_class(bound, holder_id, &type));
    MANAGED(xrt_value_image_inline_array(bound, array_id, &local));
    MANAGED(xrt_value_image_inline_array(foreign, array_id, &wrong));
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 4, &frame));
    const Node leaf = {0};
    MANAGED(xrt_array_backing_inline_create(frame, 0, local.ops, &leaf, 1, 1));
    MANAGED(xrt_array_backing_inline_create(frame, 1, wrong.ops, NULL, 0, 0));
    Optional good = {.present=1,.value.tag=2}, bad = good, saved = {0};
    const Optional absent = {0};
    MANAGED(xrt_managed_slot_borrow(frame, 0, &good.value.children));
    MANAGED(xrt_managed_slot_borrow(frame, 1, &bad.value.children));
    CHECK(xrt_class_create(frame, 2, type.ops, &bad) == XRT_MANAGED_ARGUMENT);
    MANAGED(xrt_class_create(frame, 2, type.ops, &good));
    XrtManagedHeader *instance = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 2, &instance));
    const XrtValuePlan *optional = NULL;
    const void *field = NULL;
    MANAGED(xrt_class_field_borrow(instance, type.plan, 0, &optional, &field));
    MANAGED(xrt_value_copy_empty(optional, field, &saved));
    CHECK(saved.present == 1 && saved.value.children == good.value.children);
    CHECK(xrt_class_scalar_field_write(instance, type.plan, 0, &bad, sizeof(bad)) == XRT_MANAGED_ARGUMENT);
    bad = good;
    bad.value.tag = 1;
    CHECK(xrt_class_scalar_field_write(instance, type.plan, 0, &bad, sizeof(bad)) == XRT_MANAGED_ARGUMENT);
    bad.present = 2;
    CHECK(xrt_class_scalar_field_write(instance, type.plan, 0, &bad, sizeof(bad)) == XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(owner.billing, 0);
    CHECK(xrt_class_scalar_field_write(instance, type.plan, 0, &absent, sizeof(absent)) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    const Optional *present = field;
    CHECK(present->present == 1 && present->value.children == good.value.children &&
        xr_signed_rc_read(&good.value.children->references) == 3);
    MANAGED(xrt_class_scalar_field_write(instance, type.plan, 0, field, sizeof(Optional)));
    MANAGED(xrt_class_scalar_field_write(instance, type.plan, 0, &absent, sizeof(absent)));
    CHECK(!present->present && xr_signed_rc_read(&good.value.children->references) == 2);
    MANAGED(xrt_managed_root_destroy(&root));
    const void *recovered = NULL;
    MANAGED(xrt_array_backing_inline_at((XrtArrayBacking *)saved.value.children, local.element, 0, &recovered));
    CHECK(((const Node *)recovered)->tag == 0);
    xrt_value_drop(optional, &saved);
    xrt_value_image_drop(&bound);
    xrt_value_image_drop(&foreign);
    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    const XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void class_recursive_array_construction_keeps_exact_owners(void) {
    typedef struct Tree { uint8_t tag; XrtManagedHeader *children; } Tree;
    const XrLirRecordIdentity tree_key = {.module="image.test",.module_length=10,.name="Tree",.name_length=4};
    const XrLirRecordIdentity holder_key = {.module="image.test",.module_length=10,.name="Holder",.name_length=6};
    XrLirRecordField edge = {.name="children",.name_length=8,.type=XR_LIR_ARRAY};
    const XrLirSumVariant arms[] = {{.name="Empty",.name_length=5},
        {.name="Branch",.name_length=6,.field_count=1}};
    XrLirModule *module = NULL;
    XrLirType tree, holder, tuple;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_internal_recursive_array_sum(module, &tree_key, &edge, 1, arms, 2, &tree));
    const XrLirRecordField field = {.name="children",.name_length=8,.type=XR_LIR_ARRAY,.array_element=tree};
    LIR(xr_lir_internal_named_class_type(module, &holder_key, &field, 1, XR_LIR_TYPE_INVALID, &holder));
    const XrLirRecordField operand = {.type=XR_LIR_ARRAY,.array_element=tree};
    LIR(xr_lir_tuple_type(module, &operand, 1, &tuple));
    LIR(xr_lir_array_catalog_install(module));
    LIR(xr_lir_module_finish(module, NULL));

    Owner owner;
    owner_new(&owner, SIZE_MAX);
    const XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    const XrLirValueLayoutKey keys[] = {{holder,0,0},{tuple,0,0}};
    LAYOUT(xr_lir_value_layouts_create(module, keys, 2, owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValuePlan *plan = NULL;
    uint32_t holder_id = 0, array_id = 0, tuple_id = 0;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, keys[0], &plan, &holder_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, keys[1], &plan, &tuple_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){XR_LIR_ARRAY,tree,0}, &plan, &array_id));
    const XrtValueImage *raw = xr_lir_value_image_view(image);
    XrtValueImagePlans *bound = NULL, *foreign = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, raw, (XrtManagedLease){0}, &bound));
    MANAGED(xrt_value_image_bind(owner.billing, raw, (XrtManagedLease){0}, &foreign));
    XrtBoundClass type = {0};
    XrtBoundInlineArray exact = {0}, wrong = {0};
    MANAGED(xrt_value_image_class(bound, holder_id, &type));
    MANAGED(xrt_value_image_inline_array(bound, array_id, &exact));
    MANAGED(xrt_value_image_inline_array(foreign, array_id, &wrong));
    const XrtValuePlan *tuple_plan = NULL;
    MANAGED(xrt_value_image_get(bound, tuple_id, &tuple_plan));
    CHECK(exact.element != wrong.element);

    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 4, &frame));
    const Tree leaf = {0};
    MANAGED(xrt_array_backing_inline_create(frame, 0, exact.ops, &leaf, 1, 1));
    MANAGED(xrt_array_backing_inline_create(frame, 1, exact.ops, NULL, 0, 0));
    MANAGED(xrt_array_backing_inline_create(frame, 2, wrong.ops, NULL, 0, 0));
    XrtManagedHeader *original = NULL, *replacement = NULL, *wrong_rows = NULL, *saved = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &original));
    MANAGED(xrt_managed_slot_borrow(frame, 1, &replacement));
    MANAGED(xrt_managed_slot_borrow(frame, 2, &wrong_rows));
    CHECK(xrt_value_copy_empty(tuple_plan, &wrong_rows, &saved) == XRT_MANAGED_ARGUMENT && !saved);
    MANAGED(xrt_value_copy_empty(tuple_plan, &original, &saved));
    MANAGED(xrt_class_create(frame, 3, type.ops, &saved));
    XrtManagedHeader *holder_before = NULL, *holder_after = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 3, &holder_before));
    CHECK(xrt_class_create(frame, 3, type.ops, &wrong_rows) == XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(owner.billing, 0);
    CHECK(xrt_class_create(frame, 3, type.ops, &replacement) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    MANAGED(xrt_managed_slot_borrow(frame, 3, &holder_after));
    CHECK(holder_after == holder_before && xr_signed_rc_read(&original->references) == 3 &&
        xr_signed_rc_read(&replacement->references) == 1);
    MANAGED(xrt_class_create(frame, 3, type.ops, &replacement));
    holder_after = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 3, &holder_after));
    const XrtValuePlan *field_plan = NULL;
    const void *rows = NULL;
    MANAGED(xrt_class_field_borrow(holder_after, type.plan, 0, &field_plan, &rows));
    CHECK(field_plan && *(XrtManagedHeader *const *)rows == replacement &&
        xr_signed_rc_read(&original->references) == 2);
    const XrtClassFieldAccess access = {.instance=holder_after,.plan=type.plan,.index=0};
    XrtClassArrayBinding edit = {0};
    CHECK(xrt_class_array_binding(&access, &edit) == XRT_MANAGED_ARGUMENT);

    MANAGED(xrt_managed_root_destroy(&root));
    const void *recovered = NULL;
    MANAGED(xrt_array_backing_inline_at((XrtArrayBacking *)saved, exact.element, 0, &recovered));
    CHECK(((const Tree *)recovered)->tag == 0);
    xrt_value_drop(tuple_plan, &saved);
    xrt_value_image_drop(&bound);
    xrt_value_image_drop(&foreign);
    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    const XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void sum_arrays_keep_active_owners_on_failure_and_copy(bool array_field) {
    typedef struct Row { uint8_t tag; XrtManagedHeader *payload; } Row;
    const XrLirRecordField field = {.type=array_field ? XR_LIR_ARRAY : XR_LIR_STRING,
        .array_element=array_field ? XR_LIR_I64 : XR_LIR_TYPE_INVALID};
    const XrLirSumVariant variants[] = {{.field_count=1}, {.field_begin=1}};
    XrLirModule *module = NULL;
    XrLirType sum;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_sum_type(module, &field, 1, variants, 2, &sum));
    LIR(xr_lir_require_inline_array_element(module, sum));
    LIR(xr_lir_array_catalog_install(module));
    LIR(xr_lir_module_finish(module, NULL));
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    const XrLirValueLayoutKey key = {XR_LIR_ARRAY, sum, 0};
    LAYOUT(xr_lir_value_layouts_create(module, &key, 1, owner.billing, &layouts));
    const XrtValuePlan *array_plan = NULL;
    uint32_t array_id;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, key, &array_plan, &array_id));
    XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    XrtValueImagePlans *received = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, xr_lir_value_image_view(image), (XrtManagedLease){0}, &received));
    XrtBoundInlineArray array = {0};
    MANAGED(xrt_value_image_inline_array(received, array_id, &array));
    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    XrtValuePlanSpec spec;
    MANAGED(xrt_value_plan_view(array.element, &spec));
    CHECK(spec.dynamic_owners && spec.size == sizeof(Row) && spec.alignment == _Alignof(Row) &&
        spec.fields[0].offset == offsetof(Row, payload));

    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtBackingTypes types = {0};
    MANAGED(xrt_backing_types_init(owner.billing, &types));
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 6, &frame));
    if (array_field) {
        const int64_t first_item = 29, next_item = 37;
        MANAGED(xrt_array_backing_i64_create(frame, 3, &types, &first_item, 1, 1));
        MANAGED(xrt_array_backing_i64_create(frame, 4, &types, &next_item, 1, 1));
        MANAGED(xrt_array_backing_u8_create(frame, 5, &types, NULL, 0, 0));
    } else {
        MANAGED(xrt_string_backing_create(frame, 3, &types, "first", 5, 0));
        MANAGED(xrt_string_backing_create(frame, 4, &types, "next", 4, 0));
        MANAGED(xrt_array_backing_i64_create(frame, 5, &types, NULL, 0, 0));
    }
    XrtManagedHeader *first = NULL, *next = NULL, *wrong = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 3, &first));
    MANAGED(xrt_managed_slot_borrow(frame, 4, &next));
    MANAGED(xrt_managed_slot_borrow(frame, 5, &wrong));
    const Row rows[] = {{.payload=first}, {.tag=1, .payload=wrong}};
    const Row invalid[] = {{.payload=first}, {.payload=wrong}};
    const Row append = {.payload=next};
    XrtBillingStats before = xrt_billing_owner_stats(owner.billing);
    CHECK(xrt_array_backing_inline_create(frame, 0, array.ops, invalid, 2, 2) == XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(owner.billing, 0);
    CHECK(xrt_array_backing_inline_create(frame, 0, array.ops, rows, 2, 2) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    CHECK(xr_signed_rc_read(&first->references) == 1 && xr_signed_rc_read(&wrong->references) == 1);
    CHECK(xrt_billing_owner_stats(owner.billing).bytes == before.bytes);
    MANAGED(xrt_array_backing_inline_create(frame, 0, array.ops, rows, 2, 2));
    XrtManagedHeader *original = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &original)); CHECK(xrt_managed_retain(original));
    XrtManagedHeader *alias = original;
    MANAGED(xrt_managed_slot_adopt(frame, 2, &alias)); CHECK(!alias);
    CHECK(xr_signed_rc_read(&first->references) == 2 && xr_signed_rc_read(&wrong->references) == 1);
    XrtPlace binding = {.frame=frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    before = xrt_billing_owner_stats(owner.billing);
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 1, array.ops, array.element,
        &invalid[1]) == XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(owner.billing, 0);
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 1, array.ops, array.element, &append) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(owner.billing, SIZE_MAX);
    atomic_store_explicit(&next->references, INT32_MAX, memory_order_relaxed);
    CHECK(xrt_array_backing_inline_aggregate_append(binding, frame, 1, array.ops, array.element, &append) == XRT_MANAGED_REFCOUNT);
    atomic_store_explicit(&next->references, 1, memory_order_relaxed);
    XrtBillingStats after = xrt_billing_owner_stats(owner.billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    CHECK(xr_signed_rc_read(&first->references) == 2 && xr_signed_rc_read(&next->references) == 1);
    XrtManagedHeader *published = NULL, *pending = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &published)); CHECK(published == original);
    MANAGED(xrt_managed_slot_borrow(frame, 1, &pending)); CHECK(!pending);
    MANAGED(xrt_array_backing_inline_aggregate_append(binding, frame, 1, array.ops, array.element, &append));
    published = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &published)); CHECK(published != original);
    CHECK(((const XrtArrayBacking *)original)->length == 2 && ((const XrtArrayBacking *)published)->length == 3);
    const void *borrow = NULL;
    MANAGED(xrt_array_backing_inline_at((const XrtArrayBacking *)published, array.element, 2, &borrow));
    Row retained = {0};
    MANAGED(xrt_value_copy_empty(array.element, borrow, &retained));
    MANAGED(xrt_managed_root_destroy(&root));
    CHECK(retained.payload == next && xr_signed_rc_read(&retained.payload->references) == 1);
    CHECK(array_field ? xrt_backing_array_matches(retained.payload, XRT_BACKING_ARRAY_I64) :
        xrt_backing_string_matches(retained.payload));
    xrt_value_drop(array.element, &retained);
    xrt_backing_types_drop(&types);
    xrt_value_image_drop(&received);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void inline_arrays_keep_their_element_plan(XrLirType leaf) {
    typedef struct OptionalArray { uint8_t tag; XrtManagedHeader *payload; } OptionalArray;
    XrLirModule *module = NULL;
    XrLirType row, record, optional, other_optional, mixed, unrelated;
    const XrLirRecordIdentity identity = {.module="tests.lir.value_image",
        .module_length=sizeof("tests.lir.value_image")-1,.name="Events",.name_length=6};
    LIR(xr_lir_module_create(NULL, &module));
    if (leaf) LIR(xr_lir_intern_array_element(module, leaf, &row));
    else LIR(xr_lir_internal_json_scalar_type(module, &row));
    LIR(xr_lir_require_inline_array_element(module, row));
    const XrLirRecordField field = {"events", 6, XR_LIR_ARRAY, 0, row};
    LIR(xr_lir_record_type(module, &identity, &field, 1, &record));
    LIR(xr_lir_nullable_array_type(module, row, &optional));
    const XrLirSumVariant variants[] = {{.field_count=1}, {.field_begin=1,.field_count=1}};
    const XrLirRecordField members[] = {{.type=XR_LIR_STRING}, {.type=XR_LIR_ARRAY,.array_element=row}};
    const XrLirRecordField other_members[] = {{.type=XR_LIR_STRING}, {.type=XR_LIR_ARRAY,.array_element=XR_LIR_U8}};
    LIR(xr_lir_sum_type(module, members, 2, variants, 2, &mixed));
    LIR(xr_lir_sum_type(module, other_members, 2, variants, 2, &unrelated));
    CHECK(xr_lir_invoke_edge_owner_type(module, mixed));
    CHECK(!xr_lir_invoke_edge_owner_type(module, unrelated));
    CHECK(xr_lir_internal_invoke_result_type(module, optional));
    const XrLirType invoke_elements[] = {XR_LIR_I1, XR_LIR_I64, XR_LIR_U8, XR_LIR_F64, XR_LIR_STRING};
    for (size_t i = 0; i < sizeof(invoke_elements) / sizeof(*invoke_elements); ++i) {
        LIR(xr_lir_nullable_array_type(module, invoke_elements[i], &other_optional));
        CHECK(xr_lir_internal_invoke_result_type(module, other_optional));
    }
    LIR(xr_lir_array_catalog_install(module));
    LIR(xr_lir_module_finish(module, NULL));

    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    const XrLirValueLayoutKey roots[] = {{record, 0, 0}, {optional, 0, 0}, {mixed, 0, 0}, {unrelated, 0, 0}};
    const XrLirValueLayoutKey row_type = leaf ? (XrLirValueLayoutKey){XR_LIR_ARRAY, leaf, 0} :
        (XrLirValueLayoutKey){row, 0, 0};
    LAYOUT(xr_lir_value_layouts_create(module, roots, sizeof(roots) / sizeof(*roots), owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValueImage *view = xr_lir_value_image_view(image);
    XrtValueImagePlans *receiving = NULL, *other = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, view, (XrtManagedLease){0}, &receiving));
    MANAGED(xrt_value_image_bind(owner.billing, view, (XrtManagedLease){0}, &other));
    uint32_t record_id, row_id, optional_id, mixed_id, unrelated_id;
    const XrtValuePlan *unused = NULL, *plan = NULL, *optional_plan = NULL, *mixed_plan = NULL;
    const XrtValuePlan *element = NULL, *wrong_element = NULL;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[0], &unused, &record_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[1], &unused, &optional_id));
    MANAGED(xrt_value_image_get(receiving, optional_id, &optional_plan));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[2], &unused, &mixed_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[3], &unused, &unrelated_id));
    CHECK(xrt_value_image_collection_union(view, mixed_id - 1));
    CHECK(!xrt_value_image_collection_union(view, unrelated_id - 1));
    MANAGED(xrt_value_image_get(receiving, mixed_id, &mixed_plan));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, row_type, &unused, &row_id));
    MANAGED(xrt_value_image_get(receiving, record_id, &plan));
    MANAGED(xrt_value_image_get(receiving, row_id, &element));
    MANAGED(xrt_value_image_get(other, row_id, &wrong_element));
    CHECK(element != wrong_element);

    XrtManagedOps *ops = NULL, *wrong_ops = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_array_backing_inline_bind(owner.billing, element, &ops));
    MANAGED(xrt_array_backing_inline_bind(owner.billing, wrong_element, &wrong_ops));
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 2, &frame));
    MANAGED(xrt_array_backing_inline_create(frame, 0, ops, NULL, 0, 0));
    MANAGED(xrt_array_backing_inline_create(frame, 1, wrong_ops, NULL, 0, 0));
    XrtManagedHeader *valid = NULL, *wrong = NULL, *target = NULL;
    MANAGED(xrt_managed_slot_take(frame, 0, &valid));
    MANAGED(xrt_managed_slot_borrow(frame, 1, &wrong));
    XrtManagedHeader *original = wrong;
    CHECK(xrt_value_copy_empty(plan, &wrong, &target) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_move_empty(plan, &wrong, &target) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_publish(plan, &wrong, owner.billing) == XRT_MANAGED_ARGUMENT);
    CHECK(!target && wrong == original && xr_signed_rc_read(&wrong->references) == 1);
    MANAGED(xrt_value_copy_empty(plan, &valid, &target));
    CHECK(target == valid && xr_signed_rc_read(&valid->references) == 2);
    xrt_value_drop(plan, &target);

    OptionalArray wrong_array = {1, wrong}, copied = {0};
    CHECK(xrt_value_copy_empty(optional_plan, &wrong_array, &copied) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_move_empty(optional_plan, &wrong_array, &copied) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_publish(optional_plan, &wrong_array, owner.billing) == XRT_MANAGED_ARGUMENT);
    CHECK(wrong_array.tag == 1 && wrong_array.payload == wrong && !copied.tag && !copied.payload &&
        xr_signed_rc_read(&wrong->references) == 1);
    const OptionalArray absent = {0}, inactive_owner = {0, valid}, missing_owner = {1, NULL};
    MANAGED(xrt_value_publish(optional_plan, &absent, owner.billing));
    CHECK(xrt_value_publish(optional_plan, &inactive_owner, owner.billing) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_publish(optional_plan, &missing_owner, owner.billing) == XRT_MANAGED_ARGUMENT);
    const OptionalArray present = {1, valid};
    MANAGED(xrt_value_copy_empty(optional_plan, &present, &copied));
    CHECK(copied.tag == 1 && copied.payload == valid && xr_signed_rc_read(&valid->references) == 2);
    xrt_value_drop(optional_plan, &copied);

    OptionalArray same_shape_other_plan = {1, wrong}, wrong_active_type = {0, valid};
    CHECK(xrt_value_copy_empty(mixed_plan, &same_shape_other_plan, &copied) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_move_empty(mixed_plan, &same_shape_other_plan, &copied) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_publish(mixed_plan, &same_shape_other_plan, owner.billing) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_copy_empty(mixed_plan, &wrong_active_type, &copied) == XRT_MANAGED_ARGUMENT);
    CHECK(!copied.tag && !copied.payload && same_shape_other_plan.tag == 1 &&
        same_shape_other_plan.payload == wrong && xr_signed_rc_read(&wrong->references) == 1);
    CHECK(xr_signed_rc_read(&valid->references) == 1);
    MANAGED(xrt_value_copy_empty(mixed_plan, &present, &copied));
    CHECK(copied.tag == 1 && copied.payload == valid && xr_signed_rc_read(&valid->references) == 2);
    xrt_value_drop(mixed_plan, &copied);
    xrt_value_drop(plan, &valid);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_managed_ops_drop(wrong_ops);
    xrt_managed_ops_drop(ops);
    xrt_value_image_drop(&other);
    xrt_value_image_drop(&receiving);
    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void collection_unions_hold_exact_family(void) {
    typedef struct TaggedOwner { uint8_t tag; XrtManagedHeader *payload; } TaggedOwner;
    typedef union ScalarOrOwner { int64_t integer; XrtManagedHeader *owner; } ScalarOrOwner;
    typedef struct TaggedScalar { uint8_t tag; ScalarOrOwner payload; } TaggedScalar;
    enum { array_count = 4, bool_index = array_count, f64_index, i64_index, string_index, collection_count };
    const XrLirType elements[array_count] = {XR_LIR_I64, XR_LIR_STRING, XR_LIR_I1, XR_LIR_F64};
    const XrtBackingArrayKind families[array_count] = {
        XRT_BACKING_ARRAY_I64, XRT_BACKING_ARRAY_STRING, XRT_BACKING_ARRAY_BOOL, XRT_BACKING_ARRAY_F64};
    const XrLirSumVariant variants[] = {{.field_count=1}, {.field_begin=1,.field_count=1}};
    XrLirModule *module = NULL;
    XrLirValueLayoutKey roots[collection_count + 1] = {{0}};
    LIR(xr_lir_module_create(NULL, &module));
    for (uint32_t i = 0; i < array_count; ++i) {
        const XrLirRecordField fields[] = {{.type=XR_LIR_STRING}, {.type=XR_LIR_ARRAY,.array_element=elements[i]}};
        LIR(xr_lir_sum_type(module, fields, 2, variants, 2, &roots[i].type));
    }
    const XrLirType maps[] = {
        XR_LIR_MAP_STRING_BOOL, XR_LIR_MAP_STRING_F64, XR_LIR_MAP_STRING_I64, XR_LIR_MAP_STRING_STRING};
    for (uint32_t i = bool_index; i < collection_count; ++i) {
        const XrLirRecordField fields[] = {{.type=XR_LIR_STRING}, {.type=maps[i - bool_index]}};
        LIR(xr_lir_sum_type(module, fields, 2, variants, 2, &roots[i].type));
    }
    const XrLirRecordField numeric_fields[] = {{.type=XR_LIR_I64}, {.type=XR_LIR_ARRAY,.array_element=XR_LIR_F64}};
    LIR(xr_lir_sum_type(module, numeric_fields, 2, variants, 2, &roots[collection_count].type));
    for (uint32_t i = 0; i <= collection_count; ++i)
        CHECK(xr_lir_invoke_collection_union(module, roots[i].type));
    LIR(xr_lir_module_finish(module, NULL));

    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_layouts_create(module, roots, sizeof(roots) / sizeof(*roots), owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValueImage *view = xr_lir_value_image_view(image);
    XrtValueImagePlans *receiving = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, view, (XrtManagedLease){0}, &receiving));
    XrtBackingTypes backings = {0};
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(owner.billing, &backings));
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 1, &frame));
    XrtManagedHeader *owners[collection_count] = {0};
    for (uint32_t i = 0; i < array_count; ++i) {
        MANAGED(xrt_array_backing_with_capacity_create(frame, 0, &backings, families[i], 0));
        MANAGED(xrt_managed_slot_take(frame, 0, &owners[i]));
    }
    XrtManagedOps *bool_map = NULL, *f64_map = NULL, *string_map = NULL;
    const XrtMapLiteral empty = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    MANAGED(xrt_map_bool_value_ops(owner.billing, &bool_map));
    MANAGED(xrt_map_bool_literal_create(frame, 0, bool_map, &empty, NULL, &duplicate));
    MANAGED(xrt_managed_slot_take(frame, 0, &owners[bool_index]));
    MANAGED(xrt_map_f64_value_ops(owner.billing, &f64_map));
    MANAGED(xrt_map_f64_literal_create(frame, 0, f64_map, &empty, NULL, &duplicate));
    MANAGED(xrt_managed_slot_take(frame, 0, &owners[f64_index]));
    MANAGED(xrt_map_backing_create(frame, 0, &backings, NULL, NULL, 0));
    MANAGED(xrt_managed_slot_take(frame, 0, &owners[i64_index]));
    MANAGED(xrt_map_string_value_ops(owner.billing, &string_map));
    MANAGED(xrt_map_string_literal_create(frame, 0, string_map, &empty, NULL, &duplicate));
    MANAGED(xrt_managed_slot_take(frame, 0, &owners[string_index]));
    const uint32_t foreign_maps[] = {i64_index, bool_index, f64_index, i64_index};
    for (uint32_t i = 0; i < collection_count; ++i) {
        uint32_t id = 0;
        const XrtValuePlan *unused = NULL, *plan = NULL;
        LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[i], &unused, &id));
        CHECK(xrt_value_image_collection_union(view, id - 1));
        MANAGED(xrt_value_image_get(receiving, id, &plan));
        XrtManagedHeader *foreign = i < array_count ? owners[(i + 1) % array_count] :
            owners[foreign_maps[i - bool_index]];
        TaggedOwner wrong = {1, foreign}, copied = {0}, moved = {0};
        CHECK(xrt_value_copy_empty(plan, &wrong, &copied) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_move_empty(plan, &wrong, &copied) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_publish(plan, &wrong, owner.billing) == XRT_MANAGED_ARGUMENT);
        CHECK(wrong.tag == 1 && wrong.payload == foreign && !copied.tag && !copied.payload &&
            xr_signed_rc_read(&foreign->references) == 1);
        const TaggedOwner genuine = {1, owners[i]};
        MANAGED(xrt_value_copy_empty(plan, &genuine, &copied));
        MANAGED(xrt_value_move_empty(plan, &copied, &moved));
        CHECK(!copied.tag && !copied.payload && moved.tag == 1 && moved.payload == owners[i] &&
            xr_signed_rc_read(&owners[i]->references) == 2);
        xrt_value_drop(plan, &moved);
        CHECK(xr_signed_rc_read(&owners[i]->references) == 1);
    }
    const XrtValuePlan *unused = NULL, *numeric_plan = NULL;
    uint32_t numeric_id;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[collection_count], &unused, &numeric_id));
    CHECK(xrt_value_image_collection_union(view, numeric_id - 1));
    MANAGED(xrt_value_image_get(receiving, numeric_id, &numeric_plan));
    TaggedScalar integer = {.payload.integer=INT64_MIN}, copy = {0};
    MANAGED(xrt_value_copy_empty(numeric_plan, &integer, &copy));
    CHECK(copy.tag == 0 && copy.payload.integer == INT64_MIN);
    MANAGED(xrt_value_publish(numeric_plan, &copy, owner.billing));
    xrt_value_drop(numeric_plan, &copy);
    CHECK(!copy.tag && !copy.payload.owner);
    TaggedScalar wrong_array = {.tag=1,.payload.owner=owners[0]};
    CHECK(xrt_value_copy_empty(numeric_plan, &wrong_array, &copy) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_move_empty(numeric_plan, &wrong_array, &copy) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_value_publish(numeric_plan, &wrong_array, owner.billing) == XRT_MANAGED_ARGUMENT);
    CHECK(!copy.tag && !copy.payload.owner && wrong_array.tag == 1 && wrong_array.payload.owner == owners[0]);
    TaggedScalar valid_array = {.tag=1,.payload.owner=owners[3]};
    MANAGED(xrt_value_copy_empty(numeric_plan, &valid_array, &copy));
    CHECK(copy.tag == 1 && copy.payload.owner == owners[3] && xr_signed_rc_read(&owners[3]->references) == 2);
    xrt_value_drop(numeric_plan, &copy);
    for (uint32_t i = 0; i < collection_count; ++i) xrt_managed_drop(owners[i]);
    xrt_managed_ops_drop(bool_map);
    xrt_managed_ops_drop(f64_map);
    xrt_managed_ops_drop(string_map);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&receiving);
    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void wrapped_json_object_keeps_its_value_plan(void) {
    typedef struct OptionalObject { uint8_t tag; XrtManagedHeader *payload; } OptionalObject;
    XrLirModule *module = NULL;
    XrLirType json, object, optional, mixed;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_internal_json_scalar_type(module, &json));
    LIR(xr_lir_json_map_type(module, json, &object));
    LIR(xr_lir_nullable_type(module, object, &optional));
    CHECK(xr_lir_internal_invoke_result_type(module, optional));
    const XrLirRecordField fields[] = {{.type=XR_LIR_STRING}, {.type=object}};
    const XrLirSumVariant variants[] = {{.field_count=1}, {.field_begin=1,.field_count=1}};
    LIR(xr_lir_sum_type(module, fields, 2, variants, 2, &mixed));
    CHECK(xr_lir_invoke_edge_owner_type(module, mixed));
    LIR(xr_lir_module_finish(module, NULL));

    Owner owner;
    owner_new(&owner, SIZE_MAX);
    const XrLirValueLayoutKey roots[] = {{optional, 0, 0}, {mixed, 0, 0}};
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    LAYOUT(xr_lir_value_layouts_create(module, roots, sizeof(roots) / sizeof(*roots), owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValueImage *view = xr_lir_value_image_view(image);
    XrtValueImagePlans *bound = NULL, *other = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, view, (XrtManagedLease){0}, &bound));
    MANAGED(xrt_value_image_bind(owner.billing, view, (XrtManagedLease){0}, &other));
    const XrtValuePlan *layout = NULL, *plan = NULL, *mixed_plan = NULL, *object_plan = NULL, *other_plan = NULL;
    uint32_t optional_id, mixed_id;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[0], &layout, &optional_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[1], &layout, &mixed_id));
    CHECK(xrt_value_image_collection_union(view, mixed_id - 1));
    MANAGED(xrt_value_image_get(bound, optional_id, &plan));
    MANAGED(xrt_value_image_get(bound, mixed_id, &mixed_plan));
    uint32_t object_id = view->types[optional_id - 1].nullable_element;
    uint32_t json_id = view->types[object_id - 1].element;
    MANAGED(xrt_value_image_get(bound, json_id, &object_plan));
    MANAGED(xrt_value_image_get(other, json_id, &other_plan));
    CHECK(object_plan != other_plan);

    XrtManagedOps *own_ops = NULL, *other_ops = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    const XrtMapLiteral empty = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 2, &frame));
    MANAGED(xrt_map_json_value_ops(owner.billing, object_plan, &own_ops));
    MANAGED(xrt_map_json_value_ops(owner.billing, other_plan, &other_ops));
    MANAGED(xrt_map_json_literal_create(frame, 0, own_ops, &empty, NULL, &duplicate));
    MANAGED(xrt_map_json_literal_create(frame, 1, other_ops, &empty, NULL, &duplicate));

    OptionalObject valid = {.tag=1}, none = {0}, copy = {0}, moved = {0};
    XrtManagedHeader *wrong = NULL;
    MANAGED(xrt_managed_slot_take(frame, 0, &valid.payload));
    MANAGED(xrt_managed_slot_borrow(frame, 1, &wrong));
    CHECK(valid.payload && wrong && valid.payload != wrong);
    MANAGED(xrt_value_copy_empty(plan, &none, &copy));
    MANAGED(xrt_value_move_empty(plan, &copy, &moved));
    CHECK(!moved.tag && !moved.payload);

    OptionalObject invalid[] = {{1, wrong}, {0, valid.payload}, {2, valid.payload}, {1, NULL}};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        const OptionalObject before = invalid[i];
        CHECK(xrt_value_copy_empty(plan, &invalid[i], &copy) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_move_empty(plan, &invalid[i], &copy) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_publish(plan, &invalid[i], owner.billing) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_copy_empty(mixed_plan, &invalid[i], &copy) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_move_empty(mixed_plan, &invalid[i], &copy) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_publish(mixed_plan, &invalid[i], owner.billing) == XRT_MANAGED_ARGUMENT);
        CHECK(invalid[i].tag == before.tag && invalid[i].payload == before.payload && !copy.tag && !copy.payload);
        CHECK(xr_signed_rc_read(&valid.payload->references) == 1 && xr_signed_rc_read(&wrong->references) == 1);
    }

    MANAGED(xrt_value_copy_empty(mixed_plan, &valid, &copy));
    CHECK(copy.tag == 1 && copy.payload == valid.payload);
    xrt_value_drop(mixed_plan, &copy);
    MANAGED(xrt_value_copy_empty(plan, &valid, &copy));
    MANAGED(xrt_value_move_empty(plan, &copy, &moved));
    CHECK(!copy.tag && !copy.payload && moved.tag == 1 && moved.payload == valid.payload);
    xrt_value_drop(plan, &valid);
    MANAGED(xrt_value_publish(plan, &moved, owner.billing));
    xrt_value_drop(plan, &moved);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_managed_ops_drop(other_ops);
    xrt_managed_ops_drop(own_ops);
    xrt_value_image_drop(&other);
    xrt_value_image_drop(&bound);
    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void nullable_json_value_checks_its_selected_arm(void) {
    typedef union JsonPayload { uint64_t number; XrtManagedHeader *owner; } JsonPayload;
    typedef struct JsonValue { uint8_t arm; JsonPayload payload; } JsonValue;
    typedef struct OptionalValue { uint8_t tag; JsonValue value; } OptionalValue;
    XrLirModule *module = NULL;
    XrLirType json, optional;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_internal_json_scalar_type(module, &json));
    LIR(xr_lir_nullable_type(module, json, &optional));
    CHECK(xr_lir_internal_invoke_result_type(module, optional));
    LIR(xr_lir_module_finish(module, NULL));

    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrLirValueLayoutKey key = {optional, 0, 0};
    XrLirValueLayouts *layouts = NULL;
    const XrtValuePlan *plan = NULL;
    uint32_t id;
    LAYOUT(xr_lir_value_layouts_create(module, &key, 1, owner.billing, &layouts));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, key, &plan, &id));
    XrtValuePlanSpec spec, value;
    MANAGED(xrt_value_plan_view(plan, &spec));
    MANAGED(xrt_value_plan_view(spec.nullable.element, &value));
    CHECK(spec.dynamic_owners && !spec.owned_count && spec.size == sizeof(OptionalValue) &&
        spec.nullable.payload_offset == offsetof(OptionalValue, value) &&
        value.json_scalar && value.sum.payload_offset == offsetof(JsonValue, payload));

    XrtBackingTypes backings = {0};
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(owner.billing, &backings));
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 2, &frame));
    MANAGED(xrt_string_backing_create(frame, 0, &backings, "leaf", 4, 0));
    MANAGED(xrt_map_backing_create(frame, 1, &backings, NULL, NULL, 0));
    XrtManagedHeader *text = NULL, *wrong = NULL;
    MANAGED(xrt_managed_slot_take(frame, 0, &text));
    MANAGED(xrt_managed_slot_borrow(frame, 1, &wrong));

    OptionalValue none = {0}, literal_null = {.tag=1}, copy = {0}, moved = {0};
    MANAGED(xrt_value_copy_empty(plan, &none, &copy));
    CHECK(!copy.tag);
    MANAGED(xrt_value_copy_empty(plan, &literal_null, &copy));
    CHECK(copy.tag == 1 && copy.value.arm == XR_XIR_JSON_NULL_ARM && !copy.value.payload.owner);
    xrt_value_drop(plan, &copy);

    OptionalValue invalid[] = {
        {0, {XR_XIR_JSON_STRING_ARM, {.owner=text}}},
        {0, {XR_XIR_JSON_NULL_ARM, {.owner=text}}},
        {1, {XR_XIR_JSON_NULL_ARM, {.owner=text}}},
        {1, {XR_XIR_JSON_STRING_ARM, {.owner=NULL}}},
        {1, {XR_XIR_JSON_STRING_ARM, {.owner=wrong}}},
        {1, {XR_XIR_JSON_OBJECT_ARM, {.owner=text}}},
        {1, {XR_XIR_JSON_ARM_COUNT, {.owner=text}}},
        {2, {XR_XIR_JSON_STRING_ARM, {.owner=text}}},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        const OptionalValue before = invalid[i];
        XrtManagedPublication publication = {.billing=owner.billing};
        CHECK(xrt_value_copy_empty(plan, &invalid[i], &copy) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_move_empty(plan, &invalid[i], &copy) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_prepare_publication(plan, &invalid[i], &publication) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_publish(plan, &invalid[i], owner.billing) == XRT_MANAGED_ARGUMENT);
        CHECK(!publication.count && !publication.storage && !copy.tag && !copy.value.payload.owner);
        CHECK(invalid[i].tag == before.tag && invalid[i].value.arm == before.value.arm &&
            invalid[i].value.payload.owner == before.value.payload.owner);
        CHECK(xr_signed_rc_read(&text->references) == 1 && xr_signed_rc_read(&wrong->references) == 1);
    }

    OptionalValue string = {1, {XR_XIR_JSON_STRING_ARM, {.owner=text}}};
    MANAGED(xrt_value_copy_empty(plan, &string, &copy));
    MANAGED(xrt_value_move_empty(plan, &copy, &moved));
    CHECK(!copy.tag && !copy.value.payload.owner && moved.tag == 1 &&
        moved.value.arm == XR_XIR_JSON_STRING_ARM && moved.value.payload.owner == text);
    xrt_value_drop(plan, &string);
    MANAGED(xrt_value_publish(plan, &moved, owner.billing));
    xrt_value_drop(plan, &moved);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&backings);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void nullable_arrays_keep_their_exact_backing(void) {
    typedef struct OptionalArray { uint8_t tag; XrtManagedHeader *payload; } OptionalArray;
    typedef struct OptionalI64 { uint8_t tag; int64_t payload; } OptionalI64;
    typedef struct Row { OptionalArray bytes, items, texts; } Row;
    XrLirModule *module = NULL, *imported = NULL;
    XrLirType bytes, items, texts, flags, scalar, again, row_type, holder_type;
    LIR(xr_lir_module_create(NULL, &module));
    CHECK(xr_lir_nullable_type(module, XR_LIR_ARRAY, &bytes) == XR_LIR_INVALID_ARGUMENT);
    xr_lir_module_destroy(module); module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    CHECK(xr_lir_nullable_array_type(module, XR_LIR_U64, &bytes) == XR_LIR_INVALID_ARGUMENT);
    xr_lir_module_destroy(module); module = NULL;

    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_nullable_array_type(module, XR_LIR_U8, &bytes));
    LIR(xr_lir_nullable_array_type(module, XR_LIR_I64, &items));
    LIR(xr_lir_nullable_array_type(module, XR_LIR_STRING, &texts));
    LIR(xr_lir_nullable_array_type(module, XR_LIR_I1, &flags));
    /* Grow the index before finding the existing shapes again. */
    for (uint32_t count = 1; count <= 64; ++count)
        LIR(xr_lir_fixed_array_type(module, XR_LIR_U8, count, &again));
    LIR(xr_lir_nullable_array_type(module, XR_LIR_U8, &again)); CHECK(again == bytes);
    LIR(xr_lir_nullable_array_type(module, XR_LIR_I64, &again)); CHECK(again == items && items != bytes);
    LIR(xr_lir_nullable_array_type(module, XR_LIR_STRING, &again)); CHECK(again == texts && texts != bytes && texts != items);
    LIR(xr_lir_nullable_array_type(module, XR_LIR_I1, &again)); CHECK(again == flags && flags != bytes && flags != items && flags != texts);
    XrLirTypeView shape;
    LIR(xr_lir_type_view(module, bytes, &shape)); CHECK(shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_ARRAY);
    LIR(xr_lir_type_view(module, items, &shape)); CHECK(shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_ARRAY);
    CHECK(xr_lir_nullable_array_element(module, bytes) == XR_LIR_U8);
    CHECK(xr_lir_nullable_array_element(module, items) == XR_LIR_I64);
    CHECK(xr_lir_nullable_array_element(module, texts) == XR_LIR_STRING);
    LIR(xr_lir_nullable_type(module, XR_LIR_I64, &scalar));
    CHECK(xr_lir_nullable_array_element(module, scalar) == XR_LIR_TYPE_INVALID);

    const XrLirRecordField fields[] = {{"bytes",5,bytes,0,0},{"items",5,items,0,0},{"texts",5,texts,0,0}};
    const XrLirRecordIdentity record = {.module="tests.lir.value_image",.module_length=sizeof("tests.lir.value_image")-1,
        .name="ArrayPair",.name_length=sizeof("ArrayPair")-1};
    LIR(xr_lir_record_type(module, &record, fields, 3, &row_type));
    LIR(xr_lir_internal_class_type(module, row_type, XR_LIR_TYPE_INVALID, &holder_type));
    LIR(xr_lir_module_finish(module, NULL));
    LIR(xr_lir_module_create(NULL, &imported));
    LIR(xr_lir_import_type(imported, module, items, &again));
    CHECK(xr_lir_nullable_array_element(imported, again) == XR_LIR_I64);
    LIR(xr_lir_import_type(imported, module, bytes, &again));
    CHECK(xr_lir_nullable_array_element(imported, again) == XR_LIR_U8);
    LIR(xr_lir_import_type(imported, module, texts, &again));
    CHECK(xr_lir_nullable_array_element(imported, again) == XR_LIR_STRING);
    LIR(xr_lir_import_type(imported, module, flags, &again));
    CHECK(xr_lir_nullable_array_element(imported, again) == XR_LIR_I1);
    xr_lir_module_destroy(imported);

    Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL; XrLirValueImage *image = NULL;
    const XrLirValueLayoutKey roots[] = {{holder_type,0,0},{scalar,0,0},{flags,0,0}};
    LAYOUT(xr_lir_value_layouts_create(module, roots, sizeof(roots)/sizeof(*roots), owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValueImage *view = xr_lir_value_image_view(image);
    const XrLirType types[] = {bytes,items,texts,flags,scalar,holder_type};
    const XrtValueKind families[] = {XRT_VALUE_ARRAY_U8,XRT_VALUE_ARRAY_I64,XRT_VALUE_ARRAY_STRING,XRT_VALUE_ARRAY_BOOL};
    uint32_t ids[sizeof(types)/sizeof(*types)];
    for (size_t i = 0; i < sizeof(ids)/sizeof(*ids); ++i) {
        const XrtValuePlan *plan = NULL;
        LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){types[i],0,0}, &plan, &ids[i]));
    }
    for (size_t i = 0; i < sizeof(families)/sizeof(*families); ++i) {
        const XrtValueImageType *type = &view->types[ids[i] - 1];
        CHECK(type->kind == XRT_VALUE_NULLABLE && type->nullable_tag == 0 && type->count == 0);
        CHECK(type->size == sizeof(OptionalArray) && type->alignment == _Alignof(OptionalArray));
        CHECK(type->nullable_payload == offsetof(OptionalArray,payload) && type->owned_count == 1);
        CHECK(view->owned_offsets[type->first_owned] == type->nullable_payload);
        CHECK(type->nullable_element && type->nullable_element < ids[i] &&
            view->types[type->nullable_element - 1].kind == families[i]);
    }
    const XrtValueImageType *old = &view->types[ids[4] - 1];
    CHECK(old->kind == XRT_VALUE_NULLABLE && old->nullable_payload == offsetof(OptionalI64,payload) &&
        old->size == sizeof(OptionalI64) && !old->owned_count && old->nullable_element &&
        view->types[old->nullable_element - 1].kind == XRT_VALUE_I64);

    XrtValueImagePlans *bound = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, view, (XrtManagedLease){0}, &bound));
    xr_lir_value_image_destroy(image); xr_lir_value_layouts_destroy(layouts); xr_lir_module_destroy(module);
    XrtBoundClass holder = {0}; MANAGED(xrt_value_image_class(bound, ids[5], &holder));
    XrtBackingTypes backings = {0}; XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(owner.billing, &backings));
    MANAGED(xrt_managed_root_new(owner.billing, &root)); MANAGED(xrt_managed_frame_enter(root, 5, &frame));
    MANAGED(xrt_array_backing_u8_create(frame, 0, &backings, (const uint8_t[]){7}, 1, 1));
    MANAGED(xrt_array_backing_i64_create(frame, 1, &backings, (const int64_t[]){-4}, 1, 1));
    MANAGED(xrt_array_backing_string_create(frame, 2, &backings, NULL, 0, 0));
    MANAGED(xrt_array_backing_bool_create(frame, 3, &backings, (const uint8_t[]){1}, 1, 1));
    XrtManagedHeader *owners[4] = {0};
    for (size_t i = 0; i < sizeof(owners)/sizeof(*owners); ++i)
        MANAGED(xrt_managed_slot_borrow(frame, i, &owners[i]));
    for (size_t i = 0; i < sizeof(families)/sizeof(*families); ++i) {
        const XrtValuePlan *plan = NULL; MANAGED(xrt_value_image_get(bound, ids[i], &plan));
        OptionalArray some = {1,owners[i]}, none = {0}, copy = {0};
        MANAGED(xrt_value_copy_empty(plan, &none, &copy)); CHECK(!copy.tag && !copy.payload);
        MANAGED(xrt_value_copy_empty(plan, &some, &copy)); CHECK(copy.tag && copy.payload == owners[i]);
        CHECK(xr_signed_rc_read(&owners[i]->references) == 2);
        MANAGED(xrt_value_move_empty(plan, &copy, &none)); CHECK(!copy.tag && !copy.payload && none.payload == owners[i]);
        xrt_value_drop(plan, &none); CHECK(xr_signed_rc_read(&owners[i]->references) == 1);
        OptionalArray forged[] = {{1,owners[(i+1) % (sizeof(owners)/sizeof(*owners))]},{1,NULL},{0,owners[i]},{2,owners[i]}};
        for (size_t n = 0; n < sizeof(forged)/sizeof(*forged); ++n) {
            CHECK(xrt_value_copy_empty(plan, &forged[n], &copy) == XRT_MANAGED_ARGUMENT);
            CHECK(xrt_value_move_empty(plan, &forged[n], &copy) == XRT_MANAGED_ARGUMENT);
            CHECK(!copy.tag && !copy.payload);
        }
    }
    Row row = {{1,owners[0]},{1,owners[1]},{1,owners[2]}};
    MANAGED(xrt_class_create(frame, 4, holder.ops, &row));
    XrtManagedHeader *saved = NULL; MANAGED(xrt_managed_slot_borrow(frame, 4, &saved));
    row.bytes.payload = owners[1]; CHECK(xrt_class_create(frame, 4, holder.ops, &row) == XRT_MANAGED_ARGUMENT);
    row.bytes = (OptionalArray){0}; row.items.payload = owners[0];
    CHECK(xrt_class_create(frame, 4, holder.ops, &row) == XRT_MANAGED_ARGUMENT);
    XrtManagedHeader *current = NULL; MANAGED(xrt_managed_slot_borrow(frame, 4, &current)); CHECK(current == saved);
    row.items.payload = owners[1]; row.texts.payload = owners[0];
    CHECK(xrt_class_create(frame, 4, holder.ops, &row) == XRT_MANAGED_ARGUMENT);
    row.texts.payload = owners[2]; MANAGED(xrt_class_create(frame, 4, holder.ops, &row));
    CHECK(xr_signed_rc_read(&owners[0]->references) == 1 && xr_signed_rc_read(&owners[1]->references) == 2 &&
        xr_signed_rc_read(&owners[2]->references) == 2);
    MANAGED(xrt_managed_root_destroy(&root)); xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&bound); owner_drop(&owner); CHECK(owner.audit.final == 1);
}
static void class_array_elements_keep_their_exact_backing(void) {
    typedef struct OptionalArray { uint8_t tag; XrtManagedHeader *payload; } OptionalArray;
    const size_t offsets[] = {0, offsetof(OptionalArray,payload)};
    const XrtValueImageSlot fields[] = {{.type=1,.name_length=5}};
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_I64,.size=8,.alignment=8},
        {.kind=XRT_VALUE_RECORD,.size=8,.alignment=8,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=2},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=2},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=3},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=4},
        {.kind=XRT_VALUE_NULLABLE,.size=sizeof(OptionalArray),.alignment=_Alignof(OptionalArray),
            .first_owned=1,.owned_count=1,.nullable_element=5,.nullable_payload=offsetof(OptionalArray,payload)},
    };
    const XrtValueImage image = {.types=types,.type_count=sizeof(types)/sizeof(*types),.slots=fields,.slot_count=1,
        .owned_offsets=offsets,.owned_count=sizeof(offsets)/sizeof(*offsets),.names="count",.name_bytes=5};
    Owner owner; owner_new(&owner, SIZE_MAX);
    XrtValueImagePlans *bound = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, &image, (XrtManagedLease){0}, &bound));
    XrtBoundClass type = {0}, other = {0};
    XrtBoundInlineArray array_type = {0}, other_array_type = {0};
    MANAGED(xrt_value_image_class(bound, 3, &type));
    MANAGED(xrt_value_image_class(bound, 4, &other));
    MANAGED(xrt_value_image_inline_array(bound, 5, &array_type));
    MANAGED(xrt_value_image_inline_array(bound, 6, &other_array_type));
    const XrtValuePlan *optional = NULL;
    MANAGED(xrt_value_image_get(bound, 7, &optional));
    CHECK(array_type.element == type.plan && other_array_type.element == other.plan && other.plan != type.plan);
    XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 4, &frame));
    int64_t count = 42;
    MANAGED(xrt_class_create(frame, 0, type.ops, &count));
    MANAGED(xrt_class_create(frame, 1, other.ops, &count));
    XrtManagedHeader *original = NULL, *wrong = NULL, *array = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &original));
    MANAGED(xrt_managed_slot_borrow(frame, 1, &wrong));
    XrtManagedHeader *rows[] = {original, original};
    MANAGED(xrt_array_backing_inline_create(frame, 2, array_type.ops, rows, 2, 2));
    MANAGED(xrt_managed_slot_borrow(frame, 2, &array));
    MANAGED(xrt_array_backing_inline_create(frame, 3, other_array_type.ops, NULL, 0, 0));
    XrtManagedHeader *wrong_array = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 3, &wrong_array));
    OptionalArray some = {1,array}, none = {0}, copy = {0}, held = {0};
    MANAGED(xrt_value_copy_empty(optional, &none, &copy));
    MANAGED(xrt_value_copy_empty(optional, &some, &copy));
    MANAGED(xrt_value_move_empty(optional, &copy, &held));
    CHECK(held.tag == 1 && held.payload == array && !copy.tag && !copy.payload);
    OptionalArray forged[] = {{1,wrong_array},{1,NULL},{0,array},{2,array}};
    for (size_t i = 0; i < sizeof(forged)/sizeof(*forged); ++i) {
        CHECK(xrt_value_copy_empty(optional, &forged[i], &copy) == XRT_MANAGED_ARGUMENT);
        CHECK(xrt_value_move_empty(optional, &forged[i], &copy) == XRT_MANAGED_ARGUMENT);
        CHECK(!copy.tag && !copy.payload);
    }
    CHECK(xr_signed_rc_read(&array->references) == 2 && xr_signed_rc_read(&wrong_array->references) == 1);
    CHECK(xr_signed_rc_read(&original->references) == 3);
    size_t allocations = owner.audit.allocations;
    rows[1] = wrong;
    CHECK(xrt_array_backing_inline_create(frame, 2, array_type.ops, rows, 2, 2) == XRT_MANAGED_ARGUMENT);
    rows[1] = NULL;
    CHECK(xrt_array_backing_inline_create(frame, 2, array_type.ops, rows, 2, 2) == XRT_MANAGED_ARGUMENT);
    XrtManagedHeader *current = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 2, &current));
    CHECK(current == array && owner.audit.allocations == allocations &&
        xr_signed_rc_read(&original->references) == 3 && xr_signed_rc_read(&wrong->references) == 1);
    MANAGED(xrt_managed_slot_drop(frame, 0));
    const void *row = NULL;
    CHECK(xrt_array_backing_inline_at((const XrtArrayBacking *)array, other.plan, 1, &row) == XRT_MANAGED_ARGUMENT && !row);
    MANAGED(xrt_array_backing_inline_at((const XrtArrayBacking *)array, type.plan, 1, &row));
    XrtManagedHeader *kept = NULL;
    MANAGED(xrt_value_copy_empty(type.plan, row, &kept)); CHECK(kept == original);
    MANAGED(xrt_managed_slot_drop(frame, 2));
    CHECK(xr_signed_rc_read(&kept->references) == 3);
    row = NULL;
    MANAGED(xrt_array_backing_inline_at((const XrtArrayBacking *)held.payload, type.plan, 0, &row));
    CHECK(*(XrtManagedHeader *const *)row == kept);
    xrt_value_drop(optional, &held);
    CHECK(xr_signed_rc_read(&kept->references) == 1);
    const XrtValuePlan *field = NULL; const void *payload = NULL;
    MANAGED(xrt_class_field_borrow(kept, type.plan, 0, &field, &payload));
    CHECK(*(const int64_t *)payload == count);
    xrt_value_drop(type.plan, &kept);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_value_image_drop(&bound); owner_drop(&owner); CHECK(owner.audit.final == 1);
}
static void imported_nullable_array_elements_are_remapped(void) {
    const XrLirRecordField member = {"count",5,XR_LIR_I64,0,0};
    XrLirRecordIdentity identity = {.module="tests.lir.value_image",.module_length=sizeof("tests.lir.value_image")-1,
        .name="Row",.name_length=3};
    XrLirModule *source = NULL;
    XrLirType other, element, optional;
    LIR(xr_lir_module_create(NULL, &source));
    LIR(xr_lir_internal_named_class_type(source, &identity, &member, 1, XR_LIR_TYPE_INVALID, &element));
    LIR(xr_lir_require_inline_array_element(source, element));
    LIR(xr_lir_nullable_array_type(source, element, &optional));
    LIR(xr_lir_array_catalog_install(source));
    LIR(xr_lir_module_finish(source, NULL));
    for (unsigned selective = 0; selective < 2; ++selective) {
        XrLirModule *target = NULL;
        XrLirType received = optional;
        LIR(xr_lir_module_create(NULL, &target));
        if (selective) {
            identity.name = "Alt";
            LIR(xr_lir_internal_named_class_type(target, &identity, &member, 1, XR_LIR_TYPE_INVALID, &other));
            LIR(xr_lir_require_inline_array_element(target, other));
            LIR(xr_lir_import_type(target, source, optional, &received));
            CHECK(received != optional && xr_lir_nullable_array_element(target, received) != other);
        } else {
            LIR(xr_lir_copy_types(target, source));
        }
        LIR(xr_lir_array_catalog_install(target));
        LIR(xr_lir_module_finish(target, NULL));
        XrLirType received_element = xr_lir_nullable_array_element(target, received);
        XrLirType payload;
        XrLirRecordIdentity received_identity;
        CHECK(xr_lir_class_payload(target, received_element, &payload));
        CHECK(xr_lir_record_identity(target, payload, &received_identity) == XR_LIR_OK &&
            received_identity.name_length == 3 && !memcmp(received_identity.name, "Row", 3));
        CHECK(xr_lir_inline_array_ordinal(target, received_element) == selective + 1);
        xr_lir_module_destroy(target);
    }
    xr_lir_module_destroy(source);
}
static void class_optional_i64_fields_keep_their_inline_layout(void) {
    typedef struct OptionalI64 { uint8_t tag; int64_t payload; } OptionalI64;
    typedef struct Row { OptionalI64 uid; int64_t size; OptionalI64 gid; } Row;
    const XrLirRecordIdentity identity = {.module="tests.lir.value_image",.module_length=sizeof("tests.lir.value_image")-1,
        .name="Metadata",.name_length=sizeof("Metadata")-1};
    XrLirModule *module = NULL;
    XrLirType optional, class_type, derived_type;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_nullable_type(module, XR_LIR_I64, &optional));
    const XrLirRecordField fields[] = {{"uid",3,optional,XR_LIR_RECORD_MUTABLE,0},
        {"size",4,XR_LIR_I64,0,0},{"gid",3,optional,0,0}};
    LIR(xr_lir_internal_named_class_type(module, &identity, fields, 3, XR_LIR_TYPE_INVALID, &class_type));
    XrLirRecordIdentity derived = identity;
    derived.name = "DerivedMetadata";
    derived.name_length = sizeof("DerivedMetadata") - 1;
    LIR(xr_lir_internal_named_class_type(module, &derived, fields, 3, class_type, &derived_type));
    LIR(xr_lir_module_finish(module, NULL));
    for (unsigned selective = 0; selective < 2; ++selective) {
        XrLirModule *receiving = NULL;
        XrLirType received = derived_type, row;
        LIR(xr_lir_module_create(NULL, &receiving));
        if (selective) {
            XrLirType extra;
            LIR(xr_lir_nullable_type(receiving, XR_LIR_I1, &extra));
            LIR(xr_lir_import_type(receiving, module, derived_type, &received));
            CHECK(received != derived_type);
        } else {
            LIR(xr_lir_copy_types(receiving, module));
        }
        CHECK(xr_lir_class_payload(receiving, xr_lir_class_parent(receiving, received), &row));
        CHECK(!xr_lir_internal_type_valid(receiving, row, true) && !xr_lir_inline_aggregate_type(receiving, row));
        CHECK(xr_lir_internal_types_valid(receiving));
        if (selective) {
            LIR(xr_lir_require_inline_array_element(receiving, received));
            CHECK(xr_lir_internal_array_element(receiving, received));
            CHECK(xr_lir_require_inline_array_element(receiving, row) == XR_LIR_UNSUPPORTED);
        } else {
            const XrLirRecordField tuple_member = {.type=row};
            XrLirType refused = XR_LIR_I64;
            CHECK(xr_lir_tuple_type(receiving, &tuple_member, 1, &refused) == XR_LIR_INVALID_ARGUMENT &&
                refused == XR_LIR_I64);
        }
        xr_lir_module_destroy(receiving);
    }

    Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    const XrLirValueLayoutKey key = {class_type,0,0};
    LAYOUT(xr_lir_value_layouts_create(module, &key, 1, owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValuePlan *class_plan = NULL;
    uint32_t id;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, key, &class_plan, &id));
    const XrtValueImage *view = xr_lir_value_image_view(image);
    const XrtValueImageType *payload = &view->types[view->types[id - 1].element - 1];
    CHECK(payload->kind == XRT_VALUE_RECORD && payload->size == sizeof(Row) &&
        !payload->owned_count && payload->field_count == 3 && view->slot_count == 3);
    const XrtValueImageSlot *slots = view->slots;
    CHECK(slots[0].offset == offsetof(Row,uid) && slots[1].offset == offsetof(Row,size) &&
        slots[2].offset == offsetof(Row,gid) && slots[0].type == slots[2].type &&
        slots[0].flags == XRT_VALUE_FIELD_MUTABLE && !slots[2].flags);
    const XrtValueImageType *member = &view->types[slots[0].type - 1];
    CHECK(member->kind == XRT_VALUE_NULLABLE && member->size == sizeof(OptionalI64) &&
        member->nullable_tag == offsetof(OptionalI64,tag) && member->nullable_payload == offsetof(OptionalI64,payload) &&
        !member->owned_count && view->types[member->nullable_element - 1].kind == XRT_VALUE_I64);

    XrtValueImageSlot forged_slots[3];
    memcpy(forged_slots, slots, sizeof(forged_slots));
    forged_slots[2].offset = forged_slots[1].offset;
    XrtValueImage forged = *view;
    forged.slots = forged_slots;
    XrtValueImagePlans *bound = NULL;
    CHECK(xrt_value_image_bind(owner.billing, &forged, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT && !bound);
    XrtValueImageType forged_types[16];
    CHECK(view->type_count <= sizeof(forged_types) / sizeof(*forged_types));
    memcpy(forged_types, view->types, sizeof(*forged_types) * view->type_count);
    forged_types[view->types[id - 1].element - 1].flags = XRT_VALUE_RECORD_SCALAR_OPTIONALS;
    forged = *view;
    forged.types = forged_types;
    CHECK(xrt_value_image_bind(owner.billing, &forged, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT && !bound);
    MANAGED(xrt_value_image_bind(owner.billing, view, (XrtManagedLease){0}, &bound));
    xr_lir_value_image_destroy(image); xr_lir_value_layouts_destroy(layouts); xr_lir_module_destroy(module);

    XrtBoundClass type = {0};
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_value_image_class(bound, id, &type));
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 1, &frame));
    Row row = {{1,0},7,{0,0}};
    MANAGED(xrt_class_create(frame, 0, type.ops, &row));
    XrtManagedHeader *original = NULL, *current = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &original));
    size_t allocations = owner.audit.allocations;
    XrtValuePlanSpec class_spec;
    MANAGED(xrt_value_plan_view(type.plan, &class_spec));
    const XrtValueSlotSpec nested = {.type=class_spec.element,.name="nested",.name_length=6};
    const XrtValuePlanSpec nested_row = {.kind=XRT_VALUE_RECORD,.size=sizeof(Row),.alignment=_Alignof(Row),
        .fields=&nested,.field_count=1};
    XrtValuePlan *rejected = NULL;
    CHECK(xrt_value_plan_new(owner.billing, &nested_row, &rejected) == XRT_MANAGED_ARGUMENT && !rejected);
    row.uid.tag = 2;
    CHECK(xrt_class_create(frame, 0, type.ops, &row) == XRT_MANAGED_ARGUMENT);
    MANAGED(xrt_managed_slot_borrow(frame, 0, &current));
    CHECK(current == original && owner.audit.allocations == allocations);

    const XrtValuePlan *uid = NULL, *gid = NULL;
    const void *uid_bytes = NULL, *gid_bytes = NULL;
    MANAGED(xrt_class_field_borrow(current, type.plan, 0, &uid, &uid_bytes));
    MANAGED(xrt_class_field_borrow(current, type.plan, 2, &gid, &gid_bytes));
    OptionalI64 some = {0}, none = {0};
    CHECK(uid == gid);
    MANAGED(xrt_value_copy_empty(uid, uid_bytes, &some));
    MANAGED(xrt_value_copy_empty(gid, gid_bytes, &none));
    OptionalI64 replacement = {1,-29};
    MANAGED(xrt_class_scalar_field_write(current, type.plan, 0, &replacement, sizeof(replacement)));
    CHECK(xrt_class_scalar_field_write(current, type.plan, 2, &replacement, sizeof(replacement)) == XRT_MANAGED_ARGUMENT);
    replacement.tag = 2;
    CHECK(xrt_class_scalar_field_write(current, type.plan, 0, &replacement, sizeof(replacement)) == XRT_MANAGED_ARGUMENT);
    CHECK(((const OptionalI64 *)uid_bytes)->tag == 1 && ((const OptionalI64 *)uid_bytes)->payload == -29);
    MANAGED(xrt_class_scalar_field_write(current, type.plan, 0, uid_bytes, sizeof(replacement)));
    CHECK(((const OptionalI64 *)uid_bytes)->tag == 1 && ((const OptionalI64 *)uid_bytes)->payload == -29);
    memset(&replacement, 0xff, sizeof(replacement));
    replacement.tag = 0;
    MANAGED(xrt_class_scalar_field_write(current, type.plan, 0, &replacement, sizeof(replacement)));
    const unsigned char zero[sizeof(OptionalI64)] = {0};
    CHECK(!memcmp(uid_bytes, zero, sizeof(zero)));
    CHECK(((const OptionalI64 *)gid_bytes)->tag == 0);
    CHECK(owner.audit.allocations == allocations);
    MANAGED(xrt_managed_root_destroy(&root));
    CHECK(some.tag == 1 && some.payload == 0 && none.tag == 0);
    xrt_value_image_drop(&bound); owner_drop(&owner); CHECK(owner.audit.final == 1);
}
static void payloadless_enums_keep_their_tuple_field_identity(void) {
    typedef struct EnumTuple {
        uint8_t first, flag;
        XrtManagedHeader *text;
        uint8_t second;
        int64_t number;
    } EnumTuple;
    XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    const XrLirSumVariant variants[] = {{.name="Normal",.name_length=6},{.name="Urgent",.name_length=6}};
    XrLirType first, second, anonymous, with_payload, tuple;
    const XrLirRecordIdentity left = {.module="left",.module_length=4,.name="Level",.name_length=5};
    const XrLirRecordIdentity right = {.module="right",.module_length=5,.name="Level",.name_length=5};
    LIR(xr_lir_internal_payloadless_enum_type(module, &left, variants, 2, &first));
    LIR(xr_lir_internal_payloadless_enum_type(module, &right, variants, 2, &second));
    CHECK(first != second);
    const XrLirSumVariant no_names[] = {{0},{0}};
    LIR(xr_lir_sum_type(module, NULL, 0, no_names, 2, &anonymous));
    const XrLirRecordIdentity payload_type = {.module="left",.module_length=4,.name="Payload",.name_length=7};
    const XrLirRecordField payload_field = {.name="text",.name_length=4,.type=XR_LIR_STRING};
    const XrLirSumVariant payload_variant = {.name="Present",.name_length=7,.field_count=1};
    LIR(xr_lir_error_sum_type(module, &payload_type, &payload_field, 1, &payload_variant, 1, &with_payload));
    CHECK(!xr_lir_tuple_field_type(module, anonymous, 0) && !xr_lir_tuple_field_type(module, with_payload, 0));
    const XrLirRecordField fields[] = {{.type=first},{.type=XR_LIR_I1},{.type=XR_LIR_STRING},
        {.type=second},{.type=XR_LIR_I64}};
    LIR(xr_lir_tuple_type(module, fields, 5, &tuple));
    LIR(xr_lir_module_finish(module, NULL));

    Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    const XrLirValueLayoutKey roots[] = {{tuple,0,0}};
    LAYOUT(xr_lir_value_layouts_create(module, roots, 1, owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValuePlan *plan = NULL;
    uint32_t tuple_id, first_id, second_id;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[0], &plan, &tuple_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){first,0,0}, &plan, &first_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, (XrLirValueLayoutKey){second,0,0}, &plan, &second_id));
    const XrtValueImage *view = xr_lir_value_image_view(image);
    const XrtValueImageType *row = &view->types[tuple_id - 1];
    CHECK(row->kind == XRT_VALUE_TUPLE && row->field_count == 5 && row->size == sizeof(EnumTuple));
    CHECK(row->alignment == _Alignof(EnumTuple) && row->owned_count == 1 && !row->dynamic_owners);
    CHECK(view->owned_offsets[row->first_owned] == offsetof(EnumTuple, text));
    CHECK(first_id != second_id && view->slots[row->first_field].type == first_id &&
          view->slots[row->first_field + 3].type == second_id);
    CHECK(view->slots[row->first_field + 3].offset == offsetof(EnumTuple, second));

    XrtValueImageSlot slots[8];
    CHECK(view->slot_count <= sizeof(slots) / sizeof(*slots));
    memcpy(slots, view->slots, view->slot_count * sizeof(*slots));
    XrtValueImage malformed = *view;
    malformed.slots = slots;
    --slots[row->first_field + 2].offset;
    XrtValueImagePlans *bound = NULL;
    CHECK(xrt_value_image_bind(owner.billing, &malformed, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT && !bound);
    MANAGED(xrt_value_image_bind(owner.billing, view, (XrtManagedLease){0}, &bound));
    const XrtValuePlan *left_plan = NULL, *right_plan = NULL;
    MANAGED(xrt_value_image_get(bound, first_id, &left_plan));
    MANAGED(xrt_value_image_get(bound, second_id, &right_plan));
    plan = NULL;
    MANAGED(xrt_value_image_get(bound, tuple_id, &plan));
    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    XrtValuePlanSpec closed;
    MANAGED(xrt_value_plan_view(plan, &closed));
    CHECK(left_plan != right_plan && closed.fields[0].type == left_plan && closed.fields[3].type == right_plan);

    XrtBackingTypes types = {0}; XrtManagedRoot *managed_root = NULL; XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(owner.billing, &types));
    MANAGED(xrt_managed_root_new(owner.billing, &managed_root));
    MANAGED(xrt_managed_frame_enter(managed_root, 1, &frame));
    MANAGED(xrt_string_backing_create(frame, 0, &types, "owner", 5, 0));
    XrtManagedHeader *header = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &header));
    CHECK(xrt_managed_retain(header));
    EnumTuple source = {1, 1, header, 0, 17}, copy = {0};
    MANAGED(xrt_value_copy_empty(plan, &source, &copy));
    MANAGED(xrt_managed_root_destroy(&managed_root));
    CHECK(xr_signed_rc_read(&header->references) == 2);
    xrt_value_drop(plan, &source);
    CHECK(xr_signed_rc_read(&header->references) == 1 && copy.text == header &&
          copy.first == 1 && copy.flag == 1 && copy.second == 0 && copy.number == 17);
    xrt_value_drop(plan, &copy);
    xrt_backing_types_drop(&types);
    xrt_value_image_drop(&bound);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void value_record_arrays_require_exact_rows(void) {
    XrLirModule *module = NULL;
    XrLirType row, batch, optional, object;
    LIR(xr_lir_module_create(NULL, &module));
    XrLirRecordIdentity id = {.module="tests.lir",.module_length=9,.name="Row",.name_length=3};
    const XrLirRecordField label = {"label",5,XR_LIR_STRING,0,0};
    LIR(xr_lir_record_type(module, &id, &label, 1, &row));
    LIR(xr_lir_require_inline_array_element(module, row));
    const XrLirRecordField rows = {"rows",4,XR_LIR_ARRAY,0,row};
    id.name = "Batch"; id.name_length = 5;
    LIR(xr_lir_record_type(module, &id, &rows, 1, &batch));
    LIR(xr_lir_nullable_type(module, batch, &optional));
    id.name = "Owner";
    LIR(xr_lir_internal_named_class_type(module, &id, &rows, 1, XR_LIR_TYPE_INVALID, &object));
    LIR(xr_lir_array_catalog_install(module));
    LIR(xr_lir_module_finish(module, NULL));
    Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    const XrLirValueLayoutKey roots[] = {{optional,0,0},{object,0,0},{row,0,0}};
    LAYOUT(xr_lir_value_layouts_create(module, roots, 3, owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValueImage *view = xr_lir_value_image_view(image);
    uint32_t ids[3];
    const XrtValuePlan *original_plans[3] = {0};
    for (size_t i = 0; i < 3; ++i)
        LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[i], &original_plans[i], &ids[i]));
    uint32_t batch_id = view->types[ids[0]-1].nullable_element;
    uint32_t payload_id = view->types[ids[1]-1].element;
    CHECK(view->types[batch_id-1].flags == XRT_VALUE_RECORD_ARRAY_ROWS && !view->types[payload_id-1].flags);
    XrtValueImageType types[32];
    CHECK(view->type_count <= sizeof(types) / sizeof(*types));
    XrtValueImage forged = *view;
    forged.types = types;
    XrtValueImagePlans *plans = NULL;
    const uint32_t altered[] = {batch_id, payload_id, ids[2], ids[0]};
    for (size_t i = 0; i < sizeof(altered) / sizeof(*altered); ++i) {
        memcpy(types, view->types, view->type_count * sizeof(*types));
        types[altered[i]-1].flags ^= XRT_VALUE_RECORD_ARRAY_ROWS;
        CHECK(xrt_value_image_bind(owner.billing, &forged, (XrtManagedLease){0}, &plans) ==
            XRT_MANAGED_ARGUMENT && !plans);
    }
    MANAGED(xrt_value_image_bind(owner.billing, view, (XrtManagedLease){0}, &plans));
    const XrtValuePlan *plan = NULL, *element = NULL;
    MANAGED(xrt_value_image_get(plans, batch_id, &plan));
    MANAGED(xrt_value_image_get(plans, ids[2], &element));
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 1, &frame));
    /* Identical shape from a different binding still has a distinct lifetime. */
    CHECK(original_plans[2] != element);
    for (int valid = 0; valid <= 1; ++valid) {
        XrtManagedOps *ops = NULL;
        MANAGED(xrt_array_backing_inline_bind(owner.billing, valid ? element : original_plans[2], &ops));
        MANAGED(xrt_array_backing_inline_create(frame, 0, ops, NULL, 0, 0));
        XrtManagedHeader *source = NULL, *copy = NULL;
        MANAGED(xrt_managed_slot_take(frame, 0, &source));
        XrtManagedHeader *original = source;
        if (valid) {
            MANAGED(xrt_value_copy_empty(plan, &source, &copy));
            CHECK(copy == original && xr_signed_rc_read(&source->references) == 2);
            xrt_value_drop(plan, &copy);
        } else {
            CHECK(xrt_value_copy_empty(plan, &source, &copy) == XRT_MANAGED_ARGUMENT);
            CHECK(xrt_value_move_empty(plan, &source, &copy) == XRT_MANAGED_ARGUMENT);
            CHECK(xrt_value_publish(plan, &source, owner.billing) == XRT_MANAGED_ARGUMENT);
        }
        CHECK(source == original && !copy && xr_signed_rc_read(&source->references) == 1);
        xrt_managed_drop(source);
        xrt_managed_ops_drop(ops);
    }
    MANAGED(xrt_managed_frame_leave(root, frame));
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_value_image_drop(&plans);
    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

static void inline_json_fields_keep_class_payloads_separate(void) {
    XrLirModule *module = NULL;
    XrLirType json, scalar, row, optional, class_type;
    LIR(xr_lir_module_create(NULL, &module));
    LIR(xr_lir_internal_json_scalar_type(module, &json));
    LIR(xr_lir_nullable_type(module, XR_LIR_I64, &scalar));
    const XrLirRecordField fields[] = {{"data",4,json,0,0},{"count",5,scalar,0,0}};
    const XrLirRecordIdentity record = {.module="tests.lir.value_image",.module_length=sizeof("tests.lir.value_image")-1,
        .name="JsonRecord",.name_length=sizeof("JsonRecord")-1};
    XrLirRecordIdentity class_row = record;
    class_row.name = "JsonClass";
    class_row.name_length = sizeof("JsonClass") - 1;
    LIR(xr_lir_record_type(module, &record, fields, 2, &row));
    LIR(xr_lir_nullable_type(module, row, &optional));
    LIR(xr_lir_internal_named_class_type(module, &class_row, fields, 1, XR_LIR_TYPE_INVALID, &class_type));
    LIR(xr_lir_module_finish(module, NULL));
    XrLirType restricted;
    CHECK(xr_lir_class_payload(module, class_type, &restricted));
    CHECK(xr_lir_inline_aggregate_type(module, row) && !xr_lir_inline_aggregate_type(module, restricted));

    Owner owner; owner_new(&owner, SIZE_MAX);
    XrLirValueLayouts *layouts = NULL;
    XrLirValueImage *image = NULL;
    const XrLirValueLayoutKey roots[] = {{optional,0,0},{class_type,0,0}};
    LAYOUT(xr_lir_value_layouts_create(module, roots, 2, owner.billing, &layouts));
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &image));
    const XrtValuePlan *plan = NULL;
    uint32_t optional_id, class_id;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[0], &plan, &optional_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, roots[1], &plan, &class_id));
    const XrtValueImage *view = xr_lir_value_image_view(image);
    uint32_t inline_row = view->types[optional_id - 1].nullable_element - 1;
    uint32_t class_payload = view->types[class_id - 1].element - 1;
    CHECK(view->types[inline_row].flags == (XRT_VALUE_RECORD_SCALAR_OPTIONALS | XRT_VALUE_RECORD_JSON_FIELDS));
    CHECK(view->types[inline_row].dynamic_owners && !view->types[class_payload].flags);

    XrtValueImagePlans *bound = NULL;
    MANAGED(xrt_value_image_bind(owner.billing, view, (XrtManagedLease){0}, &bound));
    xrt_value_image_drop(&bound);
    XrtValueImageType forged_types[32];
    CHECK(view->type_count <= sizeof(forged_types) / sizeof(*forged_types));
    memcpy(forged_types, view->types, sizeof(*forged_types) * view->type_count);
    XrtValueImage forged = *view;
    forged.types = forged_types;
    forged_types[class_payload].flags = XRT_VALUE_RECORD_JSON_FIELDS;
    CHECK(xrt_value_image_bind(owner.billing, &forged, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT && !bound);
    forged_types[class_payload] = view->types[class_payload];
    forged_types[inline_row].flags = XRT_VALUE_RECORD_SCALAR_OPTIONALS;
    CHECK(xrt_value_image_bind(owner.billing, &forged, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT && !bound);
    forged_types[inline_row].flags = 0;
    CHECK(xrt_value_image_bind(owner.billing, &forged, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT && !bound);

    xr_lir_value_image_destroy(image);
    xr_lir_value_layouts_destroy(layouts);
    xr_lir_module_destroy(module);
    owner_drop(&owner);
}

static void string_map_image_carries_independent_owner(void) {
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrLirModule *module = NULL;
    LIR(xr_lir_module_create(NULL, &module));
    XrLirType optional = 0;
    LIR(xr_lir_nullable_type(module, XR_LIR_STRING, &optional));
    LIR(xr_lir_module_finish(module, NULL));
    const XrLirValueLayoutKey requests[] = {
        {XR_LIR_MAP_STRING_I64, 0, 0}, {XR_LIR_MAP_STRING_STRING, 0, 0}, {optional, 0, 0}
    };
    XrLirValueLayouts *layouts = NULL;
    LAYOUT(xr_lir_value_layouts_create(module, requests, 3, owner.billing, &layouts));
    xr_lir_module_destroy(module);
    uint32_t numeric_id = 0, string_id = 0, optional_id = 0;
    const XrtValuePlan *plan = NULL;
    LAYOUT(xr_lir_value_layouts_lookup(layouts, requests[0], &plan, &numeric_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, requests[1], &plan, &string_id));
    LAYOUT(xr_lir_value_layouts_lookup(layouts, requests[2], &plan, &optional_id));
    CHECK(string_id && numeric_id && optional_id && string_id != numeric_id);
    XrLirValueImage *raw = NULL;
    LAYOUT(xr_lir_value_image_create(layouts, owner.billing, &raw));
    xr_lir_value_layouts_destroy(layouts);
    const XrtValueImage *image = xr_lir_value_image_view(raw);
    CHECK(image->types[numeric_id - 1].kind == XRT_VALUE_MAP_STRING_I64);
    CHECK(image->types[string_id - 1].kind == XRT_VALUE_MAP_STRING_STRING);
    CHECK(image->types[string_id - 1].owned_count == 1);
    CHECK(!image->owned_offsets[image->types[string_id - 1].first_owned]);
    CHECK(image->type_count == 4);
    XrtValueImageType fields[4];
    memcpy(fields, image->types, sizeof(fields));
    XrtValueImage malformed = *image;
    malformed.types = fields;
    fields[string_id - 1].owned_count = 0;
    XrtValueImagePlans *bound = NULL;
    CHECK(xrt_value_image_bind(owner.billing, &malformed, (XrtManagedLease){0}, &bound) == XRT_MANAGED_ARGUMENT);
    CHECK(!bound);
    MANAGED(xrt_value_image_bind(owner.billing, image, (XrtManagedLease){0}, &bound));
    xr_lir_value_image_destroy(raw);
    plan = NULL;
    MANAGED(xrt_value_image_get(bound, string_id, &plan));
    XrtValuePlan *owned_plan = (XrtValuePlan *)plan;
    CHECK(xrt_value_plan_retain(owned_plan));
    plan = NULL;
    MANAGED(xrt_value_image_get(bound, optional_id, &plan));
    XrtValuePlan *optional_plan = (XrtValuePlan *)plan;
    CHECK(xrt_value_plan_retain(optional_plan));
    xrt_value_image_drop(&bound);
    XrtValuePlanSpec spec = {0};
    MANAGED(xrt_value_plan_view(owned_plan, &spec));
    CHECK(spec.kind == XRT_VALUE_MAP_STRING_STRING && spec.size == sizeof(void *) && spec.owned_count == 1);

    XrtBackingTypes types = {0};
    XrtManagedOps *map_ops = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_backing_types_init(owner.billing, &types));
    MANAGED(xrt_map_string_value_ops(owner.billing, &map_ops));
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    MANAGED(xrt_managed_frame_enter(root, 3, &frame));
    MANAGED(xrt_string_backing_create(frame, 0, &types, "key", 3, 0));
    MANAGED(xrt_string_backing_create(frame, 1, &types, "value", 5, 0));
    XrtManagedHeader *key = NULL, *value = NULL, *map = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &key));
    MANAGED(xrt_managed_slot_borrow(frame, 1, &value));
    XrtStringBacking *keys[] = {(XrtStringBacking *)key};
    XrtStringBacking *values[] = {(XrtStringBacking *)value};
    MANAGED(xrt_map_string_create(frame, 2, map_ops, keys, values, 1));
    MANAGED(xrt_managed_slot_borrow(frame, 2, &map));
    XrtManagedHeader *copy = NULL, *moved = NULL;
    MANAGED(xrt_value_copy_empty(owned_plan, &map, &copy));
    CHECK(copy == map && xr_signed_rc_read(&copy->references) == 2);
    MANAGED(xrt_value_move_empty(owned_plan, &copy, &moved));
    CHECK(!copy && moved == map);
    MANAGED(xrt_managed_root_destroy(&root));
    CHECK(xrt_map_string_value_matches(moved) && xr_signed_rc_read(&moved->references) == 1);

    frame = NULL;
    key = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &root));
    typedef struct MapLookupStorage { XrtHostNullableOwner result; XrtManagedHeader *stage; } MapLookupStorage;
    const size_t offsets[] = {offsetof(MapLookupStorage, result.owner), offsetof(MapLookupStorage, stage), SIZE_MAX, SIZE_MAX};
    const XrtManagedFrameSpec layout = {.slot_count=4, .payload_size=sizeof(MapLookupStorage),
        .payload_alignment=_Alignof(MapLookupStorage), .owned_offsets=offsets};
    void *payload = NULL;
    MANAGED(xrt_managed_frame_enter_payload(root, &layout, &frame, &payload));
    MapLookupStorage *storage = payload;
    const XrtHostNullableSlots output = {frame, 0, 1, 0, offsets[1]};
    MANAGED(xrt_string_backing_create(frame, 2, &types, "key", 3, 0));
    MANAGED(xrt_string_backing_create(frame, 3, &types, "miss", 4, 0));
    MANAGED(xrt_managed_slot_borrow(frame, 2, &key));
    XrtManagedHeader *miss = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 3, &miss));
    const int64_t integers[] = {9};
    MANAGED(xrt_array_backing_i64_create(frame, 0, &types, integers, 1, 1));
    storage->result.present = 1;
    XrtManagedHeader *wrong = storage->result.owner;
    XrtManagedRoot *foreign = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &foreign));
    const XrtMapBacking *backing = (const XrtMapBacking *)moved;
    CHECK(xrt_map_string_get_publish(&output, NULL, backing, (XrtStringBacking *)key) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_map_string_get_publish(&output, foreign, backing, (XrtStringBacking *)key) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_map_string_get_publish(&output, root, backing, (XrtStringBacking *)key) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_map_string_get_publish(&output, root, backing, (XrtStringBacking *)miss) == XRT_MANAGED_ARGUMENT);
    CHECK(storage->result.owner == wrong && storage->result.present == 1 && !storage->stage &&
        xr_signed_rc_read(&wrong->references) == 1);
    MANAGED(xrt_managed_root_destroy(&foreign));

    MANAGED(xrt_managed_slot_drop(frame, 0));
    storage->result.present = 0;
    MANAGED(xrt_string_backing_create(frame, 0, &types, "old", 3, 0));
    storage->result.present = 1;
    MANAGED(xrt_map_string_get_publish(&output, root, backing, (XrtStringBacking *)miss));
    CHECK(!storage->result.present && !storage->result.owner && !storage->stage);
    MANAGED(xrt_map_string_get_publish(&output, root, backing, (XrtStringBacking *)key));
    CHECK(storage->result.present == 1 && storage->result.owner && !storage->stage);
    OptionalString published = {0};
    MANAGED(xrt_value_move_empty(optional_plan, &storage->result, &published));
    xrt_value_drop(owned_plan, &moved);
    CHECK(!moved && !storage->result.owner && !storage->result.present);
    const XrtStringBacking *string = (const XrtStringBacking *)published.payload;
    CHECK(published.tag == 1 && string->length == 5 && !memcmp(string->bytes, "value", 5));
    xrt_value_drop(optional_plan, &published);
    CHECK(!published.tag && !published.payload);
    MANAGED(xrt_managed_root_destroy(&root));
    xrt_managed_ops_drop(map_ops);
    xrt_backing_types_drop(&types);
    xrt_value_plan_drop(optional_plan);
    xrt_value_plan_drop(owned_plan);
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}
static void publish_string_map_into_foreign_frame(void *context) {
    CHECK(xrt_native_managed_root(0));
    const XrtMapLiteral empty = {0};
    xrt_native_map_string_literal_create(context, 0, &empty, NULL, 0);
}

static void string_map_literal_requires_execution_root(void) {
    Owner owner;
    owner_new(&owner, SIZE_MAX);
    XrtManagedRoot *foreign = NULL;
    XrtManagedFrame *frame = NULL;
    MANAGED(xrt_managed_root_new(owner.billing, &foreign));
    MANAGED(xrt_managed_frame_enter(foreign, 1, &frame));
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(NULL, 0, &locations) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    XrtValueRoot execution = {0};
    CHECK(xrt_run_embedded_owned(locations, &failure, publish_string_map_into_foreign_frame,
        frame, &execution) == XRT_EXECUTION_FAILURE);
    CHECK(failure.kind == XRT_FAILURE_VALUE && xrt_value_root_empty(&execution));
    XrtManagedHeader *slot = NULL;
    MANAGED(xrt_managed_slot_borrow(frame, 0, &slot));
    CHECK(!slot);
    xrt_execution_failure_drop(&failure);
    xrt_locations_release(locations);
    MANAGED(xrt_managed_root_destroy(&foreign));
    owner_drop(&owner);
    CHECK(owner.audit.final == 1);
}

int main(void) {
    string_map_image_carries_independent_owner();
    string_map_literal_requires_execution_root();
    class_arrays_keep_their_exact_backing();
    class_array_update_failure_preserves_the_field(false);
    class_array_update_failure_preserves_the_field(true);
    class_string_array_set_preserves_owners();
    class_f64_array_writes_preserve_snapshots();
    derived_classes_keep_concrete_identity();
    nested_classes_keep_exact_owner_plans();
    nested_class_owners_are_checked_before_publication();
    nullable_arrays_keep_their_exact_backing();
    nullable_map_keeps_its_backing_plan(XR_LIR_MAP_STRING_I64, XRT_VALUE_MAP_STRING_I64);
    nullable_map_keeps_its_backing_plan(XR_LIR_MAP_STRING_STRING, XRT_VALUE_MAP_STRING_STRING);
    nullable_map_keeps_its_backing_plan(XR_LIR_MAP_STRING_BOOL, XRT_VALUE_MAP_STRING_BOOL);
    nullable_map_keeps_its_backing_plan(XR_LIR_MAP_STRING_F64, XRT_VALUE_MAP_STRING_F64);
    wrapped_json_object_keeps_its_value_plan();
    record_arrays_keep_their_exact_backing();
    scalar_sum_arrays_reject_invalid_rows_and_preserve_aliases();
    recursive_sum_import_rebinds_its_array_keys();
    recursive_array_sum_keeps_its_finite_backing_groups();
    array_sum_keeps_exact_class_leaves(true);
    array_sum_keeps_exact_class_leaves(false);
    class_recursive_nullable_replaces_the_exact_owned_arm();
    class_recursive_array_construction_keeps_exact_owners();
    sum_arrays_keep_active_owners_on_failure_and_copy(false);
    sum_arrays_keep_active_owners_on_failure_and_copy(true);
    nullable_json_value_checks_its_selected_arm();
    inline_arrays_keep_their_element_plan(XR_LIR_TYPE_INVALID);
    inline_arrays_keep_their_element_plan(XR_LIR_I64);
    inline_arrays_keep_their_element_plan(XR_LIR_I1);
    inline_arrays_keep_their_element_plan(XR_LIR_F64);
    inline_arrays_keep_their_element_plan(XR_LIR_STRING);
    collection_unions_hold_exact_family();
    class_array_elements_keep_their_exact_backing();
    imported_nullable_array_elements_are_remapped();
    class_optional_i64_fields_keep_their_inline_layout();
    payloadless_enums_keep_their_tuple_field_identity();
    inline_json_fields_keep_class_payloads_separate();
    value_record_arrays_require_exact_rows();
    copied_names_and_real_values(); failures_and_empty(); deep_single_inventory(); rejects_forged_display_closure();
    class_values_follow_their_exact_owner();
    puts("raw value images: billed ownership, copied names, exact ids, creator retirement and real inline values passed");
    return 0;
}
