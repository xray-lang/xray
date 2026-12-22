/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_class_identity.c - Direction of a Class-identity observation
 *
 * KEY CONCEPT:
 *   A Class-identity union value is one nominal handle. `is` must ask whether
 *   the value's actual class equals the target or derives from it, walking UP
 *   from the value's class. Walking DOWN from the target instead would answer
 *   the reverse question and report an ancestor as an instance of its child.
 *   These fixtures build the class mirrors directly through the same receiving
 *   image and construction path generated C uses, with no source compilation.
 */
#include "runtime/native/xnative_value.h"
#include "proven_rejection.h"
#include "slot_support.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_place.h"
#include "runtime/native/xnative_value_image.h"
#include "runtime/native/xnative_class_array.h"
#include "runtime/native/xnative_host_nullable.h"
#include "runtime/native/xnative_host_stat.h"
#include "runtime/native/xnative_buffer_storage.h"
#include "os/os_thread.h"
#include "runtime/native/xnative_managed.h"
#include "runtime/native/xnative_managed_root.h"
#include "runtime/native/xnative_string_backing.h"
#include "base/xmalloc.h"
#include "shared/xnative_declaration.h"
#include "xray_native_values.h"
#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)
/* How many owners a value has, whether its count is still local or already
 * shared, which binding it does. */
static int32_t owner_count(const XrtManagedHeader *owner) {
    int32_t references = xr_signed_rc_read(&owner->references);
    return references < 0 ? -references : references;
}

enum { ROW_I64 = 1, ROW_BASE_PAYLOAD = 2, ROW_BASE = 3,
    ROW_DERIVED_PAYLOAD = 4, ROW_DERIVED = 5,
    ROW_GRAND_PAYLOAD = 6, ROW_GRAND = 7,
    ROW_UNRELATED_PAYLOAD = 8, ROW_UNRELATED = 9 };

/* One field per payload keeps the three mirrors distinguishable only by their
 * nominal Class row and parent link, exactly like the compiler's layout. */
typedef struct Payload { int64_t fd; } Payload;

static const char field_names[] = "fd";
static const size_t class_owned[] = {0};
static const XrtValueImageSlot slots[] = {
    {ROW_I64, 0, 0, 0, 2},
    {ROW_I64, 0, 0, 0, 2},
    {ROW_I64, 0, 0, 0, 2},
    {ROW_I64, 0, 0, 0, 2},
};
static const XrtValueImageType rows[] = {
    /* 1 */ {.kind = XRT_VALUE_I64, .size = 8, .alignment = 8},
    /* 2 */ {.kind = XRT_VALUE_RECORD, .size = 8, .alignment = 8, .first_field = 0, .field_count = 1},
    /* 3 */ {.kind = XRT_VALUE_CLASS, .size = sizeof(void *), .alignment = alignof(void *),
        .first_owned = 0, .owned_count = 1, .element = ROW_BASE_PAYLOAD},
    /* 4 */ {.kind = XRT_VALUE_RECORD, .size = 8, .alignment = 8, .first_field = 1, .field_count = 1},
    /* 5 */ {.kind = XRT_VALUE_CLASS, .size = sizeof(void *), .alignment = alignof(void *),
        .first_owned = 0, .owned_count = 1, .element = ROW_DERIVED_PAYLOAD, .class_parent = ROW_BASE},
    /* 6 */ {.kind = XRT_VALUE_RECORD, .size = 8, .alignment = 8, .first_field = 2, .field_count = 1},
    /* 7 */ {.kind = XRT_VALUE_CLASS, .size = sizeof(void *), .alignment = alignof(void *),
        .first_owned = 0, .owned_count = 1, .element = ROW_GRAND_PAYLOAD, .class_parent = ROW_DERIVED},
    /* 8 */ {.kind = XRT_VALUE_RECORD, .size = 8, .alignment = 8, .first_field = 3, .field_count = 1},
    /* 9 */ {.kind = XRT_VALUE_CLASS, .size = sizeof(void *), .alignment = alignof(void *),
        .first_owned = 0, .owned_count = 1, .element = ROW_UNRELATED_PAYLOAD},
};
static const XrtValueImage image = {
    .types = rows, .type_count = sizeof(rows) / sizeof(rows[0]),
    .slots = slots, .slot_count = sizeof(slots) / sizeof(slots[0]),
    .owned_offsets = class_owned, .owned_count = sizeof(class_owned) / sizeof(class_owned[0]),
    .names = field_names, .name_bytes = sizeof(field_names) - 1,
};

static XrtManagedHeader *instance(XrtManagedFrame *frame, size_t slot, uint32_t type, int64_t fd) {
    Payload payload = {.fd = fd};
    XrtManagedHeader *owner = xrt_native_class_create(&image, type, &payload, 1), *stored = owner;
    OK(xrt_managed_slot_replace(frame, slot, &stored));
    CHECK(owner && owner->ops);
    return owner;
}

/* Stores a constructed class into one Frame slot, retiring its previous owner. */
static XrtManagedStatus class_into(XrtManagedFrame *frame, size_t slot, XrtManagedOps *ops, const void *row) {
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_class_create(ops, row, &made);
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_replace(frame, slot, &made);
    xrt_managed_drop(made);
    return status;
}
static void file_stat_payload_facts(void) {
    XrtBillingOwner *billing = NULL;
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    XrtValuePlan *integer = NULL, *boolean = NULL, *nullable = NULL, *record = NULL;
    const XrtValuePlanSpec i64 = {.kind=XRT_VALUE_I64, .size=8, .alignment=8};
    const XrtValuePlanSpec flag = {.kind=XRT_VALUE_BOOL, .size=1, .alignment=1};
    OK(xrt_value_plan_new(billing, &i64, &integer));
    OK(xrt_value_plan_new(billing, &flag, &boolean));
    const XrtValuePlanSpec optional_i64 = {.kind=XRT_VALUE_NULLABLE, .size=16, .alignment=8,
        .nullable={.tag_offset=0, .payload_offset=8, .element=integer}};
    OK(xrt_value_plan_new(billing, &optional_i64, &nullable));
    XrtValueSlotSpec fields[] = {
        {integer, 0, "size", 4, 0}, {integer, 8, "mode", 4, 0}, {integer, 16, "mtime", 5, 0},
        {integer, 24, "atime", 5, 0}, {integer, 32, "ctime", 5, 0}, {nullable, 40, "uid", 3, 0},
        {nullable, 56, "gid", 3, 0}, {boolean, 72, "isFile", 6, 0}, {boolean, 73, "isDir", 5, 0},
        {boolean, 74, "isSymlink", 9, 0}, {integer, 80, "device", 6, 0}, {integer, 88, "inode", 5, 0},
    };
    const XrtValuePlanSpec type = {.kind=XRT_VALUE_RECORD, .size=96, .alignment=8,
        .fields=fields, .field_count=sizeof(fields) / sizeof(*fields)};
    OK(xrt_value_plan_new(billing, &type, &record));
    XrtValuePlanSpec received;
    OK(xrt_value_plan_view(record, &received));
    CHECK(xrt_host_stat_row_matches(&received));
    const size_t owner_offset = 0;
    XrtValuePlanSpec stat_class = {.kind=XRT_VALUE_CLASS, .size=sizeof(XrtManagedHeader *),
        .alignment=alignof(XrtManagedHeader *), .owned_offsets=&owner_offset, .owned_count=1,
        .element=record, .class_storage=XR_NATIVE_DECLARATION_FILE_STAT};
    XrtValuePlan *stat_plan = NULL;
    OK(xrt_value_plan_new(billing, &stat_class, &stat_plan));

    fields[5].type = boolean;
    CHECK(!xrt_host_stat_row_matches(&type));
    fields[5].type = nullable;
    fields[0].flags = XRT_VALUE_FIELD_MUTABLE;
    CHECK(!xrt_host_stat_row_matches(&type));
    fields[0].flags = 0;
    fields[6].offset = 57;
    CHECK(!xrt_host_stat_row_matches(&type));
    CHECK(xrt_host_stat_row_matches(&received));
    fields[6].offset = 56;

    const XrOsFileMetadata metadata = {.present=true, .size=42, .mode=0644, .mtime=-30, .atime=40, .ctime=50,
        .uid={true, 0}, .gid={false, 13}, .is_file=true, .is_dir=false, .is_symlink=true, .device=-7, .inode=99};
    XrtHostStatRow row;
    memset(&row, 0xa5, sizeof(row));
    xrt_host_stat_row(&metadata, &row);
    CHECK(row.size == 42 && row.mode == 0644 && row.mtime == -30 && row.atime == 40 && row.ctime == 50);
    CHECK(row.uid.present == 1 && row.uid.value == 0 && row.gid.present == 0 && row.gid.value == 0);
    CHECK(row.is_file == 1 && row.is_dir == 0 && row.is_symlink == 1 && row.device == -7 && row.inode == 99);
    unsigned char expected[96] = {0};
    const int64_t required[] = {42, 0644, -30, 40, 50}, identity[] = {-7, 99};
    memcpy(expected, required, sizeof(required));
    memcpy(expected + 80, identity, sizeof(identity));
    expected[40] = expected[72] = expected[74] = 1;
    CHECK(sizeof(row) == sizeof(expected) && !memcmp(&row, expected, sizeof(expected)));

    XrtManagedOps *ops = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_class_backing_bind(billing, stat_plan, &ops));
    OK(xrt_managed_root_new(billing, &root));
    OK(xrt_managed_frame_enter(root, 1, &frame));
    XrtManagedHeader *stat = NULL;
    OK(xrt_host_stat_class_create((XrtBoundClass){stat_plan, ops}, &row, &stat));
    OK(xrt_managed_slot_replace(frame, 0, &stat));
    XrtManagedHeader *object = NULL;
    const XrtValuePlan *field_type = NULL;
    const void *field = NULL;
    OK(xrt_managed_slot_borrow(frame, 0, &object));
    OK(xrt_class_field_borrow(object, stat_plan, 0, &field_type, &field));
    CHECK(field_type == integer && *(const int64_t *)field == 42);
    OK(xrt_managed_root_destroy(&root));
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(stat_plan);

    xrt_value_plan_drop(record);
    xrt_value_plan_drop(nullable);
    xrt_value_plan_drop(integer);
    xrt_value_plan_drop(boolean);
    xrt_billing_owner_drop(billing);
}

typedef struct StringClassRow {
    XrtManagedHeader *plain;
    XrtHostNullableOwner optional;
    XrtManagedHeader *immutable;
} StringClassRow;
typedef struct StringClassBacking {
    XrtManagedHeader header;
    StringClassRow row;
    bool guards[3];
} StringClassBacking;

typedef struct StringRetirement {
    const void *watched;
    const bool *field_guard;
    const uint8_t *present;
    XrtManagedHeader *const *published;
    const XrtManagedHeader *replacement;
    XrtManagedFrame *frame;
    size_t slot, observed, leases;
} StringRetirement;

static bool string_allocator_retain(void *context) {
    ++((StringRetirement *)context)->leases;
    return true;
}
static void string_allocator_drop(void *context) {
    StringRetirement *audit = context;
    CHECK(audit->leases == 1);
    --audit->leases;
}
static void *string_allocator_alloc(void *context, size_t bytes) {
    (void)context;
    return xr_malloc(bytes);
}
static void string_allocator_free(void *context, void *memory, size_t bytes) {
    (void)bytes;
    StringRetirement *audit = context;
    if (memory == audit->watched) {
        audit->watched = NULL;
        CHECK(!*audit->field_guard && *audit->published == audit->replacement);
        if (audit->present) CHECK(!*audit->present);
        ++audit->observed;
    }
    xr_free(memory);
}

static XrtValuePlan *string_field_plan(XrtBillingOwner *billing, XrtValuePlanSpec spec) {
    XrtValuePlan *plan = NULL;
    OK(xrt_value_plan_new(billing, &spec, &plan));
    return plan;
}
static XrtManagedHeader *read_owner(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *owner = NULL;
    OK(xrt_managed_slot_borrow(frame, slot, &owner));
    return owner;
}
static void check_text(const XrtManagedHeader *owner, const char *expected) {
    CHECK(xrt_backing_string_matches(owner));
    const XrtStringBacking *text = (const XrtStringBacking *)owner;
    CHECK(text->length == strlen(expected) && !memcmp(text->bytes, expected, text->length));
}

enum { INSTANCE_SLOT, SCRATCH_SLOT, OPTIONAL_SLOT, STRING_SLOT_COUNT };

/* Copy a field the way generated code does: the receiver stores the returned
 * owner and tag only after the copy has released the field guard. */
static XrtManagedStatus optional_copy(const XrtClassFieldAccess *field, XrtHostNullableOwner *result) {
    XrtManagedHeader *made = NULL;
    uint8_t present = 2;
    XrtManagedStatus status = xrt_class_string_field_copy(field, &present, &made);
    if (status != XRT_MANAGED_OK) {
        CHECK(!made && present == 2);
        return status;
    }
    XrtManagedHeader *old = result->owner;
    result->owner = made;
    result->present = present;
    xrt_managed_drop(old);
    return status;
}
static XrtManagedStatus string_copy(const XrtClassFieldAccess *field, XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_class_string_field_copy(field, NULL, &made);
    if (status == XRT_MANAGED_OK) slot_keep(frame, slot, made);
    else CHECK(!made);
    return status;
}

static void string_field_refusals(const XrtClassFieldAccess *field, XrtManagedFrame *frame,
    XrtHostNullableOwner *result, StringClassBacking *backing, XrtManagedHeader *first, XrtManagedHeader *second) {
    (void)frame;
    const int32_t first_references = xr_signed_rc_read(&first->references);
    atomic_store(&first->references, INT32_MAX);
    CHECK(xrt_class_string_field_replace(field, first, 1, true) == XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&first->references) == INT32_MAX);
    atomic_store(&first->references, first_references);
    const int32_t second_references = xr_signed_rc_read(&second->references);
    atomic_store(&second->references, INT32_MAX);
    CHECK(optional_copy(field, result) == XRT_MANAGED_REFCOUNT);
    CHECK(xrt_class_string_field_replace(field, second, 1, true) == XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&second->references) == INT32_MAX);
    atomic_store(&second->references, second_references);
    CHECK(result->present == 1 && result->owner == first && backing->row.optional.present == 1 &&
        backing->row.optional.owner == second);
}

static void string_field_transactions(void) {
    StringRetirement audit = {0};
    XrtManagedAllocator allocator = {&audit, string_allocator_alloc, string_allocator_free,
        {&audit, string_allocator_retain, string_allocator_drop}};
    XrtBillingOwner *billing = NULL;
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &billing));
    XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    const size_t pointer = 0, optional_owner = offsetof(XrtHostNullableOwner, owner);
    XrtValuePlan *text = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_STRING,
        .size=sizeof(void *), .alignment=alignof(void *), .owned_offsets=&pointer, .owned_count=1});
    XrtValuePlan *nullable = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_NULLABLE,
        .size=sizeof(XrtHostNullableOwner), .alignment=alignof(XrtHostNullableOwner), .owned_offsets=&optional_owner,
        .owned_count=1, .nullable={.element=text,.payload_offset=optional_owner}});
    const size_t owners[] = {offsetof(StringClassRow, plain), offsetof(StringClassRow, optional) + optional_owner,
        offsetof(StringClassRow, immutable)};
    XrtValueSlotSpec fields[] = {{text, offsetof(StringClassRow, plain), "plain", 5, XRT_VALUE_FIELD_MUTABLE},
        {nullable, offsetof(StringClassRow, optional), "optional", 8, XRT_VALUE_FIELD_MUTABLE},
        {text, offsetof(StringClassRow, immutable), "immutable", 9, 0}};
    XrtValuePlan *record = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD,
        .size=sizeof(StringClassRow), .alignment=alignof(StringClassRow), .owned_offsets=owners,
        .owned_count=3, .fields=fields, .field_count=3});
    const XrtValuePlanSpec type = {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),
        .owned_offsets=&pointer,.owned_count=1,.element=record};
    XrtValuePlan *class_plan = string_field_plan(billing, type);
    XrtManagedOps *ops = NULL;
    OK(xrt_class_backing_bind(billing, class_plan, &ops));
    XrtBackingTypes types = {0};
    OK(xrt_backing_types_init(billing, &types));
    XrtManagedRoot *root = NULL, *producer = NULL;
    XrtManagedFrame *frame = NULL, *input = NULL;
    OK(xrt_managed_root_new(billing, &root));
    OK(xrt_managed_root_new(billing, &producer));
    OK(xrt_managed_frame_enter(producer, 2, &input));
    OK(SLOT_INTO(input, 0, xrt_string_backing_create(&types, "first", 5, 0, &slot_out)));
    OK(SLOT_INTO(input, 1, xrt_string_backing_create(&types, "second", 6, 0, &slot_out)));
    XrtManagedHeader *first = read_owner(input, 0), *second = read_owner(input, 1);
    const size_t frame_owners[] = {SIZE_MAX, SIZE_MAX, optional_owner};
    const XrtManagedFrameSpec layout = {.slot_count=STRING_SLOT_COUNT, .payload_size=sizeof(XrtHostNullableOwner),
        .payload_alignment=alignof(XrtHostNullableOwner), .owned_offsets=frame_owners};
    void *bytes = NULL;
    OK(xrt_managed_frame_enter_payload(root, &layout, &frame, &bytes));
    XrtHostNullableOwner *result = bytes;
    StringClassRow initial = {.plain=first,.immutable=first};
    initial.optional = (XrtHostNullableOwner){0};
    OK(class_into(frame, INSTANCE_SLOT, ops, &initial));
    StringClassBacking *backing = (StringClassBacking *)read_owner(frame, INSTANCE_SLOT);
    XrtClassFieldAccess plain = {&backing->header,class_plan,0}, optional = {&backing->header,class_plan,1};
    XrtClassFieldAccess missing = {&backing->header,class_plan,3};
    CHECK(optional_copy(&missing, result) == XRT_MANAGED_BOUNDS);
    const XrtValuePlan *borrow_type = NULL;
    const void *borrow = NULL;
    OK(xrt_class_field_borrow(&backing->header, class_plan, 2, &borrow_type, &borrow));
    CHECK(borrow_type == text && *(XrtManagedHeader *const *)borrow == first);

    initial.optional = (XrtHostNullableOwner){1,first};
    OK(class_into(frame, SCRATCH_SLOT, ops, &initial));
    const XrtClassFieldAccess initialized = {read_owner(frame, SCRATCH_SLOT),class_plan,1};
    OK(optional_copy(&initialized, result));
    OK(xrt_managed_slot_drop(frame, SCRATCH_SLOT));
    CHECK(result->present == 1 && result->owner == first);
    OK(optional_copy(&optional, result));
    CHECK(!result->present && !result->owner);
    OK(xrt_class_string_field_replace(&optional, first, 1, true));
    OK(optional_copy(&optional, result));
    CHECK(result->present == 1 && result->owner == first);
    OK(xrt_class_string_field_replace(&optional, second, 1, true));
    check_text(result->owner, "first");
    string_field_refusals(&optional, frame, result, backing, first, second);
    const int32_t references = xr_signed_rc_read(&second->references);
    OK(xrt_class_string_field_replace(&optional, second, 1, true));
    CHECK(xr_signed_rc_read(&second->references) == references);
    OK(optional_copy(&optional, result));
    CHECK(result->present == 1 && result->owner == second);
    OK(xrt_class_string_field_replace(&optional, NULL, 0, true));
    check_text(result->owner, "second");
    OK(optional_copy(&optional, result));
    CHECK(!result->present && !result->owner);

    OK(SLOT_INTO(frame, SCRATCH_SLOT, xrt_string_backing_create(&types, "retired", 7, 0, &slot_out)));
    XrtManagedHeader *retired = read_owner(frame, SCRATCH_SLOT);
    OK(xrt_class_string_field_replace(&plain, retired, 1, false));
    OK(xrt_managed_slot_drop(frame, SCRATCH_SLOT));
    audit.watched = retired; audit.field_guard = &backing->guards[0];
    audit.published = &backing->row.plain; audit.replacement = second;
    OK(xrt_class_string_field_replace(&plain, second, 1, false));
    CHECK(audit.observed == 1 && !audit.watched);
    OK(xrt_managed_root_destroy(&producer));
    XrtManagedSlotLocation destination;
    OK(xrt_managed_slot_location(frame, INSTANCE_SLOT, &destination));
    audit.watched = backing; audit.published = destination.owner; audit.frame = frame; audit.slot = INSTANCE_SLOT;
    OK(string_copy(&plain, frame, INSTANCE_SLOT));
    CHECK(audit.observed == 2 && !audit.watched);
    check_text(read_owner(frame, INSTANCE_SLOT), "second");

    OK(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&types);
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(class_plan);
    xrt_value_plan_drop(record);
    xrt_value_plan_drop(nullable);
    xrt_value_plan_drop(text);
    XrtBillingStats remaining = xrt_billing_owner_stats(billing);
    CHECK(remaining.bytes == baseline.bytes && remaining.blocks == baseline.blocks);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.leases);
    puts("class String fields: guarded snapshots, failure-atomic replacement and receiver retirement verified");
}

static XrtManagedHeader *slot_owner(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *owner = NULL;
    OK(xrt_managed_slot_borrow(frame, slot, &owner));
    return owner;
}

static void check_inline_class_row(const XrtArrayBacking *array, const XrtValuePlan *element,
    int64_t index, const XrtManagedHeader *expected) {
    const void *row = NULL;
    OK(xrt_array_backing_inline_at(array, element, index, &row));
    XrtManagedHeader *actual = NULL;
    memcpy(&actual, row, sizeof(actual));
    CHECK(actual == expected);
}

typedef struct TaskBindingProbe {
    XrtScheduler *scheduler;
    XrtManagedHeader *key,*outer;
} TaskBindingProbe;
static XrtTaskStep observe_binding(void *context,uint32_t worker,const int64_t *arguments,uint32_t count) {
    TaskBindingProbe *probe=context;
    (void)worker;(void)arguments;
    CHECK(!count && xrt_sched_binding_lookup(probe->scheduler,probe->key)==probe->outer);
    OK(xrt_sched_binding_push(probe->scheduler,probe->key,probe->key));
    CHECK(xrt_sched_binding_lookup(probe->scheduler,probe->key)==probe->key);
    return (XrtTaskStep){.result={.value=7}};
}
typedef struct SuspendedBindingProbe {
    TaskBindingProbe binding;
    XrtTaskHandle wait;
    unsigned started, resumed, dropped;
} SuspendedBindingProbe;

static void drop_binding_frame(void *raw) {
    ++((SuspendedBindingProbe *)raw)->dropped;
}
static XrtTaskStep resume_with_binding(void *raw,XrtTaskResult result) {
    SuspendedBindingProbe *p=raw;
    ++p->resumed;
    CHECK(xrt_sched_binding_lookup(p->binding.scheduler,p->binding.key)==p->binding.key);
    OK(xrt_sched_binding_pop(p->binding.scheduler));
    CHECK(xrt_sched_binding_lookup(p->binding.scheduler,p->binding.key)==p->binding.outer);
    return (XrtTaskStep){.result=result};
}
static XrtTaskStep wait_with_binding(void *raw,uint32_t worker,const int64_t *args,uint32_t count) {
    (void)worker;
    (void)args;
    CHECK(!count);
    SuspendedBindingProbe *p=raw;
    ++p->started;
    CHECK(xrt_sched_binding_lookup(p->binding.scheduler,p->binding.key)==p->binding.outer);
    OK(xrt_sched_binding_push(p->binding.scheduler,p->binding.key,p->binding.key));
    return (XrtTaskStep){.wait_for=p->wait,.resume=resume_with_binding,.frame=p,.drop_frame=drop_binding_frame};
}
static XrtTaskStep finish_sentinel(void *raw,uint32_t worker,const int64_t *args,uint32_t count) {
    (void)raw;
    (void)worker;
    (void)args;
    (void)count;
    return (XrtTaskStep){.result={.value=87}};
}
static void suspended_binding_lifetime(XrtBillingOwner *billing,XrtManagedHeader *key,XrtManagedHeader *box,
                                       bool cancel) {
    XrtValueRoot values={0};
    XrtScheduler scheduler={.values=&values,.billing=billing};
    OK(xrt_sched_init(&scheduler));
    SuspendedBindingProbe probe={.binding={&scheduler,key,box}};
    const int32_t key_owners=owner_count(key);
    const int32_t box_owners=owner_count(box);
    const XrtBillingStats before=xrt_billing_owner_stats(billing);
    XrtTaskHandle child=0,sentinel=0;
    XrtTaskResult result={0};
    OK(xrt_sched_promise(&scheduler,&probe.wait));
    OK(xrt_sched_binding_push(&scheduler,key,box));
    OK(xrt_sched_spawn(&scheduler,wait_with_binding,&probe,0,NULL,0,&child));
    OK(xrt_sched_binding_pop(&scheduler));
    OK(xrt_sched_spawn(&scheduler,finish_sentinel,NULL,0,NULL,0,&sentinel));
    OK(xrt_sched_await(&scheduler,sentinel,&result));
    CHECK(result.value==87 && probe.started==1 && !probe.resumed && !probe.dropped);
    if (cancel) {
        OK(xrt_sched_cancel(&scheduler,child,91));
        OK(xrt_sched_await(&scheduler,child,&result));
        CHECK(result.kind==XRT_TASK_CANCELLED && result.source_id==91 && probe.resumed==1 && probe.dropped==1);
        CHECK(owner_count(key)==key_owners && owner_count(box)==box_owners);
    }
    xrt_sched_dispose(&scheduler);
    CHECK(probe.dropped==1 && owner_count(key)==key_owners &&
          owner_count(box)==box_owners);
    const XrtBillingStats after=xrt_billing_owner_stats(billing);
    CHECK(after.bytes==before.bytes && after.blocks==before.blocks);
}
static void task_binding_ownership(XrtBillingOwner *billing,XrtManagedHeader *key,XrtManagedHeader *outer) {
    XrtValueRoot values={0};
    XrtScheduler scheduler={.values=&values,.billing=billing};
    OK(xrt_sched_init(&scheduler));
    const XrtBillingStats before=xrt_billing_owner_stats(billing);
    const int32_t key_owners=owner_count(key);
    const int32_t outer_owners=owner_count(outer);
    CHECK(xrt_sched_binding_lookup(NULL,key)==key);
    xrt_billing_owner_fail_after(billing,0);
    CHECK(xrt_sched_binding_push(&scheduler,key,outer)==XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing,SIZE_MAX);
    const int32_t key_count=atomic_exchange(&key->references,INT32_MAX);
    CHECK(xrt_sched_binding_push(&scheduler,key,outer)==XRT_MANAGED_REFCOUNT);
    atomic_store(&key->references,key_count);
    CHECK(owner_count(outer)==outer_owners);
    const int32_t outer_count=atomic_exchange(&outer->references,INT32_MAX);
    CHECK(xrt_sched_binding_push(&scheduler,key,outer)==XRT_MANAGED_REFCOUNT);
    CHECK(owner_count(key)==key_owners);
    atomic_store(&outer->references,outer_count);
    CHECK(xrt_sched_binding_lookup(&scheduler,key)==key);
    OK(xrt_sched_binding_push(&scheduler,key,outer));
    TaskBindingProbe probe={&scheduler,key,outer};
    XrtTaskHandle child=0;
    OK(xrt_sched_spawn(&scheduler,observe_binding,&probe,0,NULL,0,&child));
    OK(xrt_sched_binding_pop(&scheduler));
    CHECK(xrt_sched_binding_lookup(&scheduler,key)==key);
    XrtTaskResult result={0};
    OK(xrt_sched_await(&scheduler,child,&result));
    CHECK(result.value==7);
    CHECK(owner_count(key)==key_owners && owner_count(outer)==outer_owners);
    OK(xrt_sched_release(&scheduler,child));
    xrt_sched_dispose(&scheduler);
    CHECK(owner_count(key)==key_owners && owner_count(outer)==outer_owners);
    const XrtBillingStats after=xrt_billing_owner_stats(billing);
    CHECK(after.bytes==before.bytes && after.blocks==before.blocks);
}

/* Follows random pushes, spreads and pops with plain arrays of the bound
 * values. Each change first fails at every allocation it makes, and a failed
 * change must leave every binding as it was. */
enum { MAP_KEYS = 40, MAP_DEPTH = 24, MAP_STEPS = 600 };
typedef struct {
    XrtManagedHeader *bound[MAP_DEPTH + 1][MAP_KEYS];
    uint32_t depth;
} BindingModel;
static void check_binding_model(XrtScheduler *scheduler,XrtManagedHeader **keys,const BindingModel *model) {
    for (uint32_t i=0;i<MAP_KEYS;++i) {
        XrtManagedHeader *expected=model->bound[model->depth][i];
        CHECK(xrt_sched_binding_lookup(scheduler,keys[i])==(expected ? expected : keys[i]));
    }
}
static void task_binding_map(XrtBillingOwner *billing,XrtManagedOps *ops) {
    const XrtBillingStats empty=xrt_billing_owner_stats(billing);
    XrtManagedHeader *keys[MAP_KEYS]={0};
    for (int64_t i=0;i<MAP_KEYS;++i) {
        const Payload value={i};
        OK(xrt_class_create(ops,&value,&keys[i]));
    }
    XrtValueRoot values={0};
    XrtScheduler scheduler={.values=&values,.billing=billing};
    OK(xrt_sched_init(&scheduler));
    BindingModel model={0};
    XrtManagedHeader *kept[MAP_KEYS]={0};
    int64_t snapshot=0;
    uint32_t random=1;
    for (uint32_t step=0;step<MAP_STEPS;++step) {
        random=random*1664525u+1013904223u;
        uint32_t choice=(random>>24)%8u,key=(random>>8)%MAP_KEYS,box=(random>>16)%MAP_KEYS;
        if (choice<3u && model.depth) {
            OK(xrt_sched_binding_pop(&scheduler));
            --model.depth;
        } else if (choice==3u) {
            xrt_task_context_release(snapshot);
            snapshot=xrt_sched_context_capture(&scheduler);
            xrt_task_context_retain(snapshot);
            memcpy(kept,model.bound[model.depth],sizeof(kept));
        } else if (model.depth<MAP_DEPTH) {
            bool spread=choice==4u;
            XrtManagedStatus status=XRT_MANAGED_OOM;
            for (size_t allowed=0;status==XRT_MANAGED_OOM;++allowed) {
                xrt_billing_owner_fail_after(billing,allowed);
                status=spread ? xrt_sched_binding_spread(&scheduler,snapshot) :
                    xrt_sched_binding_push(&scheduler,keys[key],keys[box]);
                xrt_billing_owner_fail_after(billing,SIZE_MAX);
                if (status==XRT_MANAGED_OOM) check_binding_model(&scheduler,keys,&model);
            }
            OK(status);
            memcpy(model.bound[model.depth+1],model.bound[model.depth],sizeof(model.bound[0]));
            ++model.depth;
            if (!spread) model.bound[model.depth][key]=keys[box];
            for (uint32_t i=0;spread && i<MAP_KEYS;++i) if (kept[i]) model.bound[model.depth][i]=kept[i];
        }
        check_binding_model(&scheduler,keys,&model);
    }
    /* What is still provided goes with the scheduler, the snapshot after it. */
    xrt_sched_dispose(&scheduler);
    xrt_task_context_release(snapshot);
    for (uint32_t i=0;i<MAP_KEYS;++i) {
        CHECK(owner_count(keys[i])==1);
        xrt_managed_drop(keys[i]);
    }
    const XrtBillingStats after=xrt_billing_owner_stats(billing);
    CHECK(after.bytes==empty.bytes && after.blocks==empty.blocks);
}

/* Binding identical image bytes twice creates two independent nominal classes. */
static void worker_key_image_identity(XrtBillingOwner *billing,XrtManagedFrame *frame) {
    XrtValueImageType types[3]={rows[0],rows[1],rows[2]};
    XrtValueImageSlot field=slots[0];
    field.name_length=sizeof("_default")-1;
    XrtValueImage key_image={.types=types,.type_count=3,.slots=&field,.slot_count=1,
        .owned_offsets=class_owned,.owned_count=1,.names="_default",.name_bytes=sizeof("_default")-1};
    XrtValueImagePlans *a=NULL,*b=NULL;
    CHECK(!xrt_value_image_task_key_shape(&key_image,ROW_BASE));
    types[2].flags=XRT_VALUE_TASK_LOCAL_KEY;
    types[0].kind=XRT_VALUE_ARRAY_I64;
    CHECK(!xrt_value_image_task_key_shape(&key_image,ROW_BASE));
    types[0].kind=XRT_VALUE_I64;
    OK(xrt_value_image_bind(billing,&key_image,(XrtManagedLease){0},&a));
    OK(xrt_value_image_bind(billing,&key_image,(XrtManagedLease){0},&b));
    XrtBoundClass first={0},second={0};
    OK(xrt_value_image_class(a,ROW_BASE,&first));
    OK(xrt_value_image_class(b,ROW_BASE,&second));
    const Payload value={7};
    OK(class_into(frame,0,first.ops,&value));
    const XrtManagedHeader *owner=slot_owner(frame,0);
    CHECK(xrt_class_shared_backing(owner) && xrt_class_backing_matches(owner,first.plan));
    CHECK(!xrt_class_backing_matches(owner,second.plan) && !xrt_class_backing_assignable(owner,second.plan));
    OK(xrt_managed_slot_drop(frame,0));
    xrt_value_image_drop(&b);
    xrt_value_image_drop(&a);
}

static void class_reference_field_append(XrtBillingOwner *billing, XrtManagedRoot *root,
    XrtBoundInlineArray array, XrtManagedHeader *first, XrtManagedHeader *second, XrtManagedHeader *subclass) {
    const XrtBillingStats empty = xrt_billing_owner_stats(billing);
    const size_t owned = 0;
    XrtValuePlan *backing = NULL, *payload = NULL, *type = NULL;
    XrtManagedOps *ops = NULL;
    const XrtValuePlanSpec shape = {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(void *),
        .alignment=alignof(void *),.owned_offsets=&owned,.owned_count=1,.element=array.element};
    OK(xrt_value_plan_new(billing, &shape, &backing));
    const XrtValueSlotSpec field = {backing,0,"items",5,XRT_VALUE_FIELD_MUTABLE};
    const XrtValuePlanSpec record = {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),
        .alignment=alignof(void *),.fields=&field,.field_count=1,.owned_offsets=&owned,.owned_count=1};
    OK(xrt_value_plan_new(billing, &record, &payload));
    const XrtValuePlanSpec holder = {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),
        .alignment=alignof(void *),.owned_offsets=&owned,.owned_count=1,.element=payload};
    OK(xrt_value_plan_new(billing, &holder, &type));
    OK(xrt_class_backing_bind(billing, type, &ops));

    enum { INPUT, HOLDER, SNAPSHOT, COPY, STAGING, COUNT };
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_frame_enter(root, COUNT, &frame));
    CHECK(xrt_class_backing_assignable(subclass, array.element));
    OK(SLOT_INTO(frame, INPUT, xrt_array_backing_inline_create(array.ops, &subclass, 1, 2, &slot_out)));
    OK(xrt_managed_slot_drop(frame, INPUT));
    OK(SLOT_INTO(frame, INPUT, xrt_array_backing_inline_create(array.ops, &first, 1, 2, &slot_out)));
    XrtManagedHeader *input = slot_owner(frame, INPUT);
    OK(SLOT_INTO(frame, HOLDER, xrt_class_create(ops, &input, &slot_out)));
    const XrtClassFieldAccess access = {slot_owner(frame,HOLDER),type,0};
    OK(SLOT_INTO(frame, SNAPSHOT, xrt_class_array_field_copy(&access, &slot_out)));
    OK(xrt_managed_slot_drop(frame, INPUT));
    XrtArrayBacking *old = (XrtArrayBacking *)slot_owner(frame, SNAPSHOT);

    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_class_array_field_push_row(&access, array, &second) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(xrt_billing_owner_stats(billing).bytes == before.bytes &&
        xrt_billing_owner_stats(billing).blocks == before.blocks && !slot_owner(frame, STAGING));
    OK(SLOT_INTO(frame, COPY, xrt_class_array_field_copy(&access, &slot_out)));
    CHECK(slot_owner(frame, COPY) == &old->managed && old->length == 1);
    OK(xrt_managed_slot_drop(frame, COPY));
    OK(xrt_class_array_field_push_row(&access, array, &second));
    OK(SLOT_INTO(frame, COPY, xrt_class_array_field_copy(&access, &slot_out)));
    const XrtArrayBacking *current = (const XrtArrayBacking *)slot_owner(frame, COPY);
    CHECK(current != old && current->length == 2 && old->length == 1 && !slot_owner(frame, STAGING));
    check_inline_class_row(current, array.element, 1, second);
    check_inline_class_row(old, array.element, 0, first);

    OK(xrt_managed_frame_leave(root, frame));
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(type);
    xrt_value_plan_drop(payload);
    xrt_value_plan_drop(backing);
    CHECK(xrt_billing_owner_stats(billing).bytes == empty.bytes &&
        xrt_billing_owner_stats(billing).blocks == empty.blocks);
}

static XrtManagedStatus optional_class_snapshot(const XrtClassFieldAccess *access, XrtHostNullableOwner *target) {
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_class_optional_reference_copy(access, &made);
    if (status == XRT_MANAGED_OK) {
        target->present = made != NULL;
        xrt_managed_home_replace(&target->owner, made);
    } else CHECK(!made);
    return status;
}
static void optional_class_field_clear(void) {
    StringRetirement audit = {0};
    XrtManagedAllocator allocator = {&audit, string_allocator_alloc, string_allocator_free,
        {&audit, string_allocator_retain, string_allocator_drop}};
    XrtBillingOwner *billing = NULL;
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &billing));
    const XrtBillingStats empty = xrt_billing_owner_stats(billing);
    XrtValueImagePlans *plans = NULL;
    XrtBoundClass base = {0}, child = {0};
    OK(xrt_value_image_bind(billing, &image, (XrtManagedLease){0}, &plans));
    OK(xrt_value_image_class(plans, ROW_BASE, &base));
    OK(xrt_value_image_class(plans, ROW_DERIVED, &child));
    const size_t owner_at = offsetof(XrtHostNullableOwner, owner), zero = 0;
    XrtValuePlan *nullable = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_NULLABLE,
        .size=sizeof(XrtHostNullableOwner),.alignment=alignof(XrtHostNullableOwner),
        .owned_offsets=&owner_at,.owned_count=1,.nullable={.element=base.plan,.payload_offset=owner_at}});
    const XrtValueSlotSpec field = {nullable,0,"child",5,XRT_VALUE_FIELD_MUTABLE};
    XrtValuePlan *row = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD,
        .size=sizeof(XrtHostNullableOwner),.alignment=alignof(XrtHostNullableOwner),
        .fields=&field,.field_count=1,.owned_offsets=&owner_at,.owned_count=1});
    XrtValuePlan *type = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_CLASS,.size=sizeof(void *),
        .alignment=alignof(void *),.owned_offsets=&zero,.owned_count=1,.element=row});
    typedef struct { XrtHostNullableOwner field; int64_t stamp; } DerivedRow;
    typedef struct { XrtManagedHeader header; DerivedRow payload; bool guards[2]; } Backing;
    const int64_t stamp = INT64_C(0x7654321001234567);
    XrtValuePlan *integer = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_I64,
        .size=sizeof(int64_t),.alignment=alignof(int64_t)});
    const XrtValueSlotSpec fields[] = {field, {integer,offsetof(DerivedRow,stamp),"stamp",5,0}};
    XrtValuePlan *derived_row = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD,
        .size=sizeof(DerivedRow),.alignment=alignof(DerivedRow),.fields=fields,.field_count=2,
        .owned_offsets=&owner_at,.owned_count=1});
    XrtValuePlan *derived_type = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_CLASS,.size=sizeof(void *),
        .alignment=alignof(void *),.owned_offsets=&zero,.owned_count=1,.element=derived_row,.class_parent=type});
    XrtManagedOps *ops = NULL;
    OK(xrt_class_backing_bind(billing, derived_type, &ops));
    const size_t homes[] = {SIZE_MAX, SIZE_MAX, owner_at};
    const XrtManagedFrameSpec layout = {.slot_count=3,.payload_size=sizeof(XrtHostNullableOwner),
        .payload_alignment=alignof(XrtHostNullableOwner),.owned_offsets=homes};
    enum { CHILD, HOLDER, SNAPSHOT };
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    void *bytes = NULL;
    OK(xrt_managed_root_new(billing, &root));
    OK(xrt_managed_frame_enter_payload(root, &layout, &frame, &bytes));
    XrtHostNullableOwner *snapshot = bytes;
    OK(class_into(frame, CHILD, child.ops, &(Payload){42}));
    const XrtHostNullableOwner item = {1, read_owner(frame, CHILD)};
    OK(class_into(frame, HOLDER, ops, &(DerivedRow){item, stamp}));
    Backing *backing = (Backing *)read_owner(frame, HOLDER);
    const XrtClassFieldAccess access = {&backing->header,type,0};
    const XrtClassFieldAccess foreign = {&backing->header,base.plan,0};
    (void)foreign;
    CHECK(backing->payload.field.owner == item.owner && backing->payload.field.present && !snapshot->owner);
    const XrtClassFieldAccess hidden = {&backing->header,type,1};
    CHECK(xrt_class_reference_field_clear(&hidden) == XRT_MANAGED_BOUNDS);
    CHECK(optional_class_snapshot(&hidden, snapshot) == XRT_MANAGED_BOUNDS);
    CHECK(xr_signed_rc_read(&item.owner->references) == 2);
    atomic_store(&item.owner->references, INT32_MAX);
    CHECK(optional_class_snapshot(&access, snapshot) == XRT_MANAGED_REFCOUNT);
    CHECK(!snapshot->owner && !snapshot->present && !backing->guards[0]);
    atomic_store(&item.owner->references, 2);
    OK(optional_class_snapshot(&access, snapshot));
    OK(xrt_managed_slot_drop(frame, CHILD));
    OK(xrt_class_reference_field_clear(&access));
    CHECK(!backing->payload.field.owner && !backing->payload.field.present && snapshot->owner == item.owner && snapshot->present);
    OK(xrt_class_reference_field_clear(&access));
    OK(optional_class_snapshot(&access, snapshot));
    CHECK(!snapshot->owner && !snapshot->present && backing->payload.stamp == stamp && !backing->guards[0]);

    OK(xrt_managed_slot_drop(frame, HOLDER));
    OK(class_into(frame, CHILD, child.ops, &(Payload){73}));
    const XrtHostNullableOwner last = {1, read_owner(frame, CHILD)};
    OK(class_into(frame, HOLDER, ops, &(DerivedRow){last, stamp}));
    backing = (Backing *)read_owner(frame, HOLDER);
    const XrtClassFieldAccess final = {&backing->header,type,0};
    OK(xrt_managed_slot_drop(frame, CHILD));
    audit.watched = last.owner; audit.field_guard = &backing->guards[0];
    audit.published = &backing->payload.field.owner; audit.present = &backing->payload.field.present;
    OK(xrt_class_reference_field_clear(&final));
    CHECK(!backing->payload.field.present && !backing->payload.field.owner);
    OK(xrt_managed_slot_drop(frame, HOLDER));
    OK(class_into(frame, CHILD, child.ops, &(Payload){91}));
    const XrtHostNullableOwner shared = {1, read_owner(frame, CHILD)};
    OK(class_into(frame, HOLDER, ops, &(DerivedRow){shared, stamp}));
    backing = (Backing *)read_owner(frame, HOLDER);
    const XrtClassFieldAccess published = {&backing->header,type,0};
    OK(xrt_managed_publish(billing, &backing->header));
    /* A published snapshot never reads or writes the confined mutation guard. */
    backing->guards[0] = true;
    OK(optional_class_snapshot(&published, snapshot));
    CHECK(snapshot->present && snapshot->owner == shared.owner && backing->payload.field.owner == shared.owner);
    CHECK(backing->guards[0] && backing->payload.stamp == stamp);
    backing->guards[0] = false;
    CHECK(audit.observed == 1 && !audit.watched);
    /* The execution that owns a published object still writes its fields. */
    OK(xrt_class_reference_field_clear(&published));
    CHECK(!backing->payload.field.present && !backing->payload.field.owner && backing->payload.stamp == stamp);
    OK(xrt_managed_root_destroy(&root));
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(derived_type);
    xrt_value_plan_drop(derived_row);
    xrt_value_plan_drop(integer);
    xrt_value_plan_drop(type);
    xrt_value_plan_drop(row);
    xrt_value_plan_drop(nullable);
    xrt_value_image_drop(&plans);
    const XrtBillingStats remaining = xrt_billing_owner_stats(billing);
    CHECK(remaining.bytes == empty.bytes && remaining.blocks == empty.blocks);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.leases);
}

static void inline_class_append(void) {
    enum { FIRST, SECOND, OTHER, DERIVED, ARRAY, ALIAS, SLOT_COUNT };
    const size_t limit = 65536;
    XrtBillingOwner *billing = NULL;
    XrtValueImagePlans *plans = NULL;
    XrtManagedOps *array_ops = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtBoundClass base = {0}, other = {0}, derived = {0};
    OK(xrt_billing_owner_new(NULL, limit, &billing));
    const XrtBillingStats empty = xrt_billing_owner_stats(billing);
    OK(xrt_value_image_bind(billing, &image, (XrtManagedLease){0}, &plans));
    OK(xrt_value_image_class(plans, ROW_BASE, &base));
    OK(xrt_value_image_class(plans, ROW_UNRELATED, &other));
    OK(xrt_value_image_class(plans, ROW_DERIVED, &derived));
    OK(xrt_array_backing_inline_bind(billing, base.plan, &array_ops));
    OK(xrt_managed_root_new(billing, &root));
    OK(xrt_managed_frame_enter(root, SLOT_COUNT, &frame));
    worker_key_image_identity(billing,frame);

    const Payload one = {1}, two = {2}, three = {3};
    OK(class_into(frame, FIRST, base.ops, &one));
    OK(class_into(frame, SECOND, base.ops, &two));
    OK(class_into(frame, OTHER, other.ops, &three));
    OK(class_into(frame, DERIVED, derived.ops, &three));
    XrtManagedHeader *first = slot_owner(frame, FIRST);
    XrtManagedHeader *second = slot_owner(frame, SECOND);
    XrtManagedHeader *subclass = slot_owner(frame, DERIVED);
    task_binding_ownership(billing,first,second);
    task_binding_map(billing,base.ops);
    suspended_binding_lifetime(billing,first,second,false);
    suspended_binding_lifetime(billing,first,second,true);
    CHECK(!xrt_class_backing_matches(subclass, base.plan));
    CHECK(xrt_class_backing_assignable(subclass, base.plan));
    CHECK(!xrt_class_backing_assignable(first, derived.plan));
    XrtManagedHeader *rows_to_copy[] = {first, second};
    OK(SLOT_INTO(frame, ARRAY, xrt_array_backing_inline_create(array_ops, rows_to_copy, 2, 4, &slot_out)));
    XrtArrayBacking *old = (XrtArrayBacking *)slot_owner(frame, ARRAY);
    XrtPlace binding = {.frame=frame, .slot=ARRAY, .nulls=XRT_PLACE_NONNULL};
    CHECK(old->length == 2);
    CHECK(xrt_array_backing_inline_nested_set(binding, array_ops, 0, slot_owner(frame, OTHER)) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_array_backing_inline_nested_set(binding, array_ops, -1, first) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_array_backing_inline_nested_set(binding, array_ops, 2, second) == XRT_MANAGED_BOUNDS);
    CHECK(slot_owner(frame, ARRAY) == (XrtManagedHeader *)old && old->length == 2);
    check_inline_class_row(old, base.plan, 0, first);
    OK(xrt_array_backing_inline_nested_set(binding, array_ops, 0, subclass));
    check_inline_class_row(old, base.plan, 0, subclass);
    OK(xrt_array_backing_inline_nested_set(binding, array_ops, 0, first));
    OK(xrt_array_backing_inline_nested_set(binding, array_ops, 0, first));
    check_inline_class_row(old, base.plan, 0, first);
    CHECK(owner_count(first) == 2 && xr_signed_rc_read(&subclass->references) == 1);

    OK(xrt_array_backing_inline_class_append(binding, array_ops, base.plan, subclass));
    CHECK(slot_owner(frame, ARRAY) == &old->managed && old->length == 3 && old->capacity == 4);
    check_inline_class_row(old, base.plan, 2, subclass);
    CHECK(!xrt_array_backing_inline_matches(&old->managed, derived.plan));
    CHECK(xrt_managed_retain(&old->managed));
    XrtManagedHeader *snapshot = &old->managed;
    OK(xrt_managed_slot_adopt(frame, ALIAS, &snapshot));
    CHECK(snapshot == NULL);

    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    int32_t first_count = xr_signed_rc_read(&first->references);
    int32_t second_count = xr_signed_rc_read(&second->references);
    atomic_store_explicit(&second->references, INT32_MAX, memory_order_relaxed);
    CHECK(xrt_array_backing_inline_nested_set(binding, array_ops, 0, first) == XRT_MANAGED_REFCOUNT);
    CHECK(xrt_array_backing_inline_class_append(binding, array_ops, base.plan, first)
        == XRT_MANAGED_REFCOUNT);
    atomic_store_explicit(&second->references, second_count, memory_order_relaxed);
    CHECK(xr_signed_rc_read(&first->references) == first_count);
    CHECK(xrt_billing_owner_stats(billing).bytes == before.bytes &&
        xrt_billing_owner_stats(billing).blocks == before.blocks);
    CHECK(slot_owner(frame, ARRAY) == &old->managed && slot_owner(frame, ALIAS) == &old->managed &&
        old->length == 3);
    check_inline_class_row(old, base.plan, 1, second);

    void *filler = NULL;
    CHECK(before.bytes < limit);
    OK(xrt_managed_metadata_allocate(billing, limit - before.bytes, &filler));
    CHECK(xrt_array_backing_inline_nested_set(binding, array_ops, 1, subclass) == XRT_MANAGED_LIMIT);
    CHECK(xrt_array_backing_inline_class_append(binding, array_ops, base.plan, second)
        == XRT_MANAGED_LIMIT);
    CHECK(xrt_billing_owner_stats(billing).bytes == limit);
    xrt_managed_metadata_free(billing, filler, limit - before.bytes);
    CHECK(slot_owner(frame, ARRAY) == &old->managed && old->length == 3);

    OK(xrt_array_backing_inline_class_append(binding, array_ops, base.plan, second));
    XrtArrayBacking *copy = (XrtArrayBacking *)slot_owner(frame, ARRAY);
    CHECK(copy != old && copy->length == 4 && old->length == 3);
    check_inline_class_row(copy, base.plan, 3, second);
    OK(xrt_array_backing_inline_class_append(binding, array_ops, base.plan, first));
    XrtArrayBacking *grown = (XrtArrayBacking *)slot_owner(frame, ARRAY);
    CHECK(grown->length == 5 && grown->capacity == 8 && old->length == 3);
    check_inline_class_row(grown, base.plan, 4, first);
    OK(xrt_array_backing_inline_nested_set(binding, array_ops, 1, subclass));
    check_inline_class_row(grown, base.plan, 1, subclass);
    check_inline_class_row(old, base.plan, 1, second);
    class_reference_field_append(billing, root, (XrtBoundInlineArray){base.plan, array_ops},
        first, second, subclass);

    OK(xrt_managed_root_destroy(&root));
    xrt_managed_ops_drop(array_ops);
    xrt_value_image_drop(&plans);
    const XrtBillingStats remaining = xrt_billing_owner_stats(billing);
    CHECK(remaining.bytes == empty.bytes && remaining.blocks == empty.blocks);
    xrt_billing_owner_drop(billing);
}

static void class_string_matrix_edits(bool wrap_record) {
    enum { STRING_ROW = 1, RECORD_ROW, MATRIX, PAYLOAD, CLASS };
    const size_t owned = 0;
    const XrtValueImageType shapes[] = {
        {.kind=XRT_VALUE_ARRAY_STRING,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,
            .element=wrap_record ? RECORD_ROW : STRING_ROW},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.first_field=1,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=PAYLOAD},
    };
    const XrtValueImageSlot fields[] = {{.type=STRING_ROW,.name_length=4},
        {.type=MATRIX,.flags=XRT_VALUE_FIELD_MUTABLE,.name_length=4}};
    const XrtValueImage matrix = {.types=shapes,.type_count=CLASS,.slots=fields,.slot_count=2,
        .owned_offsets=&owned,.owned_count=1,.names="rows",.name_bytes=4};

    enum { FIRST, SECOND, INPUT, INSTANCE, OLD, CURRENT, TEMPORARY, COUNT };
    XrtBillingOwner *billing = NULL;
    XrtValueImagePlans *plans = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtBackingTypes backings = {0};
    XrtBoundClass type = {0};
    XrtBoundInlineArray array = {0};
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    const XrtBillingStats empty = xrt_billing_owner_stats(billing);
    OK(xrt_value_image_bind(billing, &matrix, (XrtManagedLease){0}, &plans));
    OK(xrt_value_image_class(plans, CLASS, &type));
    OK(xrt_value_image_inline_array(plans, MATRIX, &array));
    OK(xrt_backing_types_init(billing, &backings));
    OK(xrt_managed_root_new(billing, &root));
    OK(xrt_managed_frame_enter(root, COUNT, &frame));
    OK(SLOT_INTO(frame, FIRST, xrt_array_backing_string_create(&backings, NULL, 0, 1, &slot_out)));
    OK(SLOT_INTO(frame, SECOND, xrt_array_backing_string_create(&backings, NULL, 0, 2, &slot_out)));
    XrtManagedHeader *first = slot_owner(frame, FIRST);
    XrtManagedHeader *second = slot_owner(frame, SECOND);
    OK(SLOT_INTO(frame, INPUT, xrt_array_backing_inline_create(array.ops, &first, 1, 2, &slot_out)));
    XrtManagedHeader *input = slot_owner(frame, INPUT);
    OK(SLOT_INTO(frame, INSTANCE, xrt_class_create(type.ops, &input, &slot_out)));
    const XrtClassFieldAccess access = {slot_owner(frame, INSTANCE), type.plan, 0};
    OK(SLOT_INTO(frame, OLD, xrt_class_array_field_copy(&access, &slot_out)));
    OK(xrt_managed_slot_drop(frame, INPUT));
    XrtArrayBacking *old = (XrtArrayBacking *)slot_owner(frame, OLD);
    CHECK(old->length == 1 && old->capacity == 2);

    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_class_array_field_push_row(&access, array, &second) == XRT_MANAGED_OOM);
    if (wrap_record) {
        CHECK(xrt_class_array_field_set_record(&access, array, 0, &second) == XRT_MANAGED_OOM);
        XrtBoundInlineArray wrong = array;
        wrong.element = NULL;
        REJECT_PROVEN("a record update names the field's element",
            xrt_class_array_field_set_record(&access, wrong, 0, &second));
    } else {
        REJECT_PROVEN("a record update requires a record element",
            xrt_class_array_field_set_record(&access, array, 0, &second));
    }
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(xrt_billing_owner_stats(billing).bytes == before.bytes &&
        xrt_billing_owner_stats(billing).blocks == before.blocks && !slot_owner(frame, TEMPORARY));
    OK(SLOT_INTO(frame, CURRENT, xrt_class_array_field_copy(&access, &slot_out)));
    CHECK(slot_owner(frame, CURRENT) == &old->managed && old->length == 1);
    check_inline_class_row(old, array.element, 0, first);
    OK(xrt_managed_slot_drop(frame, CURRENT));

    OK(xrt_class_array_field_push_row(&access, array, &second));
    OK(SLOT_INTO(frame, CURRENT, xrt_class_array_field_copy(&access, &slot_out)));
    const XrtArrayBacking *current = (const XrtArrayBacking *)slot_owner(frame, CURRENT);
    CHECK(current != old && current->length == 2 && old->length == 1 && !slot_owner(frame, TEMPORARY));
    check_inline_class_row(current, array.element, 0, first);
    check_inline_class_row(current, array.element, 1, second);
    if (wrap_record) {
        CHECK(xrt_class_array_field_set_record(&access, array, -1, &second) == XRT_MANAGED_BOUNDS);
        CHECK(xrt_class_array_field_set_record(&access, array, 2, &second) == XRT_MANAGED_BOUNDS);
        OK(xrt_class_array_field_set_record(&access, array, 0, &second));
        OK(SLOT_INTO(frame, INPUT, xrt_class_array_field_copy(&access, &slot_out)));
        const XrtArrayBacking *updated = (const XrtArrayBacking *)slot_owner(frame, INPUT);
        CHECK(updated != current && updated->length == 2 && !slot_owner(frame, TEMPORARY));
        check_inline_class_row(updated, array.element, 0, second);
        check_inline_class_row(updated, array.element, 1, second);
        check_inline_class_row(current, array.element, 0, first);
    }
    OK(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&plans);
    CHECK(xrt_billing_owner_stats(billing).bytes == empty.bytes &&
        xrt_billing_owner_stats(billing).blocks == empty.blocks);
    xrt_billing_owner_drop(billing);
}

typedef struct BufferPointerRetirement {
    const XrtManagedHeader *pointer;
    XrtBoundClass binding;
    _Atomic(bool) started, retired;
} BufferPointerRetirement;

static void *buffer_pointer_reader(void *argument) {
    BufferPointerRetirement *race = argument;
    uint8_t byte = 0;
    OK(xrt_buffer_pointer_load(race->pointer, race->binding, 15, &byte));
    CHECK(byte == 117);
    atomic_store_explicit(&race->started, true, memory_order_release);
    do {
        XrtManagedStatus status = xrt_buffer_pointer_load(race->pointer, race->binding, 15, &byte);
        CHECK(status == XRT_MANAGED_ARGUMENT || (status == XRT_MANAGED_OK && byte == 117));
    } while (!atomic_load_explicit(&race->retired, memory_order_acquire));
    byte = 23;
    CHECK(xrt_buffer_pointer_load(race->pointer, race->binding, 15, &byte) == XRT_MANAGED_ARGUMENT && byte == 23);
    return NULL;
}

static void buffer_pointer_retirement(XrtManagedFrame *frame, XrtBoundClass buffer, XrtBoundClass pointer) {
    for (unsigned resize = 0; resize <= 1; ++resize) {
        OK(SLOT_INTO(frame, 0, xrt_buffer_storage_allocate(buffer, XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ZEROED, 32, 0, &slot_out)));
        OK(SLOT_INTO(frame, 1, xrt_buffer_storage_borrow_pointer(pointer, slot_owner(frame, 0), buffer, &slot_out)));
        XrtManagedHeader *borrowed = slot_owner(frame, 1);
        OK(xrt_buffer_pointer_store(borrowed, pointer, 15, 117));
        BufferPointerRetirement race = {.pointer=borrowed,.binding=pointer};
        atomic_init(&race.started, false);
        atomic_init(&race.retired, false);
        xr_thread_t reader;
        CHECK(xr_thread_create(&reader, buffer_pointer_reader, &race));
        while (!atomic_load_explicit(&race.started, memory_order_acquire)) xr_thread_yield();
        if (resize) {
            bool resized = false;
            XrtManagedStatus status = XRT_MANAGED_ARGUMENT;
            for (unsigned attempt = 0; attempt < 100000 && status == XRT_MANAGED_ARGUMENT; ++attempt) {
                status = xrt_buffer_storage_resize(slot_owner(frame, 0), buffer, 64, &resized);
                if (status == XRT_MANAGED_ARGUMENT) xr_thread_yield();
            }
            OK(status);
            CHECK(resized);
        } else OK(xrt_managed_slot_drop(frame, 0));
        atomic_store_explicit(&race.retired, true, memory_order_release);
        CHECK(xr_thread_join(reader, NULL) == 0);
        CHECK(xrt_buffer_pointer_store(borrowed, pointer, 15, 57) == XRT_MANAGED_ARGUMENT);
        if (resize) OK(xrt_managed_slot_drop(frame, 0));
        OK(xrt_managed_slot_drop(frame, 1));
    }
}

typedef struct BufferCopyRace {
    _Atomic(uint32_t) ready, attempted;
    _Atomic(bool) retired;
} BufferCopyRace;

typedef struct BufferOppositeCopy {
    const XrtManagedHeader *destination, *source;
    XrtBoundClass type;
    BufferCopyRace *race;
} BufferOppositeCopy;

static void *buffer_copy_opposite(void *argument) {
    BufferOppositeCopy *copy = argument;
    BufferCopyRace *race = copy->race;
    atomic_fetch_add_explicit(&race->ready, 1, memory_order_acq_rel);
    while (atomic_load_explicit(&race->ready, memory_order_acquire) != 2) xr_thread_yield();
    for (unsigned i = 0; i < 512; ++i) {
        XrtManagedStatus status = xrt_buffer_pointer_copy(copy->destination, copy->type,
            copy->source, copy->type, 32, false);
        CHECK(status == XRT_MANAGED_OK || status == XRT_MANAGED_ARGUMENT);
        if (i == 3) atomic_fetch_add_explicit(&race->attempted, 1, memory_order_acq_rel);
    }
    while (!atomic_load_explicit(&race->retired, memory_order_acquire)) xr_thread_yield();
    CHECK(xrt_buffer_pointer_copy(copy->destination, copy->type, copy->source,
        copy->type, 32, false) == XRT_MANAGED_ARGUMENT);
    return NULL;
}

static void buffer_pointer_copy_control(XrtManagedFrame *frame, XrtBoundClass buffer,
    XrtBoundClass pointer, XrtBoundClass readonly) {
    uint32_t zeroed = XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ZEROED;
    OK(SLOT_INTO(frame, 0, xrt_buffer_storage_allocate(buffer, zeroed, 32, 0, &slot_out)));
    OK(SLOT_INTO(frame, 1, xrt_buffer_storage_allocate(buffer, zeroed, 32, 0, &slot_out)));
    XrtManagedHeader *left = slot_owner(frame, 0), *right = slot_owner(frame, 1);
    OK(SLOT_INTO(frame, 2, xrt_buffer_storage_borrow_pointer(pointer, left, buffer, &slot_out)));
    OK(SLOT_INTO(frame, 3, xrt_buffer_storage_borrow_pointer(pointer, right, buffer, &slot_out)));
    XrtManagedHeader *input = slot_owner(frame, 2), *output = slot_owner(frame, 3);
    OK(xrt_buffer_pointer_store(input, pointer, 0, 11));
    OK(xrt_buffer_pointer_store(input, pointer, 1, 22));
    OK(xrt_buffer_pointer_store(input, pointer, 2, 33));
    OK(xrt_buffer_pointer_store(input, pointer, 3, 44));
    OK(xrt_buffer_pointer_store(input, pointer, 31, 7));

    OK(SLOT_INTO(frame, 4, xrt_buffer_pointer_readonly(readonly, input, pointer, &slot_out)));
    XrtManagedHeader *qualified = slot_owner(frame, 4);
    XrtBillingOwner *billing = buffer.ops->billing;
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    OK(xrt_buffer_pointer_copy(output, pointer, qualified, readonly, 32, false));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);

    uint8_t byte = 0;
    OK(xrt_buffer_pointer_load(output, pointer, 31, &byte));
    CHECK(byte == 7);
    CHECK(xrt_buffer_pointer_copy(output, pointer, qualified, readonly, -1, false) == XRT_MANAGED_BOUNDS);
    OK(xrt_managed_slot_drop(frame, 4));

    OK(SLOT_INTO(frame, 4, xrt_buffer_pointer_offset(pointer, output, 1, &slot_out)));
    XrtManagedHeader *shifted = slot_owner(frame, 4);
    OK(xrt_buffer_pointer_copy(shifted, pointer, output, pointer, 3, true));
    OK(xrt_buffer_pointer_load(output, pointer, 3, &byte));
    CHECK(byte == 33);
    OK(xrt_buffer_pointer_copy(output, pointer, shifted, pointer, 3, true));
    OK(xrt_buffer_pointer_load(output, pointer, 0, &byte));
    CHECK(byte == 11);
    OK(xrt_managed_slot_drop(frame, 4));
    OK(SLOT_INTO(frame, 4, xrt_buffer_pointer_offset(pointer, output, 32, &slot_out)));
    XrtManagedHeader *end = slot_owner(frame, 4);
    OK(xrt_buffer_pointer_copy(end, pointer, end, pointer, 0, false));
    OK(xrt_managed_slot_drop(frame, 4));

    typedef struct CopyReadView { XrtReadonlyWindowBundle view, temporary; } CopyReadView;
    const size_t offsets[] = {offsetof(CopyReadView, view.hold), offsetof(CopyReadView, temporary.hold)};
    const XrtManagedFrameSpec layout = {.slot_count=2,.payload_size=sizeof(CopyReadView),
        .payload_alignment=alignof(CopyReadView),.owned_offsets=offsets};
    XrtManagedFrameLocations reading = {0};
    OK(xrt_managed_frame_enter_locations(xrt_managed_frame_root(frame), &layout, &reading));
    CopyReadView *views = reading.payload;
    const XrtInlineValueHome home = {reading.frame,&views->view,0};
    OK(xrt_buffer_storage_readonly_window(&home, left, buffer));
    OK(xrt_buffer_pointer_copy(output, pointer, input, pointer, 32, false));
    CHECK(xrt_buffer_pointer_copy(input, pointer, output, pointer, 32, false) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_copy(input, pointer, input, pointer, 1, true) == XRT_MANAGED_ARGUMENT);
    OK(xrt_array_slice_clear(reading.frame,home.value,0));
    OK(xrt_managed_frame_leave(xrt_managed_frame_root(frame), reading.frame));

    BufferCopyRace race;
    atomic_init(&race.ready, 0);
    atomic_init(&race.attempted, 0);
    atomic_init(&race.retired, false);
    BufferOppositeCopy forward = {output,input,pointer,&race};
    BufferOppositeCopy reverse = {input,output,pointer,&race};
    xr_thread_t first, second;
    CHECK(xr_thread_create(&first, buffer_copy_opposite, &forward));
    CHECK(xr_thread_create(&second, buffer_copy_opposite, &reverse));
    while (atomic_load_explicit(&race.attempted, memory_order_acquire) != 2) xr_thread_yield();
    OK(xrt_managed_slot_drop(frame, 0));
    atomic_store_explicit(&race.retired, true, memory_order_release);
    CHECK(xr_thread_join(first, NULL) == 0);
    CHECK(xr_thread_join(second, NULL) == 0);

    CHECK(xrt_buffer_pointer_copy(output, pointer, input, pointer, 32, false) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_copy(input, pointer, output, pointer, 32, true) == XRT_MANAGED_ARGUMENT);
    OK(xrt_buffer_pointer_load(output, pointer, 31, &byte));
    CHECK(byte == 7);
    OK(xrt_buffer_pointer_store(output, pointer, 31, 149));
    OK(xrt_buffer_pointer_load(output, pointer, 31, &byte));
    CHECK(byte == 149);
    OK(xrt_managed_slot_drop(frame, 1));
    OK(xrt_managed_slot_drop(frame, 2));
    OK(xrt_managed_slot_drop(frame, 3));
}

/* A normal owned class field must retain the exact protected slot from this
 * receiving image while the private factory alone can construct its backing. */
static void protected_slot_field(void) {
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,
            .element=1,.class_storage=XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=3}
    };
    const XrtValueImageSlot fields[] = {{.type=2,.name_length=5}};
    const XrtValueImage storage = {.types=types,.type_count=4,.slots=fields,.slot_count=1,
        .owned_offsets=class_owned,.owned_count=1,.names="_slot",.name_bytes=5};
    XrtBillingOwner *billing = NULL;
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    XrtValueImagePlans *first = NULL, *second = NULL;
    OK(xrt_value_image_bind(billing, &storage, (XrtManagedLease){0}, &first));
    OK(xrt_value_image_bind(billing, &storage, (XrtManagedLease){0}, &second));
    XrtBoundClass slot = {0}, wrapper = {0}, foreign = {0};
    OK(xrt_value_image_class(first, 2, &slot));
    OK(xrt_value_image_class(first, 4, &wrapper));
    OK(xrt_value_image_class(second, 4, &foreign));
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(billing, &root));
    OK(xrt_managed_frame_enter(root, 2, &frame));
    OK(SLOT_INTO(frame, 0, xrt_protected_i64_create(slot.ops, 21, &slot_out)));
    XrtManagedHeader *owner = slot_owner(frame, 0);
    /* A row for another class plan is proven away by the caller. */
    (void)foreign.ops;
    OK(class_into(frame, 1, wrapper.ops, &owner));
    xrt_value_image_drop(&first);
    xrt_value_image_drop(&second);
    OK(xrt_managed_slot_drop(frame, 0));
    OK(xrt_managed_publish(billing, slot_owner(frame, 1)));
    CHECK(xr_signed_rc_read(&owner->references) == -1);
    XrtProtectedI64Write write = {0};
    OK(xrt_protected_i64_begin_write(owner, &write));
    OK(xrt_managed_slot_drop(frame, 1));
    *write.value *= 2;
    CHECK(*write.value == 42);
    xrt_protected_i64_end_write(&write);
    OK(xrt_managed_frame_leave(root, frame));
    OK(xrt_managed_root_destroy(&root));
    xrt_billing_owner_drop(billing);
}

/* Freshly allocated memory is never zero here, so a byte that reads as zero was
 * cleared by the storage itself. */
static bool poison_allocator_retain(void *context) {
    ++*(size_t *)context;
    return true;
}
static void poison_allocator_drop(void *context) {
    --*(size_t *)context;
}
static void *poison_allocator_alloc(void *context, size_t bytes) {
    (void)context;
    void *memory = xr_malloc(bytes);
    if (memory) memset(memory, 0xa5, bytes);
    return memory;
}
static void poison_allocator_free(void *context, void *memory, size_t bytes) {
    (void)context;
    (void)bytes;
    xr_free(memory);
}

static void buffer_storage_ownership(void) {
    static const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,
            .element=1,.class_storage=XR_NATIVE_DECLARATION_BUFFER_STORAGE},
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=3},
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,
            .element=5,.class_storage=XR_NATIVE_DECLARATION_BUFFER_MUT_PTR},
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,
            .element=7,.class_storage=XR_NATIVE_DECLARATION_BUFFER_PTR},
    };
    static const XrtValueImage storage_image = {.types=types,.type_count=8,.owned_offsets=class_owned,.owned_count=1};
    size_t leases = 0;
    const XrtManagedAllocator allocator = {&leases, poison_allocator_alloc, poison_allocator_free,
        {&leases, poison_allocator_retain, poison_allocator_drop}};
    XrtBillingOwner *billing = NULL, *foreign_billing = NULL;
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &billing));
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &foreign_billing));
    xrt_billing_track_live_values(billing);
    XrtValueImagePlans *plans = NULL;
    OK(xrt_value_image_bind(billing, &storage_image, (XrtManagedLease){0}, &plans));
    XrtBoundClass buffer = {0}, pointer = {0}, readonly = {0};
    OK(xrt_value_image_class(plans, 2, &buffer));
    OK(xrt_value_image_class(plans, 6, &pointer));
    OK(xrt_value_image_class(plans, 8, &readonly));

    XrtManagedRoot *root = NULL, *foreign_root = NULL;
    XrtManagedFrame *frame = NULL, *foreign_frame = NULL;
    OK(xrt_managed_root_new(billing, &root));
    OK(xrt_managed_root_new(foreign_billing, &foreign_root));
    OK(xrt_managed_frame_enter(root, 5, &frame));
    OK(xrt_managed_frame_enter(foreign_root, 1, &foreign_frame));
    uint32_t zeroed = XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ZEROED;
    uint32_t aligned = XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ALIGNED;
    OK(SLOT_INTO(frame, 0, xrt_buffer_storage_allocate(buffer, zeroed, 4096, 0, &slot_out)));
    XrtManagedHeader *owner = slot_owner(frame, 0);
    const uint8_t *bytes = NULL;
    size_t length = 0;
    int64_t observed = -1;
    OK(xrt_buffer_storage_length(owner, buffer, &observed));
    OK(xrt_buffer_storage_bytes(owner, buffer, &bytes, &length));
    CHECK(observed == 4096 && length == 4096 && bytes);
    for (size_t i = 0; i < length; ++i) CHECK(!bytes[i]);
    CHECK(slot_owner(frame, 0) == owner);
    XrtManagedLiveValues live = {0};
    CHECK(xrt_billing_live_values(billing, &live) && live.bytes > 4096 && live.objects == 2);
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    for (size_t fail_after = 0; fail_after < 2; ++fail_after) {
        xrt_billing_owner_fail_after(billing, fail_after);
        CHECK(SLOT_INTO(frame, 1, xrt_buffer_storage_allocate(buffer, aligned, 16, 4096, &slot_out)) == XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        XrtBillingStats after = xrt_billing_owner_stats(billing);
        CHECK(before.blocks == after.blocks && before.bytes == after.bytes &&
            slot_owner(frame, 0) == owner && !slot_owner(frame, 1));
    }

    OK(SLOT_INTO(frame, 1, xrt_buffer_storage_allocate(buffer, aligned, 16, 4096, &slot_out)));
    OK(xrt_buffer_storage_bytes(slot_owner(frame, 1), buffer, &bytes, &length));
    CHECK(bytes && !((uintptr_t)bytes % 4096) && length == 16);
    for (size_t i = 0; i < length; ++i) CHECK(!bytes[i]);
    memset((uint8_t *)bytes, 0x5a, length);
    bool resized = false;
    OK(xrt_buffer_storage_resize(slot_owner(frame, 1), buffer, 31, &resized));
    CHECK(resized);
    OK(xrt_buffer_storage_bytes(slot_owner(frame, 1), buffer, &bytes, &length));
    CHECK(bytes && !((uintptr_t)bytes % 4096) && length == 31);
    for (size_t i = 0; i < length; ++i) CHECK(bytes[i] == (i < 16 ? 0x5a : 0));
    OK(xrt_managed_slot_drop(frame, 1));
    OK(SLOT_INTO(frame, 1, xrt_buffer_storage_allocate(buffer, zeroed, 0, 0, &slot_out)));
    OK(xrt_buffer_storage_bytes(slot_owner(frame, 1), buffer, &bytes, &length));
    CHECK(!bytes && !length);
    OK(xrt_managed_slot_drop(frame, 1));

    /* A pointer keeps only its generation record alive. Failure constructing
     * that record leaves the real Buffer and every result slot intact. */
    for (size_t fail_after = 0; fail_after < 2; ++fail_after) {
        before = xrt_billing_owner_stats(billing);
        xrt_billing_owner_fail_after(billing, fail_after);
        CHECK(SLOT_INTO(frame, 1, xrt_buffer_storage_borrow_pointer(pointer, owner, buffer, &slot_out)) == XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        XrtBillingStats after = xrt_billing_owner_stats(billing);
        CHECK(before.blocks == after.blocks && before.bytes == after.bytes &&
            slot_owner(frame, 0) == owner && !slot_owner(frame, 1));
    }
    OK(SLOT_INTO(frame, 1, xrt_buffer_storage_borrow_pointer(pointer, owner, buffer, &slot_out)));
    OK(SLOT_INTO(frame, 2, xrt_buffer_storage_borrow_pointer(pointer, owner, buffer, &slot_out)));
    XrtManagedHeader *first = slot_owner(frame, 1), *second = slot_owner(frame, 2);
    size_t offset = SIZE_MAX;
    OK(xrt_buffer_pointer_range(first, pointer, owner, buffer, 4096, &offset));
    CHECK(offset == 0);
    offset = SIZE_MAX;
    CHECK(xrt_buffer_pointer_range(second, pointer, owner, buffer, 4097, &offset) == XRT_MANAGED_BOUNDS &&
        offset == SIZE_MAX);
    CHECK(xrt_buffer_pointer_range(first, pointer, owner, buffer, -1, &offset) == XRT_MANAGED_BOUNDS);
    OK(xrt_buffer_pointer_store(first, pointer, 13, 69));
    OK(SLOT_INTO(frame, 3, xrt_buffer_pointer_offset(pointer, first, 14, &slot_out)));
    XrtManagedHeader *shifted = slot_owner(frame, 3);
    uint8_t byte = 0;
    OK(xrt_buffer_pointer_load(shifted, pointer, -1, &byte));
    CHECK(byte == 69);
    OK(SLOT_INTO(frame, 4, xrt_buffer_pointer_readonly(readonly, shifted, pointer, &slot_out)));
    OK(xrt_buffer_pointer_load(slot_owner(frame, 4), readonly, -1, &byte));
    CHECK(byte == 69);
    OK(xrt_managed_slot_drop(frame, 4));
    OK(xrt_managed_slot_drop(frame, 3));

    before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(SLOT_INTO(frame, 3, xrt_buffer_pointer_offset(pointer, first, 14, &slot_out)) == XRT_MANAGED_OOM && !slot_owner(frame, 3));
    CHECK(SLOT_INTO(frame, 4, xrt_buffer_pointer_readonly(readonly, first, pointer, &slot_out)) == XRT_MANAGED_OOM && !slot_owner(frame, 4));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after_derivation = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after_derivation.bytes && before.blocks == after_derivation.blocks);
    OK(xrt_buffer_pointer_load(first, pointer, 13, &byte));
    CHECK(byte == 69);
    OK(SLOT_INTO(frame, 3, xrt_buffer_storage_allocate(buffer, zeroed, 4096, 0, &slot_out)));
    XrtManagedHeader *distinct = slot_owner(frame, 3);
    CHECK(xrt_buffer_pointer_range(first, pointer, distinct, buffer, 0, &offset) == XRT_MANAGED_ARGUMENT);
    OK(xrt_managed_slot_drop(frame, 3));
    OK(xrt_managed_slot_drop(frame, 0));
    CHECK(xrt_billing_live_values(billing, &live) && live.bytes < 4096 && live.objects == 2);
    OK(SLOT_INTO(frame, 0, xrt_buffer_storage_allocate(buffer, zeroed, 4096, 0, &slot_out)));
    XrtManagedHeader *replacement = slot_owner(frame, 0);
    OK(SLOT_INTO(frame, 3, xrt_buffer_storage_borrow_pointer(pointer, replacement, buffer, &slot_out)));
    CHECK(xrt_buffer_pointer_range(first, pointer, replacement, buffer, 0, &offset) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_range(second, pointer, replacement, buffer, 0, &offset) == XRT_MANAGED_ARGUMENT);
    OK(xrt_buffer_pointer_range(slot_owner(frame, 3), pointer, replacement, buffer, 4096, &offset));
    CHECK(offset == 0);

    /* Hold the same Buffer across a real nested frame unwind. The Frame owns
     * its loan token, so the nonlocal exit retires exclusivity before the
     * enclosing frame touches the modified payload. */
    typedef struct Windows { XrtMutableWindowBundle value, temporary; } Windows;
    const size_t offsets[] = {offsetof(Windows, value.hold), offsetof(Windows, temporary.hold)};
    const XrtManagedFrameSpec layout = {.slot_count=2,.payload_size=sizeof(Windows),
        .payload_alignment=alignof(Windows),.owned_offsets=offsets};
    XrtManagedFrameLocations locations = {0};
    OK(xrt_managed_frame_enter_locations(root, &layout, &locations));
    Windows *homes = locations.payload;
    const XrtInlineValueHome home = {locations.frame,&homes->value,0};
    XrtManagedHeader *matching = slot_owner(frame, 3);
    CHECK(xrt_buffer_storage_mutable_window(&home, replacement, buffer, first, pointer, 4) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_storage_mutable_window(&home, replacement, buffer, matching, pointer, 4097) == XRT_MANAGED_BOUNDS);
    before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_buffer_storage_mutable_window(&home, replacement, buffer, matching, pointer, 4) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks && !homes->value.hold && !homes->temporary.hold);
    OK(xrt_buffer_storage_length(replacement, buffer, &observed));
    CHECK(observed == 4096);
    OK(xrt_buffer_storage_mutable_window(&home, replacement, buffer, matching, pointer, 4));
    CHECK(xrt_buffer_storage_length(replacement, buffer, &observed) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_load(matching, pointer, 0, &byte) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_store(matching, pointer, 0, 118) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_storage_bytes(replacement, buffer, &bytes, &length) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_storage_mutable_window(&home, replacement, buffer, matching, pointer, 4) ==
        XRT_MANAGED_ARGUMENT);
    OK(xrt_mutable_window_write_bits(&homes->value.value, XRT_BACKING_ARRAY_U8, 0, 7));
    OK(xrt_mutable_window_write_bits(&homes->value.value, XRT_BACKING_ARRAY_U8, 1, 9));
    CHECK(xrt_mutable_window_write_bits(&homes->value.value, XRT_BACKING_ARRAY_U8, 4, 7) == XRT_MANAGED_BOUNDS);
    OK(xrt_managed_frame_unwind(root, frame));
    OK(xrt_buffer_storage_bytes(replacement, buffer, &bytes, &length));
    CHECK(length == 4096 && bytes[0] == 7 && bytes[1] == 9 && !bytes[2] && !bytes[3]);
    XrtManagedFrameLocations reopened = {0};
    OK(xrt_managed_frame_enter_locations(root, &layout, &reopened));
    Windows *after_unwind = reopened.payload;
    const XrtInlineValueHome second_home = {reopened.frame,&after_unwind->value,0};
    OK(xrt_buffer_storage_mutable_window(&second_home, replacement, buffer, matching, pointer, 4));
    uint64_t bits = 0;
    OK(xrt_mutable_window_read_bits(&after_unwind->value.value, XRT_BACKING_ARRAY_U8, 0, &bits));
    CHECK(bits == 7);
    OK(xrt_mutable_window_read_bits(&after_unwind->value.value, XRT_BACKING_ARRAY_U8, 1, &bits));
    CHECK(bits == 9);
    OK(xrt_array_slice_clear(reopened.frame,second_home.value,0));
    OK(xrt_buffer_storage_length(replacement, buffer, &observed));
    CHECK(observed == 4096);

    typedef struct ReadWindows { XrtReadonlyWindowBundle first, second, sub, temporary; } ReadWindows;
    const size_t read_offsets[] = {offsetof(ReadWindows, first.hold), offsetof(ReadWindows, second.hold),
        offsetof(ReadWindows, sub.hold), offsetof(ReadWindows, temporary.hold)};
    const XrtManagedFrameSpec read_layout = {.slot_count=4,.payload_size=sizeof(ReadWindows),
        .payload_alignment=alignof(ReadWindows),.owned_offsets=read_offsets};
    XrtManagedFrameLocations reading = {0};
    OK(xrt_managed_frame_enter_locations(root, &read_layout, &reading));
    ReadWindows *views = reading.payload;
    const XrtInlineValueHome left = {reading.frame,&views->first,0};
    const XrtInlineValueHome right = {reading.frame,&views->second,1};
    const XrtInlineValueHome sub = {reading.frame,&views->sub,2};
    OK(xrt_buffer_storage_readonly_window(&left, replacement, buffer));
    OK(xrt_buffer_storage_readonly_window(&right, replacement, buffer));
    OK(xrt_window_range_reborrow(&sub, XRT_BACKING_ARRAY_U8, &views->first.value, 1, 3, false));
    const unsigned char *actual = NULL;
    OK(xrt_buffer_readonly_loan_bytes(&views->sub.value, &actual));
    CHECK(actual == bytes + 1 && views->first.hold == views->sub.hold && views->second.hold != views->first.hold);
    OK(xrt_window_read_bits(&views->sub.value, XRT_BACKING_ARRAY_U8, 0, &bits));
    CHECK(bits == 9);
    OK(xrt_buffer_pointer_load(matching, pointer, 1, &byte));
    CHECK(byte == 9 && xrt_buffer_pointer_store(matching, pointer, 1, 22) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_window_read_bits(&views->sub.value, XRT_BACKING_ARRAY_U8, 2, &bits) == XRT_MANAGED_BOUNDS &&
        bits == 9);
    CHECK(xrt_buffer_storage_mutable_window(&second_home, replacement, buffer, matching, pointer, 4) ==
        XRT_MANAGED_ARGUMENT);
    resized = false;
    CHECK(xrt_buffer_storage_resize(replacement, buffer, 2, &resized) == XRT_MANAGED_ARGUMENT && !resized);
    OK(xrt_array_slice_clear(reading.frame,left.value,0));
    OK(xrt_array_slice_clear(reading.frame,right.value,1));
    CHECK(xrt_buffer_storage_resize(replacement, buffer, 2, &resized) == XRT_MANAGED_ARGUMENT && !resized);
    OK(xrt_array_slice_clear(reading.frame,sub.value,2));

    /* A refund and unchanged origin distinguish rollback from retiring an
     * alias or replacing the bytes before a failed allocation. */
    before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_buffer_storage_resize(replacement, buffer, 2, &resized) == XRT_MANAGED_OOM && !resized);
    CHECK(xrt_buffer_storage_readonly_window(&left, replacement, buffer) == XRT_MANAGED_OOM && !views->first.hold);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
    const uint8_t *previous_bytes = bytes;
    OK(xrt_buffer_storage_bytes(replacement, buffer, &bytes, &length));
    CHECK(bytes == previous_bytes && length == 4096 && bytes[0] == 7 && bytes[1] == 9);
    OK(xrt_buffer_pointer_range(matching, pointer, replacement, buffer, 4096, &offset));
    OK(xrt_buffer_pointer_load(matching, pointer, 1, &byte));
    CHECK(byte == 9);

    OK(xrt_managed_slot_drop(frame, 1));
    OK(SLOT_INTO(frame, 1, xrt_buffer_storage_borrow_pointer(pointer, replacement, buffer, &slot_out)));
    XrtManagedHeader *alias = slot_owner(frame, 1);
    OK(xrt_buffer_storage_resize(replacement, buffer, 4096, &resized));
    CHECK(resized);
    CHECK(xrt_buffer_pointer_range(matching, pointer, replacement, buffer, 0, &offset) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_range(alias, pointer, replacement, buffer, 0, &offset) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_load(matching, pointer, 0, &byte) == XRT_MANAGED_ARGUMENT && byte == 9);
    CHECK(xrt_buffer_pointer_store(alias, pointer, 0, 10) == XRT_MANAGED_ARGUMENT);
    CHECK(SLOT_INTO(frame, 4, xrt_buffer_pointer_offset(pointer, alias, 1, &slot_out)) == XRT_MANAGED_ARGUMENT && !slot_owner(frame, 4));
    OK(xrt_buffer_storage_resize(replacement, buffer, 2, &resized));
    OK(xrt_buffer_storage_bytes(replacement, buffer, &bytes, &length));
    CHECK(length == 2 && bytes[0] == 7 && bytes[1] == 9);
    OK(xrt_buffer_storage_resize(replacement, buffer, 0, &resized));
    OK(xrt_buffer_storage_readonly_window(&left, replacement, buffer));
    OK(xrt_window_length(&views->first.value, &observed));
    CHECK(!observed && xrt_window_read_bits(&views->first.value, XRT_BACKING_ARRAY_U8, 0, &bits) == XRT_MANAGED_BOUNDS);
    OK(xrt_array_slice_clear(reading.frame,left.value,0));
    OK(xrt_managed_slot_drop(frame, 0));
    OK(xrt_managed_slot_drop(frame, 1));
    buffer_pointer_retirement(frame, buffer, pointer);
    OK(xrt_managed_slot_drop(frame, 2));
    OK(xrt_managed_slot_drop(frame, 3));
    buffer_pointer_copy_control(frame, buffer, pointer, readonly);
    OK(xrt_managed_root_destroy(&foreign_root));
    OK(xrt_managed_root_destroy(&root));
    CHECK(xrt_billing_live_values(billing, &live) && !live.bytes && !live.objects);
    xrt_value_image_drop(&plans);
    xrt_billing_owner_drop(foreign_billing);
    xrt_billing_owner_drop(billing);
}

int main(int argc, char **argv) {
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (argc == 2 && rejection_probe(argv[1])) {
        class_string_matrix_edits(false);
        class_string_matrix_edits(true);
        return 1;
    }
#endif
    (void)argv;
    CHECK(argc == 1);
    protected_slot_field();
    buffer_storage_ownership();
    class_string_matrix_edits(false);
    class_string_matrix_edits(true);
    inline_class_append();
    file_stat_payload_facts();
    string_field_transactions();
    optional_class_field_clear();
    XrtValueRoot owner = {0};
    XrtValueBinding previous = xrt_value_root_bind((XrtValueBinding){.root=&owner, .sources=1});
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(root);
    OK(xrt_managed_frame_enter(root, 3, &frame));

    /* A Base instance is exactly Base and is NOT an instance of its children.
     * This is the assertion that fails when the ancestor walk is reversed. */
    XrtManagedHeader *base = instance(frame, 0, ROW_BASE, 11);
    CHECK(xrt_native_class_is(base, &image, ROW_BASE, 1));
    CHECK(!xrt_native_class_is(base, &image, ROW_DERIVED, 1));
    CHECK(!xrt_native_class_is(base, &image, ROW_GRAND, 1));

    /* A Derived instance is Derived, its direct parent Base, and no grandchild. */
    XrtManagedHeader *derived = instance(frame, 1, ROW_DERIVED, 22);
    CHECK(xrt_native_class_is(derived, &image, ROW_BASE, 1));
    CHECK(xrt_native_class_is(derived, &image, ROW_DERIVED, 1));
    CHECK(!xrt_native_class_is(derived, &image, ROW_GRAND, 1));

    /* A Grand instance reaches both ancestors across the multi-level chain. */
    XrtManagedHeader *grand = instance(frame, 2, ROW_GRAND, 33);
    CHECK(xrt_native_class_is(grand, &image, ROW_BASE, 1));
    CHECK(xrt_native_class_is(grand, &image, ROW_DERIVED, 1));
    CHECK(xrt_native_class_is(grand, &image, ROW_GRAND, 1));

    OK(xrt_managed_frame_leave(root, frame));
    xrt_value_root_drain(&owner);
    (void)xrt_value_root_bind(previous);
    printf("class identity: base/derived/grand direction and chain verified\n");
    return 0;
}
