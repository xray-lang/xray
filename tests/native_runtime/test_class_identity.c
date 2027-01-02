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
#include "class_field_support.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_place.h"
#include "runtime/native/xnative_value_image.h"
#include "runtime/native/xnative_host_nullable.h"
#include "runtime/native/xnative_array_slice.h"
#include "runtime/native/xnative_buffer_storage.h"
#include "os/os_thread.h"
#include "runtime/native/xnative_managed.h"
#include "runtime/native/xnative_managed_root.h"
#include "runtime/native/xnative_string_backing.h"
#include "base/xmalloc.h"
#include "shared/xnative_declaration.h"
#include "xray_native_values.h"
#include "runtime_entries.h"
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
typedef struct StringClassRow {
    XrtManagedHeader *plain;
    XrtHostNullableOwner optional;
    XrtManagedHeader *immutable;
} StringClassRow;
typedef struct StringClassBacking {
    XrtManagedHeader header;
    StringClassRow row;
} StringClassBacking;

/* Watches one owner until its memory is freed. The home that held it must
 * already name something else by then. */
typedef struct StringRetirement {
    const void *watched;
    XrtManagedHeader *const *published;
    const XrtManagedHeader *replacement;
    size_t observed, leases;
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
        CHECK(*audit->published == audit->replacement);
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

enum { INSTANCE_SLOT, SCRATCH_SLOT, STRING_SLOT_COUNT };

static bool field_optional_is(const ClassField *field, const XrtManagedHeader *owner) {
    const XrtHostNullableOwner *stored = field_read(field);
    return stored->present == (owner != NULL) && stored->owner == owner;
}

/* A write that cannot hold its value changes neither the value nor the field. */
static void string_field_refusals(const ClassField *field, XrtManagedHeader *first, XrtManagedHeader *second) {
    const int32_t references = xr_signed_rc_read(&first->references);
    atomic_store(&first->references, INT32_MAX);
    CHECK(field_write(field, &(XrtHostNullableOwner){1, first}) == XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&first->references) == INT32_MAX);
    atomic_store(&first->references, references);
    CHECK(field_optional_is(field, second));
}

/* A captured Error is the mutable field of one shared object. */
static void error_field_transactions(void) {
    XrtBillingOwner *billing = NULL;
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    const size_t pointer = 0;
    XrtValuePlanSpec spec = {.kind=XRT_VALUE_ERASED_ERROR, .size=sizeof(void *),
        .alignment=alignof(void *), .owned_offsets=&pointer, .owned_count=1};
    XrtValuePlan *error = string_field_plan(billing, spec);
    XrtValueSlotSpec value = {error, 0, "value", 5, XRT_VALUE_FIELD_MUTABLE};
    XrtValuePlan *record = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD,
        .size=sizeof(void *), .alignment=alignof(void *), .owned_offsets=&pointer, .owned_count=1,
        .fields=&value, .field_count=1});
    spec.kind = XRT_VALUE_CLASS;
    spec.element = record;
    XrtValuePlan *type = string_field_plan(billing, spec);
    XrtManagedOps *ops = NULL;
    OK(xrt_class_backing_bind(billing, type, &ops));
    XrtValueRoot root = {0};
    OK(xrt_native_values_prepare_shared_billing(&root, billing));
    XrtManagedHeader *first = NULL, *second = NULL, *instance = NULL;
    OK(xrt_failure_snapshot(&root, (XrtTaskResult){.kind=XRT_TASK_ERROR,.value=1}, &first));
    OK(xrt_failure_snapshot(&root, (XrtTaskResult){.kind=XRT_TASK_ERROR,.value=2}, &second));
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_class_create(ops, &first, &instance) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(!instance && owner_count(first) == 1 && xrt_billing_owner_stats(billing).bytes == before.bytes &&
        xrt_billing_owner_stats(billing).blocks == before.blocks);

    OK(xrt_class_create(ops, &first, &instance));
    const ClassField field = {instance, type, 0};
    CHECK(field_owner(&field) == first && owner_count(first) == 2);
    const int32_t count = xr_signed_rc_read(&second->references);
    atomic_store(&second->references, INT32_MAX);
    CHECK(field_write(&field, &second) == XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&second->references) == INT32_MAX && field_owner(&field) == first && owner_count(first) == 2);
    atomic_store(&second->references, count);
    OK(field_write(&field, &second));
    OK(field_write(&field, &second));
    CHECK(field_owner(&field) == second && owner_count(first) == 1 && owner_count(second) == 2);
    xrt_managed_drop(instance);
    CHECK(owner_count(second) == 1);
    xrt_managed_drop(first);
    xrt_managed_drop(second);
    CHECK(xrt_value_root_drain(&root) == XR_OS_IO_OK);
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(type);
    xrt_value_plan_drop(record);
    xrt_value_plan_drop(error);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == baseline.bytes && after.blocks == baseline.blocks);
    xrt_billing_owner_drop(billing);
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
    OK(frame_enter(producer, 2, &input));
    OK(SLOT_INTO(input, 0, xrt_string_backing_create(&types, "first", 5, 0, &slot_out)));
    OK(SLOT_INTO(input, 1, xrt_string_backing_create(&types, "second", 6, 0, &slot_out)));
    XrtManagedHeader *first = read_owner(input, 0), *second = read_owner(input, 1);
    OK(frame_enter(root, STRING_SLOT_COUNT, &frame));
    StringClassRow initial = {.plain=first,.immutable=first};
    initial.optional = (XrtHostNullableOwner){0};
    OK(class_into(frame, INSTANCE_SLOT, ops, &initial));
    StringClassBacking *backing = (StringClassBacking *)read_owner(frame, INSTANCE_SLOT);
    const ClassField plain = {&backing->header,class_plan,0}, optional = {&backing->header,class_plan,1};
    const ClassField immutable = {&backing->header,class_plan,2};
    XrtHostNullableOwner taken = {0};
    REJECT_PROVEN("a field access names a field of its class",
        xrt_class_field_borrow(&backing->header, class_plan, 3));
    REJECT_PROVEN("only a mutable field is replaced", field_write(&immutable, &second));
    REJECT_PROVEN("only a mutable field is taken out",
        (xrt_class_field_take(&backing->header, class_plan, 2, &taken), 0));
    CHECK(field_owner(&immutable) == first && field_optional_is(&optional, NULL));

    initial.optional = (XrtHostNullableOwner){1,first};
    OK(class_into(frame, SCRATCH_SLOT, ops, &initial));
    const ClassField initialized = {read_owner(frame, SCRATCH_SLOT),class_plan,1};
    CHECK(field_optional_is(&initialized, first));
    OK(xrt_managed_slot_drop(frame, SCRATCH_SLOT));
    OK(field_write(&optional, &(XrtHostNullableOwner){1,first}));
    CHECK(field_optional_is(&optional, first));
    OK(field_write(&optional, &(XrtHostNullableOwner){1,second}));
    CHECK(field_optional_is(&optional, second));
    string_field_refusals(&optional, first, second);
    const int32_t references = xr_signed_rc_read(&second->references);
    OK(field_write(&optional, &(XrtHostNullableOwner){1,second}));
    CHECK(field_optional_is(&optional, second) && xr_signed_rc_read(&second->references) == references);
    /* A taken value keeps its owner, and the field it left owns nothing. */
    xrt_class_field_take(&backing->header, class_plan, 1, &taken);
    CHECK(taken.present == 1 && taken.owner == second && xr_signed_rc_read(&second->references) == references);
    CHECK(field_optional_is(&optional, NULL));
    OK(field_write(&optional, &taken));
    CHECK(field_optional_is(&optional, second) && xr_signed_rc_read(&second->references) == references + 1);
    xrt_managed_drop(taken.owner);
    OK(field_write(&optional, &(XrtHostNullableOwner){0}));
    CHECK(field_optional_is(&optional, NULL) && xr_signed_rc_read(&second->references) == references - 1);

    OK(SLOT_INTO(frame, SCRATCH_SLOT, xrt_string_backing_create(&types, "retired", 7, 0, &slot_out)));
    XrtManagedHeader *retired = read_owner(frame, SCRATCH_SLOT);
    OK(field_write(&plain, &retired));
    OK(xrt_managed_slot_drop(frame, SCRATCH_SLOT));
    /* The field no longer names an owner that is being freed. */
    audit.watched = retired; audit.published = &backing->row.plain;
    OK(field_write(&plain, &second));
    CHECK(audit.observed == 1 && !audit.watched && field_owner(&plain) == second);
    /* A home gives its owner to the field, and only the replaced one is released. */
    XrtManagedHeader *home = second;
    CHECK(xrt_managed_retain(second));
    const int32_t held = xr_signed_rc_read(&second->references);
    REJECT_PROVEN("only a mutable field of one owner takes a home over",
        (xrt_class_field_give(&backing->header, class_plan, 1, &home), 0));
    REJECT_PROVEN("only a mutable field of one owner takes a home over",
        (xrt_class_field_give(&backing->header, class_plan, 2, &home), 0));
    xrt_class_field_give(&backing->header, class_plan, 0, &home);
    CHECK(!home && field_owner(&plain) == second && xr_signed_rc_read(&second->references) == held - 1);
    OK(xrt_managed_root_destroy(&producer));
    XrtManagedSlotLocation destination;
    OK(xrt_managed_slot_location(frame, INSTANCE_SLOT, &destination));
    audit.watched = backing; audit.published = destination.owner; audit.replacement = second;
    CHECK(xrt_managed_retain(second));
    slot_keep(frame, INSTANCE_SLOT, second);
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
    puts("class String fields: reads, takes, failure-atomic writes and receiver retirement verified");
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
    OK(sched_spawn(&scheduler,wait_with_binding,&probe,0,NULL,0,&child));
    OK(xrt_sched_binding_pop(&scheduler));
    OK(sched_spawn(&scheduler,finish_sentinel,NULL,0,NULL,0,&sentinel));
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
    xrt_managed_drop(probe.wait);
    xrt_managed_drop(child);
    xrt_managed_drop(sentinel);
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
    OK(sched_spawn(&scheduler,observe_binding,&probe,0,NULL,0,&child));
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
            xrt_task_context_release(snapshot, NULL);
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
    xrt_task_context_release(snapshot, NULL);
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

    enum { INPUT, HOLDER, SNAPSHOT, STAGING, COUNT };
    XrtManagedFrame *frame = NULL;
    OK(frame_enter(root, COUNT, &frame));
    CHECK(xrt_class_backing_assignable(subclass, array.element));
    OK(SLOT_INTO(frame, INPUT, xrt_array_backing_inline_create(array.ops, &subclass, 1, 2, &slot_out)));
    OK(xrt_managed_slot_drop(frame, INPUT));
    OK(SLOT_INTO(frame, INPUT, xrt_array_backing_inline_create(array.ops, &first, 1, 2, &slot_out)));
    XrtManagedHeader *input = slot_owner(frame, INPUT);
    OK(SLOT_INTO(frame, HOLDER, xrt_class_create(ops, &input, &slot_out)));
    const ClassField field_access = {slot_owner(frame,HOLDER),type,0};
    CHECK(field_owner(&field_access) == input);
    CHECK(xrt_managed_retain(input));
    slot_keep(frame, SNAPSHOT, input);
    OK(xrt_managed_slot_drop(frame, INPUT));
    XrtArrayBacking *old = (XrtArrayBacking *)slot_owner(frame, SNAPSHOT);

    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    /* The snapshot shares the Array, so the push needs a copy. */
    XrtPlace edited = field_take_out(&field_access, frame, STAGING);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_array_backing_inline_class_append(edited, array.ops, array.element, second) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    field_put_back(&field_access, edited);
    CHECK(xrt_billing_owner_stats(billing).bytes == before.bytes &&
        xrt_billing_owner_stats(billing).blocks == before.blocks && !slot_owner(frame, STAGING));
    CHECK(field_owner(&field_access) == &old->managed && old->length == 1);
    edited = field_take_out(&field_access, frame, STAGING);
    OK(xrt_array_backing_inline_class_append(edited, array.ops, array.element, second));
    field_put_back(&field_access, edited);
    const XrtArrayBacking *current = (const XrtArrayBacking *)field_owner(&field_access);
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
    typedef struct { XrtManagedHeader header; DerivedRow payload; } Backing;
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
    enum { CHILD, HOLDER, COUNT };
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(billing, &root));
    OK(frame_enter(root, COUNT, &frame));
    OK(class_into(frame, CHILD, child.ops, &(Payload){42}));
    const XrtHostNullableOwner item = {1, read_owner(frame, CHILD)}, none = {0};
    OK(class_into(frame, HOLDER, ops, &(DerivedRow){item, stamp}));
    Backing *backing = (Backing *)read_owner(frame, HOLDER);
    /* The parent names its own fields of a subclass instance and no more. */
    const ClassField access = {&backing->header,type,0};
    REJECT_PROVEN("a field is reached through the instance's class or an ancestor",
        xrt_class_field_borrow(&backing->header, base.plan, 0));
    REJECT_PROVEN("a field access names a field of its class", xrt_class_field_borrow(&backing->header, type, 1));
    CHECK(field_optional_is(&access, item.owner) && field_read(&access) == &backing->payload.field);
    CHECK(xr_signed_rc_read(&item.owner->references) == 2);
    OK(field_write(&access, &none));
    CHECK(field_optional_is(&access, NULL) && xr_signed_rc_read(&item.owner->references) == 1);
    OK(field_write(&access, &none));
    CHECK(field_optional_is(&access, NULL) && backing->payload.stamp == stamp);

    OK(field_write(&access, &item));
    OK(xrt_managed_slot_drop(frame, CHILD));
    audit.watched = item.owner; audit.published = &backing->payload.field.owner;
    OK(field_write(&access, &none));
    CHECK(audit.observed == 1 && !audit.watched && field_optional_is(&access, NULL));
    OK(class_into(frame, CHILD, child.ops, &(Payload){91}));
    const XrtHostNullableOwner shared = {1, read_owner(frame, CHILD)};
    OK(class_into(frame, HOLDER, ops, &(DerivedRow){shared, stamp}));
    backing = (Backing *)read_owner(frame, HOLDER);
    const ClassField published = {&backing->header,type,0};
    OK(xrt_managed_publish(billing, &backing->header));
    CHECK(field_optional_is(&published, shared.owner));
    /* The execution that owns a published object still writes its fields. */
    OK(field_write(&published, &none));
    CHECK(field_optional_is(&published, NULL) && backing->payload.stamp == stamp);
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

/* A full Array that nobody else holds gives its rows to the longer one. One
 * that has the room takes a row where it is, with no type at hand. */
static void full_array_gives_its_rows(XrtBillingOwner *billing, XrtManagedFrame *frame, size_t slot,
    XrtBoundInlineArray array, XrtManagedHeader *first, XrtManagedHeader *second) {
    XrtManagedHeader *rows[] = {first, second};
    OK(SLOT_INTO(frame, slot, xrt_array_backing_inline_create(array.ops, rows, 2, 2, &slot_out)));
    const XrtPlace binding = {.frame=frame, .slot=slot, .nulls=XRT_PLACE_NONNULL};
    const XrtInlineRowStore push = {.owner=second}, set = {.owner=second, .setting=true};
    const int32_t firsts = xr_signed_rc_read(&first->references), seconds = xr_signed_rc_read(&second->references);
    XrtArrayBacking *full = (XrtArrayBacking *)slot_owner(frame, slot);
    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    bool applied = false;
    OK(xrt_array_backing_inline_store(binding, &push, &applied));
    CHECK(!applied && !xrt_array_frame_store(binding, second, 0, false));
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_array_backing_inline_class_append(binding, array.ops, array.element, second) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    atomic_store_explicit(&second->references, INT32_MAX, memory_order_relaxed);
    CHECK(xrt_array_backing_inline_class_append(binding, array.ops, array.element, second) == XRT_MANAGED_REFCOUNT);
    atomic_store_explicit(&second->references, seconds, memory_order_relaxed);
    CHECK(slot_owner(frame, slot) == &full->managed && full->length == 2);
    check_inline_class_row(full, array.element, 0, first);
    check_inline_class_row(full, array.element, 1, second);

    /* A row that moves takes no further reference, which this count refuses. */
    atomic_store_explicit(&first->references, INT32_MAX, memory_order_relaxed);
    OK(xrt_array_backing_inline_class_append(binding, array.ops, array.element, second));
    CHECK(xr_signed_rc_read(&first->references) == INT32_MAX);
    atomic_store_explicit(&first->references, firsts, memory_order_relaxed);
    const XrtArrayBacking *grown = (const XrtArrayBacking *)slot_owner(frame, slot);
    CHECK(grown->length == 3 && grown->capacity > 3 && xr_signed_rc_read(&second->references) == seconds + 1);
    CHECK(xrt_billing_owner_stats(billing).blocks == before.blocks);
    check_inline_class_row(grown, array.element, 0, first);
    check_inline_class_row(grown, array.element, 1, second);
    check_inline_class_row(grown, array.element, 2, second);

    OK(xrt_array_backing_inline_store(binding, &push, &applied));
    CHECK(applied && xrt_array_frame_store(binding, second, 0, true) && grown->length == 4);
    check_inline_class_row(grown, array.element, 0, second);
    CHECK(xr_signed_rc_read(&first->references) == firsts - 1 && xr_signed_rc_read(&second->references) == seconds + 3);
    applied = false;
    const XrtInlineRowStore outside = {.owner=second, .index=4, .setting=true};
    CHECK(xrt_array_backing_inline_store(binding, &outside, &applied) == XRT_MANAGED_BOUNDS && !applied);
    CHECK(!xrt_array_frame_store(binding, second, 4, true) && !xrt_array_frame_store(binding, second, -1, true));
    XrtManagedHeader *shared = slot_owner(frame, slot);
    CHECK(xrt_managed_retain(shared));
    OK(xrt_array_backing_inline_store(binding, &set, &applied));
    CHECK(!applied && !xrt_array_frame_store(binding, first, 1, true));
    xrt_managed_drop(shared);
    OK(xrt_managed_slot_drop(frame, slot));
    CHECK(xr_signed_rc_read(&first->references) == firsts - 1 && xr_signed_rc_read(&second->references) == seconds - 1);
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
    OK(frame_enter(root, SLOT_COUNT, &frame));
    worker_key_image_identity(billing,frame);

    const Payload one = {1}, two = {2}, three = {3};
    OK(class_into(frame, FIRST, base.ops, &one));
    OK(class_into(frame, SECOND, base.ops, &two));
    OK(class_into(frame, OTHER, other.ops, &three));
    OK(class_into(frame, DERIVED, derived.ops, &three));
    XrtManagedHeader *first = slot_owner(frame, FIRST);
    XrtManagedHeader *second = slot_owner(frame, SECOND);
    XrtManagedHeader *subclass = slot_owner(frame, DERIVED);
    full_array_gives_its_rows(billing, frame, ARRAY, (XrtBoundInlineArray){base.plan, array_ops}, first, second);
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
    CHECK(xrt_array_backing_inline_class_rows(&old->managed, base.plan));
    CHECK(!xrt_array_backing_inline_class_rows(&old->managed, derived.plan));
    CHECK(!xrt_array_backing_inline_matches(&old->managed, derived.plan));
    CHECK(xrt_managed_retain(&old->managed));
    XrtManagedHeader *snapshot = &old->managed;
    OK(xrt_managed_slot_replace(frame, ALIAS, &snapshot));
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

    enum { FIRST, SECOND, INPUT, INSTANCE, OLD, TEMPORARY, COUNT };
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
    OK(frame_enter(root, COUNT, &frame));
    OK(SLOT_INTO(frame, FIRST, xrt_array_backing_string_create(&backings, NULL, 0, 1, &slot_out)));
    OK(SLOT_INTO(frame, SECOND, xrt_array_backing_string_create(&backings, NULL, 0, 2, &slot_out)));
    XrtManagedHeader *first = slot_owner(frame, FIRST);
    XrtManagedHeader *second = slot_owner(frame, SECOND);
    OK(SLOT_INTO(frame, INPUT, xrt_array_backing_inline_create(array.ops, &first, 1, 2, &slot_out)));
    XrtManagedHeader *input = slot_owner(frame, INPUT);
    OK(SLOT_INTO(frame, INSTANCE, xrt_class_create(type.ops, &input, &slot_out)));
    const ClassField access = {slot_owner(frame, INSTANCE), type.plan, 0};
    CHECK(field_owner(&access) == input);
    CHECK(xrt_managed_retain(input));
    slot_keep(frame, OLD, input);
    OK(xrt_managed_slot_drop(frame, INPUT));
    XrtArrayBacking *old = (XrtArrayBacking *)slot_owner(frame, OLD);
    CHECK(old->length == 1 && old->capacity == 2);

    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    XrtPlace edited = field_take_out(&access, frame, TEMPORARY);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_array_backing_inline_aggregate_append(edited, array.ops, array.element, &second) == XRT_MANAGED_OOM);
    if (wrap_record)
        CHECK(xrt_array_backing_inline_aggregate_set(edited, array.ops, array.element, 0, &second) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    field_put_back(&access, edited);
    CHECK(xrt_billing_owner_stats(billing).bytes == before.bytes &&
        xrt_billing_owner_stats(billing).blocks == before.blocks && !slot_owner(frame, TEMPORARY));
    CHECK(field_owner(&access) == &old->managed && old->length == 1);
    check_inline_class_row(old, array.element, 0, first);

    edited = field_take_out(&access, frame, TEMPORARY);
    OK(xrt_array_backing_inline_aggregate_append(edited, array.ops, array.element, &second));
    field_put_back(&access, edited);
    const XrtArrayBacking *current = (const XrtArrayBacking *)field_owner(&access);
    CHECK(current != old && current->length == 2 && old->length == 1 && !slot_owner(frame, TEMPORARY));
    check_inline_class_row(current, array.element, 0, first);
    check_inline_class_row(current, array.element, 1, second);
    if (wrap_record) {
        OK(xrt_managed_slot_drop(frame, OLD));
        edited = field_take_out(&access, frame, TEMPORARY);
        CHECK(xrt_array_backing_inline_aggregate_set(edited, array.ops, array.element, -1, &second) == XRT_MANAGED_BOUNDS);
        CHECK(xrt_array_backing_inline_aggregate_set(edited, array.ops, array.element, 2, &second) == XRT_MANAGED_BOUNDS);
        OK(xrt_array_backing_inline_aggregate_set(edited, array.ops, array.element, 0, &second));
        field_put_back(&access, edited);
        /* Nothing else held the full Array that left the field, so the row changed in place. */
        CHECK(field_owner(&access) == &current->managed && current->length == 2 && current->capacity == 2);
        check_inline_class_row(current, array.element, 0, second);
        check_inline_class_row(current, array.element, 1, second);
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
    _Atomic(bool) started, retired;
} BufferPointerRetirement;

static void *buffer_pointer_reader(void *argument) {
    BufferPointerRetirement *race = argument;
    uint8_t byte = 0;
    OK(xrt_buffer_pointer_load(race->pointer, 15, &byte));
    CHECK(byte == 117);
    atomic_store_explicit(&race->started, true, memory_order_release);
    do {
        XrtManagedStatus status = xrt_buffer_pointer_load(race->pointer, 15, &byte);
        CHECK(status == XRT_MANAGED_ARGUMENT || (status == XRT_MANAGED_OK && byte == 117));
    } while (!atomic_load_explicit(&race->retired, memory_order_acquire));
    byte = 23;
    CHECK(xrt_buffer_pointer_load(race->pointer, 15, &byte) == XRT_MANAGED_ARGUMENT && byte == 23);
    return NULL;
}

static void buffer_pointer_retirement(XrtManagedFrame *frame, XrtBoundClass buffer, XrtBoundClass pointer) {
    for (unsigned resize = 0; resize <= 1; ++resize) {
        OK(SLOT_INTO(frame, 0, xrt_buffer_storage_allocate(buffer, 32, 0, &slot_out)));
        OK(SLOT_INTO(frame, 1, xrt_buffer_storage_borrow_pointer(pointer, slot_owner(frame, 0), &slot_out)));
        XrtManagedHeader *borrowed = slot_owner(frame, 1);
        OK(xrt_buffer_pointer_store(borrowed, 15, 117));
        BufferPointerRetirement race = {.pointer=borrowed};
        atomic_init(&race.started, false);
        atomic_init(&race.retired, false);
        xr_thread_t reader;
        CHECK(xr_thread_create(&reader, buffer_pointer_reader, &race));
        while (!atomic_load_explicit(&race.started, memory_order_acquire)) xr_thread_yield();
        if (resize) {
            XrtManagedStatus status = XRT_MANAGED_ARGUMENT;
            for (unsigned attempt = 0; attempt < 100000 && status == XRT_MANAGED_ARGUMENT; ++attempt) {
                status = xrt_buffer_storage_resize(slot_owner(frame, 0), 64);
                if (status == XRT_MANAGED_ARGUMENT) xr_thread_yield();
            }
            OK(status);
        } else OK(xrt_managed_slot_drop(frame, 0));
        atomic_store_explicit(&race.retired, true, memory_order_release);
        CHECK(xr_thread_join(reader, NULL) == 0);
        CHECK(xrt_buffer_pointer_store(borrowed, 15, 57) == XRT_MANAGED_ARGUMENT);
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
    BufferCopyRace *race;
} BufferOppositeCopy;

static void *buffer_copy_opposite(void *argument) {
    BufferOppositeCopy *copy = argument;
    BufferCopyRace *race = copy->race;
    atomic_fetch_add_explicit(&race->ready, 1, memory_order_acq_rel);
    while (atomic_load_explicit(&race->ready, memory_order_acquire) != 2) xr_thread_yield();
    for (unsigned i = 0; i < 512; ++i) {
        XrtManagedStatus status = xrt_buffer_pointer_copy(copy->destination, copy->source, 32, false);
        CHECK(status == XRT_MANAGED_OK || status == XRT_MANAGED_ARGUMENT);
        if (i == 3) atomic_fetch_add_explicit(&race->attempted, 1, memory_order_acq_rel);
    }
    while (!atomic_load_explicit(&race->retired, memory_order_acquire)) xr_thread_yield();
    CHECK(xrt_buffer_pointer_copy(copy->destination, copy->source, 32, false) == XRT_MANAGED_ARGUMENT);
    return NULL;
}

static void buffer_pointer_copy_control(XrtManagedFrame *frame, XrtBoundClass buffer,
    XrtBoundClass pointer, XrtBoundClass readonly) {
    OK(SLOT_INTO(frame, 0, xrt_buffer_storage_allocate(buffer, 32, 0, &slot_out)));
    OK(SLOT_INTO(frame, 1, xrt_buffer_storage_allocate(buffer, 32, 0, &slot_out)));
    XrtManagedHeader *left = slot_owner(frame, 0), *right = slot_owner(frame, 1);
    OK(SLOT_INTO(frame, 2, xrt_buffer_storage_borrow_pointer(pointer, left, &slot_out)));
    OK(SLOT_INTO(frame, 3, xrt_buffer_storage_borrow_pointer(pointer, right, &slot_out)));
    XrtManagedHeader *input = slot_owner(frame, 2), *output = slot_owner(frame, 3);
    OK(xrt_buffer_pointer_store(input, 0, 11));
    OK(xrt_buffer_pointer_store(input, 1, 22));
    OK(xrt_buffer_pointer_store(input, 2, 33));
    OK(xrt_buffer_pointer_store(input, 3, 44));
    OK(xrt_buffer_pointer_store(input, 31, 7));

    OK(SLOT_INTO(frame, 4, xrt_buffer_pointer_readonly(readonly, input, &slot_out)));
    XrtManagedHeader *qualified = slot_owner(frame, 4);
    XrtBillingOwner *billing = buffer.ops->billing;
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    OK(xrt_buffer_pointer_copy(output, qualified, 32, false));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);

    uint8_t byte = 0;
    OK(xrt_buffer_pointer_load(output, 31, &byte));
    CHECK(byte == 7);
    CHECK(xrt_buffer_pointer_copy(output, qualified, -1, false) == XRT_MANAGED_BOUNDS);
    OK(xrt_managed_slot_drop(frame, 4));

    OK(SLOT_INTO(frame, 4, xrt_buffer_pointer_offset(output, 1, &slot_out)));
    XrtManagedHeader *shifted = slot_owner(frame, 4);
    OK(xrt_buffer_pointer_copy(shifted, output, 3, true));
    OK(xrt_buffer_pointer_load(output, 3, &byte));
    CHECK(byte == 33);
    OK(xrt_buffer_pointer_copy(output, shifted, 3, true));
    OK(xrt_buffer_pointer_load(output, 0, &byte));
    CHECK(byte == 11);
    OK(xrt_managed_slot_drop(frame, 4));
    OK(SLOT_INTO(frame, 4, xrt_buffer_pointer_offset(output, 32, &slot_out)));
    XrtManagedHeader *end = slot_owner(frame, 4);
    OK(xrt_buffer_pointer_copy(end, end, 0, false));
    OK(xrt_managed_slot_drop(frame, 4));

    typedef struct CopyReadView { XrtReadonlyWindowBundle view, temporary; } CopyReadView;
    const size_t offsets[] = {offsetof(CopyReadView, view.hold), offsetof(CopyReadView, temporary.hold)};
    const XrtManagedFrameSpec layout = {.slot_count=2,.payload_size=sizeof(CopyReadView),
        .payload_alignment=alignof(CopyReadView),.owned_offsets=offsets};
    XrtManagedFrameLocations reading = {0};
    OK(xrt_managed_frame_enter_locations(xrt_managed_frame_root(frame), &layout, &reading));
    CopyReadView *views = reading.payload;
    const XrtInlineValueHome home = {reading.frame,&views->view,0};
    OK(xrt_buffer_storage_readonly_window(&home, left));
    OK(xrt_buffer_pointer_copy(output, input, 32, false));
    CHECK(xrt_buffer_pointer_copy(input, output, 32, false) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_copy(input, input, 1, true) == XRT_MANAGED_ARGUMENT);
    OK(xrt_window_clear(reading.frame,home.value,0));
    OK(xrt_managed_frame_leave(xrt_managed_frame_root(frame), reading.frame));

    BufferCopyRace race;
    atomic_init(&race.ready, 0);
    atomic_init(&race.attempted, 0);
    atomic_init(&race.retired, false);
    BufferOppositeCopy forward = {output,input,&race};
    BufferOppositeCopy reverse = {input,output,&race};
    xr_thread_t first, second;
    CHECK(xr_thread_create(&first, buffer_copy_opposite, &forward));
    CHECK(xr_thread_create(&second, buffer_copy_opposite, &reverse));
    while (atomic_load_explicit(&race.attempted, memory_order_acquire) != 2) xr_thread_yield();
    OK(xrt_managed_slot_drop(frame, 0));
    atomic_store_explicit(&race.retired, true, memory_order_release);
    CHECK(xr_thread_join(first, NULL) == 0);
    CHECK(xr_thread_join(second, NULL) == 0);

    CHECK(xrt_buffer_pointer_copy(output, input, 32, false) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_copy(input, output, 32, true) == XRT_MANAGED_ARGUMENT);
    OK(xrt_buffer_pointer_load(output, 31, &byte));
    CHECK(byte == 7);
    OK(xrt_buffer_pointer_store(output, 31, 149));
    OK(xrt_buffer_pointer_load(output, 31, &byte));
    CHECK(byte == 149);
    OK(xrt_managed_slot_drop(frame, 1));
    OK(xrt_managed_slot_drop(frame, 2));
    OK(xrt_managed_slot_drop(frame, 3));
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

/* Where the bytes of a Buffer are, read through a loan that ends here. */
static XrtManagedStatus buffer_bytes(XrtManagedRoot *root, const XrtManagedHeader *owner,
    const uint8_t **bytes, size_t *length) {
    const size_t hold = offsetof(XrtReadonlyWindowBundle, hold);
    const XrtManagedFrameSpec layout = {.slot_count=1, .payload_size=sizeof(XrtReadonlyWindowBundle),
        .payload_alignment=alignof(XrtReadonlyWindowBundle), .owned_offsets=&hold};
    XrtManagedFrameLocations locations = {0};
    OK(xrt_managed_frame_enter_locations(root, &layout, &locations));
    XrtReadonlyWindowBundle *view = locations.payload;
    const XrtInlineValueHome home = {locations.frame, view, 0};
    const XrtManagedStatus status = xrt_buffer_storage_readonly_window(&home, owner);
    if (status == XRT_MANAGED_OK) {
        *bytes = view->value.data;
        *length = view->value.count;
    }
    OK(xrt_managed_frame_leave(root, locations.frame));
    return status;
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
    OK(frame_enter(root, 5, &frame));
    OK(frame_enter(foreign_root, 1, &foreign_frame));
    OK(SLOT_INTO(frame, 0, xrt_buffer_storage_allocate(buffer, 4096, 0, &slot_out)));
    XrtManagedHeader *owner = slot_owner(frame, 0);
    const uint8_t *bytes = NULL;
    size_t length = 0;
    int64_t observed = -1;
    OK(xrt_buffer_storage_length(owner, &observed));
    OK(buffer_bytes(root, owner, &bytes, &length));
    CHECK(observed == 4096 && length == 4096 && bytes);
    for (size_t i = 0; i < length; ++i) CHECK(!bytes[i]);
    CHECK(slot_owner(frame, 0) == owner);
    XrtManagedLiveValues live = {0};
    CHECK(xrt_billing_live_values(billing, &live) && live.bytes > 4096 && live.objects == 2);
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    for (size_t fail_after = 0; fail_after < 2; ++fail_after) {
        xrt_billing_owner_fail_after(billing, fail_after);
        CHECK(SLOT_INTO(frame, 1, xrt_buffer_storage_allocate(buffer, 16, 4096, &slot_out)) == XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        XrtBillingStats after = xrt_billing_owner_stats(billing);
        CHECK(before.blocks == after.blocks && before.bytes == after.bytes &&
            slot_owner(frame, 0) == owner && !slot_owner(frame, 1));
    }

    OK(SLOT_INTO(frame, 1, xrt_buffer_storage_allocate(buffer, 16, 4096, &slot_out)));
    OK(buffer_bytes(root, slot_owner(frame, 1), &bytes, &length));
    CHECK(bytes && !((uintptr_t)bytes % 4096) && length == 16);
    for (size_t i = 0; i < length; ++i) CHECK(!bytes[i]);
    memset((uint8_t *)bytes, 0x5a, length);
    OK(xrt_buffer_storage_resize(slot_owner(frame, 1), 31));
    OK(buffer_bytes(root, slot_owner(frame, 1), &bytes, &length));
    CHECK(bytes && !((uintptr_t)bytes % 4096) && length == 31);
    for (size_t i = 0; i < length; ++i) CHECK(bytes[i] == (i < 16 ? 0x5a : 0));
    OK(xrt_managed_slot_drop(frame, 1));
    OK(SLOT_INTO(frame, 1, xrt_buffer_storage_allocate(buffer, 0, 0, &slot_out)));
    OK(buffer_bytes(root, slot_owner(frame, 1), &bytes, &length));
    CHECK(!length);
    OK(xrt_managed_slot_drop(frame, 1));

    /* A pointer keeps only its generation record alive. Failure constructing
     * that record leaves the real Buffer and every result slot intact. */
    for (size_t fail_after = 0; fail_after < 2; ++fail_after) {
        before = xrt_billing_owner_stats(billing);
        xrt_billing_owner_fail_after(billing, fail_after);
        CHECK(SLOT_INTO(frame, 1, xrt_buffer_storage_borrow_pointer(pointer, owner, &slot_out)) == XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        XrtBillingStats after = xrt_billing_owner_stats(billing);
        CHECK(before.blocks == after.blocks && before.bytes == after.bytes &&
            slot_owner(frame, 0) == owner && !slot_owner(frame, 1));
    }
    OK(SLOT_INTO(frame, 1, xrt_buffer_storage_borrow_pointer(pointer, owner, &slot_out)));
    OK(SLOT_INTO(frame, 2, xrt_buffer_storage_borrow_pointer(pointer, owner, &slot_out)));
    XrtManagedHeader *first = slot_owner(frame, 1), *second = slot_owner(frame, 2);
    OK(xrt_buffer_pointer_store(first, 13, 69));
    OK(SLOT_INTO(frame, 3, xrt_buffer_pointer_offset(first, 14, &slot_out)));
    XrtManagedHeader *shifted = slot_owner(frame, 3);
    uint8_t byte = 0;
    OK(xrt_buffer_pointer_load(shifted, -1, &byte));
    CHECK(byte == 69);
    OK(SLOT_INTO(frame, 4, xrt_buffer_pointer_readonly(readonly, shifted, &slot_out)));
    OK(xrt_buffer_pointer_load(slot_owner(frame, 4), -1, &byte));
    CHECK(byte == 69);
    OK(xrt_managed_slot_drop(frame, 4));
    OK(xrt_managed_slot_drop(frame, 3));

    before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(SLOT_INTO(frame, 3, xrt_buffer_pointer_offset(first, 14, &slot_out)) == XRT_MANAGED_OOM && !slot_owner(frame, 3));
    CHECK(SLOT_INTO(frame, 4, xrt_buffer_pointer_readonly(readonly, first, &slot_out)) == XRT_MANAGED_OOM && !slot_owner(frame, 4));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after_derivation = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after_derivation.bytes && before.blocks == after_derivation.blocks);
    OK(xrt_buffer_pointer_load(first, 13, &byte));
    CHECK(byte == 69);
    OK(xrt_managed_slot_drop(frame, 0));
    CHECK(xrt_billing_live_values(billing, &live) && live.bytes < 4096 && live.objects == 2);
    OK(SLOT_INTO(frame, 0, xrt_buffer_storage_allocate(buffer, 4096, 0, &slot_out)));
    XrtManagedHeader *replacement = slot_owner(frame, 0);
    OK(SLOT_INTO(frame, 3, xrt_buffer_storage_borrow_pointer(pointer, replacement, &slot_out)));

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
    CHECK(xrt_buffer_storage_mutable_window(&home, replacement, first, 4) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_storage_mutable_window(&home, replacement, second, 0) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_storage_mutable_window(&home, replacement, matching, -1) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_buffer_storage_mutable_window(&home, replacement, matching, 4097) == XRT_MANAGED_BOUNDS);
    before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_buffer_storage_mutable_window(&home, replacement, matching, 4) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks && !homes->value.hold && !homes->temporary.hold);
    OK(xrt_buffer_storage_length(replacement, &observed));
    CHECK(observed == 4096);
    OK(xrt_buffer_storage_mutable_window(&home, replacement, matching, 4));
    CHECK(xrt_buffer_storage_length(replacement, &observed) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_load(matching, 0, &byte) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_pointer_store(matching, 0, 118) == XRT_MANAGED_ARGUMENT);
    CHECK(buffer_bytes(root, replacement, &bytes, &length) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_storage_mutable_window(&home, replacement, matching, 4) ==
        XRT_MANAGED_ARGUMENT);
    XrtMutableWindow *const written = &homes->value.value;
    CHECK(written->count == 4 && xrt_window_admitted(&(XrtReadonlyWindow){written->owner, written->data, 4},
        XRT_BACKING_ARRAY_U8, true));
    CHECK(!xrt_window_admitted(&(XrtReadonlyWindow){written->owner, written->data, 5}, XRT_BACKING_ARRAY_U8, true) &&
        !xrt_window_admitted(&(XrtReadonlyWindow){written->owner, written->data, 4}, XRT_BACKING_ARRAY_U8, false));
    written->data[0] = 7;
    written->data[1] = 9;
    OK(xrt_managed_frame_unwind(root, frame));
    OK(buffer_bytes(root, replacement, &bytes, &length));
    CHECK(length == 4096 && bytes[0] == 7 && bytes[1] == 9 && !bytes[2] && !bytes[3]);
    XrtManagedFrameLocations reopened = {0};
    OK(xrt_managed_frame_enter_locations(root, &layout, &reopened));
    Windows *after_unwind = reopened.payload;
    const XrtInlineValueHome second_home = {reopened.frame,&after_unwind->value,0};
    OK(xrt_buffer_storage_mutable_window(&second_home, replacement, matching, 4));
    CHECK(after_unwind->value.value.data[0] == 7 && after_unwind->value.value.data[1] == 9);
    OK(xrt_window_clear(reopened.frame,second_home.value,0));
    OK(xrt_buffer_storage_length(replacement, &observed));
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
    const size_t before_loan = xrt_billing_owner_stats(billing).bytes;
    OK(xrt_buffer_storage_readonly_window(&left, replacement));
    const size_t loan_bytes = xrt_billing_owner_stats(billing).bytes - before_loan;
    OK(xrt_buffer_storage_readonly_window(&right, replacement));
    OK(xrt_window_range_reborrow(&sub, XRT_BACKING_ARRAY_U8, &views->first.value, 1, 3, false));
    CHECK(views->sub.value.data == bytes + 1 && views->sub.value.count == 2 &&
        views->first.hold == views->sub.hold && views->second.hold != views->first.hold);
    CHECK(xrt_window_admitted(&views->sub.value, XRT_BACKING_ARRAY_U8, false) && *views->sub.value.data == 9);
    /* Two equally sized loans on one billing owner retain different things.
     * Neither a readonly Buffer nor a fixed array is a writable Buffer. */
    const XrtInlineValueHome temporary = {reading.frame,&views->temporary,3};
    const uint8_t payload[] = {31, 37};
    XrtValuePlan *octet = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_U8,.size=1,.alignment=1});
    XrtValuePlan *fixed = string_field_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_FIXED_INT,
        .size=sizeof(payload),.alignment=1,.count=sizeof(payload),.element=octet});
    const size_t before_fixed = xrt_billing_owner_stats(billing).bytes;
    OK(xrt_fixed_window_bind(&temporary, fixed, payload, 1, 2));
    CHECK(xrt_billing_owner_stats(billing).bytes - before_fixed == loan_bytes);
    const unsigned char *actual = NULL;
    size_t lent = 0;
    CHECK(xrt_buffer_loan_bytes(views->temporary.hold, false, &actual, &lent) == XRT_MANAGED_ARGUMENT &&
        xrt_buffer_loan_bytes(views->first.hold, true, &actual, &lent) == XRT_MANAGED_ARGUMENT && !actual);
    CHECK(!xrt_window_admitted(&views->first.value, XRT_BACKING_ARRAY_U8, true) &&
        !xrt_window_admitted(&views->temporary.value, XRT_BACKING_ARRAY_U8, true));
    CHECK(*views->temporary.value.data == 37 && bytes[0] == 7);
    OK(xrt_window_clear(reading.frame, temporary.value, 3));
    CHECK(xrt_billing_owner_stats(billing).bytes == before_fixed);
    xrt_value_plan_drop(fixed);
    xrt_value_plan_drop(octet);
    OK(xrt_buffer_pointer_load(matching, 1, &byte));
    CHECK(byte == 9 && xrt_buffer_pointer_store(matching, 1, 22) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_storage_mutable_window(&second_home, replacement, matching, 4) ==
        XRT_MANAGED_ARGUMENT);
    CHECK(xrt_buffer_storage_resize(replacement, 2) == XRT_MANAGED_ARGUMENT);
    OK(xrt_window_clear(reading.frame,left.value,0));
    OK(xrt_window_clear(reading.frame,right.value,1));
    CHECK(xrt_buffer_storage_resize(replacement, 2) == XRT_MANAGED_ARGUMENT);
    OK(xrt_window_clear(reading.frame,sub.value,2));

    /* A refund and unchanged origin distinguish rollback from retiring an
     * alias or replacing the bytes before a failed allocation. */
    before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_buffer_storage_resize(replacement, 2) == XRT_MANAGED_OOM);
    CHECK(xrt_buffer_storage_readonly_window(&left, replacement) == XRT_MANAGED_OOM && !views->first.hold);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
    const uint8_t *previous_bytes = bytes;
    OK(buffer_bytes(root, replacement, &bytes, &length));
    CHECK(bytes == previous_bytes && length == 4096 && bytes[0] == 7 && bytes[1] == 9);
    OK(xrt_buffer_pointer_load(matching, 1, &byte));
    CHECK(byte == 9);

    OK(xrt_managed_slot_drop(frame, 1));
    OK(SLOT_INTO(frame, 1, xrt_buffer_storage_borrow_pointer(pointer, replacement, &slot_out)));
    XrtManagedHeader *alias = slot_owner(frame, 1);
    OK(xrt_buffer_storage_resize(replacement, 4096));
    CHECK(xrt_buffer_pointer_load(matching, 0, &byte) == XRT_MANAGED_ARGUMENT && byte == 9);
    CHECK(xrt_buffer_pointer_store(alias, 0, 10) == XRT_MANAGED_ARGUMENT);
    CHECK(SLOT_INTO(frame, 4, xrt_buffer_pointer_offset(alias, 1, &slot_out)) == XRT_MANAGED_ARGUMENT && !slot_owner(frame, 4));
    OK(xrt_buffer_storage_resize(replacement, 2));
    OK(buffer_bytes(root, replacement, &bytes, &length));
    CHECK(length == 2 && bytes[0] == 7 && bytes[1] == 9);
    OK(xrt_buffer_storage_resize(replacement, 0));
    OK(xrt_buffer_storage_readonly_window(&left, replacement));
    CHECK(!views->first.value.data && !views->first.value.count &&
        xrt_window_admitted(&views->first.value, XRT_BACKING_ARRAY_U8, false));
    OK(xrt_window_clear(reading.frame,left.value,0));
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

/* The value of a guarded field changes while tasks share its object. What owns
 * references stays published during the edit, and so is all that goes in. */
static void guarded_field_edits(void) {
    enum { STRING_ROW = 1, MATRIX, PAYLOAD, CLASS };
    const size_t owned = 0;
    const XrtValueImageType shapes[] = {
        {.kind=XRT_VALUE_ARRAY_STRING,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=STRING_ROW},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=PAYLOAD},
    };
    const XrtValueImageSlot fields[] = {{.type=MATRIX,.flags=XRT_VALUE_FIELD_MUTABLE | XRT_VALUE_FIELD_GUARDED,.name_length=4}};
    const XrtValueImage guarded = {.types=shapes,.type_count=CLASS,.slots=fields,.slot_count=1,
        .owned_offsets=&owned,.owned_count=1,.names="rows",.name_bytes=4};

    enum { FIRST, SECOND, INPUT, INSTANCE, OLD, TEMPORARY, COUNT };
    XrtBillingOwner *billing = NULL;
    XrtValueImagePlans *plans = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtBackingTypes backings = {0};
    XrtBoundClass type = {0};
    XrtBoundInlineArray array = {0};
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    const XrtBillingStats empty = xrt_billing_owner_stats(billing);
    OK(xrt_value_image_bind(billing, &guarded, (XrtManagedLease){0}, &plans));
    OK(xrt_value_image_class(plans, CLASS, &type));
    OK(xrt_value_image_inline_array(plans, MATRIX, &array));
    OK(xrt_backing_types_init(billing, &backings));
    OK(xrt_managed_root_new(billing, &root));
    OK(frame_enter(root, COUNT, &frame));
    OK(SLOT_INTO(frame, FIRST, xrt_array_backing_string_create(&backings, NULL, 0, 1, &slot_out)));
    OK(SLOT_INTO(frame, SECOND, xrt_array_backing_string_create(&backings, NULL, 0, 2, &slot_out)));
    XrtManagedHeader *first = slot_owner(frame, FIRST);
    XrtManagedHeader *second = slot_owner(frame, SECOND);
    OK(SLOT_INTO(frame, INPUT, xrt_array_backing_inline_create(array.ops, &first, 1, 2, &slot_out)));
    XrtManagedHeader *input = slot_owner(frame, INPUT);
    OK(SLOT_INTO(frame, INSTANCE, xrt_class_create(type.ops, &input, &slot_out)));
    OK(xrt_managed_slot_drop(frame, INPUT));
    const ClassField access = {slot_owner(frame, INSTANCE), type.plan, 0};
    OK(xrt_managed_publish(billing, access.instance));
    CHECK(xr_signed_rc_read(&input->references) == -1 && xr_signed_rc_read(&first->references) == -2);
    CHECK(xrt_managed_guard_idle() && !xrt_managed_guarded(input));

    /* The only holder edits in place, and the row is published as it goes in. */
    XrtPlace edited = field_take_out(&access, frame, TEMPORARY);
    CHECK(!xrt_managed_guard_idle() && xrt_managed_guarded(input));
    CHECK(xr_signed_rc_read(&second->references) == 1);
    OK(xrt_array_backing_inline_aggregate_append(edited, array.ops, array.element, &second));
    CHECK(xr_signed_rc_read(&second->references) == -2);
    field_put_back(&access, edited);
    XrtArrayBacking *current = (XrtArrayBacking *)field_owner(&access);
    CHECK(xrt_managed_guard_idle() && &current->managed == input && current->length == 2);
    CHECK(xr_signed_rc_read(&input->references) == -1);

    /* Another holder keeps what it has, and the copy is published on return. */
    CHECK(xrt_managed_retain(input));
    slot_keep(frame, OLD, input);
    edited = field_take_out(&access, frame, TEMPORARY);
    CHECK(!xrt_managed_guarded(input));
    OK(xrt_array_backing_inline_aggregate_append(edited, array.ops, array.element, &second));
    field_put_back(&access, edited);
    current = (XrtArrayBacking *)field_owner(&access);
    CHECK(&current->managed != input && current->length == 3 && ((XrtArrayBacking *)input)->length == 2);
    CHECK(xr_signed_rc_read(&current->managed.references) == -1 && xr_signed_rc_read(&input->references) == -1);
    CHECK(xrt_managed_guard_idle());

    OK(xrt_managed_frame_leave(root, frame));
    OK(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&plans);
    CHECK(xrt_billing_owner_stats(billing).bytes == empty.bytes &&
        xrt_billing_owner_stats(billing).blocks == empty.blocks);
    xrt_billing_owner_drop(billing);
}

int main(int argc, char **argv) {
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (argc == 2 && rejection_probe(argv[1])) {
        string_field_transactions();
        optional_class_field_clear();
        return 1;
    }
#endif
    (void)argv;
    CHECK(argc == 1);
    buffer_storage_ownership();
    class_string_matrix_edits(false);
    class_string_matrix_edits(true);
    guarded_field_edits();
    inline_class_append();
    string_field_transactions();
    error_field_transactions();
    optional_class_field_clear();
    XrtValueRoot owner = {0};
    XrtValueBinding previous = xrt_value_root_bind((XrtValueBinding){.root=&owner, .sources=1});
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(root);
    OK(frame_enter(root, 3, &frame));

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
