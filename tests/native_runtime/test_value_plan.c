/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_value_plan.c - Independent metadata and real inline ownership leaves
 *
 * KEY CONCEPT:
 *   Source descriptions retire independently; retained metadata, payload owners
 *   and code providers each finish only after their actual last reference.
 */
#include "runtime/native/xnative_value_plan.h"
#include "runtime/native/xnative_value_image.h"
#include "shared/xnative_declaration.h"
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_class_array.h"
#include "runtime/native/xnative_map_backing.h"
#include "runtime/native/xnative_string_backing.h"
#include "xray_native_function.h"
#include "base/xmalloc.h"
#include "base/xmax_align.h"
#include <limits.h>
#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)
#define STATUS(c,s) CHECK((c) == (s))
typedef struct Audit {
    _Atomic(size_t) leases, bytes, blocks, finalized, remaining, calls, frees;
    void *watched[2];
    const void *observed;
    bool retired[2];
    void (*deferred_drop)(void *);
    void *deferred_context;
    void (*observe)(void *, void *);
    void *observer;
} Audit;
typedef struct Fixture {
    Audit audit;
    XrtBillingOwner *billing;
    XrtBackingTypes types;
    XrtManagedRoot *root;
    XrtManagedFrame *frame;
} Fixture;
static bool provider_retain(void *context) {
    atomic_fetch_add(&((Audit *)context)->leases, 1); return true;
}
static void provider_drop(void *context) {
    Audit *audit = context;
    size_t count = atomic_fetch_sub(&audit->leases, 1); CHECK(count);
    if (count == 1) {
        CHECK(!atomic_load(&audit->bytes) && !atomic_load(&audit->blocks));
        atomic_fetch_add(&audit->finalized, 1);
    }
}
static void *provider_allocate(void *context, size_t bytes) {
    Audit *audit = context;
    atomic_fetch_add(&audit->calls, 1);
    size_t remaining = atomic_load(&audit->remaining);
    while (remaining != SIZE_MAX) {
        if (!remaining) return NULL;
        if (atomic_compare_exchange_weak(&audit->remaining, &remaining, remaining - 1)) break;
    }
    if (audit->deferred_drop) {
        void (*drop)(void *) = audit->deferred_drop;
        void *context_to_drop = audit->deferred_context;
        audit->deferred_drop = NULL; audit->deferred_context = NULL;
        drop(context_to_drop);
    }
    void *memory = xr_malloc(bytes);
    if (memory) { atomic_fetch_add(&audit->bytes, bytes); atomic_fetch_add(&audit->blocks, 1); }
    return memory;
}
static void provider_free(void *context, void *memory, size_t bytes) {
    Audit *audit = context;
    if (audit->observe) audit->observe(audit->observer, memory);
    if (audit->observed) {
        for (size_t i = 0; i < 2; ++i) {
            XrtManagedHeader *installed = NULL;
            memcpy(&installed, (const unsigned char *)audit->observed + i * sizeof(installed), sizeof(installed));
            if (audit->watched[i] == memory) { CHECK(!installed); audit->retired[i] = true; }
            if (audit->retired[i]) CHECK(!installed);
        }
    }
    CHECK(atomic_fetch_sub(&audit->bytes, bytes) >= bytes);
    CHECK(atomic_fetch_sub(&audit->blocks, 1));
    atomic_fetch_add(&audit->frees, 1);
    xr_free(memory);
}
static void fixture_init(Fixture *f, size_t limit, bool storage) {
    *f = (Fixture){0}; atomic_init(&f->audit.leases, 1); atomic_init(&f->audit.remaining, SIZE_MAX);
    XrtManagedAllocator allocator = {&f->audit, provider_allocate, provider_free,
        {&f->audit, provider_retain, provider_drop}};
    OK(xrt_billing_owner_new(&allocator, limit, &f->billing));
    if (storage) {
        OK(xrt_backing_types_init(f->billing, &f->types));
        OK(xrt_managed_root_new(f->billing, &f->root));
        OK(xrt_managed_frame_enter(f->root, 4, &f->frame));
    }
}
static void fixture_retire(Fixture *f) {
    OK(xrt_managed_root_destroy(&f->root)); f->frame = NULL;
    xrt_backing_types_drop(&f->types);
    xrt_billing_owner_drop(f->billing); f->billing = NULL;
    provider_drop(&f->audit);
}
static void fixture_done(Fixture *f) {
    fixture_retire(f); CHECK(atomic_load(&f->audit.finalized) == 1);
}
static void same_bill(Fixture *f, XrtBillingStats before) {
    XrtBillingStats after = xrt_billing_owner_stats(f->billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
    CHECK(after.bytes == atomic_load(&f->audit.bytes) && after.blocks == atomic_load(&f->audit.blocks));
}
static XrtValuePlan *new_plan(Fixture *f, XrtValuePlanSpec spec) {
    XrtValuePlan *plan = NULL; OK(xrt_value_plan_new(f->billing, &spec, &plan)); return plan;
}
static XrtValuePlan *scalar(Fixture *f, XrtValueKind kind, size_t size, size_t alignment) {
    return new_plan(f, (XrtValuePlanSpec){.kind=kind, .size=size, .alignment=alignment});
}
static XrtValuePlan *reference(Fixture *f, XrtValueKind kind) {
    size_t offset = 0;
    return new_plan(f, (XrtValuePlanSpec){.kind=kind, .size=sizeof(void *), .alignment=alignof(void *),
        .owned_offsets=&offset, .owned_count=1});
}
static XrtManagedHeader *owned_string(Fixture *f, const char *bytes) {
    OK(xrt_string_backing_create(f->frame, 0, &f->types, bytes, strlen(bytes), 0));
    XrtManagedHeader *owned = NULL; OK(xrt_managed_slot_take(f->frame, 0, &owned)); return owned;
}
typedef struct Record { XrtManagedHeader *left, *right; int64_t number; } Record;
static XrtValuePlan *record_plan(Fixture *f) {
    XrtValuePlan *text = reference(f, XRT_VALUE_STRING), *integer = scalar(f, XRT_VALUE_I64, 8, 8);
    char names[][7] = {"left", "right", "number"};
    XrtValueSlotSpec fields[] = {{text,0,names[0],4,0},{text,8,names[1],5,0},{integer,16,names[2],6,0}};
    size_t offsets[] = {0,8};
    XrtValuePlan *plan = new_plan(f, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD, .size=sizeof(Record), .alignment=alignof(Record),
        .owned_offsets=offsets, .owned_count=2, .fields=fields, .field_count=3});
    memset(fields, 0xa5, sizeof(fields)); memset(names, 'x', sizeof(names)); offsets[0] = SIZE_MAX;
    xrt_value_plan_drop(text); xrt_value_plan_drop(integer);
    return plan;
}
static void inline_owners(void) {
    Fixture metadata, data; fixture_init(&metadata, SIZE_MAX, false); fixture_init(&data, SIZE_MAX, true);
    XrtValuePlan *plan = record_plan(&metadata);
    XrtValuePlanSpec view; OK(xrt_value_plan_view(plan, &view));
    CHECK(view.size == sizeof(Record) && view.owned_offsets[0] == 0 && view.owned_offsets[1] == 8);
    CHECK(!memcmp(view.fields[0].name, "left", 4) && !memcmp(view.fields[2].name, "number", 6));
    Record first = {owned_string(&data,"left"), owned_string(&data,"right"), 42}, second, moved;
    OK(xrt_value_zero(plan, &second)); OK(xrt_value_zero(plan, &moved));
    XrtBillingStats before = xrt_billing_owner_stats(metadata.billing);
    size_t calls = atomic_load(&data.audit.calls);
    OK(xrt_value_copy_empty(plan, &first, &second)); CHECK(second.number == 42 && second.left == first.left);
    CHECK(xr_signed_rc_read(&first.left->references) == 2 && xr_signed_rc_read(&first.right->references) == 2);
    STATUS(xrt_value_copy_empty(plan, &first, &second), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_copy_empty(plan, &first, &first), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_move_empty(plan, &first, &first), XRT_MANAGED_ARGUMENT);
    OK(xrt_value_move_empty(plan, &second, &moved)); CHECK(!second.left && !second.right && !second.number);
    CHECK(moved.left == first.left && moved.number == 42 && xr_signed_rc_read(&first.left->references) == 2);
    xrt_value_drop(plan, &first);
    CHECK(!first.left && !first.right && !first.number && xr_signed_rc_read(&moved.left->references) == 1);
    CHECK(atomic_load(&data.audit.calls) == calls); same_bill(&metadata, before);
    fixture_retire(&data); CHECK(!atomic_load(&data.audit.finalized));
    data.audit.observed = &moved.left; data.audit.watched[0] = moved.left; data.audit.watched[1] = moved.right;
    xrt_value_drop(plan, &moved);
    CHECK(data.audit.retired[0] && data.audit.retired[1] && atomic_load(&data.audit.finalized) == 1);
    CHECK(!moved.left && !moved.right && !moved.number);
    xrt_value_plan_drop(plan); fixture_done(&metadata);
    puts("inline record copy/move/drop, source retirement and visible sibling clearing passed");
}
static void retain_failure_and_alias(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, true);
    XrtValuePlan *plan = record_plan(&f);
    Record source = {owned_string(&f,"first"), owned_string(&f,"second"), 99}, empty;
    OK(xrt_value_zero(plan, &empty)); empty.number = 77;
    atomic_store(&source.left->references, -1);
    atomic_store(&source.right->references, INT32_MAX);
    XrtBillingStats before = xrt_billing_owner_stats(f.billing);
    size_t calls = atomic_load(&f.audit.calls);
    STATUS(xrt_value_copy_empty(plan, &source, &empty), XRT_MANAGED_REFCOUNT);
    CHECK(!empty.left && !empty.right && !empty.number);
    CHECK(xr_signed_rc_read(&source.left->references) == -1 && source.number == 99);
    atomic_store(&source.right->references, 1);
    xrt_managed_drop(source.right);
    source.right = source.left; CHECK(xrt_managed_retain(source.right));
    OK(xrt_value_copy_empty(plan, &source, &empty));
    CHECK(xr_signed_rc_read(&source.left->references) == -4);
    xrt_value_drop(plan, &source); CHECK(xr_signed_rc_read(&empty.left->references) == -2);
    xrt_value_drop(plan, &empty);
    CHECK(atomic_load(&f.audit.calls) == calls);
    CHECK(xrt_billing_owner_stats(f.billing).bytes < before.bytes);
    XrtValuePlan *octet = scalar(&f,XRT_VALUE_U8,1,1);
    XrtValuePlan *pod = new_plan(&f,(XrtValuePlanSpec){.kind=XRT_VALUE_FIXED_INT,.size=8,.alignment=1,
        .count=8,.element=octet});
    unsigned char overlapping[16]; memset(overlapping, 0x5a, sizeof(overlapping));
    STATUS(xrt_value_copy_empty(pod, overlapping, overlapping+1), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_move_empty(pod, overlapping+1, overlapping), XRT_MANAGED_ARGUMENT);
    for (size_t i = 0; i < sizeof(overlapping); ++i) CHECK(overlapping[i] == 0x5a);
    xrt_value_plan_drop(pod); xrt_value_plan_drop(octet);
    xrt_value_plan_drop(plan); fixture_done(&f);
    puts("inline partial retain rollback, duplicate real owners and overlap rejection passed");
}
static void nullable_values(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, true);
    XrtValuePlan *text = reference(&f, XRT_VALUE_STRING);
    size_t offset = 8;
    XrtValuePlanSpec spec = {.kind=XRT_VALUE_NULLABLE,.size=16,.alignment=8,.owned_offsets=&offset,.owned_count=1,
        .nullable={0,8,text}};
    XrtValuePlan *optional = new_plan(&f,spec);
    size_t outer_offset = 16;
    XrtValuePlan *outer = new_plan(&f,(XrtValuePlanSpec){.kind=XRT_VALUE_NULLABLE,.size=24,.alignment=8,
        .owned_offsets=&outer_offset,.owned_count=1,.nullable={0,8,optional}});
    xrt_value_plan_drop(text); xrt_value_plan_drop(optional);
    alignas(XrMaxAlignment) unsigned char none[24], some[24], copy[24];
    memset(none,0xa5,sizeof(none)); OK(xrt_value_zero(outer,none)); OK(xrt_value_zero(outer,some)); OK(xrt_value_zero(outer,copy));
    XrtManagedHeader *child = (XrtManagedHeader *)(uintptr_t)1;
    memcpy(&child,none+16,sizeof(child)); CHECK(!child && !none[0] && !none[8]);
    OK(xrt_value_copy_empty(outer,none,copy)); CHECK(!memcmp(none,copy,sizeof(none)));
    child = owned_string(&f,"some"); memcpy(some+16,&child,sizeof(child)); some[0] = some[8] = 1;
    OK(xrt_value_copy_empty(outer,some,copy)); CHECK(xr_signed_rc_read(&child->references)==2);
    xrt_value_drop(outer,some); CHECK(xr_signed_rc_read(&child->references)==1);
    CHECK(!memcmp(some,none,sizeof(none))); xrt_value_drop(outer,copy);
    CHECK(!memcmp(copy,none,sizeof(none)));
    XrtValuePlan *unit = scalar(&f,XRT_VALUE_UNIT,0,1);
    OK(xrt_value_zero(unit,NULL)); OK(xrt_value_copy_empty(unit,NULL,NULL)); OK(xrt_value_move_empty(unit,NULL,NULL)); xrt_value_drop(unit,NULL);
    XrtValuePlan *unit_optional = new_plan(&f,(XrtValuePlanSpec){.kind=XRT_VALUE_NULLABLE,.size=1,.alignment=1,.nullable={0,1,unit}});
    uint8_t byte = 0xa5; OK(xrt_value_zero(unit_optional,&byte)); CHECK(!byte);
    xrt_value_plan_drop(unit_optional); xrt_value_plan_drop(unit); xrt_value_plan_drop(outer); fixture_done(&f);
    puts("Nullable None true NULL inventory, nested Some owners and Unit payloads passed");
}

static void nullable_array_elements(void) {
    typedef struct OptionalString { uint8_t present; XrtManagedHeader *owner; } OptionalString;
    Fixture f; fixture_init(&f, SIZE_MAX, true);
    const size_t offset = offsetof(OptionalString, owner);
    XrtValuePlan *string = reference(&f, XRT_VALUE_STRING);
    XrtValuePlan *row = new_plan(&f, (XrtValuePlanSpec){.kind=XRT_VALUE_NULLABLE,
        .size=sizeof(OptionalString),.alignment=alignof(OptionalString),.owned_offsets=&offset,.owned_count=1,
        .nullable={0,offset,string}});
    const size_t array_owner = 0;
    XrtValuePlan *array = new_plan(&f, (XrtValuePlanSpec){.kind=XRT_VALUE_ARRAY_INLINE,
        .size=sizeof(void *),.alignment=alignof(void *),.owned_offsets=&array_owner,.owned_count=1,.element=row});
    XrtManagedOps *ops = NULL;
    OK(xrt_array_backing_inline_bind(f.billing, row, &ops));
    OK(xrt_string_backing_create(f.frame, 0, &f.types, "text", 4, 4));
    const int64_t integer = 3;
    OK(xrt_array_backing_i64_create(f.frame, 1, &f.types, &integer, 1, 1));
    XrtManagedHeader *text = NULL, *wrong = NULL, *current = NULL;
    OK(xrt_managed_slot_borrow(f.frame, 0, &text));
    OK(xrt_managed_slot_borrow(f.frame, 1, &wrong));
    const OptionalString invalid[] = {{0,text},{2,text},{1,NULL},{1,wrong}};
    const OptionalString valid[] = {{0,NULL},{1,text}};
    const XrtPlace place = {.frame=f.frame,.slot=2,.nulls=XRT_PLACE_NONNULL};
    XrtBillingStats baseline = xrt_billing_owner_stats(f.billing);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        STATUS(xrt_array_backing_inline_create(f.frame, 2, ops, &invalid[i], 1, 1), XRT_MANAGED_ARGUMENT);
    OK(xrt_managed_slot_borrow(f.frame, 2, &current));
    CHECK(!current && xr_signed_rc_read(&text->references) == 1 && xr_signed_rc_read(&wrong->references) == 1);
    same_bill(&f, baseline);
    OK(xrt_array_backing_inline_create(f.frame, 2, ops, valid, 2, 3));
    OK(xrt_managed_slot_borrow(f.frame, 2, &current));
    CHECK(xr_signed_rc_read(&text->references) == 2);
    baseline = xrt_billing_owner_stats(f.billing);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        STATUS(xrt_array_backing_inline_aggregate_append(place, f.frame, 3, ops, row, &invalid[i]), XRT_MANAGED_ARGUMENT);
    atomic_store(&text->references, INT32_MAX);
    STATUS(xrt_array_backing_inline_aggregate_append(place, f.frame, 3, ops, row, &valid[1]), XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&text->references) == INT32_MAX);
    atomic_store(&text->references, 2);
    XrtManagedHeader *after = NULL, *pending = NULL;
    OK(xrt_managed_slot_borrow(f.frame, 2, &after));
    OK(xrt_managed_slot_borrow(f.frame, 3, &pending));
    CHECK(current == after && !pending && ((const XrtArrayBacking *)current)->length == 2 &&
        xr_signed_rc_read(&wrong->references) == 1);
    same_bill(&f, baseline);
    OK(xrt_array_backing_inline_aggregate_append(place, f.frame, 3, ops, row, &valid[1]));
    CHECK(((const XrtArrayBacking *)current)->length == 3 && xr_signed_rc_read(&text->references) == 3);
    XrtManagedHeader *copied = NULL, *wrong_source = wrong;
    STATUS(xrt_value_copy_empty(array, &wrong, &copied), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_move_empty(array, &wrong_source, &copied), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_publish(array, &wrong, f.billing), XRT_MANAGED_ARGUMENT);
    CHECK(!copied && wrong_source == wrong && xr_signed_rc_read(&wrong->references) == 1);
    OK(xrt_value_copy_empty(array, &current, &copied));
    CHECK(copied == current);
    xrt_value_drop(array, &copied);

    XrtManagedOps *outer_ops = NULL;
    OK(xrt_array_backing_inline_bind(f.billing, array, &outer_ops));
    baseline = xrt_billing_owner_stats(f.billing);
    STATUS(xrt_array_backing_inline_create(f.frame, 3, outer_ops, &wrong, 1, 1), XRT_MANAGED_ARGUMENT);
    OK(xrt_managed_slot_borrow(f.frame, 3, &pending));
    CHECK(!pending && xr_signed_rc_read(&wrong->references) == 1);
    same_bill(&f, baseline);
    OK(xrt_array_backing_inline_create(f.frame, 3, outer_ops, &current, 1, 1));
    CHECK(xr_signed_rc_read(&current->references) == 2);

    xrt_managed_ops_drop(outer_ops);
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(array);
    xrt_value_plan_drop(row);
    xrt_value_plan_drop(string);
    fixture_done(&f);
}

typedef struct CodeAudit { _Atomic(size_t) retains, drops, finalized; bool reject; XrtBillingOwner *billing; size_t final_bytes; } CodeAudit;
typedef struct CodeOwner { _Atomic(size_t) references; CodeAudit *audit; char *constants; } CodeOwner;
static bool code_retain(void *context) {
    CodeOwner *code = context;
    if (code->audit->reject) return false;
    atomic_fetch_add(&code->references,1); atomic_fetch_add(&code->audit->retains,1); return true;
}
static void code_drop(void *context) {
    CodeOwner *code = context; CodeAudit *audit = code->audit;
    atomic_fetch_add(&audit->drops,1);
    if (atomic_fetch_sub(&code->references,1)==1) {
        CHECK(!memcmp(code->constants,"unbound bytes",13));
        if (audit->billing) CHECK(xrt_billing_owner_stats(audit->billing).bytes==audit->final_bytes);
        xr_free(code->constants); xr_free(code); atomic_fetch_add(&audit->finalized,1);
    }
}
static CodeOwner *code_new(CodeAudit *audit) {
    CodeOwner *owner = xr_malloc(sizeof(*owner)); CHECK(owner);
    owner->constants = xr_malloc(14); CHECK(owner->constants); memcpy(owner->constants,"unbound bytes",14);
    atomic_init(&owner->references,1); owner->audit = audit; return owner;
}
static void typed_metadata_and_code(void) {
    Fixture f; fixture_init(&f,SIZE_MAX,false);
    size_t owner_bytes=xrt_billing_owner_stats(f.billing).bytes;
    XrtValuePlan *integer = scalar(&f,XRT_VALUE_I64,8,8), *map = reference(&f,XRT_VALUE_MAP_STRING_I64);
    size_t pointer_offset = 0;
    XrtValuePlan *cell = new_plan(&f,(XrtValuePlanSpec){.kind=XRT_VALUE_CELL,.size=8,.alignment=8,
        .owned_offsets=&pointer_offset,.owned_count=1,.element=map});
    char argument[]="value", capture[]="cache";
    XrtValueParameterSpec parameter={integer,XR_PARAM_READ,false,argument,5};
    size_t function_owner=offsetof(XrtFunction,owner);
    XrtValuePlan *signature = new_plan(&f,(XrtValuePlanSpec){.kind=XRT_VALUE_FUNCTION,.size=sizeof(XrtFunction),.alignment=alignof(XrtFunction),
        .owned_offsets=&function_owner,.owned_count=1,.signature={&parameter,1,integer,XRT_VALUE_NO_SUSPEND,false}});
    CodeAudit audit={0}; CodeOwner *code=code_new(&audit);
    XrtValueSlotSpec captures[]={{.type = integer},{cell,8,capture,5,0},{.type = signature, .offset = 16}};
    size_t owned[]={8,32};
    XrtValuePlan *env = new_plan(&f,(XrtValuePlanSpec){.kind=XRT_VALUE_ENVIRONMENT,.size=40,.alignment=8,
        .owned_offsets=owned,.owned_count=2,.captures=captures,.capture_count=3,.entry={7,signature},
        .code={code,code_retain,code_drop}});
    memset(argument,'x',5); memset(capture,'x',5); memset(captures,0xa5,sizeof(captures));
    memset(&parameter,0xa5,sizeof(parameter)); owned[0]=SIZE_MAX;
    xrt_value_plan_drop(signature); xrt_value_plan_drop(cell); xrt_value_plan_drop(map); xrt_value_plan_drop(integer);
    code_drop(code); CHECK(!atomic_load(&audit.finalized));
    XrtValuePlanSpec view, fn, captured_cell;
    OK(xrt_value_plan_view(env,&view)); CHECK(view.entry.ordinal==7 && view.capture_count==3 && view.owned_offsets[1]==32);
    CHECK(!memcmp(view.captures[1].name,"cache",5));
    OK(xrt_value_plan_view(view.entry.signature,&fn));
    CHECK(fn.signature.flags==XRT_VALUE_NO_SUSPEND && fn.signature.parameter_count==1 && !memcmp(fn.signature.parameters[0].name,"value",5));
    CHECK(fn.signature.parameters[0].mode==XR_PARAM_READ && !fn.signature.parameters[0].escaping);
    OK(xrt_value_plan_view(view.captures[1].type,&captured_cell)); CHECK(captured_cell.kind==XRT_VALUE_CELL && captured_cell.element);
    audit.billing=f.billing; audit.final_bytes=xrt_billing_owner_stats(f.billing).bytes;
    XrtBillingStats held=xrt_billing_owner_stats(f.billing);
    CHECK(held.blocks==6); /* Billing plus five independently owned metadata blocks. */
    XrtManagedLease lease=xrt_value_plan_lease(env);
    XrtRuntimeTypePlan *physical=NULL;
    XrtRuntimeTypeSpec physical_spec={.fixed_size=16,.alignment=8,.capacity_offset=SIZE_MAX,.code=lease};
    OK(xrt_runtime_type_plan_new(f.billing,&physical_spec,&physical));
    CHECK(atomic_load(&audit.retains)==1);
    xrt_value_plan_drop(env); CHECK(!atomic_load(&audit.finalized));
    audit.final_bytes=owner_bytes;
    xrt_billing_owner_close(f.billing);
    fixture_retire(&f); CHECK(!atomic_load(&f.audit.finalized));
    xrt_runtime_type_plan_drop(physical);
    CHECK(atomic_load(&audit.finalized)==1 && atomic_load(&audit.drops)==2 && atomic_load(&f.audit.finalized)==1);
    puts("typed captures, signature copies and independent CodeOwner/provider retirement passed");
}
static void function_shape_admission(void) {
    Fixture f; fixture_init(&f,SIZE_MAX,false);
    size_t owner_bytes=xrt_billing_owner_stats(f.billing).bytes;
    XrtValuePlan *integer=scalar(&f,XRT_VALUE_I64,8,8), *empty=NULL;
    size_t offset=offsetof(XrtFunction,owner);
    CodeAudit audit={0}; CodeOwner *code=code_new(&audit);
    XrtValuePlanSpec function={.kind=XRT_VALUE_FUNCTION,.size=sizeof(XrtFunction),.alignment=alignof(XrtFunction),
        .owned_offsets=&offset,.owned_count=1,.signature={.result=integer},.code={code,code_retain,code_drop}};
    XrtBillingStats baseline=xrt_billing_owner_stats(f.billing);
    size_t calls=atomic_load(&f.audit.calls);
    for (unsigned fault=0;fault<6;++fault) {
        XrtValuePlanSpec rejected=function; size_t wrong=0;
        switch (fault) {
        case 0: rejected.size-=alignof(XrtFunction); break;
        case 1: rejected.size+=alignof(XrtFunction); break;
        case 2: rejected.alignment=alignof(XrtFunction)/2; break;
        case 3: wrong=offsetof(XrtFunction,entry); rejected.owned_offsets=&wrong; break;
        case 4: wrong=offsetof(XrtFunction,environment); rejected.owned_offsets=&wrong; break;
        default: rejected.owned_count=0; rejected.owned_offsets=NULL; break;
        }
        STATUS(xrt_value_plan_new(f.billing,&rejected,&empty),XRT_MANAGED_ARGUMENT);
        CHECK(!empty && atomic_load(&code->references)==1); same_bill(&f,baseline);
    }
    CHECK(atomic_load(&f.audit.calls)==calls && !atomic_load(&audit.retains));
    atomic_store(&f.audit.remaining,0);
    STATUS(xrt_value_plan_new(f.billing,&function,&empty),XRT_MANAGED_OOM);
    CHECK(!empty && atomic_load(&code->references)==1); same_bill(&f,baseline);
    atomic_store(&f.audit.remaining,SIZE_MAX);
    audit.reject=true;
    STATUS(xrt_value_plan_new(f.billing,&function,&empty),XRT_MANAGED_REFCOUNT);
    CHECK(!empty); same_bill(&f,baseline); audit.reject=false;
    xrt_billing_owner_fail_after(f.billing,0);
    STATUS(xrt_value_plan_new(f.billing,&function,&empty),XRT_MANAGED_OOM);
    CHECK(!empty && atomic_load(&code->references)==1); same_bill(&f,baseline);
    xrt_billing_owner_fail_after(f.billing,SIZE_MAX);
    OK(xrt_value_plan_new(f.billing,&function,&empty));
    XrtValuePlanSpec received; OK(xrt_value_plan_view(empty,&received));
    CHECK(received.size==sizeof(XrtFunction) && received.alignment==alignof(XrtFunction) &&
        received.owned_offsets[0]==offsetof(XrtFunction,owner));
    code_drop(code); xrt_value_plan_drop(integer);
    audit.billing=f.billing; audit.final_bytes=owner_bytes;
    fixture_retire(&f); CHECK(!atomic_load(&audit.finalized) && !atomic_load(&f.audit.finalized));
    /* The plan's physical refund precedes the code callback and billing drop. */
    xrt_value_plan_drop(empty);
    CHECK(atomic_load(&audit.finalized)==1 && atomic_load(&f.audit.finalized)==1);
    puts("canonical callable shape: malformed storage rejection, OOM/lease rollback and independent code lifetime passed");
}
static void failures_and_admission(void) {
    Fixture f; fixture_init(&f,8192,false);
    XrtValuePlan *integer=scalar(&f,XRT_VALUE_I64,8,8), *text=reference(&f,XRT_VALUE_STRING);
    XrtValuePlan *octet=scalar(&f,XRT_VALUE_U8,1,1);
    XrtValuePlan *array=reference(&f,XRT_VALUE_ARRAY_I64);
    XrtBillingStats before=xrt_billing_owner_stats(f.billing);
    CodeAudit audit={0}; CodeOwner *code=code_new(&audit);
    XrtValuePlanSpec plain={.kind=XRT_VALUE_I64,.size=8,.alignment=8,.code={code,code_retain,code_drop}};
    XrtValuePlan *empty=NULL;
    atomic_store(&f.audit.remaining,0);
    STATUS(xrt_value_plan_new(f.billing,&plain,&empty),XRT_MANAGED_OOM); CHECK(!empty); same_bill(&f,before);
    atomic_store(&f.audit.remaining,SIZE_MAX);
    xrt_billing_owner_fail_after(f.billing,0);
    STATUS(xrt_value_plan_new(f.billing,&plain,&empty),XRT_MANAGED_OOM); CHECK(!empty); same_bill(&f,before);
    xrt_billing_owner_fail_after(f.billing,SIZE_MAX);
    audit.reject=true;
    STATUS(xrt_value_plan_new(f.billing,&plain,&empty),XRT_MANAGED_REFCOUNT); CHECK(!empty); same_bill(&f,before);
    audit.reject=false;
    XrtValueSlotSpec fields[]={{array,0,"array",5,0}}; size_t zero=0;
    XrtValuePlanSpec record={.kind=XRT_VALUE_RECORD,.size=8,.alignment=8,.fields=fields,.field_count=1,.owned_offsets=&zero,.owned_count=1};
    OK(xrt_value_plan_new(f.billing,&record,&empty));
    XrtValuePlanSpec received;
    OK(xrt_value_plan_view(empty,&received));
    CHECK(received.fields[0].type==array && received.owned_count==1 && received.owned_offsets[0]==0);
    xrt_value_plan_drop(empty); empty=NULL;
    XrtValuePlan *unadmitted=reference(&f,XRT_VALUE_ARRAY_U64);
    fields[0].type=unadmitted;
    STATUS(xrt_value_plan_new(f.billing,&record,&empty),XRT_MANAGED_ARGUMENT); CHECK(!empty);
    XrtValuePlanSpec tuple=record; tuple.kind=XRT_VALUE_TUPLE;
    XrtValueSlotSpec positional={.type = unadmitted}; tuple.fields=&positional;
    STATUS(xrt_value_plan_new(f.billing,&tuple,&empty),XRT_MANAGED_ARGUMENT); CHECK(!empty);
    xrt_value_plan_drop(unadmitted); fields[0].type=array; positional.type=array;
    OK(xrt_value_plan_new(f.billing,&tuple,&empty));
    OK(xrt_value_plan_view(empty,&received));
    CHECK(received.fields[0].type==array && received.owned_count==1 && received.owned_offsets[0]==0);
    xrt_value_plan_drop(empty); empty=NULL;
    same_bill(&f,before);
    XrtValuePlanSpec nullable={.kind=XRT_VALUE_NULLABLE,.size=16,.alignment=8,.owned_offsets=&zero,.owned_count=1,
        .nullable={0,8,array}};
    STATUS(xrt_value_plan_new(f.billing,&nullable,&empty),XRT_MANAGED_ARGUMENT);
    XrtValuePlanSpec cell={.kind=XRT_VALUE_CELL,.size=8,.alignment=8,.owned_offsets=&zero,.owned_count=1,.element=text};
    STATUS(xrt_value_plan_new(f.billing,&cell,&empty),XRT_MANAGED_ARGUMENT);
    fields[0].type=text; size_t wrong=8; record.owned_offsets=&wrong;
    STATUS(xrt_value_plan_new(f.billing,&record,&empty),XRT_MANAGED_ARGUMENT); record.owned_offsets=&zero;
    fields[0].offset=1; STATUS(xrt_value_plan_new(f.billing,&record,&empty),XRT_MANAGED_ARGUMENT); fields[0].offset=0;
    XrtValueParameterSpec invalid={integer,XR_PARAM_READ,true,NULL,0}; size_t owner=16;
    XrtValuePlanSpec function={.kind=XRT_VALUE_FUNCTION,.size=24,.alignment=8,.owned_offsets=&owner,.owned_count=1,
        .signature={&invalid,1,integer,0,false}};
    STATUS(xrt_value_plan_new(f.billing,&function,&empty),XRT_MANAGED_ARGUMENT);
    invalid.escaping=false; function.signature.throws=true;
    STATUS(xrt_value_plan_new(f.billing,&function,&empty),XRT_MANAGED_ARGUMENT);
    XrtValuePlanSpec overflow=record; overflow.field_count=SIZE_MAX;
    STATUS(xrt_value_plan_new(f.billing,&overflow,&empty),XRT_MANAGED_OVERFLOW);
    overflow=record; fields[0].name_length=SIZE_MAX;
    STATUS(xrt_value_plan_new(f.billing,&overflow,&empty),XRT_MANAGED_OVERFLOW); fields[0].name_length=5;
    same_bill(&f,before);
    plain=(XrtValuePlanSpec){.kind=XRT_VALUE_FIXED_INT,.size=16000,.alignment=1,.count=16000,
        .element=octet,.code={code,code_retain,code_drop}};
    /* Names consume actual metadata bytes; the inline payload itself is not allocated. */
    char *large_name=xr_malloc(16000); CHECK(large_name); memset(large_name,'a',16000);
    fields[0]=(XrtValueSlotSpec){text,0,large_name,16000,0}; record.code=(XrtManagedLease){code,code_retain,code_drop};
    STATUS(xrt_value_plan_new(f.billing,&record,&empty),XRT_MANAGED_LIMIT); CHECK(!empty); xr_free(large_name); same_bill(&f,before);
    void *memory=NULL; STATUS(xrt_managed_metadata_allocate(f.billing,0,&memory),XRT_MANAGED_ARGUMENT);
    STATUS(xrt_managed_metadata_allocate_aligned(f.billing,31,0,&memory),XRT_MANAGED_ARGUMENT);
    STATUS(xrt_managed_metadata_allocate_aligned(f.billing,31,3,&memory),XRT_MANAGED_ARGUMENT);
    CHECK(!memory); same_bill(&f,before);
    OK(xrt_managed_metadata_allocate(f.billing,31,&memory)); CHECK(memory);
    void *occupied=memory; STATUS(xrt_managed_metadata_allocate(f.billing,1,&occupied),XRT_MANAGED_ARGUMENT); CHECK(occupied==memory);
    xrt_managed_metadata_free(f.billing,memory,31); same_bill(&f,before);
    xrt_billing_owner_close(f.billing);
    STATUS(xrt_value_plan_new(f.billing,&plain,&empty),XRT_MANAGED_CLOSED); CHECK(!empty); same_bill(&f,before);
    code_drop(code); CHECK(atomic_load(&audit.finalized)==1);
    xrt_value_plan_drop(array); xrt_value_plan_drop(text); xrt_value_plan_drop(integer);
    xrt_value_plan_drop(octet); fixture_done(&f);
    puts("metadata admission, allocation/quota/lease failures and exact cold refunds passed");
}
static void deep_metadata(void) {
    Fixture f; fixture_init(&f,SIZE_MAX,false);
    XrtBillingStats baseline=xrt_billing_owner_stats(f.billing);
    XrtValuePlan *current=scalar(&f,XRT_VALUE_I64,8,8);
    for (size_t i=0;i<100000;++i) {
        XrtValuePlan *next=new_plan(&f,(XrtValuePlanSpec){.kind=XRT_VALUE_NULLABLE,.size=(i+2)*8,.alignment=8,
            .nullable={0,8,current}});
        xrt_value_plan_drop(current); current=next;
    }
    size_t calls=atomic_load(&f.audit.calls);
    atomic_store(&f.audit.remaining,0); xrt_billing_owner_fail_after(f.billing,0);
    xrt_value_plan_drop(current); CHECK(atomic_load(&f.audit.calls)==calls);
    same_bill(&f,baseline); fixture_done(&f);
    puts("100000 immutable metadata dependencies retired iteratively on the default stack");
}
typedef struct RawImageFixture {
    XrtValueImageType types[7];
    XrtValueImageSlot slots[4];
    XrtValueImageParameter parameter;
    size_t owned[5];
    char names[20];
    XrtValueImage image;
} RawImageFixture;
static void raw_image_fixture(RawImageFixture *raw) {
    *raw=(RawImageFixture){0};
    memcpy(raw->names,"leftrightnumbervalue",20);
    raw->owned[0]=0; raw->owned[1]=8; raw->owned[2]=8; raw->owned[3]=16; raw->owned[4]=offsetof(XrtFunction,owner);
    raw->slots[0]=(XrtValueImageSlot){2,0,0,0,4};
    raw->slots[1]=(XrtValueImageSlot){2,0,8,4,5};
    raw->slots[2]=(XrtValueImageSlot){1,0,16,9,6};
    raw->slots[3]=(XrtValueImageSlot){1,0,0,0,0};
    raw->parameter=(XrtValueImageParameter){1,XR_PARAM_READ,0,15,5};
    raw->types[0]=(XrtValueImageType){.kind=XRT_VALUE_I64,.size=8,.alignment=8};
    raw->types[1]=(XrtValueImageType){.kind=XRT_VALUE_STRING,.size=8,.alignment=8,.owned_count=1};
    raw->types[2]=(XrtValueImageType){.kind=XRT_VALUE_RECORD,.size=24,.alignment=8,.owned_count=2,.field_count=3};
    raw->types[3]=(XrtValueImageType){.kind=XRT_VALUE_NULLABLE,.size=32,.alignment=8,
        .first_owned=2,.owned_count=2,.nullable_element=3,.nullable_payload=8};
    raw->types[4]=(XrtValueImageType){.kind=XRT_VALUE_RECORD,.size=1,.alignment=1};
    raw->types[5]=(XrtValueImageType){.kind=XRT_VALUE_FUNCTION,.size=sizeof(XrtFunction),.alignment=alignof(XrtFunction),
        .first_owned=4,.owned_count=1,.parameter_count=1,.result=1,.flags=XRT_VALUE_NO_SUSPEND};
    raw->types[6]=(XrtValueImageType){.kind=XRT_VALUE_ENVIRONMENT,.size=8,.alignment=8,
        .first_capture=3,.capture_count=1,.entry_ordinal=42,.entry_signature=6};
    raw->image=(XrtValueImage){raw->types,7,raw->slots,4,&raw->parameter,1,raw->owned,5,raw->names,20,NULL,0};
}
static void raw_image_retirement(void) {
    Fixture metadata,data; fixture_init(&metadata,SIZE_MAX,false); fixture_init(&data,SIZE_MAX,true);
    RawImageFixture raw; raw_image_fixture(&raw);
    CodeAudit audit={0}; CodeOwner *code=code_new(&audit);
    /* The provider retires the creator during the first receiving allocation. */
    metadata.audit.deferred_drop=code_drop; metadata.audit.deferred_context=code;
    XrtValueImagePlans *set=NULL;
    OK(xrt_value_image_bind(metadata.billing,&raw.image,(XrtManagedLease){code,code_retain,code_drop},&set));
    CHECK(xrt_value_image_count(set)==7 && !metadata.audit.deferred_drop && !atomic_load(&audit.finalized));
    const XrtValuePlan *record=NULL,*nullable=NULL,*environment=NULL;
    OK(xrt_value_image_get(set,3,&record)); OK(xrt_value_image_get(set,4,&nullable));
    OK(xrt_value_image_get(set,7,&environment));
    CHECK(xrt_value_plan_retain((XrtValuePlan *)record) && xrt_value_plan_retain((XrtValuePlan *)nullable) &&
        xrt_value_plan_retain((XrtValuePlan *)environment));
    memset(&raw,0xa5,sizeof(raw));
    xrt_value_image_drop(&set); CHECK(!set);
    fixture_retire(&metadata); CHECK(!atomic_load(&metadata.audit.finalized));
    XrtValuePlanSpec view={0}; OK(xrt_value_plan_view(environment,&view));
    CHECK(view.entry.ordinal==42 && !memcmp(((CodeOwner *)view.code.context)->constants,"unbound bytes",13));
    OK(xrt_value_plan_view(record,&view));
    CHECK(view.field_count==3 && view.owned_count==2 && !memcmp(view.fields[0].name,"left",4));
    Record source={owned_string(&data,"left"),owned_string(&data,"right"),91};
    fixture_retire(&data); CHECK(!atomic_load(&data.audit.finalized));
    Record copied={0}; OK(xrt_value_copy_empty(record,&source,&copied));
    CHECK(copied.number==91 && ((XrtStringBacking *)copied.left)->length==4);
    xrt_value_drop(record,&source);
    typedef struct OptionalRecord { uint8_t present; Record payload; } OptionalRecord;
    _Static_assert(sizeof(OptionalRecord)==32 && offsetof(OptionalRecord,payload)==8,
        "optional records have an inline tag and naturally aligned payload");
    OptionalRecord some={.present=1}, received={0};
    OK(xrt_value_move_empty(record,&copied,&some.payload));
    OK(xrt_value_copy_empty(nullable,&some,&received));
    CHECK(received.present==1 && received.payload.number==91);
    xrt_value_drop(nullable,&some); xrt_value_drop(nullable,&received);
    CHECK(atomic_load(&data.audit.finalized)==1);
    xrt_value_plan_drop((XrtValuePlan *)environment); CHECK(atomic_load(&audit.finalized)==1);
    CHECK(!atomic_load(&metadata.audit.finalized));
    xrt_value_plan_drop((XrtValuePlan *)nullable); xrt_value_plan_drop((XrtValuePlan *)record);
    CHECK(atomic_load(&metadata.audit.finalized)==1);
    puts("raw value image: creator retirement, independent names/code and real inline owner copies passed");
}
static void raw_image_failures(void) {
    Fixture f; fixture_init(&f,8192,false);
    XrtBillingStats baseline=xrt_billing_owner_stats(f.billing);
    RawImageFixture raw; raw_image_fixture(&raw);
    CodeAudit audit={0}; CodeOwner *code=code_new(&audit);
    XrtManagedLease lease={code,code_retain,code_drop};
    XrtValueImagePlans *set=NULL;
    for (unsigned fault=0;fault<10;++fault) {
        raw_image_fixture(&raw);
        switch (fault) {
        case 0: raw.types[2].first_field=UINT32_MAX; break;
        case 1: raw.slots[0].type=3; break;
        case 2: raw.types[5].result=7; break;
        case 3: raw.parameter.mode=UINT32_MAX; break;
        case 4: raw.image.name_bytes=1; break;
        case 5: raw.owned[0]=SIZE_MAX; break;
        case 6: raw.types[6].alignment=3; break;
        case 7: raw.image.types=NULL; break;
        case 8: raw.types[5].size+=alignof(XrtFunction); break;
        default: raw.owned[4]=offsetof(XrtFunction,environment); break;
        }
        STATUS(xrt_value_image_bind(f.billing,&raw.image,lease,&set),XRT_MANAGED_ARGUMENT);
        CHECK(!set && atomic_load(&code->references)==1); same_bill(&f,baseline);
    }
    raw_image_fixture(&raw); audit.reject=true;
    STATUS(xrt_value_image_bind(f.billing,&raw.image,lease,&set),XRT_MANAGED_REFCOUNT);
    audit.reject=false;
    atomic_store(&f.audit.remaining,0);
    STATUS(xrt_value_image_bind(f.billing,&raw.image,lease,&set),XRT_MANAGED_OOM);
    atomic_store(&f.audit.remaining,SIZE_MAX);
    size_t sites=0;
    for (size_t i=0;i<32;++i) {
        xrt_billing_owner_fail_after(f.billing,i);
        XrtManagedStatus status=xrt_value_image_bind(f.billing,&raw.image,lease,&set);
        xrt_billing_owner_fail_after(f.billing,SIZE_MAX);
        if (status==XRT_MANAGED_OK) { xrt_value_image_drop(&set); break; }
        CHECK(status==XRT_MANAGED_OOM && !set); ++sites;
        CHECK(atomic_load(&code->references)==1); same_bill(&f,baseline);
    }
    CHECK(sites>=9 && !set && atomic_load(&code->references)==1); same_bill(&f,baseline);
    char *large=xr_malloc(16000); CHECK(large); memset(large,'x',16000);
    raw.slots[0].name_length=16000; raw.image.names=large; raw.image.name_bytes=16000;
    STATUS(xrt_value_image_bind(f.billing,&raw.image,lease,&set),XRT_MANAGED_LIMIT);
    xr_free(large); CHECK(!set && atomic_load(&code->references)==1); same_bill(&f,baseline);
    XrtValueImage empty={0};
    size_t calls=atomic_load(&f.audit.calls);
    xrt_billing_owner_fail_after(f.billing,0);
    OK(xrt_value_image_bind(f.billing,&empty,(XrtManagedLease){0},&set));
    CHECK(!set && !xrt_value_image_count(set) && atomic_load(&f.audit.calls)==calls);
    xrt_billing_owner_fail_after(f.billing,SIZE_MAX);
    code_drop(code); CHECK(atomic_load(&audit.finalized)==1); fixture_done(&f);
    printf("raw value image: malformed spans/forward references, %zu OOM sites and quota refunds passed\n",sites);
}
static void empty_record_storage(void) {
    Fixture f; fixture_init(&f,SIZE_MAX,false);
    XrtBillingStats baseline=xrt_billing_owner_stats(f.billing);
    XrtValuePlan *record=NULL;
    XrtValuePlanSpec spec={.kind=XRT_VALUE_RECORD,.size=1,.alignment=1};
    OK(xrt_value_plan_new(f.billing,&spec,&record));
    XrtValuePlanSpec view={0}; OK(xrt_value_plan_view(record,&view));
    CHECK(view.size==1 && view.alignment==1 && !view.field_count && !view.owned_count);
    unsigned char source=37,copy=91;
    OK(xrt_value_copy_empty(record,&source,&copy)); CHECK(copy==37 && source==37);
    OK(xrt_value_move_empty(record,&source,&copy)); CHECK(copy==37 && !source);
    xrt_value_drop(record,&copy); CHECK(!copy);
    XrtValuePlan *nullable=new_plan(&f,(XrtValuePlanSpec){.kind=XRT_VALUE_NULLABLE,
        .size=2,.alignment=1,.nullable={0,1,record}});
    unsigned char present[2]={1,0},received[2]={0};
    OK(xrt_value_copy_empty(nullable,present,received)); CHECK(received[0]==1 && !received[1]);
    xrt_value_drop(nullable,received); CHECK(!received[0] && !received[1]);
    XrtValuePlan *invalid=NULL;
    spec.size=0; STATUS(xrt_value_plan_new(f.billing,&spec,&invalid),XRT_MANAGED_ARGUMENT);
    CHECK(!invalid);
    xrt_value_plan_drop(record); xrt_value_plan_drop(nullable);
    same_bill(&f,baseline); fixture_done(&f);
    puts("empty records keep a shared one-byte C11 home without logical fields or owners");
}
typedef struct InlineWatch {
    XrtInlineValueHome home;
    XrtInlineValueSpec spec;
    Record expected;
    XrtManagedHeader *old[2];
    size_t retired;
} InlineWatch;
static void inline_observe(void *context, void *memory) {
    InlineWatch *watch = context;
    if (memory != watch->old[0] && memory != watch->old[1]) return;
    const Record *value = watch->home.value, *temporary = watch->home.temporary;
    CHECK(value->left == watch->expected.left && value->right == watch->expected.right && value->number == watch->expected.number);
    CHECK(!temporary->number);
    STATUS(xrt_inline_value_replace(&watch->home, &watch->spec, NULL), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_managed_slot_drop(watch->home.frame, watch->home.first_owner), XRT_MANAGED_ARGUMENT);
    ++watch->retired;
}
static void inline_frame_replacement(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, true);
    size_t leaves[] = {offsetof(Record, left), offsetof(Record, right)};
    size_t frame_leaves[] = {offsetof(Record, left), offsetof(Record, right),
        sizeof(Record) + offsetof(Record, left), sizeof(Record) + offsetof(Record, right)};
    XrtManagedFrameSpec frame_spec = {.slot_count=4, .payload_size=sizeof(Record) * 2,
        .payload_alignment=alignof(Record), .owned_offsets=frame_leaves};
    XrtManagedFrame *frame = NULL; OK(xrt_managed_frame_enter_layout(f.root, &frame_spec, &frame));
    void *bytes = NULL; size_t extent = 0; OK(xrt_managed_frame_payload(frame, &bytes, &extent));
    CHECK(extent == sizeof(Record) * 2);
    XrtInlineValueHome home = {frame, bytes, (unsigned char *)bytes + sizeof(Record), 0, 2};
    XrtInlineValueSpec spec = {sizeof(Record), alignof(Record), leaves, 2};
    Record initial = {owned_string(&f, "old-left"), owned_string(&f, "old-right"), 7};
    OK(xrt_inline_value_replace(&home, &spec, &initial));
    xrt_managed_drop(initial.left); xrt_managed_drop(initial.right);
    initial = *(Record *)home.value;
    Record next = {owned_string(&f, "next-left"), owned_string(&f, "next-right"), 42};
    XrtBillingStats baseline = xrt_billing_owner_stats(f.billing);
    int32_t references = xr_signed_rc_read(&next.right->references);
    atomic_store(&next.right->references, INT32_MAX);
    STATUS(xrt_inline_value_replace(&home, &spec, &next), XRT_MANAGED_REFCOUNT);
    atomic_store(&next.right->references, references);
    CHECK(!memcmp(home.value, &initial, sizeof(initial)) && !((Record *)home.temporary)->left &&
        !((Record *)home.temporary)->right && !((Record *)home.temporary)->number);
    CHECK(xr_signed_rc_read(&next.left->references) == 1); same_bill(&f, baseline);
    InlineWatch watch = {home, spec, next, {initial.left, initial.right}, 0};
    f.audit.observe = inline_observe; f.audit.observer = &watch;
    atomic_store(&f.audit.remaining, 0);
    size_t allocations = atomic_load(&f.audit.calls);
    OK(xrt_inline_value_replace(&home, &spec, &next));
    f.audit.observe = NULL;
    CHECK(watch.retired == 2 && atomic_load(&f.audit.calls) == allocations);
    xrt_managed_drop(next.left); xrt_managed_drop(next.right);
    next = *(Record *)home.value;
    OK(xrt_inline_value_replace(&home, &spec, home.value));
    CHECK(!memcmp(home.value, &next, sizeof(next)) && xr_signed_rc_read(&next.left->references) == 1 &&
        xr_signed_rc_read(&next.right->references) == 1);
    XrtInlineValueHome invalid = home; invalid.temporary = home.value;
    STATUS(xrt_inline_value_replace(&invalid, &spec, &next), XRT_MANAGED_ARGUMENT);
    invalid = home; ++invalid.temporary_first_owner;
    STATUS(xrt_inline_value_replace(&invalid, &spec, &next), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_inline_value_replace(&home, &spec, home.temporary), XRT_MANAGED_ARGUMENT);
    atomic_store(&f.audit.remaining, SIZE_MAX);
    XrtManagedHeader *pending = NULL;
    OK(xrt_managed_slot_prepare(frame, 2, f.types.string, sizeof(XrtStringBacking) + 2, &pending));
    XrtManagedSlotLocation location; OK(xrt_managed_slot_location(frame, 2, &location));
    STATUS(xrt_inline_value_replace(&home, &spec, &next), XRT_MANAGED_ARGUMENT);
    CHECK(location.pending->value == pending && !memcmp(home.value, &next, sizeof(next)));
    OK(xrt_managed_slot_abort(frame, 2));
    watch = (InlineWatch){home, spec, {0}, {next.left, next.right}, 0};
    f.audit.observe = inline_observe; f.audit.observer = &watch;
    OK(xrt_inline_value_replace(&home, &spec, NULL));
    f.audit.observe = NULL; CHECK(watch.retired == 2);
    CHECK(!((Record *)home.value)->left && !((Record *)home.value)->right && !((Record *)home.value)->number);
    int64_t pod[2] = {7, 42};
    XrtInlineValueHome pod_home = {.value=pod};
    XrtInlineValueSpec pod_spec = {sizeof(pod), alignof(int64_t), NULL, 0};
    OK(xrt_inline_value_replace(&pod_home, &pod_spec, pod)); CHECK(pod[0] == 7 && pod[1] == 42);
    OK(xrt_inline_value_replace(&pod_home, &pod_spec, NULL)); CHECK(!pod[0] && !pod[1]);
    OK(xrt_managed_frame_leave(f.root, frame)); fixture_done(&f);
    puts("inline Frame replacement publishes all leaves and bytes before guarded retirement");
}
static void explicit_record_alignment(void) {
    /* A declaration may raise its record above what its fields need. Field
     * offsets stay natural and only the total extent is padded to the promise. */
    Fixture f; fixture_init(&f, SIZE_MAX, false);
    XrtValuePlan *flag = scalar(&f, XRT_VALUE_BOOL, 1, 1);
    char name[] = "on";
    XrtValueSlotSpec raised[] = {{flag, 0, name, 2, 0}};
    XrtValuePlan *aligned = new_plan(&f, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD, .size=8, .alignment=8,
        .fields=raised, .field_count=1});
    XrtValuePlanSpec view = {0}; OK(xrt_value_plan_view(aligned, &view));
    CHECK(view.size == 8 && view.alignment == 8 && view.fields[0].offset == 0);
    unsigned char bytes[8] = {1}, copy[8] = {0};
    OK(xrt_value_copy_empty(aligned, bytes, copy)); CHECK(copy[0] == 1);
    xrt_value_drop(aligned, copy);
    /* The same fields without the padded extent cannot carry that promise. */
    XrtValueSlotSpec tight[] = {{flag, 0, name, 2, 0}};
    XrtValuePlanSpec unpadded = {.kind=XRT_VALUE_RECORD, .size=1, .alignment=8,
        .fields=tight, .field_count=1};
    XrtValuePlan *rejected = NULL;
    STATUS(xrt_value_plan_new(f.billing, &unpadded, &rejected), XRT_MANAGED_ARGUMENT);
    CHECK(!rejected);
    /* A Tuple is positional physical layout, never a declaration promise. */
    XrtValueSlotSpec tuple_fields[] = {{flag, 0, NULL, 0, 0}};
    XrtValuePlanSpec tuple = {.kind=XRT_VALUE_TUPLE, .size=8, .alignment=8,
        .fields=tuple_fields, .field_count=1};
    XrtValuePlan *tuple_raised = NULL;
    STATUS(xrt_value_plan_new(f.billing, &tuple, &tuple_raised), XRT_MANAGED_ARGUMENT);
    CHECK(!tuple_raised);
    /* The natural record stays exactly as it was. */
    XrtValueSlotSpec plain_fields[] = {{flag, 0, name, 2, 0}};
    XrtValuePlan *plain = new_plan(&f, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD, .size=1, .alignment=1,
        .fields=plain_fields, .field_count=1});
    XrtValuePlanSpec plain_view = {0}; OK(xrt_value_plan_view(plain, &plain_view));
    CHECK(plain_view.size == 1 && plain_view.alignment == 1);
    /* An empty record's one private home is padded to its own alignment. */
    XrtValuePlan *empty = new_plan(&f, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD, .size=8, .alignment=8});
    XrtValuePlanSpec empty_view = {0}; OK(xrt_value_plan_view(empty, &empty_view));
    CHECK(empty_view.size == 8 && empty_view.alignment == 8);
    XrtValuePlanSpec bad_empty = {.kind=XRT_VALUE_RECORD, .size=1, .alignment=8};
    XrtValuePlan *bad_empty_plan = NULL;
    STATUS(xrt_value_plan_new(f.billing, &bad_empty, &bad_empty_plan), XRT_MANAGED_ARGUMENT);
    CHECK(!bad_empty_plan);
    xrt_value_plan_drop(empty);
    xrt_value_plan_drop(plain);
    xrt_value_plan_drop(aligned);
    xrt_value_plan_drop(flag);
    fixture_done(&f);
    puts("a declared record alignment raises the plan and pads its extent");
}
/* A sum whose fields own anything finds its owners through its tag. These
 * plans are built directly; value layouts do not produce them yet. */
static XrtValuePlan *sum_plan(Fixture *f, size_t tag, size_t payload, size_t size, const XrtValueSlotSpec *fields,
    size_t field_count, const XrtValueSumVariantSpec *variants, size_t variant_count, bool dynamic) {
    XrtValuePlanSpec spec = {.kind=XRT_VALUE_SUM, .size=size, .alignment=8, .fields=fields, .field_count=field_count,
        .dynamic_owners=dynamic, .sum={0, tag, payload, variants, variant_count}};
    XrtValuePlan *plan = NULL;
    return xrt_value_plan_new(f->billing, &spec, &plan) == XRT_MANAGED_OK ? plan : NULL;
}
typedef struct OwnerAudit { size_t count, stop_after; XrtManagedHeader *seen[4]; } OwnerAudit;
static bool audit_owner(void *context, XrtManagedHeader **owner) {
    OwnerAudit *audit = context;
    XrtManagedHeader *seen = NULL; memcpy(&seen, owner, sizeof(seen));
    CHECK(seen);
    if (audit->count < 4) audit->seen[audit->count] = seen;
    return ++audit->count != audit->stop_after;
}
static size_t owners_seen(const XrtValuePlan *plan, void *payload, XrtManagedStatus expected) {
    OwnerAudit audit = {0};
    STATUS(xrt_value_owners_visit(plan, payload, audit_owner, &audit), expected);
    return audit.count;
}
static void put_owner(unsigned char *payload, size_t offset, XrtManagedHeader *owner) {
    memcpy(payload + offset, &owner, sizeof(owner));
}
static XrtManagedHeader *get_owner(const unsigned char *payload, size_t offset) {
    XrtManagedHeader *owner = NULL; memcpy(&owner, payload + offset, sizeof(owner)); return owner;
}
static bool all_zero(const unsigned char *bytes, size_t size) {
    for (size_t i = 0; i < size; ++i) if (bytes[i]) return false;
    return true;
}
/* Choice = A(String) | B(i64) | C: one tag byte, one overlapping payload at 8. */
static XrtValuePlan *choice_plan(Fixture *f, XrtValuePlan *text, XrtValuePlan *number, bool dynamic) {
    XrtValueSlotSpec fields[] = {{text,8,NULL,0,0},{number,8,NULL,0,0}};
    XrtValueSumVariantSpec variants[] = {{0,1},{1,1},{2,0}};
    return sum_plan(f, 1, 8, 16, fields, 2, variants, 3, dynamic);
}
static void dynamic_sum_admission(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, false);
    XrtValuePlan *text = reference(&f, XRT_VALUE_STRING), *number = scalar(&f, XRT_VALUE_I64, 8, 8);
    CHECK(!choice_plan(&f, text, number, false));
    XrtValuePlan *choice = choice_plan(&f, text, number, true);
    XrtValuePlanSpec view; OK(xrt_value_plan_view(choice, &view));
    CHECK(choice && view.dynamic_owners && !view.owned_count && !xrt_value_spec_owner_free(&view));
    /* Overlapping owners have no fixed offsets, so a sum never lists one. */
    size_t offset = 8; XrtValuePlan *empty = NULL;
    XrtValueSlotSpec fields[] = {{text,8,NULL,0,0},{number,8,NULL,0,0}};
    XrtValueSumVariantSpec variants[] = {{0,1},{1,1},{2,0}};
    XrtValuePlanSpec listed = {.kind=XRT_VALUE_SUM, .size=16, .alignment=8, .owned_offsets=&offset, .owned_count=1,
        .dynamic_owners=true, .fields=fields, .field_count=2, .sum={0,1,8,variants,3}};
    STATUS(xrt_value_plan_new(f.billing, &listed, &empty), XRT_MANAGED_ARGUMENT);
    /* An owner-free sum cannot claim the flag, and scalar types cannot set it. */
    XrtValueSumVariantSpec scalar_variants[] = {{0,1},{1,0}};
    CHECK(!sum_plan(&f, 1, 8, 16, &fields[1], 1, scalar_variants, 2, true));
    XrtValuePlan *plain = sum_plan(&f, 1, 8, 16, &fields[1], 1, scalar_variants, 2, false);
    OK(xrt_value_plan_view(plain, &view)); CHECK(xrt_value_spec_owner_free(&view));
    XrtValuePlanSpec flagged = {.kind=XRT_VALUE_I64, .size=8, .alignment=8, .dynamic_owners=true};
    STATUS(xrt_value_plan_new(f.billing, &flagged, &empty), XRT_MANAGED_ARGUMENT);
    /* Until every container walks its children, none accepts a dynamic one. */
    char name[] = "value";
    XrtValueSlotSpec member = {choice, 0, name, 5, 0};
    XrtValuePlanSpec record = {.kind=XRT_VALUE_RECORD, .size=16, .alignment=8, .fields=&member, .field_count=1};
    STATUS(xrt_value_plan_new(f.billing, &record, &empty), XRT_MANAGED_ARGUMENT);
    size_t owner = offsetof(XrtFunction, owner);
    XrtValuePlanSpec function = {.kind=XRT_VALUE_FUNCTION, .size=sizeof(XrtFunction), .alignment=alignof(XrtFunction),
        .owned_offsets=&owner, .owned_count=1, .signature={.result=choice}};
    STATUS(xrt_value_plan_new(f.billing, &function, &empty), XRT_MANAGED_ARGUMENT);
    XrtValueParameterSpec parameter = {choice, XR_PARAM_READ, false, NULL, 0};
    function.signature = (XrtValueSignatureSpec){.parameters=&parameter, .parameter_count=1, .result=number};
    STATUS(xrt_value_plan_new(f.billing, &function, &empty), XRT_MANAGED_ARGUMENT);
    CHECK(!empty);
    /* One-variant sums add no bytes per level, so the walk's depth is capped. */
    XrtValuePlan *level = text; CHECK(xrt_value_plan_retain(level));
    XrtValueSumVariantSpec only = {0,1};
    for (unsigned depth = 1; depth <= XRT_VALUE_OWNER_DEPTH_LIMIT + 1; ++depth) {
        XrtValueSlotSpec inner = {level,0,NULL,0,0};
        XrtValuePlan *next = sum_plan(&f, 0, 0, 8, &inner, 1, &only, 1, true);
        CHECK((next != NULL) == (depth <= XRT_VALUE_OWNER_DEPTH_LIMIT));
        if (!next) break;
        xrt_value_plan_drop(level); level = next;
    }
    xrt_value_plan_drop(level); xrt_value_plan_drop(plain); xrt_value_plan_drop(choice);
    xrt_value_plan_drop(number); xrt_value_plan_drop(text); fixture_done(&f);
    puts("dynamic sum flag recomputation, container rejection and walk depth cap passed");
}
static void dynamic_sum_values(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, true);
    XrtValuePlan *text = reference(&f, XRT_VALUE_STRING), *number = scalar(&f, XRT_VALUE_I64, 8, 8);
    XrtValuePlan *choice = choice_plan(&f, text, number, true);
    alignas(8) unsigned char value[16], copy[16], moved[16];
    memset(value, 0xa5, sizeof(value)); OK(xrt_value_zero(choice, value));
    CHECK(all_zero(value, 16) && owners_seen(choice, value, XRT_MANAGED_OK) == 0);
    OK(xrt_value_zero(choice, copy)); OK(xrt_value_zero(choice, moved));
    /* B's integer is never read as an owner, whatever its bits. */
    value[0] = 1; put_owner(value, 8, (XrtManagedHeader *)(uintptr_t)0x1234);
    CHECK(owners_seen(choice, value, XRT_MANAGED_OK) == 0);
    OK(xrt_value_copy_empty(choice, value, copy)); CHECK(!memcmp(value, copy, 16));
    xrt_value_drop(choice, copy); xrt_value_drop(choice, value); CHECK(all_zero(copy, 16) && all_zero(value, 16));
    /* C has no fields; its payload bytes are unconstrained scratch. */
    memset(value, 0xa5, sizeof(value)); value[0] = 2;
    CHECK(owners_seen(choice, value, XRT_MANAGED_OK) == 0);
    xrt_value_drop(choice, value); CHECK(all_zero(value, 16));
    /* An out-of-range tag visits nothing and leaves both sides unchanged. */
    XrtManagedHeader *string = owned_string(&f, "left");
    value[0] = 3; put_owner(value, 8, string);
    CHECK(owners_seen(choice, value, XRT_MANAGED_ARGUMENT) == 0);
    STATUS(xrt_value_copy_empty(choice, value, copy), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_move_empty(choice, value, copy), XRT_MANAGED_ARGUMENT);
    CHECK(all_zero(copy, 16) && xr_signed_rc_read(&string->references) == 1);
    value[0] = 0;
    CHECK(owners_seen(choice, value, XRT_MANAGED_OK) == 1);
    OK(xrt_value_copy_empty(choice, value, copy));
    CHECK(!memcmp(value, copy, 16) && xr_signed_rc_read(&string->references) == 2);
    /* A destination is empty only when the walk finds no owner in it. */
    STATUS(xrt_value_copy_empty(choice, value, copy), XRT_MANAGED_ARGUMENT);
    moved[0] = 3; STATUS(xrt_value_move_empty(choice, copy, moved), XRT_MANAGED_ARGUMENT);
    moved[0] = 0; OK(xrt_value_move_empty(choice, copy, moved));
    CHECK(all_zero(copy, 16) && get_owner(moved, 8) == string && xr_signed_rc_read(&string->references) == 2);
    xrt_value_drop(choice, moved); CHECK(all_zero(moved, 16) && xr_signed_rc_read(&string->references) == 1);
    xrt_value_drop(choice, value); CHECK(all_zero(value, 16));
    xrt_value_plan_drop(choice); xrt_value_plan_drop(number); xrt_value_plan_drop(text); fixture_done(&f);
    puts("dynamic sum tag-selected owners, scratch variants and out-of-range tags passed");
}
static void optional_dynamic_sum(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, true);
    XrtValuePlan *text = reference(&f, XRT_VALUE_STRING), *number = scalar(&f, XRT_VALUE_I64, 8, 8);
    XrtValuePlan *choice = choice_plan(&f, text, number, true);
    XrtValuePlanSpec spec = {.kind=XRT_VALUE_NULLABLE, .alignment=8, .size=24, .nullable={0,8,choice}};
    XrtValuePlan *option = NULL;
    STATUS(xrt_value_plan_new(f.billing, &spec, &option), XRT_MANAGED_ARGUMENT);
    spec.dynamic_owners = true;
    OK(xrt_value_plan_new(f.billing, &spec, &option));
    alignas(8) unsigned char value[24] = {0}, copy[24] = {0};
    /* An absent payload may contain scratch. Only a present payload has a sum tag. */
    memset(value + 8, 0xff, 16);
    OK(xrt_value_copy_empty(option, value, copy));
    xrt_value_drop(option, copy);
    CHECK(all_zero(copy, sizeof(copy)));
    value[0] = 1;
    STATUS(xrt_value_copy_empty(option, value, copy), XRT_MANAGED_ARGUMENT);
    value[0] = 2;
    STATUS(xrt_value_copy_empty(option, value, copy), XRT_MANAGED_ARGUMENT);
    value[0] = 1; value[8] = 0;
    XrtManagedHeader *string = owned_string(&f, "active");
    put_owner(value, 16, string);
    OK(xrt_value_copy_empty(option, value, copy));
    CHECK(xr_signed_rc_read(&string->references) == 2);
    xrt_value_drop(option, value);
    CHECK(xr_signed_rc_read(&string->references) == 1 && get_owner(copy, 16) == string);
    xrt_value_drop(option, copy);
    xrt_value_plan_drop(option); xrt_value_plan_drop(choice);
    xrt_value_plan_drop(number); xrt_value_plan_drop(text); fixture_done(&f);
}
static void nested_dynamic_sums(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, true);
    XrtValuePlan *text = reference(&f, XRT_VALUE_STRING), *number = scalar(&f, XRT_VALUE_I64, 8, 8);
    XrtValuePlan *choice = choice_plan(&f, text, number, true);
    /* Pair = X(Choice, String) | Y, and Wrapper = W(Choice) with a zero-width tag. */
    XrtValueSlotSpec pair_fields[] = {{choice,8,NULL,0,0},{text,24,NULL,0,0}};
    XrtValueSumVariantSpec pair_variants[] = {{0,2},{2,0}}, only = {0,1};
    XrtValuePlan *pair = sum_plan(&f, 1, 8, 32, pair_fields, 2, pair_variants, 2, true);
    XrtValueSlotSpec wrapped = {choice,0,NULL,0,0};
    XrtValuePlan *wrapper = sum_plan(&f, 0, 0, 16, &wrapped, 1, &only, 1, true);
    CHECK(pair && wrapper);
    XrtManagedHeader *inner = owned_string(&f, "inner"), *outer = owned_string(&f, "outer");
    alignas(8) unsigned char value[32] = {0}, copy[32] = {0};
    put_owner(value, 16, inner); put_owner(value, 24, outer);
    OwnerAudit audit = {0};
    OK(xrt_value_owners_visit(pair, value, audit_owner, &audit));
    CHECK(audit.count == 2 && audit.seen[0] == inner && audit.seen[1] == outer);
    audit = (OwnerAudit){.stop_after=1};
    OK(xrt_value_owners_visit(pair, value, audit_owner, &audit)); CHECK(audit.count == 1);
    value[8] = 3; CHECK(owners_seen(pair, value, XRT_MANAGED_ARGUMENT) == 0); value[8] = 0;
    /* A failed retain releases exactly the owners it already retained. */
    atomic_store(&outer->references, INT32_MAX);
    STATUS(xrt_value_copy_empty(pair, value, copy), XRT_MANAGED_REFCOUNT);
    CHECK(all_zero(copy, 32) && xr_signed_rc_read(&inner->references) == 1);
    atomic_store(&outer->references, 1);
    OK(xrt_value_copy_empty(pair, value, copy));
    CHECK(xr_signed_rc_read(&inner->references) == 2 && xr_signed_rc_read(&outer->references) == 2);
    xrt_value_drop(pair, copy); xrt_value_drop(pair, value);
    CHECK(all_zero(copy, 32) && all_zero(value, 32));
    XrtManagedHeader *only_owner = owned_string(&f, "wrapped");
    put_owner(value, 8, only_owner);
    CHECK(owners_seen(wrapper, value, XRT_MANAGED_OK) == 1);
    value[0] = 3; CHECK(owners_seen(wrapper, value, XRT_MANAGED_ARGUMENT) == 0); value[0] = 0;
    xrt_value_drop(wrapper, value); CHECK(all_zero(value, 16));
    xrt_value_plan_drop(wrapper); xrt_value_plan_drop(pair); xrt_value_plan_drop(choice);
    xrt_value_plan_drop(number); xrt_value_plan_drop(text); fixture_done(&f);
    puts("nested dynamic sums, zero-width tags and retain rollback passed");
}
static void record_with_task_array(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX, true);
    XrtValuePlan *tasks = reference(&fixture, XRT_VALUE_ARRAY_TASK_I64);
    XrtValueSlotSpec field = {tasks, 0, "tasks", 5, 0};
    size_t offset = 0;
    XrtValuePlanSpec spec = {.kind=XRT_VALUE_RECORD, .size=sizeof(void *), .alignment=alignof(void *),
        .fields=&field, .field_count=1, .owned_offsets=&offset, .owned_count=1};
    XrtValuePlan *record = new_plan(&fixture, spec);

    XrtManagedHeader *other = owned_string(&fixture, "not a task array");
    XrtManagedHeader *copy = NULL;
    STATUS(xrt_value_copy_empty(record, &other, &copy), XRT_MANAGED_ARGUMENT);
    CHECK(other && !copy);
    xrt_managed_drop(other);

    XrtValuePlan *empty = NULL;
    field.flags = XRT_VALUE_FIELD_MUTABLE;
    STATUS(xrt_value_plan_new(fixture.billing, &spec, &empty), XRT_MANAGED_ARGUMENT);
    CHECK(!empty);
    spec = (XrtValuePlanSpec){.kind=XRT_VALUE_CLASS, .size=sizeof(void *), .alignment=alignof(void *),
        .element=record, .owned_offsets=&offset, .owned_count=1};
    STATUS(xrt_value_plan_new(fixture.billing, &spec, &empty), XRT_MANAGED_ARGUMENT);
    CHECK(!empty);

    xrt_value_plan_drop(record);
    xrt_value_plan_drop(tasks);
    fixture_done(&fixture);
}

static void record_with_callback_enum(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, false);
    XrtValuePlan *integer = scalar(&f, XRT_VALUE_I64, 8, 8);
    size_t owner = offsetof(XrtFunction, owner);
    for (unsigned mode = 0; mode < 3; ++mode) {
        bool mixed = mode == 2;
        XrtValuePlan *callback = new_plan(&f, (XrtValuePlanSpec){
            .kind=XRT_VALUE_FUNCTION, .size=sizeof(XrtFunction), .alignment=alignof(XrtFunction),
            .owned_offsets=&owner, .owned_count=1,
            .signature={.result=integer, .flags=mode ? XRT_VALUE_SENDABLE : 0}});
        XrtValueSlotSpec members[] = {{.type=callback,.offset=8},{.type=integer,.offset=8+sizeof(XrtFunction)}};
        XrtValueSumVariantSpec variants[] = {{0,0},{0,mixed ? 2u : 1u}};
        size_t size = 8 + sizeof(XrtFunction) + (mixed ? 8 : 0);
        XrtValuePlan *choice = sum_plan(&f, 1, 8, size, members, mixed ? 2 : 1, variants, 2, true);
        CHECK(choice);
        XrtValueSlotSpec field = {.type=choice,.name="action",.name_length=6};
        XrtValuePlanSpec row = {.kind=XRT_VALUE_RECORD,.size=size,.alignment=8,
            .fields=&field,.field_count=1,.dynamic_owners=true};
        XrtValuePlan *record = NULL;
        XrtBillingStats before = xrt_billing_owner_stats(f.billing);
        if (mode == 1) {
            OK(xrt_value_plan_new(f.billing, &row, &record));
            alignas(8) unsigned char bytes[8+sizeof(XrtFunction)] = {2};
            CHECK(owners_seen(record, bytes, XRT_MANAGED_ARGUMENT) == 0);
            xrt_value_plan_drop(record);
        } else {
            STATUS(xrt_value_plan_new(f.billing, &row, &record), XRT_MANAGED_ARGUMENT);
            CHECK(!record);
        }
        same_bill(&f, before);
        xrt_value_plan_drop(choice);
        xrt_value_plan_drop(callback);
    }
    xrt_value_plan_drop(integer);
    fixture_retire(&f);
}
static void record_with_string_array_enum(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, true);
    XrtValuePlan *array = reference(&f, XRT_VALUE_ARRAY_STRING), *text = reference(&f, XRT_VALUE_STRING);
    XrtValueSlotSpec member = {array,8,NULL,0,0};
    XrtValueSumVariantSpec variants[] = {{0,0},{0,1}};
    XrtValuePlan *choice = sum_plan(&f, 1, 8, 16, &member, 1, variants, 2, true);
    CHECK(choice);
    XrtValueSlotSpec fields[] = {{choice,0,"header",6,0},{text,16,"label",5,0}};
    size_t offsets[] = {16};
    XrtValuePlanSpec row = {.kind=XRT_VALUE_RECORD, .size=24, .alignment=8, .fields=fields, .field_count=2,
        .owned_offsets=offsets, .owned_count=1};
    XrtValuePlan *record = NULL;
    STATUS(xrt_value_plan_new(f.billing, &row, &record), XRT_MANAGED_ARGUMENT);
    CHECK(!record);
    row.dynamic_owners = true;
    OK(xrt_value_plan_new(f.billing, &row, &record));

    XrtManagedHeader *label = owned_string(&f, "label"), *strings = NULL, *wrong = NULL;
    int64_t number = 7;
    OK(xrt_array_backing_string_create(f.frame, 0, &f.types, NULL, 0, 1));
    OK(xrt_managed_slot_take(f.frame, 0, &strings));
    OK(xrt_array_backing_i64_create(f.frame, 1, &f.types, &number, 1, 1));
    OK(xrt_managed_slot_borrow(f.frame, 1, &wrong));
    alignas(8) unsigned char source[24] = {0}, copy[24] = {0}, moved[24] = {0};
    source[0] = 1;
    put_owner(source, 8, wrong);
    put_owner(source, 16, label);
    STATUS(xrt_value_copy_empty(record, source, copy), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_move_empty(record, source, moved), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_publish(record, source, f.billing), XRT_MANAGED_ARGUMENT);
    CHECK(all_zero(copy, sizeof(copy)) && all_zero(moved, sizeof(moved)));
    CHECK(get_owner(source, 8) == wrong && xr_signed_rc_read(&wrong->references) == 1 &&
        xr_signed_rc_read(&label->references) == 1);

    put_owner(source, 8, strings);
    source[0] = 0;
    CHECK(owners_seen(record, source, XRT_MANAGED_OK) == 1);
    source[0] = 1;
    CHECK(owners_seen(record, source, XRT_MANAGED_OK) == 2);
    source[0] = 2;
    CHECK(owners_seen(record, source, XRT_MANAGED_ARGUMENT) == 0);
    source[0] = 1;
    atomic_store(&label->references, INT32_MAX);
    STATUS(xrt_value_copy_empty(record, source, copy), XRT_MANAGED_REFCOUNT);
    CHECK(all_zero(copy, sizeof(copy)) && xr_signed_rc_read(&strings->references) == 1);
    atomic_store(&label->references, 1);

    OK(xrt_value_copy_empty(record, source, copy));
    CHECK(xr_signed_rc_read(&strings->references) == 2 && xr_signed_rc_read(&label->references) == 2);
    OK(xrt_value_move_empty(record, copy, moved));
    CHECK(all_zero(copy, sizeof(copy)) && get_owner(moved, 8) == strings && get_owner(moved, 16) == label);
    xrt_value_drop(record, moved);
    CHECK(all_zero(moved, sizeof(moved)) && xr_signed_rc_read(&strings->references) == 1 &&
        xr_signed_rc_read(&label->references) == 1);
    xrt_value_drop(record, source);
    CHECK(all_zero(source, sizeof(source)));
    xrt_value_plan_drop(record); xrt_value_plan_drop(choice);
    xrt_value_plan_drop(array); xrt_value_plan_drop(text);
    fixture_done(&f);
}

static void dynamic_sum_image(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, false);
    XrtValueImageType types[2] = {
        {.kind=XRT_VALUE_STRING, .size=8, .alignment=8, .owned_count=1},
        {.kind=XRT_VALUE_SUM, .size=16, .alignment=8, .dynamic_owners=1, .field_count=1,
            .sum_tag_size=1, .sum_payload=8, .variant_count=2}};
    XrtValueImageSlot slot = {1, 0, 8, 0, 0};
    XrtValueImageVariant variants[2] = {{0,1},{1,0}};
    size_t owned = 0;
    XrtValueImage image = {types, 2, &slot, 1, NULL, 0, &owned, 1, NULL, 0, variants, 2};
    CHECK(!xrt_value_image_type_owner_free(&types[1]) && xrt_value_image_type_owner_free(&(XrtValueImageType){0}));
    XrtValueImagePlans *set = NULL;
    OK(xrt_value_image_bind(f.billing, &image, (XrtManagedLease){0}, &set));
    const XrtValuePlan *sum = NULL; OK(xrt_value_image_get(set, 2, &sum));
    XrtValuePlanSpec view; OK(xrt_value_plan_view(sum, &view)); CHECK(view.dynamic_owners);
    xrt_value_image_drop(&set);
    for (uint32_t flag = 0; flag <= 2; flag += 2) {
        types[1].dynamic_owners = flag;
        STATUS(xrt_value_image_bind(f.billing, &image, (XrtManagedLease){0}, &set), XRT_MANAGED_ARGUMENT);
        CHECK(!set);
    }
    fixture_done(&f);
    puts("dynamic sum image rows bind, and a missing or malformed flag is rejected");
}

static void json_scalar_image(void) {
    Fixture f; fixture_init(&f, SIZE_MAX, true);
    XrtValueImageType types[] = {
        {.kind=XRT_VALUE_BOOL, .size=1, .alignment=1},
        {.kind=XRT_VALUE_I64, .size=8, .alignment=8},
        {.kind=XRT_VALUE_F64, .size=8, .alignment=8},
        {.kind=XRT_VALUE_SUM, .size=16, .alignment=8, .field_count=3,
            .flags=XRT_VALUE_INLINE_DISPLAY, .sum_tag_size=1, .sum_payload=8, .variant_count=4}
    };
    XrtValueImageSlot slots[] = {{.type=1, .offset=8}, {.type=2, .offset=8}, {.type=3, .offset=8}};
    XrtValueImageVariant variants[] = {{0,0}, {0,1}, {1,1}, {2,1}};
    XrtValueImage image = {.types=types, .type_count=4, .slots=slots, .slot_count=3,
        .variants=variants, .variant_count=4};

    XrtValueImagePlans *set = NULL;
    OK(xrt_value_image_bind(f.billing, &image, (XrtManagedLease){0}, &set));
    const XrtValuePlan *plan = NULL;
    OK(xrt_value_image_get(set, 4, &plan));
    XrtValuePlanSpec view;
    OK(xrt_value_plan_view(plan, &view));
    CHECK(view.json_scalar && xrt_value_spec_owner_free(&view));
    alignas(8) unsigned char value[16] = {XR_XIR_JSON_BOOL_ARM};
    value[8] = 1;
    OK(xrt_string_backing_json_display_held(f.frame, 0, &f.types, &image, 4, value));
    const XrtBillingStats before = xrt_billing_owner_stats(f.billing);

    value[8] = 2;
    STATUS(xrt_string_backing_json_display_held(f.frame, 0, &f.types, &image, 4, value),
        XRT_MANAGED_ARGUMENT);
    value[0] = XR_XIR_JSON_STRING_ARM;
    STATUS(xrt_string_backing_json_display_held(f.frame, 0, &f.types, &image, 4, value),
        XRT_MANAGED_ARGUMENT);
    value[0] = XR_XIR_JSON_NULL_ARM;
    xrt_billing_owner_fail_after(f.billing, 0);
    STATUS(xrt_string_backing_json_display_held(f.frame, 0, &f.types, &image, 4, value),
        XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(f.billing, SIZE_MAX);
    same_bill(&f, before);

    XrtManagedHeader *kept = NULL;
    OK(xrt_managed_slot_take(f.frame, 0, &kept));
    const XrtStringBacking *text = (const XrtStringBacking *)kept;
    CHECK(text && text->length == 4 && !memcmp(text->bytes, "true", 4));
    xrt_managed_drop(kept);
    xrt_value_image_drop(&set);

    types[3].flags = 0;
    OK(xrt_value_image_bind(f.billing, &image, (XrtManagedLease){0}, &set));
    plan = NULL;
    OK(xrt_value_image_get(set, 4, &plan));
    OK(xrt_value_plan_view(plan, &view));
    CHECK(!view.json_scalar);
    STATUS(xrt_string_backing_json_display_held(f.frame, 0, &f.types, &image, 4, value),
        XRT_MANAGED_ARGUMENT);
    xrt_value_image_drop(&set);

    types[3].flags = XRT_VALUE_INLINE_DISPLAY;
    variants[XR_XIR_JSON_I64_ARM].field_count = 0;
    STATUS(xrt_value_image_bind(f.billing, &image, (XrtManagedLease){0}, &set), XRT_MANAGED_ARGUMENT);
    CHECK(!set);
    variants[XR_XIR_JSON_I64_ARM].field_count = 1;
    slots[2].type = 2;
    STATUS(xrt_value_image_bind(f.billing, &image, (XrtManagedLease){0}, &set), XRT_MANAGED_ARGUMENT);
    CHECK(!set);
    fixture_done(&f);
    puts("JSON scalar image and failure-atomic display passed");
}

static void tls_context_image(void) {
    Fixture f;
    fixture_init(&f, SIZE_MAX, false);
    XrtBillingStats baseline = xrt_billing_owner_stats(f.billing);
    const size_t owner = 0;
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,
            .element=1,.class_storage=XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE},
    };
    const XrtValueImage image = {.types=types,.type_count=2,.owned_offsets=&owner,.owned_count=1};
    XrtValueImagePlans *plans = NULL;
    for (size_t fail_after = 0; !plans && fail_after < 32; ++fail_after) {
        xrt_billing_owner_fail_after(f.billing, fail_after);
        XrtManagedStatus status = xrt_value_image_bind(f.billing, &image, (XrtManagedLease){0}, &plans);
        xrt_billing_owner_fail_after(f.billing, SIZE_MAX);
        if (status == XRT_MANAGED_OK) {
            CHECK(plans && fail_after > 0);
        } else {
            CHECK(status == XRT_MANAGED_OOM && !plans);
            same_bill(&f, baseline);
        }
    }
    XrtBoundClass context = {0};
    OK(xrt_value_image_class(plans, 2, &context));
    XrtManagedOps *generic = NULL;
    STATUS(xrt_class_backing_bind(f.billing, context.plan, &generic), XRT_MANAGED_ARGUMENT);
    CHECK(!generic && !xrt_billing_finalizer_count(f.billing));
    xrt_value_image_drop(&plans);
    same_bill(&f, baseline);
    fixture_done(&f);
}

static void path_segment_array_image(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX, false);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    const size_t alignment = _Alignof(uint64_t);
    const size_t owned[] = {0};
    XrtValueImageType types[] = {
        {.kind=XRT_VALUE_I64,.size=sizeof(int64_t),.alignment=_Alignof(int64_t)},
        {.kind=XRT_VALUE_STRING,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_SUM,.size=2 * alignment,.alignment=alignment,.dynamic_owners=1,
            .field_count=2,.variant_count=2,.sum_tag_size=1,.sum_payload=alignment},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(void *),.alignment=_Alignof(void *),
            .owned_count=1,.element=3},
    };
    XrtValueImageSlot fields[] = {{1,0,alignment,0,0}, {2,0,alignment,0,0}};
    XrtValueImageVariant variants[] = {{0,1}, {1,1}};
    const XrtValueImage image = {.types=types,.type_count=4,.slots=fields,.slot_count=2,
        .owned_offsets=owned,.owned_count=1,.variants=variants,.variant_count=2};
    XrtValueImagePlans *plans = NULL;
    CHECK(xrt_value_image_path_segment(&image, 2));
    CHECK(xrt_value_image_inline_array_element(&image, 2));
    OK(xrt_value_image_bind(fixture.billing, &image, (XrtManagedLease){0}, &plans));
    xrt_value_image_drop(&plans);
    same_bill(&fixture, baseline);

    types[0].kind = XRT_VALUE_F64;
    CHECK(!xrt_value_image_path_segment(&image, 2));
    CHECK(xrt_value_image_array_sum_shape(&image, 2));
    OK(xrt_value_image_bind(fixture.billing, &image, (XrtManagedLease){0}, &plans));
    xrt_value_image_drop(&plans);
    types[0].kind = XRT_VALUE_I64;
    types[2].sum_tag_size = 2;
    CHECK(!xrt_value_image_path_segment(&image, 2));
    types[2].sum_tag_size = 3;
    STATUS(xrt_value_image_bind(fixture.billing, &image, (XrtManagedLease){0}, &plans), XRT_MANAGED_ARGUMENT);
    CHECK(!plans);
    types[2].sum_tag_size = 1;
    fields[0].type = 2;
    fields[1].type = 1;
    CHECK(!xrt_value_image_path_segment(&image, 2));
    CHECK(xrt_value_image_array_sum_shape(&image, 2));
    OK(xrt_value_image_bind(fixture.billing, &image, (XrtManagedLease){0}, &plans));
    xrt_value_image_drop(&plans);
    fields[1].type = 2;
    fields[0].type = 3;
    CHECK(!xrt_value_image_inline_array_element(&image, 2));
    STATUS(xrt_value_image_bind(fixture.billing, &image, (XrtManagedLease){0}, &plans), XRT_MANAGED_ARGUMENT);
    CHECK(!plans);
    fields[0].type = 1;
    variants[0].field_count = 2;
    CHECK(!xrt_value_image_path_segment(&image, 2));
    STATUS(xrt_value_image_bind(fixture.billing, &image, (XrtManagedLease){0}, &plans), XRT_MANAGED_ARGUMENT);
    CHECK(!plans);
    same_bill(&fixture, baseline);
    fixture_done(&fixture);
}

typedef struct ScalarFieldEdit {
    XrtClassFieldAccess access;
    XrtManagedFrame *frame;
    const void *address;
    uint32_t calls;
    bool drop_binding;
} ScalarFieldEdit;

static XrtManagedStatus edit_scalar_field(void *context, int64_t *field) {
    ScalarFieldEdit *edit = context;
    const XrtClassFieldAccess access = edit->access;
    const XrtValuePlan *type = NULL;
    const void *bytes = NULL;
    const int64_t value = 90;
    CHECK(field == edit->address);
    ++edit->calls;
    if (edit->drop_binding) OK(xrt_managed_slot_drop(edit->frame, 0));
    STATUS(xrt_class_field_borrow(access.instance, access.plan, 0, &type, &bytes), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_class_scalar_field_write(access.instance, access.plan, 0, &value, sizeof(value)), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_class_edit_i64_field(&access, edit_scalar_field, edit), XRT_MANAGED_ARGUMENT);
    OK(xrt_class_field_borrow(access.instance, access.plan, 1, &type, &bytes));
    CHECK(*(const int64_t *)bytes == 7);
    *field += 5;
    return XRT_MANAGED_BOUNDS;
}

static void scalar_field_exclusivity(void) {
    Fixture f;
    fixture_init(&f, SIZE_MAX, true);
    XrtValuePlan *integer = scalar(&f, XRT_VALUE_I64, sizeof(int64_t), alignof(int64_t));
    const XrtValueSlotSpec fields[] = {
        {.type=integer,.flags=XRT_VALUE_FIELD_MUTABLE,.name="value",.name_length=5},
        {.type=integer,.offset=sizeof(int64_t),.name="other",.name_length=5}
    };
    XrtValuePlan *row = new_plan(&f, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD,.fields=fields,
        .field_count=2,.size=2*sizeof(int64_t),.alignment=alignof(int64_t)});
    const size_t owner_offset = 0;
    XrtValuePlan *plan = new_plan(&f, (XrtValuePlanSpec){.kind=XRT_VALUE_CLASS,.element=row,
        .size=sizeof(void *),.alignment=alignof(void *),.owned_offsets=&owner_offset,.owned_count=1});
    XrtManagedOps *ops = NULL;
    OK(xrt_class_backing_bind(f.billing, plan, &ops));
    const int64_t values[] = {10,7};
    OK(xrt_class_create(f.frame, 0, ops, values));
    ScalarFieldEdit edit = {.access={.plan=plan},.frame=f.frame};
    OK(xrt_managed_slot_borrow(f.frame, 0, &edit.access.instance));
    const XrtValuePlan *type = NULL;
    OK(xrt_class_field_borrow(edit.access.instance, plan, 0, &type, &edit.address));
    CHECK(type == integer);
    XrtClassFieldAccess other = edit.access;
    other.index = 1;
    XrtClassI64Borrow held = {0}, second = {0};
    OK(xrt_class_i64_borrow_begin(&edit.access, &held));
    CHECK(held.owner == edit.access.instance && held.field == edit.address && *held.field == 10);
    STATUS(xrt_class_i64_borrow_begin(&edit.access, &held), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_class_i64_borrow_begin(&edit.access, &second), XRT_MANAGED_ARGUMENT);
    CHECK(!second.owner && !second.field && !second.busy);
    xrt_class_i64_borrow_end(&held);
    CHECK(!held.owner && !held.field && !held.busy);
    STATUS(xrt_class_edit_i64_field(&other, edit_scalar_field, &edit), XRT_MANAGED_ARGUMENT);
    other.index = 2;
    STATUS(xrt_class_edit_i64_field(&other, edit_scalar_field, &edit), XRT_MANAGED_BOUNDS);
    other.plan = row;
    STATUS(xrt_class_edit_i64_field(&other, edit_scalar_field, &edit), XRT_MANAGED_ARGUMENT);
    atomic_store(&edit.access.instance->references, INT32_MAX);
    STATUS(xrt_class_edit_i64_field(&edit.access, edit_scalar_field, &edit), XRT_MANAGED_REFCOUNT);
    atomic_store(&edit.access.instance->references, 1);
    STATUS(xrt_class_edit_i64_field(&edit.access, edit_scalar_field, &edit), XRT_MANAGED_BOUNDS);
    CHECK(edit.calls == 1 && *(const int64_t *)edit.address == 15);
    OK(xrt_class_scalar_field_write(edit.access.instance, plan, 0, &values[0], sizeof(values[0])));
    edit.drop_binding = true;
    STATUS(xrt_class_edit_i64_field(&edit.access, edit_scalar_field, &edit), XRT_MANAGED_BOUNDS);
    CHECK(edit.calls == 2);
    OK(xrt_class_create(f.frame, 0, ops, values));
    edit.access.instance = NULL;
    OK(xrt_managed_slot_borrow(f.frame, 0, &edit.access.instance));
    OK(xrt_managed_publish(f.billing, edit.access.instance));
    STATUS(xrt_class_edit_i64_field(&edit.access, edit_scalar_field, &edit), XRT_MANAGED_ARGUMENT);
    CHECK(edit.calls == 2);
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(plan);
    xrt_value_plan_drop(row);
    xrt_value_plan_drop(integer);
    fixture_done(&f);
}

static void bool_map_named_record_fields(void) {
    typedef struct OptionalMap { uint8_t tag; XrtManagedHeader *owner; } OptionalMap;
    typedef struct NestedMap { uint8_t tag; OptionalMap payload; } NestedMap;
    typedef struct Fields { XrtManagedHeader *flags; NestedMap selected; } Fields;
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX, true);
    const size_t owner_at = 0;
    const size_t optional_owner_at = offsetof(OptionalMap, owner);
    const size_t nested_owner_at = offsetof(NestedMap, payload) + offsetof(OptionalMap, owner);
    XrtValuePlan *map = reference(&fixture, XRT_VALUE_MAP_STRING_BOOL);
    XrtValuePlan *optional = new_plan(&fixture, (XrtValuePlanSpec){
        .kind=XRT_VALUE_NULLABLE,.size=sizeof(OptionalMap),.alignment=alignof(OptionalMap),
        .owned_offsets=&optional_owner_at,.owned_count=1,
        .nullable={offsetof(OptionalMap, tag),offsetof(OptionalMap, owner),map}});
    XrtValuePlan *nested = new_plan(&fixture, (XrtValuePlanSpec){
        .kind=XRT_VALUE_NULLABLE,.size=sizeof(NestedMap),.alignment=alignof(NestedMap),
        .owned_offsets=&nested_owner_at,.owned_count=1,
        .nullable={offsetof(NestedMap, tag),offsetof(NestedMap, payload),optional}});
    const size_t owners[] = {offsetof(Fields, flags), offsetof(Fields, selected) + nested_owner_at};
    XrtValueSlotSpec fields[] = {{.type=map,.name="flags",.name_length=5},
        {.type=nested,.offset=offsetof(Fields, selected),.name="selected",.name_length=8}};
    const XrtValuePlanSpec record_spec = {.kind=XRT_VALUE_RECORD,.size=sizeof(Fields),.alignment=alignof(Fields),
        .owned_offsets=owners,.owned_count=2,.fields=fields,.field_count=2};
    XrtValuePlan *record = new_plan(&fixture, record_spec);
    XrtValuePlanSpec class_spec = {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),
        .alignment=alignof(void *),.owned_offsets=&owner_at,.owned_count=1,.element=record};
    XrtValuePlan *class_plan = new_plan(&fixture, class_spec), *rejected = NULL;
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    for (size_t i = 0; i < 2; ++i) {
        fields[i].flags = XRT_VALUE_FIELD_MUTABLE;
        STATUS(xrt_value_plan_new(fixture.billing, &record_spec, &rejected), XRT_MANAGED_ARGUMENT);
        CHECK(!rejected);
        fields[i].flags = 0;
    }
    class_spec.element = map;
    STATUS(xrt_value_plan_new(fixture.billing, &class_spec, &rejected), XRT_MANAGED_ARGUMENT);
    CHECK(!rejected);
    same_bill(&fixture, baseline);

    XrtManagedOps *map_ops = NULL, *class_ops = NULL;
    OK(xrt_map_bool_value_ops(fixture.billing, &map_ops));
    OK(xrt_class_backing_bind(fixture.billing, class_plan, &class_ops));
    XrtMapLiteralDuplicate duplicate = {0};
    const XrtMapLiteral empty_map = {0};
    OK(xrt_map_bool_literal_create(fixture.frame, 0, map_ops, &empty_map, NULL, &duplicate));
    Fields input = {.selected={1,{0,NULL}}};
    OK(xrt_managed_slot_borrow(fixture.frame, 0, &input.flags));
    OK(xrt_class_create(fixture.frame, 1, class_ops, &input));
    XrtManagedHeader *instance = NULL;
    OK(xrt_managed_slot_borrow(fixture.frame, 1, &instance));
    OK(xrt_map_backing_create(fixture.frame, 2, &fixture.types, NULL, NULL, 0));
    Fields mismatch = input;
    mismatch.flags = NULL;
    OK(xrt_managed_slot_borrow(fixture.frame, 2, &mismatch.flags));
    STATUS(xrt_class_create(fixture.frame, 1, class_ops, &mismatch), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_class_scalar_field_write(instance, class_plan, 0, &input.flags, sizeof(input.flags)), XRT_MANAGED_ARGUMENT);
    XrtManagedHeader *current = NULL;
    OK(xrt_managed_slot_borrow(fixture.frame, 1, &current));
    CHECK(current == instance);
    const XrtValuePlan *read_type = NULL;
    const void *read_value = NULL;
    OK(xrt_class_field_borrow(instance, class_plan, 0, &read_type, &read_value));
    CHECK(read_type == map && *(XrtManagedHeader *const *)read_value == input.flags);
    read_type = NULL; read_value = NULL;
    OK(xrt_class_field_borrow(instance, class_plan, 1, &read_type, &read_value));
    const NestedMap *selected = read_value;
    CHECK(read_type == nested && selected->tag == 1 && selected->payload.tag == 0 && !selected->payload.owner);

    xrt_managed_ops_drop(class_ops);
    xrt_managed_ops_drop(map_ops);
    xrt_value_plan_drop(class_plan);
    xrt_value_plan_drop(record);
    xrt_value_plan_drop(nested);
    xrt_value_plan_drop(optional);
    xrt_value_plan_drop(map);
    fixture_done(&fixture);
}

static void replace_string_map_class_field(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX, true);
    const size_t owner_at = 0;
    XrtValuePlan *map = reference(&fixture, XRT_VALUE_MAP_STRING_STRING);
    const XrtValueSlotSpec field = {.type=map,.name="params",.name_length=6,.flags=XRT_VALUE_FIELD_MUTABLE};
    XrtValuePlan *record = new_plan(&fixture, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD,
        .size=sizeof(void *),.alignment=alignof(void *),.owned_offsets=&owner_at,.owned_count=1,
        .fields=&field,.field_count=1});
    XrtValuePlan *class_plan = new_plan(&fixture, (XrtValuePlanSpec){.kind=XRT_VALUE_CLASS,
        .size=sizeof(void *),.alignment=alignof(void *),.owned_offsets=&owner_at,.owned_count=1,.element=record});
    XrtManagedOps *map_ops = NULL, *class_ops = NULL;
    OK(xrt_map_string_value_ops(fixture.billing, &map_ops));
    OK(xrt_class_backing_bind(fixture.billing, class_plan, &class_ops));
    OK(xrt_map_string_create(fixture.frame, 0, map_ops, NULL, NULL, 0));
    OK(xrt_map_string_create(fixture.frame, 1, map_ops, NULL, NULL, 0));
    OK(xrt_map_backing_create(fixture.frame, 2, &fixture.types, NULL, NULL, 0));
    XrtManagedHeader *original = NULL, *replacement = NULL, *wrong_family = NULL, *instance = NULL;
    OK(xrt_managed_slot_borrow(fixture.frame, 0, &original));
    OK(xrt_managed_slot_borrow(fixture.frame, 1, &replacement));
    OK(xrt_managed_slot_borrow(fixture.frame, 2, &wrong_family));
    OK(xrt_class_create(fixture.frame, 3, class_ops, &original));
    OK(xrt_managed_slot_borrow(fixture.frame, 3, &instance));
    STATUS(xrt_class_scalar_field_write(instance, class_plan, 0, &wrong_family, sizeof(wrong_family)), XRT_MANAGED_ARGUMENT);
    atomic_store(&replacement->references, INT32_MAX);
    STATUS(xrt_class_scalar_field_write(instance, class_plan, 0, &replacement, sizeof(replacement)), XRT_MANAGED_REFCOUNT);
    atomic_store(&replacement->references, 1);
    const XrtValuePlan *read_type = NULL;
    const void *read_value = NULL;
    OK(xrt_class_field_borrow(instance, class_plan, 0, &read_type, &read_value));
    CHECK(read_type == map && *(XrtManagedHeader *const *)read_value == original);
    CHECK(xr_signed_rc_read(&original->references) == 2 && xr_signed_rc_read(&wrong_family->references) == 1);
    OK(xrt_class_scalar_field_write(instance, class_plan, 0, &replacement, sizeof(replacement)));
    OK(xrt_class_scalar_field_write(instance, class_plan, 0, &replacement, sizeof(replacement)));
    CHECK(xr_signed_rc_read(&original->references) == 1 && xr_signed_rc_read(&replacement->references) == 2);
    OK(xrt_managed_slot_drop(fixture.frame, 3));
    CHECK(xr_signed_rc_read(&replacement->references) == 1);
    xrt_managed_ops_drop(class_ops);
    xrt_managed_ops_drop(map_ops);
    xrt_value_plan_drop(class_plan);
    xrt_value_plan_drop(record);
    xrt_value_plan_drop(map);
    fixture_done(&fixture);
}

static void nested_array_aggregate_fields(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX, true);
    const size_t owner_at = 0;
    XrtValuePlan *element = reference(&fixture, XRT_VALUE_ARRAY_I64);
    XrtValuePlan *array = new_plan(&fixture, (XrtValuePlanSpec){
        .kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(void *),.alignment=alignof(void *),
        .owned_offsets=&owner_at,.owned_count=1,.element=element});
    const XrtValueSlotSpec field = {.type=array,.name="matrix",.name_length=6};
    XrtValuePlan *record = new_plan(&fixture, (XrtValuePlanSpec){
        .kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=alignof(void *),
        .owned_offsets=&owner_at,.owned_count=1,.fields=&field,.field_count=1});
    const XrtValueSlotSpec position = {.type=array};
    XrtValuePlan *tuple = new_plan(&fixture, (XrtValuePlanSpec){
        .kind=XRT_VALUE_TUPLE,.size=sizeof(void *),.alignment=alignof(void *),
        .owned_offsets=&owner_at,.owned_count=1,.fields=&position,.field_count=1});
    const XrtValuePlanSpec class_spec = {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),
        .alignment=alignof(void *),.owned_offsets=&owner_at,.owned_count=1,.element=record};
    XrtValuePlan *class_plan = NULL;
    STATUS(xrt_value_plan_new(fixture.billing, &class_spec, &class_plan), XRT_MANAGED_ARGUMENT);
    CHECK(!class_plan);

    int64_t value = 7;
    XrtManagedHeader *inner = NULL, *outer = NULL, *copied = NULL;
    XrtManagedOps *ops = NULL;
    OK(xrt_array_backing_i64_create(fixture.frame, 0, &fixture.types, &value, 1, 1));
    OK(xrt_managed_slot_borrow(fixture.frame, 0, &inner));
    STATUS(xrt_value_copy_empty(record, &inner, &copied), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_copy_empty(tuple, &inner, &copied), XRT_MANAGED_ARGUMENT);
    CHECK(!copied);
    OK(xrt_array_backing_inline_bind(fixture.billing, element, &ops));
    OK(xrt_array_backing_inline_create(fixture.frame, 1, ops, &inner, 1, 1));
    OK(xrt_managed_slot_borrow(fixture.frame, 1, &outer));
    OK(xrt_value_copy_empty(record, &outer, &copied));
    CHECK(copied == outer);
    xrt_value_drop(record, &copied);
    OK(xrt_value_copy_empty(tuple, &outer, &copied));
    CHECK(copied == outer);
    xrt_value_drop(tuple, &copied);
    CHECK(!copied);

    XrtPlace binding = {.frame=fixture.frame,.slot=1,.nulls=XRT_PLACE_NONNULL};
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    STATUS(xrt_array_backing_inline_nested_set(binding, 2, ops, 0, outer), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_array_backing_inline_nested_set(binding, 2, ops, -1, inner), XRT_MANAGED_BOUNDS);
    STATUS(xrt_array_backing_inline_nested_set(binding, 2, ops, 1, inner), XRT_MANAGED_BOUNDS);
    same_bill(&fixture, baseline);
    const int64_t replacement_value = 9;
    XrtManagedHeader *replacement = NULL, *after = NULL, *pending = NULL;
    OK(xrt_array_backing_i64_create(fixture.frame, 3, &fixture.types, &replacement_value, 1, 1));
    OK(xrt_managed_slot_borrow(fixture.frame, 3, &replacement));
    atomic_store(&fixture.audit.remaining, 0);
    OK(xrt_array_backing_inline_nested_set(binding, 2, ops, 0, replacement));
    OK(xrt_array_backing_inline_nested_set(binding, 2, ops, 0, replacement));
    OK(xrt_managed_slot_borrow(fixture.frame, 1, &after));
    CHECK(outer == after && xr_signed_rc_read(&replacement->references) == 2);
    OK(xrt_value_copy_empty(array, &outer, &copied));
    STATUS(xrt_array_backing_inline_nested_set(binding, 2, ops, 0, inner), XRT_MANAGED_OOM);
    after = NULL;
    OK(xrt_managed_slot_borrow(fixture.frame, 1, &after));
    OK(xrt_managed_slot_borrow(fixture.frame, 2, &pending));
    CHECK(after == outer && !pending && xr_signed_rc_read(&replacement->references) == 2);
    atomic_store(&fixture.audit.remaining, SIZE_MAX);
    OK(xrt_array_backing_inline_nested_set(binding, 2, ops, 0, inner));
    after = NULL;
    OK(xrt_managed_slot_borrow(fixture.frame, 1, &after));
    CHECK(after != copied && ((XrtArrayBacking *)after)->length == 1);
    const void *old_row = NULL, *new_row = NULL;
    OK(xrt_array_backing_inline_at((XrtArrayBacking *)copied, element, 0, &old_row));
    OK(xrt_array_backing_inline_at((XrtArrayBacking *)after, element, 0, &new_row));
    XrtManagedHeader *child = NULL;
    memcpy(&child, old_row, sizeof(child));
    CHECK(child == replacement);
    memcpy(&child, new_row, sizeof(child));
    CHECK(child == inner);
    xrt_value_drop(array, &copied);

    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(tuple);
    xrt_value_plan_drop(record);
    xrt_value_plan_drop(array);
    xrt_value_plan_drop(element);
    fixture_done(&fixture);
}

static void matrix_sum_owners(Fixture *fixture, XrtValuePlan *matrix, XrtManagedHeader *valid,
    XrtManagedHeader *wrong) {
    struct MatrixRecordSum {
        uint8_t tag;
        XrtManagedHeader *payload;
    };
    const size_t owner_at = 0, payload = offsetof(struct MatrixRecordSum, payload);
    const XrtValueSlotSpec record_field = {.type=matrix,.name="rows",.name_length=4};
    XrtValuePlan *record = new_plan(fixture, (XrtValuePlanSpec){.kind=XRT_VALUE_RECORD,
        .size=sizeof(void *),.alignment=alignof(void *),.owned_offsets=&owner_at,.owned_count=1,
        .fields=&record_field,.field_count=1});
    XrtValuePlan *string = reference(fixture, XRT_VALUE_STRING);
    const XrtValueSlotSpec record_fields[] = {{.type=string,.offset=payload},{.type=record,.offset=payload}};
    const XrtValueSlotSpec matrix_field = {.type=matrix,.offset=payload};
    const XrtValueSumVariantSpec record_variants[] = {{0,1},{1,1}};
    const XrtValueSumVariantSpec matrix_variants[] = {{0,0},{0,1}};
    const XrtValuePlanSpec sums[] = {
        {.kind=XRT_VALUE_SUM,.size=sizeof(struct MatrixRecordSum),.alignment=alignof(struct MatrixRecordSum),
            .dynamic_owners=true,.fields=record_fields,.field_count=2,.sum={0,1,payload,record_variants,2}},
        {.kind=XRT_VALUE_SUM,.size=sizeof(struct MatrixRecordSum),.alignment=alignof(struct MatrixRecordSum),
            .dynamic_owners=true,.fields=&matrix_field,.field_count=1,.sum={0,1,payload,matrix_variants,2}},
    };
    for (size_t i = 0; i < sizeof(sums) / sizeof(*sums); ++i) {
        XrtValuePlan *sum = new_plan(fixture, sums[i]);
        struct MatrixRecordSum rejected = {1,wrong}, retained = {1,valid}, copied = {0};
        int32_t wrong_refs = xr_signed_rc_read(&wrong->references);
        STATUS(xrt_value_copy_empty(sum, &rejected, &copied), XRT_MANAGED_ARGUMENT);
        STATUS(xrt_value_move_empty(sum, &rejected, &copied), XRT_MANAGED_ARGUMENT);
        STATUS(xrt_value_publish(sum, &rejected, fixture->billing), XRT_MANAGED_ARGUMENT);
        CHECK(!copied.payload && rejected.payload == wrong && xr_signed_rc_read(&wrong->references) == wrong_refs);
        OK(xrt_value_copy_empty(sum, &retained, &copied));
        CHECK(copied.tag == 1 && copied.payload == valid);
        xrt_value_drop(sum, &copied);
        xrt_value_plan_drop(sum);
    }
    xrt_value_plan_drop(string);
    xrt_value_plan_drop(record);
}

static void payloadless_array_replacement(void) {
    Fixture f;
    fixture_init(&f, SIZE_MAX, true);
    const XrtValueSumVariantSpec variants[257] = {{0,0}};
    XrtValuePlan *plan = new_plan(&f, (XrtValuePlanSpec){.kind=XRT_VALUE_SUM,
        .size=sizeof(uint16_t),.alignment=alignof(uint16_t),.sum={0,2,2,variants,257}});
    XrtManagedOps *ops = NULL;
    OK(xrt_array_backing_inline_bind(f.billing, plan, &ops));
    const uint16_t rows[] = {1, 256}, invalid = 257;
    OK(xrt_array_backing_inline_create(f.frame, 0, ops, rows, 2, 2));
    XrtPlace binding = {.frame=f.frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    XrtManagedHeader *original = NULL, *read = NULL;
    OK(xrt_managed_slot_borrow(f.frame, 0, &original));
    const void *first = NULL, *last = NULL;
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)original, plan, 0, &first));
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)original, plan, 1, &last));
    XrtBillingStats baseline = xrt_billing_owner_stats(f.billing);
    xrt_billing_owner_fail_after(f.billing, 0);
    STATUS(xrt_array_backing_inline_aggregate_set(binding, f.frame, 1, ops, plan, 0, &invalid), XRT_MANAGED_ARGUMENT);
    CHECK(*(const uint16_t *)first == 1);
    OK(xrt_array_backing_inline_aggregate_set(binding, f.frame, 1, ops, plan, 0, first));
    OK(xrt_array_backing_inline_aggregate_set(binding, f.frame, 1, ops, plan, 0, last));
    CHECK(*(const uint16_t *)first == 256);
    CHECK(xrt_managed_retain(original));
    STATUS(xrt_array_backing_inline_aggregate_set(binding, f.frame, 1, ops, plan, 0, rows), XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(f.billing, SIZE_MAX);
    same_bill(&f, baseline);
    OK(xrt_array_backing_inline_aggregate_set(binding, f.frame, 1, ops, plan, 0, rows));
    OK(xrt_managed_slot_borrow(f.frame, 0, &read));
    const void *updated = NULL;
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)read, plan, 0, &updated));
    CHECK(read != original && *(const uint16_t *)first == 256 && *(const uint16_t *)updated == 1);
    xrt_managed_drop(original);
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(plan);
    fixture_done(&f);
}

static void record_array_replacement_preserves_owners(void) {
    Fixture f;
    fixture_init(&f, SIZE_MAX, true);
    XrtValuePlan *plan = record_plan(&f);
    XrtManagedOps *ops = NULL;
    OK(xrt_array_backing_inline_bind(f.billing, plan, &ops));
    Record prior = {owned_string(&f,"before"), owned_string(&f,"retained"), 1};
    Record next = {owned_string(&f,"after"), owned_string(&f,"later"), 2};
    OK(xrt_array_backing_inline_create(f.frame, 0, ops, &prior, 1, 2));
    XrtPlace binding = {.frame=f.frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    XrtManagedHeader *original = NULL, *read = NULL, *temporary = NULL;
    OK(xrt_managed_slot_borrow(f.frame, 0, &original));
    XrtValuePlan *other_plan=record_plan(&f);
    STATUS(xrt_array_backing_inline_aggregate_set(binding, binding.frame, 1, ops, other_plan, 0, &next), XRT_MANAGED_ARGUMENT);
    xrt_value_plan_drop(other_plan);
    XrtBillingStats baseline = xrt_billing_owner_stats(f.billing);
    STATUS(xrt_array_backing_inline_aggregate_set(binding, binding.frame, 1, ops, plan, -1, &next), XRT_MANAGED_BOUNDS);
    STATUS(xrt_array_backing_inline_aggregate_set(binding, binding.frame, 1, ops, plan, 1, &next), XRT_MANAGED_BOUNDS);
    atomic_store(&next.right->references, INT32_MAX);
    STATUS(xrt_array_backing_inline_aggregate_set(binding, binding.frame, 1, ops, plan, 0, &next), XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&next.left->references)==1);
    atomic_store(&next.right->references, 1);
    OK(xrt_managed_slot_borrow(f.frame, 1, &temporary));
    CHECK(!temporary);
    same_bill(&f,baseline);

    xrt_billing_owner_fail_after(f.billing,0);
    OK(xrt_array_backing_inline_aggregate_set(binding, binding.frame, 1, ops, plan, 0, &next));
    xrt_billing_owner_fail_after(f.billing,SIZE_MAX);
    OK(xrt_managed_slot_borrow(f.frame, 0, &read));
    CHECK(read==original && ((const XrtArrayBacking *)read)->length==1);
    CHECK(xr_signed_rc_read(&prior.left->references)==1 && xr_signed_rc_read(&next.left->references)==2);
    CHECK(xrt_managed_retain(original));
    xrt_billing_owner_fail_after(f.billing,0);
    STATUS(xrt_array_backing_inline_aggregate_set(binding, binding.frame, 1, ops, plan, 0, &prior), XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(f.billing,SIZE_MAX);
    read=NULL;
    OK(xrt_managed_slot_borrow(f.frame, 0, &read));
    CHECK(read==original);
    OK(xrt_array_backing_inline_aggregate_set(binding, binding.frame, 1, ops, plan, 0, &prior));
    read=NULL;
    OK(xrt_managed_slot_borrow(f.frame, 0, &read));
    CHECK(read!=original);
    const void *old_row=NULL, *new_row=NULL;
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)original, plan, 0, &old_row));
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)read, plan, 0, &new_row));
    CHECK(((const Record *)old_row)->number==2 && ((const Record *)new_row)->number==1);
    xrt_managed_drop(original);
    xrt_value_drop(plan,&prior);
    xrt_value_drop(plan,&next);
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(plan);
    fixture_done(&f);
}

static void nested_matrix_keeps_exact_backing(XrtValueKind kind) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX, true);
    XrtValuePlan *row_plan = reference(&fixture, kind);
    XrtValuePlan *integer_row = reference(&fixture, XRT_VALUE_ARRAY_I64);
    const size_t owner_at = 0;
    XrtValuePlanSpec outer_spec = {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(void *),
        .alignment=alignof(void *),.owned_offsets=&owner_at,.owned_count=1,.element=row_plan};
    XrtValuePlan *matrix = new_plan(&fixture, outer_spec);
    outer_spec.element = matrix;
    XrtValuePlan *nested = new_plan(&fixture, outer_spec);
    XrtManagedOps *rows = NULL, *integers = NULL;
    OK(xrt_array_backing_inline_bind(fixture.billing, row_plan, &rows));
    OK(xrt_array_backing_inline_bind(fixture.billing, integer_row, &integers));

    const double value = -0.0;
    const int64_t other = 0;
    const uint8_t bit = 1;
    if (kind == XRT_VALUE_ARRAY_STRING) {
        XrtManagedHeader *text = NULL;
        OK(xrt_string_backing_create(fixture.frame, 1, &fixture.types, "row", 3, 3));
        OK(xrt_managed_slot_borrow(fixture.frame, 1, &text));
        XrtStringBacking *items[] = {(XrtStringBacking *)text};
        OK(xrt_array_backing_string_create(fixture.frame, 0, &fixture.types, items, 1, 1));
        OK(xrt_managed_slot_drop(fixture.frame, 1));
        OK(xrt_array_backing_i64_create(fixture.frame, 1, &fixture.types, &other, 1, 1));
    } else if (kind == XRT_VALUE_ARRAY_U8) {
        OK(xrt_array_backing_u8_create(fixture.frame, 0, &fixture.types, &bit, 1, 1));
        OK(xrt_array_backing_bool_create(fixture.frame, 1, &fixture.types, &bit, 1, 1));
    } else if (kind == XRT_VALUE_ARRAY_BOOL) {
        OK(xrt_array_backing_bool_create(fixture.frame, 0, &fixture.types, &bit, 1, 1));
        OK(xrt_array_backing_u8_create(fixture.frame, 1, &fixture.types, &bit, 1, 1));
    } else {
        OK(xrt_array_backing_f64_create(fixture.frame, 0, &fixture.types, &value, 1, 1));
        OK(xrt_array_backing_i64_create(fixture.frame, 1, &fixture.types, &other, 1, 1));
    }
    XrtManagedHeader *row = NULL, *wrong_row = NULL, *stored = NULL;
    OK(xrt_managed_slot_borrow(fixture.frame, 0, &row));
    OK(xrt_managed_slot_borrow(fixture.frame, 1, &wrong_row));
    const XrtValueSlotSpec position = {.type=row_plan};
    XrtValuePlan *tuple = new_plan(&fixture, (XrtValuePlanSpec){.kind=XRT_VALUE_TUPLE,
        .size=sizeof(void *),.alignment=alignof(void *),.owned_offsets=&owner_at,.owned_count=1,
        .fields=&position,.field_count=1});
    XrtManagedHeader *copied_row = NULL;
    STATUS(xrt_value_copy_empty(tuple, &wrong_row, &copied_row), XRT_MANAGED_ARGUMENT);
    CHECK(!copied_row && xr_signed_rc_read(&wrong_row->references) == 1);
    OK(xrt_value_copy_empty(tuple, &row, &copied_row));
    CHECK(copied_row == row && xr_signed_rc_read(&row->references) == 2);
    xrt_value_drop(tuple, &copied_row);
    CHECK(!copied_row);
    xrt_value_plan_drop(tuple);

    XrtManagedHeader *mixed[] = {row, wrong_row};
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    STATUS(xrt_array_backing_inline_create(fixture.frame, 2, rows, mixed, 2, 2), XRT_MANAGED_ARGUMENT);
    OK(xrt_managed_slot_borrow(fixture.frame, 2, &stored));
    CHECK(!stored && xr_signed_rc_read(&row->references) == 1 && xr_signed_rc_read(&wrong_row->references) == 1);
    same_bill(&fixture, baseline);
    OK(xrt_array_backing_inline_create(fixture.frame, 2, rows, &row, 1, 2));
    OK(xrt_managed_slot_borrow(fixture.frame, 2, &stored));
    const XrtPlace binding = {.frame=fixture.frame,.slot=2,.nulls=XRT_PLACE_NONNULL};
    baseline = xrt_billing_owner_stats(fixture.billing);
    STATUS(xrt_array_backing_inline_aggregate_append(binding, fixture.frame, 3, rows, row_plan, &wrong_row), XRT_MANAGED_ARGUMENT);
    XrtManagedHeader *current = NULL, *temporary = NULL;
    OK(xrt_managed_slot_borrow(fixture.frame, 2, &current));
    OK(xrt_managed_slot_borrow(fixture.frame, 3, &temporary));
    CHECK(!temporary && current == stored && ((const XrtArrayBacking *)current)->length == 1 &&
        xr_signed_rc_read(&wrong_row->references) == 1);
    same_bill(&fixture, baseline);
    OK(xrt_array_backing_inline_aggregate_append(binding, fixture.frame, 3, rows, row_plan, &row));
    CHECK(((const XrtArrayBacking *)current)->length == 2);

    if (kind == XRT_VALUE_ARRAY_BOOL || kind == XRT_VALUE_ARRAY_U8) {
        OK(xrt_managed_slot_drop(fixture.frame, 1));
        wrong_row = NULL;
        OK(xrt_array_backing_i64_create(fixture.frame, 1, &fixture.types, &other, 1, 1));
        OK(xrt_managed_slot_borrow(fixture.frame, 1, &wrong_row));
    }
    OK(xrt_array_backing_inline_create(fixture.frame, 3, integers, &wrong_row, 1, 1));
    XrtManagedHeader *wrong_outer = NULL, *copied = NULL;
    OK(xrt_managed_slot_borrow(fixture.frame, 3, &wrong_outer));
    XrtManagedHeader *wrong_source = wrong_outer;
    const int32_t wrong_refs = xr_signed_rc_read(&wrong_outer->references);
    const void *borrowed = NULL;
    STATUS(xrt_array_backing_inline_at((const XrtArrayBacking *)wrong_outer, row_plan, 0, &borrowed),
        XRT_MANAGED_ARGUMENT);
    CHECK(!borrowed);
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)current, row_plan, 0, &borrowed));
    CHECK(*(XrtManagedHeader *const *)borrowed == row);
    STATUS(xrt_value_copy_empty(matrix, &wrong_outer, &copied), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_move_empty(matrix, &wrong_source, &copied), XRT_MANAGED_ARGUMENT);
    STATUS(xrt_value_publish(matrix, &wrong_outer, fixture.billing), XRT_MANAGED_ARGUMENT);
    CHECK(!copied && wrong_source == wrong_outer && xr_signed_rc_read(&wrong_outer->references) == wrong_refs);
    OK(xrt_value_copy_empty(matrix, &current, &copied));
    CHECK(copied == current);
    xrt_value_drop(matrix, &copied);
    matrix_sum_owners(&fixture, matrix, current, wrong_outer);

    OK(xrt_managed_slot_drop(fixture.frame, 0));
    OK(xrt_managed_slot_drop(fixture.frame, 1));
    XrtManagedOps *matrices = NULL;
    OK(xrt_array_backing_inline_bind(fixture.billing, matrix, &matrices));
    const XrtPlace nested_binding = {.frame=fixture.frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    const XrtManagedHeader *const matrix_inputs[] = {current, wrong_outer};
    baseline = xrt_billing_owner_stats(fixture.billing);
    STATUS(xrt_array_backing_inline_create(fixture.frame, 0, matrices, matrix_inputs, 2, 2), XRT_MANAGED_ARGUMENT);
    XrtManagedHeader *tree = NULL;
    OK(xrt_managed_slot_borrow(fixture.frame, 0, &tree));
    CHECK(!tree && xr_signed_rc_read(&wrong_outer->references) == wrong_refs);
    same_bill(&fixture, baseline);
    OK(xrt_array_backing_inline_create(fixture.frame, 0, matrices, &current, 1, 2));
    OK(xrt_managed_slot_borrow(fixture.frame, 0, &tree));
    baseline = xrt_billing_owner_stats(fixture.billing);
    STATUS(xrt_array_backing_inline_aggregate_append(nested_binding, fixture.frame, 1, matrices, matrix, &wrong_outer),
        XRT_MANAGED_ARGUMENT);
    OK(xrt_managed_slot_borrow(fixture.frame, 1, &temporary));
    CHECK(!temporary && ((const XrtArrayBacking *)tree)->length == 1 &&
        xr_signed_rc_read(&wrong_outer->references) == wrong_refs);
    same_bill(&fixture, baseline);
    OK(xrt_array_backing_inline_aggregate_append(nested_binding, fixture.frame, 1, matrices, matrix, &current));
    CHECK(((const XrtArrayBacking *)tree)->length == 2);
    OK(xrt_value_copy_empty(nested, &tree, &copied));
    CHECK(copied == tree);
    xrt_value_drop(nested, &copied);
    xrt_managed_ops_drop(matrices);
    xrt_value_plan_drop(nested);
    xrt_managed_ops_drop(integers);
    xrt_managed_ops_drop(rows);
    xrt_value_plan_drop(matrix);
    xrt_value_plan_drop(integer_row);
    xrt_value_plan_drop(row_plan);
    fixture_done(&fixture);
}

static void string_map_constructor_tuple(void) {
    typedef struct OptionalMap { uint8_t tag; XrtManagedHeader *owner; } OptionalMap;
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX, true);
    const size_t owner_offset = offsetof(OptionalMap, owner);
    XrtValuePlan *map = reference(&fixture, XRT_VALUE_MAP_STRING_STRING);
    XrtValuePlan *optional = new_plan(&fixture, (XrtValuePlanSpec){
        .kind=XRT_VALUE_NULLABLE,.size=sizeof(OptionalMap),.alignment=alignof(OptionalMap),
        .owned_offsets=&owner_offset,.owned_count=1,
        .nullable={offsetof(OptionalMap, tag),owner_offset,map}});
    const XrtValueSlotSpec field = {.type=optional};
    XrtValuePlan *tuple = new_plan(&fixture, (XrtValuePlanSpec){
        .kind=XRT_VALUE_TUPLE,.size=sizeof(OptionalMap),.alignment=alignof(OptionalMap),
        .owned_offsets=&owner_offset,.owned_count=1,.fields=&field,.field_count=1});
    XrtManagedOps *ops = NULL;
    OK(xrt_map_string_value_ops(fixture.billing, &ops));
    OK(xrt_map_string_create(fixture.frame, 0, ops, NULL, NULL, 0));
    OK(xrt_map_backing_create(fixture.frame, 1, &fixture.types, NULL, NULL, 0));
    OptionalMap actual = {.tag=1}, wrong = {.tag=1}, empty = {0}, copied = {0};
    OK(xrt_managed_slot_borrow(fixture.frame, 0, &actual.owner));
    OK(xrt_managed_slot_borrow(fixture.frame, 1, &wrong.owner));
    STATUS(xrt_value_copy_empty(tuple, &wrong, &copied), XRT_MANAGED_ARGUMENT);
    CHECK(!copied.tag && !copied.owner && xr_signed_rc_read(&wrong.owner->references) == 1);
    wrong.tag = 0;
    STATUS(xrt_value_copy_empty(tuple, &wrong, &copied), XRT_MANAGED_ARGUMENT);
    CHECK(!copied.tag && !copied.owner);
    OK(xrt_value_copy_empty(tuple, &empty, &copied));
    CHECK(!copied.tag && !copied.owner);
    OK(xrt_value_copy_empty(tuple, &actual, &copied));
    CHECK(copied.tag == 1 && copied.owner == actual.owner);
    OK(xrt_managed_slot_drop(fixture.frame, 0));
    CHECK(xrt_map_string_value_matches(copied.owner) && xr_signed_rc_read(&copied.owner->references) == 1);
    xrt_value_drop(tuple, &copied);
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(tuple);
    xrt_value_plan_drop(optional);
    xrt_value_plan_drop(map);
    fixture_done(&fixture);
}

int main(void) {
    raw_image_retirement(); raw_image_failures();
    empty_record_storage(); explicit_record_alignment();
    inline_frame_replacement();
    inline_owners(); retain_failure_and_alias(); nullable_values(); nullable_array_elements();
    typed_metadata_and_code(); function_shape_admission();
    failures_and_admission(); deep_metadata();
    dynamic_sum_admission(); dynamic_sum_values(); optional_dynamic_sum(); nested_dynamic_sums(); dynamic_sum_image();
    record_with_task_array();
    record_with_string_array_enum();
    record_with_callback_enum();
    tls_context_image();
    json_scalar_image(); path_segment_array_image(); nested_array_aggregate_fields();
    record_array_replacement_preserves_owners();
    payloadless_array_replacement();
    nested_matrix_keeps_exact_backing(XRT_VALUE_ARRAY_U8);
    nested_matrix_keeps_exact_backing(XRT_VALUE_ARRAY_F64);
    nested_matrix_keeps_exact_backing(XRT_VALUE_ARRAY_BOOL);
    nested_matrix_keeps_exact_backing(XRT_VALUE_ARRAY_STRING);
    scalar_field_exclusivity();
    bool_map_named_record_fields();
    replace_string_map_class_field();
    string_map_constructor_tuple();
    puts("immutable ValuePlan and inline ownership kernel passed");
    return 0;
}
