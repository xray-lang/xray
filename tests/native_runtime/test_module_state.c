/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_module_state.c - Real fixed values, snapshots and atomic State publication
 */
#include "runtime/native/xnative_module_state.h"
#include "runtime/native/xnative_channel.h"
#include "runtime/native/xnative_capture_backing.h"
#include "runtime/native/xnative_array_ops.h"
#include "runtime/native/xnative_map_backing.h"
#include "xray_native_values.h"
#include "xray_native_function.h"
#include "base/xmalloc.h"
#include "base/xsigned_rc.h"
#include "os/os_thread.h"
#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)
#define BAD(c) CHECK((c) == XRT_MANAGED_ARGUMENT)
typedef struct MaybeString { uint8_t tag; XrtManagedHeader *value; } MaybeString;
typedef struct Pair { XrtManagedHeader *left; MaybeString right; int64_t score; } Pair;
_Static_assert(sizeof(Pair) == 32 && offsetof(Pair, right.value) == 16, "typed C uses the shared inline layout");
static const size_t owned[] = {0,0,0,0,0,0,8,0,16,8,24,0,0};
static const XrtValueImageSlot fields[] = {{1,0,0,0,4},{10,0,8,4,5},{2,0,24,9,5},{2,0,0,0,0},{2,0,8,0,0}};
static const XrtValueImageType types[] = {
    {.kind=XRT_VALUE_STRING,.size=8,.alignment=8,.owned_count=1},
    {.kind=XRT_VALUE_I64,.size=8,.alignment=8},
    {.kind=XRT_VALUE_BOOL,.size=1,.alignment=1},
    {.kind=XRT_VALUE_RUNE,.size=8,.alignment=8},
    {.kind=XRT_VALUE_ARRAY_I64,.size=8,.alignment=8,.first_owned=1,.owned_count=1},
    {.kind=XRT_VALUE_ARRAY_STRING,.size=8,.alignment=8,.first_owned=2,.owned_count=1},
    {.kind=XRT_VALUE_ARRAY_U8,.size=8,.alignment=8,.first_owned=3,.owned_count=1},
    {.kind=XRT_VALUE_ARRAY_U64,.size=8,.alignment=8,.first_owned=4,.owned_count=1},
    {.kind=XRT_VALUE_MAP_STRING_I64,.size=8,.alignment=8,.first_owned=5,.owned_count=1},
    {.kind=XRT_VALUE_NULLABLE,.size=16,.alignment=8,.first_owned=6,.owned_count=1,
        .nullable_element=1,.nullable_payload=8},
    {.kind=XRT_VALUE_RECORD,.size=32,.alignment=8,.first_owned=7,.owned_count=2,.field_count=3},
    {.kind=XRT_VALUE_NULLABLE,.size=40,.alignment=8,.first_owned=9,.owned_count=2,
        .nullable_element=11,.nullable_payload=8},
    {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
    {.kind=XRT_VALUE_NULLABLE,.size=2,.alignment=1,.nullable_element=13,.nullable_payload=1},
    {.kind=XRT_VALUE_U8,.size=1,.alignment=1},
    {.kind=XRT_VALUE_FIXED_INT,.size=3,.alignment=1,.count=3,.element=15},
    {.kind=XRT_VALUE_TUPLE,.size=16,.alignment=8,.first_field=3,.field_count=2},
    {.kind=XRT_VALUE_SENDER_I64,.size=sizeof(void *),.alignment=alignof(void *),.first_owned=11,.owned_count=1},
    {.kind=XRT_VALUE_RECEIVER_I64,.size=sizeof(void *),.alignment=alignof(void *),.first_owned=12,.owned_count=1},
    {.kind=XRT_VALUE_NULLABLE,.size=16,.alignment=8,.nullable_element=2,.nullable_payload=8}
};
static const XrtValueImage image = {types,sizeof(types)/sizeof(types[0]),fields,5,NULL,0,owned,13,"leftrightscore",14,NULL,0};
typedef struct Audit {
    size_t leases, bytes, blocks, calls, observed, fail_at;
    void (*before_allocate)(void *);
    void *allocate_context;
    void *watched[2];
    const Pair *payload;
    Pair expected;
    XrtModuleRef *reference;
    XrtModuleState **state;
    XrtModuleRef *retiring_reference;
    XrtModuleState *retiring_state;
    size_t retirement_checks;
    void *function_watched;
    const XrtFunction *function_payload;
    XrtFunction function_expected;
    XrtModuleRef *function_reference;
    XrtModuleState *function_state;
    size_t function_checks;
} Audit;
static bool provider_retain(void *context) { ++((Audit *)context)->leases; return true; }
static void provider_drop(void *context) { CHECK(((Audit *)context)->leases); --((Audit *)context)->leases; }
static void *provider_allocate(void *context, size_t bytes) {
    Audit *a = context;
    if (++a->calls == a->fail_at) return NULL;
    if (a->before_allocate) a->before_allocate(a->allocate_context);
    void *memory = xr_malloc(bytes);
    if (memory) { a->bytes += bytes; ++a->blocks; }
    return memory;
}
static void provider_free(void *context, void *memory, size_t bytes) {
    Audit *a = context;
    if (memory == a->function_watched) {
        CHECK(a->function_payload->entry == a->function_expected.entry &&
            a->function_payload->environment == a->function_expected.environment &&
            a->function_payload->owner == a->function_expected.owner);
        BAD(xrt_module_replace(a->function_reference,&a->function_expected));
        const void *unchanged = a;
        BAD(xrt_module_borrow(a->function_reference,&unchanged)); CHECK(unchanged == a);
        xrt_module_state_clear(a->function_state);
        CHECK(a->function_payload->owner == a->function_expected.owner);
        ++a->function_checks; a->function_watched = NULL;
    }
    if (a->retiring_reference) {
        const void *unchanged = a;
        BAD(xrt_module_borrow(a->retiring_reference,&unchanged)); CHECK(unchanged == a);
        XrtModuleState *state_owner = a->retiring_state;
        xrt_module_state_drop(&state_owner); CHECK(state_owner == a->retiring_state);
        XrtModuleAccess access;
        XrtManagedStatus cached = xrt_module_access(a->retiring_state,0,&access);
        CHECK(cached == XRT_MANAGED_OK || cached == XRT_MANAGED_ARGUMENT);
        ++a->retirement_checks;
        if (memory == a->retiring_state) a->retiring_reference = NULL;
    }
    if (memory == a->watched[0] || memory == a->watched[1]) {
        CHECK(a->payload->left == a->expected.left && a->payload->right.value == a->expected.right.value &&
            a->payload->right.tag == a->expected.right.tag && a->payload->score == a->expected.score);
        BAD(xrt_module_replace(a->reference, &a->expected));
        xrt_module_state_clear(*a->state);
        CHECK(a->payload->score == a->expected.score);
        ++a->observed;
    }
    CHECK(a->bytes >= bytes && a->blocks); a->bytes -= bytes; --a->blocks;
    xr_free(memory);
}
static XrtBillingOwner *billing_new(Audit *audit, size_t limit) {
    XrtManagedAllocator allocator = {audit,provider_allocate,provider_free,{audit,provider_retain,provider_drop}};
    XrtBillingOwner *billing = NULL; OK(xrt_billing_owner_new(&allocator,limit,&billing)); return billing;
}
static void same_bill(XrtBillingOwner *billing, XrtBillingStats before) {
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
}
static XrtModuleLayout *layout_new(XrtBillingOwner *billing, const uint32_t *ids, uint32_t count, bool mutable) {
    XrtModuleSlotSpec slots[20]; CHECK(count <= 20);
    size_t end = 0, alignment = 1;
    for (uint32_t i = 0; i < count; ++i) {
        const XrtValueImageType *type = &types[ids[i] - 1];
        end = (end + type->alignment - 1) & ~(type->alignment - 1);
        slots[i] = (XrtModuleSlotSpec){0,ids[i],mutable ? XRT_MODULE_SLOT_MUTABLE : 0,end,type->size,type->alignment};
        end += type->size; if (type->alignment > alignment) alignment = type->alignment;
    }
    end = (end + alignment - 1) & ~(alignment - 1);
    XrtModuleSpec module = {0};
    XrtModuleLayoutSpec spec = {&image,&module,1,NULL,0,count ? slots : NULL,count,end,alignment};
    XrtModuleLayout *layout = NULL; OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    return layout;
}
static XrtManagedHeader *borrow(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *value = NULL; OK(xrt_managed_slot_borrow(frame,slot,&value)); CHECK(value); return value;
}
static bool empty_slot(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *value=NULL; OK(xrt_managed_slot_borrow(frame,slot,&value)); return !value;
}
static void atomic_channel_pair(void) {
    Audit audit = {0};
    XrtBillingOwner *billing = billing_new(&audit, SIZE_MAX);
    XrtModuleLayout *layout = layout_new(billing, (uint32_t[]){18,19}, 2, false);
    XrtModuleState *state = NULL;
    XrtChannelTypes endpoints = {0};
    XrtChannelPair pair = {0};
    const XrtValuePlan *element = NULL;
    OK(xrt_module_layout_plan(layout, 2, &element));
    OK(xrt_module_state_new(layout, billing, &state));
    OK(xrt_channel_types_init(billing, &endpoints));
    OK(xrt_channel_new(&endpoints, (XrtValuePlan *)element, 1, 0, &pair));
    OK(xrt_module_begin(state, 0));
    XrtManagedHeader *values[] = {pair.sender, pair.sender};
    BAD(xrt_module_initialize_channel_i64_pair(state, 0, values, sizeof(values)));
    XrtModuleRef *tx = NULL, *rx = NULL;
    BAD(xrt_module_reference(state, 0, &tx));
    BAD(xrt_module_reference(state, 1, &rx));
    BAD(xrt_module_ready(state, 0));
    BAD(xrt_module_initialize(state, 1, &pair.sender));
    values[1] = pair.receiver;
    BAD(xrt_module_initialize_channel_i64_pair(state, 0, values, sizeof(void *)));
    OK(xrt_module_initialize_channel_i64_pair(state, 0, values, sizeof(values)));
    BAD(xrt_module_initialize_channel_i64_pair(state, 0, values, sizeof(values)));
    OK(xrt_module_ready(state, 0));
    xrt_managed_drop(pair.sender);
    xrt_managed_drop(pair.receiver);
    pair = (XrtChannelPair){0};
    OK(xrt_module_reference(state, 0, &tx));
    OK(xrt_module_reference(state, 1, &rx));
    OK(xrt_module_copy(tx, &pair.sender));
    OK(xrt_module_copy(rx, &pair.receiver));
    xrt_module_state_drop(&state);
    XrtChannelResult result;
    int64_t input = INT64_MIN, output = 0;
    OK(xrt_channel_try_send(pair.sender, element, &input, &result)); CHECK(result == XRT_CHANNEL_SENT);
    OK(xrt_channel_try_recv(pair.receiver, element, &output, &result)); CHECK(result == XRT_CHANNEL_VALUE && output == input);
    xrt_managed_drop(pair.sender);
    xrt_managed_drop(pair.receiver);
    xrt_channel_types_drop(&endpoints);
    xrt_module_layout_drop(&layout);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.blocks && !audit.bytes);
}
typedef struct ExternalBusy {
    XrtModuleRef *reference;
    bool *busy;
} ExternalBusy;

static void *external_busy_of(void *context) {
    ExternalBusy *probe = context;
    XrtExternalOwner owner = {0};
    OK(xrt_module_external_owner(probe->reference, 0, &owner));
    probe->busy = owner.busy;
    return NULL;
}

typedef struct GroupRead {
    XrtModuleState *view;
    _Atomic(bool) preparing;
    _Atomic(unsigned) checked;
} GroupRead;

typedef struct GroupReader {
    GroupRead *read;
    unsigned first_slot;
} GroupReader;

static void expose_pending_group(void *context) {
    GroupRead *read = context;
    atomic_store_explicit(&read->preparing, true, memory_order_release);
    while (atomic_load_explicit(&read->checked, memory_order_acquire) != 2) xr_thread_yield();
}

static void *read_published_group(void *context) {
    GroupReader *reader = context;
    GroupRead *read = reader->read;
    while (!atomic_load_explicit(&read->preparing, memory_order_acquire)) xr_thread_yield();
    XrtModuleAccess slots[2];
    for (unsigned i = 0; i < 2; ++i) {
        OK(xrt_module_access(read->view, i, slots + i));
        CHECK(!xrt_module_reference_ready(slots[i].reference));
    }

    XrtModuleRef *prior = NULL;
    const void *payload = NULL;
    OK(xrt_module_reference(read->view, 2, &prior));
    OK(xrt_module_borrow(prior, &payload));
    CHECK(*(const int64_t *)payload == 37);
    atomic_fetch_add_explicit(&read->checked, 1, memory_order_release);

    while (!xrt_module_reference_ready(slots[reader->first_slot].reference)) xr_thread_yield();
    CHECK(xrt_module_reference_ready(slots[1 - reader->first_slot].reference));
    CHECK(*(const int64_t *)slots[0].payload == 42 && *(const int64_t *)slots[1].payload == -17);
    return NULL;
}

static void atomic_i64_group_span(void) {
    Audit audit = {0};
    XrtBillingOwner *billing = billing_new(&audit, SIZE_MAX);
    XrtModuleLayout *layout = layout_new(billing, (uint32_t[]){2, 2, 2}, 3, false);
    XrtModuleState *state = NULL;
    OK(xrt_module_state_new(layout, billing, &state));
    OK(xrt_module_begin(state, 0));
    const int64_t sentinel = 37;
    OK(xrt_module_initialize(state, 2, &sentinel));
    struct Group { int64_t first, second; } group = {42, -17};
    _Static_assert(sizeof(group) == 2 * sizeof(int64_t), "I64 group has contiguous object bytes");
    _Static_assert(offsetof(struct Group, second) == sizeof(int64_t), "the second field follows the first");
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    BAD(xrt_module_initialize_i64_group(state, 0, 2, &group, sizeof(group) - 1));
    BAD(xrt_module_initialize_i64_group(state, 0, 2, &group, sizeof(group) + 1));
    XrtModuleRef *first = NULL, *second = NULL;
    BAD(xrt_module_reference(state, 0, &first));
    BAD(xrt_module_reference(state, 1, &second));
    CHECK(!first && !second);
    same_bill(billing, before);

    audit.fail_at = audit.calls + 1;
    CHECK(xrt_module_initialize_i64_group(state, 0, 2, &group, sizeof(group)) == XRT_MANAGED_OOM);
    CHECK(audit.calls == audit.fail_at);
    same_bill(billing, before);
    CHECK(xrt_billing_owner_stats(billing).allocations == before.allocations);
    BAD(xrt_module_reference(state, 0, &first));
    BAD(xrt_module_reference(state, 1, &second));
    CHECK(!first && !second);
    XrtModuleRef *published = NULL;
    int64_t observed = 0;
    OK(xrt_module_reference(state, 2, &published));
    OK(xrt_module_copy(published, &observed));
    CHECK(observed == sentinel);
    BAD(xrt_module_ready(state, 0));

    GroupRead read = {.view=xrt_module_worker_view(state)};
    atomic_init(&read.preparing, false);
    atomic_init(&read.checked, 0);
    audit.before_allocate = expose_pending_group;
    audit.allocate_context = &read;
    xr_thread_t workers[2];
    GroupReader readers[] = {{&read, 0}, {&read, 1}};
    for (unsigned i = 0; i < 2; ++i) CHECK(xr_thread_create(workers + i, read_published_group, readers + i));
    OK(xrt_module_initialize_i64_group(state, 0, 2, &group, sizeof(group)));
    for (unsigned i = 0; i < 2; ++i) CHECK(xr_thread_join(workers[i], NULL) == 0);
    audit.before_allocate = NULL;
    OK(xrt_module_ready(state, 0));
    OK(xrt_module_reference(state, 0, &first));
    OK(xrt_module_reference(state, 1, &second));
    int64_t first_value = 0, second_value = 0;
    OK(xrt_module_copy(first, &first_value));
    OK(xrt_module_copy(second, &second_value));
    CHECK(first_value == group.first && second_value == group.second);
    XrtModuleState *view = xrt_module_worker_view(state);
    CHECK(view && view != state && xrt_module_worker_view(view) == view);
    XrtModuleRef *borrowed = NULL;
    OK(xrt_module_reference(view, 0, &borrowed));
    CHECK(borrowed == first);
    BAD(xrt_module_replace(borrowed, &sentinel));
    BAD(xrt_module_initialize(view, 0, &sentinel));
    xrt_module_state_clear(view);
    xrt_module_state_drop(&view);
    CHECK(view && xrt_module_state_read_only(view));
    OK(xrt_module_copy(borrowed, &first_value));
    CHECK(first_value == group.first);
    xrt_module_state_clear(state);
    CHECK(!xrt_module_reference_ready(first) && !xrt_module_reference_ready(second));
    xrt_module_state_drop(&state);
    xrt_module_layout_drop(&layout);
    CHECK(audit.blocks == 1);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.bytes && !audit.blocks);
    puts("I64 State group staging allocation failure left no publication and allowed retry");
}
static void mixed_scalar_group(void) {
    Audit audit = {0};
    XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtModuleLayout *layout = layout_new(billing,(uint32_t[]){3,2,3},3,false);
    XrtModuleState *state = NULL;
    OK(xrt_module_state_new(layout,billing,&state));
    OK(xrt_module_begin(state,0));
    struct { uint8_t flag; int64_t number; uint8_t last; } tuple = {1,INT64_MIN,2};
    BAD(xrt_module_initialize_scalar_group(state,0,3,&tuple,sizeof(tuple)));
    tuple.last = 0;
    BAD(xrt_module_initialize_i64_group(state,0,3,&tuple,sizeof(tuple)));
    BAD(xrt_module_initialize_scalar_group(state,0,3,&tuple,sizeof(tuple)-1));
    audit.fail_at = audit.calls + 1;
    CHECK(xrt_module_initialize_scalar_group(state,0,3,&tuple,sizeof(tuple)) == XRT_MANAGED_OOM);
    XrtModuleRef *ref = NULL;
    for (uint32_t n = 0; n < 3; ++n) BAD(xrt_module_reference(state,n,&ref));
    OK(xrt_module_initialize_scalar_group(state,0,3,&tuple,sizeof(tuple)));
    OK(xrt_module_ready(state,0));
    uint8_t bit = 0;
    int64_t number = 0;
    OK(xrt_module_reference(state,0,&ref)); OK(xrt_module_copy(ref,&bit)); CHECK(bit == 1);
    ref = NULL;
    OK(xrt_module_reference(state,1,&ref)); OK(xrt_module_copy(ref,&number)); CHECK(number == INT64_MIN);
    ref = NULL;
    OK(xrt_module_reference(state,2,&ref)); OK(xrt_module_copy(ref,&bit)); CHECK(bit == 0);
    xrt_module_state_drop(&state);
    xrt_module_layout_drop(&layout);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.bytes && !audit.blocks && !audit.leases);
}
static void optional_scalar_group(void) {
    typedef struct MaybeI64 { uint8_t tag; int64_t value; } MaybeI64;
    struct { uint8_t flag; MaybeI64 present, absent; } tuple = {1,{1,INT64_MIN},{2,17}};
    Audit audit = {0};
    XrtBillingOwner *billing = billing_new(&audit, SIZE_MAX);
    XrtModuleLayout *layout = layout_new(billing, (uint32_t[]){3,20,20}, 3, false);
    XrtModuleState *state = NULL;
    OK(xrt_module_state_new(layout, billing, &state));
    OK(xrt_module_begin(state, 0));
    XrtBillingStats prior = xrt_billing_owner_stats(billing);
    BAD(xrt_module_initialize_scalar_group(state, 0, 3, &tuple, sizeof(tuple)));
    tuple.absent.tag = 0;
    BAD(xrt_module_initialize_scalar_group(state, 0, 3, &tuple, sizeof(tuple)-1));
    audit.fail_at = audit.calls + 1;
    CHECK(xrt_module_initialize_scalar_group(state, 0, 3, &tuple, sizeof(tuple)) == XRT_MANAGED_OOM);
    same_bill(billing, prior);
    XrtModuleRef *ref = NULL;
    for (uint32_t n = 0; n < 3; ++n) BAD(xrt_module_reference(state, n, &ref));
    BAD(xrt_module_ready(state, 0));
    OK(xrt_module_initialize_scalar_group(state, 0, 3, &tuple, sizeof(tuple)));
    OK(xrt_module_ready(state, 0));
    uint8_t flag = 0;
    MaybeI64 present = {0}, absent = {1,-1};
    OK(xrt_module_reference(state, 0, &ref));
    OK(xrt_module_copy(ref, &flag));
    ref = NULL;
    OK(xrt_module_reference(state, 1, &ref));
    OK(xrt_module_copy(ref, &present));
    ref = NULL;
    OK(xrt_module_reference(state, 2, &ref));
    OK(xrt_module_copy(ref, &absent));
    CHECK(flag == 1 && present.tag == 1 && present.value == INT64_MIN && !absent.tag && !absent.value);
    xrt_module_state_drop(&state);
    xrt_module_layout_drop(&layout);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.bytes && !audit.blocks && !audit.leases);
}
static void atomic_record(void) {
    Audit meta = {0}, values = {0};
    XrtBillingOwner *mb = billing_new(&meta,SIZE_MAX), *vb = billing_new(&values,SIZE_MAX);
    XrtModuleLayout *layout = layout_new(mb,(uint32_t[]){11},1,true);
    XrtModuleLayoutView view; OK(xrt_module_layout_view(layout,&view));
    CHECK(view.slots[0].type == 11 && view.slots[0].size == sizeof(Pair));
    const XrtValuePlan *plan = NULL; OK(xrt_module_layout_plan(layout,11,&plan));
    XrtValuePlanSpec ps; OK(xrt_value_plan_view(plan,&ps)); CHECK(ps.owned_count == 2);
    XrtModuleState *state = NULL; OK(xrt_module_state_new(layout,vb,&state));
    xrt_module_layout_drop(&layout); xrt_billing_owner_drop(mb); mb = NULL;
    CHECK(meta.leases == 1 && meta.blocks);
    XrtBackingTypes setup = {0}; OK(xrt_backing_types_init(vb,&setup));
    XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(vb,&root)); OK(xrt_managed_frame_enter(root,4,&frame));
    for (size_t i = 0; i < 4; ++i) OK(xrt_string_backing_create(frame,i,&setup,"same",4,0));
    Pair old = {borrow(frame,0),{1,borrow(frame,1)},17};
    XrtModuleRef *reference = NULL;
    BAD(xrt_module_construct(state,0,&old,&reference));
    OK(xrt_module_begin(state,0)); OK(xrt_module_construct(state,0,&old,&reference));
    BAD(xrt_module_ready(state,0)); OK(xrt_module_publish(reference)); OK(xrt_module_ready(state,0));
    OK(xrt_managed_slot_drop(frame,0)); OK(xrt_managed_slot_drop(frame,1));
    const void *payload = NULL; OK(xrt_module_borrow(reference,&payload));
    CHECK(atomic_load(&old.left->references) == 1 && atomic_load(&old.right.value->references) == 1);
    Pair snapshot = {0}; OK(xrt_module_copy(reference,&snapshot));
    CHECK(atomic_load(&old.left->references) == 2 && snapshot.score == 17);
    xrt_value_drop(plan,&snapshot);
    CHECK(atomic_load(&old.left->references) == 1);
    XrtExternalOwner external; OK(xrt_module_external_owner(reference,0,&external));
    XrtPlace to = {.frame=frame,.slot=0,.nulls=XRT_PLACE_NULLABLE};
    XrtPlace from = {.external=&external,.nulls=XRT_PLACE_NULLABLE};
    BAD(xrt_place_move_replace(to,from,NULL));
    CHECK(atomic_load(&old.left->references) == 1);
    Pair replacement = {borrow(frame,2),{0,NULL},42};
    values.watched[0] = old.left; values.watched[1] = old.right.value;
    values.payload = payload; values.expected = replacement; values.reference = reference; values.state = &state;
    size_t calls = values.calls;
    xrt_billing_owner_fail_after(vb,0);
    OK(xrt_module_replace(reference,&replacement)); CHECK(values.calls == calls && values.observed == 2);
    values.watched[0] = values.watched[1] = NULL;
    OK(xrt_managed_slot_drop(frame,2));
    CHECK(atomic_load(&replacement.left->references) == 1);
    OK(xrt_module_replace(reference,payload)); CHECK(atomic_load(&replacement.left->references) == 1);
    Pair invalid = {replacement.left,{2,NULL},90}; BAD(xrt_module_replace(reference,&invalid));
    CHECK(((const Pair *)payload)->score == 42);
    invalid.right.tag = 0; invalid.right.value = borrow(frame,3); BAD(xrt_module_replace(reference,&invalid));
    Pair bad_retain = {replacement.left,{1,borrow(frame,3)},77};
    atomic_store(&bad_retain.right.value->references,INT32_MAX);
    CHECK(xrt_module_replace(reference,&bad_retain) == XRT_MANAGED_REFCOUNT);
    CHECK(atomic_load(&replacement.left->references) == 1 && ((const Pair *)payload)->score == 42);
    atomic_store(&bad_retain.right.value->references,1);
    xrt_billing_owner_close(vb);
    OK(xrt_module_replace(reference,payload));
    OK(xrt_module_copy(reference,&snapshot)); CHECK(snapshot.score == 42); xrt_value_drop(plan,&snapshot);
    xrt_module_state_clear(state); BAD(xrt_module_borrow(reference,&payload));
    meta.retiring_reference = values.retiring_reference = reference;
    meta.retiring_state = values.retiring_state = state;
    xrt_module_state_drop(&state); CHECK(!meta.blocks && !meta.bytes && !meta.leases);
    CHECK(meta.retirement_checks && values.retirement_checks && !values.retiring_reference);
    meta.retiring_reference = NULL;
    OK(xrt_managed_root_destroy(&root)); xrt_backing_types_drop(&setup);
    CHECK(values.blocks == 1); xrt_billing_owner_drop(vb);
    CHECK(!values.leases && !values.blocks && !values.bytes);
    puts("inline State snapshots, aliasing, retain rollback and whole-value publication passed");
}
static void family_borrows(void) {
    Audit audit = {0}; XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtBackingTypes setup = {0}; OK(xrt_backing_types_init(billing,&setup));
    XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(billing,&root)); OK(xrt_managed_frame_enter(root,8,&frame));
    OK(xrt_string_backing_create(frame,0,&setup,"key",3,0));
    XrtStringBacking *key = (XrtStringBacking *)borrow(frame,0);
    int64_t number = 7; uint64_t u64 = 9; uint8_t u8 = 11;
    OK(xrt_array_backing_i64_create(frame,1,&setup,&number,1,2));
    OK(xrt_array_backing_string_create(frame,2,&setup,&key,1,3));
    OK(xrt_array_backing_u8_create(frame,3,&setup,&u8,1,2));
    OK(xrt_array_backing_u64_create(frame,4,&setup,&u64,1,2));
    OK(xrt_map_backing_create(frame,5,&setup,&key,&number,1));
    XrtModuleLayout *layout = layout_new(billing,(uint32_t[]){5,6,7,8,9},5,true);
    XrtModuleState *state = NULL; OK(xrt_module_state_new(layout,billing,&state));
    OK(xrt_module_begin(state,0)); XrtModuleRef *references[5] = {0};
    for (uint32_t i = 0; i < 5; ++i) {
        XrtManagedHeader *owner = borrow(frame,i + 1);
        OK(xrt_module_construct(state,i,&owner,&references[i])); OK(xrt_module_publish(references[i]));
        OK(xrt_managed_slot_drop(frame,i + 1));
    }
    OK(xrt_module_ready(state,0));
    const void *payload = NULL; OK(xrt_module_borrow(references[0],&payload));
    XrtArrayBacking *array = (XrtArrayBacking *)*(XrtManagedHeader *const *)payload;
    CHECK(atomic_load(&array->managed.references) == 1);
    XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_SET,.index=0,
        .item={.kind=XRT_BACKING_ARRAY_I64,.value.i64=42}}; bool applied = false;
    XrtExternalOwner external; OK(xrt_module_external_owner(references[0],0,&external));
    XrtPlace binding={.external=&external,.nulls=XRT_PLACE_NONNULL};
    XrtBillingStats before=xrt_billing_owner_stats(billing); xrt_billing_owner_fail_after(billing,0);
    OK(xrt_array_update_place(binding,XRT_BACKING_ARRAY_I64,frame,6,&setup,&update));
    CHECK(atomic_load(&array->managed.references)==1 && xrt_billing_owner_stats(billing).allocations==before.allocations);
    XrtManagedHeader *snapshot = NULL; OK(xrt_module_copy(references[0],&snapshot));
    CHECK(atomic_load(&array->managed.references) == 2);
    update.item.value.i64 = 99;
    CHECK(xrt_array_update_place(binding,XRT_BACKING_ARRAY_I64,frame,6,&setup,&update)==XRT_MANAGED_OOM);
    OK(xrt_module_borrow(references[0],&payload)); CHECK(*(XrtManagedHeader *const *)payload==&array->managed);
    CHECK(empty_slot(frame,6)); xrt_billing_owner_fail_after(billing,SIZE_MAX);
    OK(xrt_array_update_place(binding,XRT_BACKING_ARRAY_I64,frame,6,&setup,&update));
    OK(xrt_module_borrow(references[0],&payload)); CHECK(*(XrtManagedHeader *const *)payload!=&array->managed);
    CHECK(empty_slot(frame,6));
    xrt_managed_drop(snapshot);
    OK(xrt_module_borrow(references[4],&payload)); XrtMapBacking *map = (XrtMapBacking *)*(XrtManagedHeader *const *)payload;
    CHECK(atomic_load(&map->managed.references) == 1);
    XrtMapUpdate set = {XRT_MAP_UPDATE_SET,key,42}; bool removed = false;
    OK(xrt_map_backing_try_update(map,&set,&applied,&removed)); CHECK(applied && !removed);
    int64_t value = 0; bool found = false; OK(xrt_map_backing_get(map,key,&value,&found)); CHECK(found && value == 42);
    for (uint32_t i = 0; i < 5; ++i) {
        snapshot = NULL; OK(xrt_module_copy(references[i],&snapshot)); CHECK(snapshot); xrt_managed_drop(snapshot);
    }
    xrt_module_state_drop(&state); xrt_module_layout_drop(&layout);
    OK(xrt_managed_root_destroy(&root)); xrt_backing_types_drop(&setup);
    CHECK(audit.blocks == 1); xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.blocks && !audit.bytes);
    puts("four Array families and Map borrow the actual unique State binding");
}
static void array_state_guards(void) {
    for (unsigned mutable=0;mutable<2;++mutable) {
        Audit audit={0}; XrtBillingOwner *billing=billing_new(&audit,SIZE_MAX);
        XrtBackingTypes setup={0}; OK(xrt_backing_types_init(billing,&setup));
        XrtManagedRoot *root=NULL; XrtManagedFrame *frame=NULL;
        OK(xrt_managed_root_new(billing,&root)); OK(xrt_managed_frame_enter(root,2,&frame));
        int64_t value=7; OK(xrt_array_backing_i64_create(frame,0,&setup,&value,1,2));
        XrtManagedHeader *array=borrow(frame,0);
        XrtModuleLayout *layout=layout_new(billing,(uint32_t[]){5},1,mutable!=0);
        XrtModuleState *state=NULL; OK(xrt_module_state_new(layout,billing,&state)); OK(xrt_module_begin(state,0));
        XrtModuleAccess published; OK(xrt_module_access(state,0,&published));
        XrtExternalOwner external; OK(xrt_module_external_owner(published.reference,0,&external));
        XrtPlace binding={.external=&external,.nulls=XRT_PLACE_NONNULL};
        XrtArrayUpdate update={XRT_ARRAY_UPDATE_SET,0,{.kind=XRT_BACKING_ARRAY_I64,.value.i64=42}};
        BAD(xrt_array_update_place(binding,XRT_BACKING_ARRAY_I64,frame,1,&setup,&update));
        if (mutable) {
            XrtModuleRef *initial=NULL; OK(xrt_module_construct(state,0,&array,&initial));
            BAD(xrt_array_update_place(binding,XRT_BACKING_ARRAY_I64,frame,1,&setup,&update));
            OK(xrt_module_publish(initial));
        } else OK(xrt_module_initialize(state,0,&array));
        OK(xrt_managed_slot_drop(frame,0)); OK(xrt_module_ready(state,0));
        const XrtManagedHeader *read=NULL; OK(xrt_place_borrow(binding,&read)); CHECK(read==array);
        xrt_billing_owner_fail_after(billing,0);
        XrtManagedStatus status=xrt_array_update_place(binding,XRT_BACKING_ARRAY_I64,frame,1,&setup,&update);
        CHECK(status==(mutable ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT));
        uint64_t bits=0; OK(xrt_array_backing_read_bits((const XrtArrayBacking *)array,XRT_BACKING_ARRAY_I64,0,&bits));
        CHECK(bits==(mutable ? 42u : 7u) && empty_slot(frame,1));
        xrt_module_state_drop(&state); xrt_module_layout_drop(&layout); OK(xrt_managed_root_destroy(&root));
        xrt_backing_types_drop(&setup); xrt_billing_owner_drop(billing);
        CHECK(!audit.leases && !audit.bytes && !audit.blocks);
    }
}
static void compact_array_state(bool rune, bool mutable) {
    Audit audit = {0};
    XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtBackingTypes setup = {0};
    OK(xrt_backing_types_init(billing,&setup));
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(billing,&root));
    OK(xrt_managed_frame_enter(root,3,&frame));
    XrtBackingArrayKind kind = rune ? XRT_BACKING_ARRAY_RUNE : XRT_BACKING_ARRAY_BOOL;
    if (rune) {
        OK(xrt_array_backing_rune_create(frame,0,&setup,(uint64_t[]){0x1f600},1,1));
        OK(xrt_array_backing_u32_create(frame,1,&setup,(uint32_t[]){0x1f600},1,1));
    } else {
        OK(xrt_array_backing_bool_create(frame,0,&setup,(uint8_t[]){1},1,1));
        OK(xrt_array_backing_u8_create(frame,1,&setup,(uint8_t[]){1},1,1));
    }
    const size_t leaf = 0;
    const XrtValueImageType type = {.kind=rune ? XRT_VALUE_ARRAY_RUNE : XRT_VALUE_ARRAY_BOOL,
        .size=sizeof(void *),.alignment=alignof(void *),.owned_count=1};
    const XrtValueImage raw = {.types=&type,.type_count=1,.owned_offsets=&leaf,.owned_count=1};
    const XrtModuleSpec module = {0};
    const XrtModuleSlotSpec slot = {0,1,mutable ? XRT_MODULE_SLOT_MUTABLE : 0,0,type.size,type.alignment};
    const XrtModuleLayoutSpec spec = {&raw,&module,1,NULL,0,&slot,1,type.size,type.alignment};
    XrtModuleLayout *layout = NULL;
    XrtModuleState *state = NULL;
    OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    OK(xrt_module_state_new(layout,billing,&state));
    OK(xrt_module_begin(state,0));
    XrtManagedHeader *original = borrow(frame,0), *wrong = borrow(frame,1);
    if (mutable) {
        XrtModuleRef *initial = NULL;
        BAD(xrt_module_construct(state,0,&wrong,&initial));
        OK(xrt_module_construct(state,0,&original,&initial));
        OK(xrt_module_publish(initial));
    } else {
        BAD(xrt_module_initialize(state,0,&wrong));
        OK(xrt_module_initialize(state,0,&original));
    }
    OK(xrt_module_ready(state,0));
    XrtModuleRef *reference = NULL;
    OK(xrt_module_reference(state,0,&reference));
    BAD(xrt_module_replace(reference,&wrong));
    XrtExternalOwner external;
    OK(xrt_module_external_owner(reference,0,&external));
    XrtPlace binding = {.external=&external,.nulls=XRT_PLACE_NONNULL};
    XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_SET,.item={.kind=kind}};
    if (rune) update.item.value.rune = 0xd800;
    else update.item.value.u8 = 2;
    BAD(xrt_array_update_place(binding,kind,frame,2,&setup,&update));
    if (rune) update.item.value.rune = 0x10ffff;
    else update.item.value.u8 = 0;
    const XrtManagedHeader *current = NULL;
    xrt_billing_owner_fail_after(billing,0);
    XrtManagedStatus status = xrt_array_update_place(binding,kind,frame,2,&setup,&update);
    CHECK(status == (mutable ? XRT_MANAGED_OOM : XRT_MANAGED_ARGUMENT));
    OK(xrt_place_borrow(binding,&current));
    CHECK(current == original && empty_slot(frame,2));
    xrt_billing_owner_fail_after(billing,SIZE_MAX);
    if (mutable) {
        OK(xrt_array_update_place(binding,kind,frame,2,&setup,&update));
        OK(xrt_place_borrow(binding,&current));
        CHECK(current != original && empty_slot(frame,2));
        uint64_t changed = 0;
        OK(xrt_array_backing_read_bits((const XrtArrayBacking *)current,kind,0,&changed));
        CHECK(changed == (rune ? 0x10ffffu : 0u));
    }
    uint64_t retained = 0;
    OK(xrt_array_backing_read_bits((const XrtArrayBacking *)original,kind,0,&retained));
    CHECK(retained == (rune ? 0x1f600u : 1u));
    OK(xrt_managed_slot_drop(frame,0));
    xrt_module_state_drop(&state);
    xrt_module_layout_drop(&layout);
    OK(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&setup);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.blocks && !audit.bytes);
}
static void inline_array_state(void) {
    Audit audit = {0};
    XrtBillingOwner *billing = billing_new(&audit, SIZE_MAX);
    const XrtValueImageSlot row_fields[] = {{.type=1},{.type=2}};
    XrtValueImageType rows[] = {
        {.kind=XRT_VALUE_I64,.size=8,.alignment=8},
        {.kind=XRT_VALUE_F64,.size=8,.alignment=8},
        {.kind=XRT_VALUE_TUPLE,.size=8,.alignment=8,.field_count=1},
        {.kind=XRT_VALUE_TUPLE,.size=8,.alignment=8,.first_field=1,.field_count=1},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=3},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=4}
    };
    const size_t owners[] = {0};
    XrtValueImage raw = {rows,6,row_fields,2,NULL,0,owners,1,NULL,0,NULL,0};
    const XrtModuleSpec module = {0};
    const XrtModuleSlotSpec slot = {0,5,XRT_MODULE_SLOT_MUTABLE,0,8,8};
    const XrtModuleLayoutSpec spec = {&raw,&module,1,NULL,0,&slot,1,8,8};
    XrtModuleLayout *layout = NULL;
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    rows[5].element = 6;
    BAD(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    rows[5].element = 1;
    BAD(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    CHECK(!layout);
    same_bill(billing,before);
    rows[5].element = 4;
    OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    XrtModuleState *state = NULL;
    OK(xrt_module_state_new(layout,billing,&state));
    XrtBoundInlineArray integer = {0}, decimal = {0};
    OK(xrt_module_layout_inline_array(layout,5,&integer));
    OK(xrt_module_state_inline_array(state,6,&decimal));
    CHECK(integer.element != decimal.element && integer.ops != decimal.ops);
    BAD(xrt_module_state_inline_array(state,3,&(XrtBoundInlineArray){0}));
    xrt_module_layout_drop(&layout);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(billing,&root));
    OK(xrt_managed_frame_enter(root,2,&frame));
    int64_t value = 42;
    double other = 42.0;
    OK(xrt_array_backing_inline_create(frame,0,integer.ops,&value,1,1));
    OK(xrt_array_backing_inline_create(frame,1,decimal.ops,&other,1,1));
    XrtManagedHeader *right = borrow(frame,0), *wrong = borrow(frame,1);
    XrtModuleRef *reference = NULL;
    OK(xrt_module_begin(state,0));
    BAD(xrt_module_construct(state,0,&wrong,&reference));
    OK(xrt_module_construct(state,0,&right,&reference));
    OK(xrt_module_publish(reference));
    OK(xrt_module_ready(state,0));
    XrtModuleState *view = xrt_module_worker_view(state);
    XrtModuleRef *forbidden = NULL;
    BAD(xrt_module_reference(view, 0, &forbidden));
    BAD(xrt_module_access(view, 0, &(XrtModuleAccess){0}));
    BAD(xrt_module_construct(view, 0, &right, &forbidden));
    BAD(xrt_module_replace(reference,&wrong));
    XrtManagedHeader *read = NULL;
    OK(xrt_module_copy(reference,&read));
    CHECK(read == right);
    xrt_module_state_drop(&state);
    OK(xrt_managed_root_destroy(&root));
    const void *row = NULL;
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)read,integer.element,0,&row));
    int64_t observed = 0;
    memcpy(&observed,row,sizeof(observed));
    CHECK(observed == value);
    xrt_managed_drop(read);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.bytes && !audit.blocks);
}
static void local_byte_sender_array_state(void) {
    typedef struct Route {
        int64_t token;
        XrtManagedHeader *sender;
    } Route;
    Audit audit = {0}, foreign_audit = {0};
    XrtBillingOwner *billing = billing_new(&audit, SIZE_MAX);
    XrtBillingOwner *foreign_billing = billing_new(&foreign_audit, SIZE_MAX);
    const size_t owner_offsets[] = {0, offsetof(Route, sender)};
    const XrtValueImageSlot route_fields[] = {
        {.type=1,.offset=offsetof(Route,token),.name_length=5},
        {.type=2,.offset=offsetof(Route,sender),.name_offset=5,.name_length=6},
    };
    const XrtValueImageType route_types[] = {
        {.kind=XRT_VALUE_I64,.size=sizeof(int64_t),.alignment=alignof(int64_t)},
        {.kind=XRT_VALUE_SENDER_ARRAY_U8,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(Route),.alignment=alignof(Route),
            .first_owned=1,.owned_count=1,.field_count=2},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=3},
    };
    const XrtValueImage route_image = {.types=route_types,.type_count=4,.slots=route_fields,.slot_count=2,
        .owned_offsets=owner_offsets,.owned_count=2,.names="tokensender",.name_bytes=11};
    const XrtModuleSpec module = {0};
    XrtModuleSlotSpec slot = {0,4,0,0,sizeof(void *),alignof(void *)};
    const XrtModuleLayoutSpec spec = {&route_image,&module,1,NULL,0,&slot,1,sizeof(void *),alignof(void *)};
    XrtModuleLayout *layout = NULL, *other_layout = NULL;
    BAD(xrt_module_layout_new(billing, &spec, (XrtManagedLease){0}, &layout));
    CHECK(!layout);
    slot.flags = XRT_MODULE_SLOT_MUTABLE;
    OK(xrt_module_layout_new(billing, &spec, (XrtManagedLease){0}, &layout));
    OK(xrt_module_layout_new(billing, &spec, (XrtManagedLease){0}, &other_layout));
    XrtModuleState *state = NULL;
    OK(xrt_module_state_new(layout, billing, &state));
    XrtBoundInlineArray binding = {0}, other_binding = {0};
    OK(xrt_module_state_inline_array(state, 4, &binding));
    OK(xrt_module_layout_inline_array(other_layout, 4, &other_binding));
    CHECK(binding.element != other_binding.element);
    const XrtValuePlanSpec byte_spec = {.kind=XRT_VALUE_ARRAY_U8,.size=sizeof(void *),
        .alignment=alignof(void *),.owned_offsets=owner_offsets,.owned_count=1};
    XrtValuePlan *byte_plan = NULL;
    OK(xrt_value_plan_new(billing, &byte_spec, &byte_plan));
    XrtChannelTypes local_types = {0}, foreign_types = {0};
    OK(xrt_channel_types_init(billing, &local_types));
    OK(xrt_channel_types_init(foreign_billing, &foreign_types));
    XrtChannelPair local = {0}, foreign = {0};
    OK(xrt_channel_new(&local_types, byte_plan, 1, 1, &local));
    OK(xrt_channel_new(&foreign_types, byte_plan, 1, 1, &foreign));

    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(billing, &root));
    OK(xrt_managed_frame_enter(root, 5, &frame));
    Route good = {7,local.sender}, bad = {9,foreign.sender};
    OK(xrt_array_backing_inline_create(frame, 0, binding.ops, &good, 1, 1));
    OK(xrt_array_backing_inline_create(frame, 1, binding.ops, &bad, 1, 1));
    OK(xrt_array_backing_inline_create(frame, 2, other_binding.ops, &good, 1, 1));
    OK(xrt_array_backing_inline_create(frame, 3, binding.ops, NULL, 0, 0));
    XrtManagedHeader *original = borrow(frame, 0), *wrong_sender = borrow(frame, 1);
    XrtManagedHeader *wrong_plan = borrow(frame, 2), *empty = borrow(frame, 3);
    XrtModuleRef *ref = NULL;
    OK(xrt_module_begin(state, 0));
    BAD(xrt_module_construct(state, 0, &wrong_sender, &ref));
    BAD(xrt_module_construct(state, 0, &wrong_plan, &ref));
    OK(xrt_module_construct(state, 0, &original, &ref));
    OK(xrt_module_publish(ref));
    OK(xrt_module_ready(state, 0));
    XrtModuleRef *refused = NULL;
    BAD(xrt_module_reference(xrt_module_worker_view(state), 0, &refused));
    BAD(xrt_module_access(xrt_module_worker_view(state), 0, &(XrtModuleAccess){0}));
    XrtExternalOwner external;
    OK(xrt_module_external_owner(ref, 0, &external));
    XrtPlace binding_place = {.external=&external,.nulls=XRT_PLACE_NONNULL};
    const XrtManagedHeader *borrowed = NULL;
    BAD(xrt_place_borrow(binding_place, &borrowed));
    BAD(xrt_place_copy_replace(binding_place,
        (XrtPlace){.frame=frame,.slot=1,.nulls=XRT_PLACE_NONNULL}, NULL));
    OK(xrt_place_copy_replace((XrtPlace){.frame=frame,.slot=4,.nulls=XRT_PLACE_NULLABLE}, binding_place, NULL));
    CHECK(borrow(frame, 4) == original);
    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    BAD(xrt_module_replace(ref, &wrong_sender));
    BAD(xrt_module_replace(ref, &wrong_plan));
    XrtManagedHeader *snapshot = NULL;
    OK(xrt_module_copy(ref, &snapshot));
    CHECK(snapshot == original);
    same_bill(billing, before);
    OK(xrt_managed_slot_drop(frame, 4));
    OK(xrt_managed_slot_drop(frame, 2));
    OK(xrt_managed_slot_drop(frame, 0));
    xrt_managed_drop(local.sender);
    OK(xrt_module_replace(ref, &empty));
    bool closed;
    OK(xrt_channel_is_closed(local.receiver, &closed));
    CHECK(!closed);
    xrt_managed_drop(snapshot);
    OK(xrt_channel_is_closed(local.receiver, &closed));
    CHECK(closed);
    OK(xrt_channel_is_closed(foreign.receiver, &closed));
    CHECK(!closed);
    xrt_module_state_drop(&state);
    OK(xrt_managed_root_destroy(&root));
    xrt_managed_drop(local.receiver);
    xrt_managed_drop(foreign.sender);
    xrt_managed_drop(foreign.receiver);
    xrt_value_plan_drop(byte_plan);
    xrt_channel_types_drop(&local_types);
    xrt_channel_types_drop(&foreign_types);
    xrt_module_layout_drop(&layout);
    xrt_module_layout_drop(&other_layout);
    xrt_billing_owner_drop(billing);
    xrt_billing_owner_drop(foreign_billing);
    CHECK(!audit.leases && !audit.bytes && !audit.blocks &&
        !foreign_audit.leases && !foreign_audit.bytes && !foreign_audit.blocks);
}

static void allocation_failures(void) {
    Audit audit = {0}; XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    size_t layout_sites = 0;
    for (;; ++layout_sites) {
        xrt_billing_owner_fail_after(billing,layout_sites);
        XrtModuleSpec module = {0}; XrtModuleSlotSpec slot = {0,11,1,0,32,8};
        XrtModuleLayoutSpec spec = {&image,&module,1,NULL,0,&slot,1,32,8};
        XrtModuleLayout *layout = NULL;
        XrtManagedStatus status = xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout);
        if (status == XRT_MANAGED_OK) { xrt_module_layout_drop(&layout); same_bill(billing,baseline); break; }
        CHECK(status == XRT_MANAGED_OOM && !layout); same_bill(billing,baseline); CHECK(layout_sites < 100);
    }
    xrt_billing_owner_fail_after(billing,SIZE_MAX);
    XrtModuleLayout *layout = layout_new(billing,(uint32_t[]){11},1,true);
    baseline = xrt_billing_owner_stats(billing);
    size_t state_sites = 0;
    for (;; ++state_sites) {
        xrt_billing_owner_fail_after(billing,state_sites);
        XrtModuleState *state = NULL; XrtManagedStatus status = xrt_module_state_new(layout,billing,&state);
        if (status == XRT_MANAGED_OK) { xrt_module_state_drop(&state); same_bill(billing,baseline); break; }
        CHECK(status == XRT_MANAGED_OOM && !state); same_bill(billing,baseline); CHECK(state_sites < 10);
    }
    xrt_billing_owner_close(billing); XrtModuleState *state = NULL;
    CHECK(xrt_module_state_new(layout,billing,&state) == XRT_MANAGED_CLOSED && !state);
    xrt_module_layout_drop(&layout); CHECK(audit.blocks == 1);
    xrt_billing_owner_drop(billing); CHECK(!audit.leases && !audit.blocks && !audit.bytes);
    CHECK(layout_sites >= 18 && state_sites >= 3);
    printf("all %zu layout and %zu State reservation failures refund exactly\n",layout_sites,state_sites);
}
static void scalar_admission(void) {
    Audit audit = {0}; XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtModuleLayout *layout = layout_new(billing,(uint32_t[]){3,4,14,16,17},5,false);
    XrtModuleState *state = NULL; OK(xrt_module_state_new(layout,billing,&state)); OK(xrt_module_begin(state,0));
    uint8_t bad = 2; BAD(xrt_module_initialize(state,0,&bad)); bad = 1; OK(xrt_module_initialize(state,0,&bad));
    int64_t rune = 0xd800; BAD(xrt_module_initialize(state,1,&rune)); rune = 0x10ffff; OK(xrt_module_initialize(state,1,&rune));
    uint8_t nullable[2] = {2,77}; BAD(xrt_module_initialize(state,2,nullable)); nullable[0] = 0;
    OK(xrt_module_initialize(state,2,nullable)); uint8_t fixed[] = {1,2,3}; OK(xrt_module_initialize(state,3,fixed));
    int64_t tuple[] = {17,25}; OK(xrt_module_initialize(state,4,tuple)); OK(xrt_module_ready(state,0));
    XrtModuleRef *ref = NULL; OK(xrt_module_reference(state,2,&ref)); const void *value = NULL;
    OK(xrt_module_borrow(ref,&value)); CHECK(!((const uint8_t *)value)[0] && !((const uint8_t *)value)[1]);
    BAD(xrt_module_replace(ref,nullable)); xrt_module_state_drop(&state); xrt_module_layout_drop(&layout);
    CHECK(audit.blocks == 1); xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.blocks && !audit.bytes);
}
static bool code_retain(void *context) { ++*(size_t *)context; return true; }
static void code_drop(void *context) { CHECK(*(size_t *)context); --*(size_t *)context; }
static void metadata_and_rejection(void) {
    Audit audit = {0}; XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    XrtValueImageType *raw = xr_malloc(sizeof(types)); CHECK(raw); memcpy(raw,types,sizeof(types));
    XrtValueImageSlot *members = xr_malloc(sizeof(fields)); CHECK(members); memcpy(members,fields,sizeof(fields));
    char *names = xr_malloc(14); CHECK(names); memcpy(names,"leftrightscore",14);
    XrtValueImage incoming = image; incoming.types = raw; incoming.slots = members; incoming.names = names;
    XrtModuleSpec module = {0}; XrtModuleSlotSpec slot = {0,11,1,0,32,8};
    XrtModuleLayoutSpec spec = {&incoming,&module,1,NULL,0,&slot,1,32,8};
    XrtModuleLayout *layout = NULL;
    size_t code = 1;
    OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){&code,code_retain,code_drop},&layout)); CHECK(code == 1);
    memset(raw,0xa5,sizeof(types)); memset(members,0xa5,sizeof(fields)); memset(names,0xa5,14);
    xr_free(raw); xr_free(members); xr_free(names); code_drop(&code); CHECK(!code);
    const XrtValuePlan *plan = NULL; OK(xrt_module_layout_plan(layout,11,&plan));
    XrtValuePlanSpec view; OK(xrt_value_plan_view(plan,&view));
    CHECK(view.field_count == 3 && view.owned_count == 2 && view.owned_offsets[1] == 16 &&
        view.fields[0].name_length == 4 && !memcmp(view.fields[0].name,"left",4));
    xrt_module_layout_drop(&layout); same_bill(billing,baseline);
    spec.values = &image; slot.type = 0;
    BAD(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout)); CHECK(!layout); same_bill(billing,baseline);
    slot.type = 11; slot.offset = 8; spec.payload_size = 40;
    BAD(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout)); same_bill(billing,baseline);
    slot.offset = 0; spec.payload_size = 32; slot.size = 8;
    BAD(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout)); same_bill(billing,baseline);
    slot.size = 32;
    XrtModuleSpec cycle[] = {{0,1},{1,1}}; uint32_t dependencies[] = {1,0};
    spec.modules = cycle; spec.module_count = 2; spec.dependencies = dependencies; spec.dependency_count = 2;
    BAD(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout)); same_bill(billing,baseline);
    spec.modules = &module; spec.module_count = 1; spec.dependencies = NULL; spec.dependency_count = 0;
    xrt_billing_owner_close(billing);
    CHECK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout) == XRT_MANAGED_CLOSED);
    same_bill(billing,baseline); xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.blocks && !audit.bytes);
    /* Room for the owner itself and nothing that a layout needs. */
    Audit quota = {0}; billing = billing_new(&quota,SIZE_MAX);
    size_t owner_bytes = xrt_billing_owner_stats(billing).bytes; xrt_billing_owner_drop(billing);
    billing = billing_new(&quota,owner_bytes + 16);
    CHECK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout) == XRT_MANAGED_LIMIT && !layout);
    xrt_billing_owner_drop(billing); CHECK(!quota.leases && !quota.blocks);
    puts("raw descriptions retire independently; invalid layout, cycles, closed and quota preserve output");
}
static void deep_nullable(void) {
    enum { COUNT = 300 };
    Audit audit = {0}; XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtValueImageType *rows = xr_malloc(COUNT * sizeof(*rows)); CHECK(rows);
    rows[0] = (XrtValueImageType){.kind=XRT_VALUE_RECORD,.size=1,.alignment=1};
    for (uint32_t i = 1; i < COUNT; ++i)
        rows[i] = (XrtValueImageType){.kind=XRT_VALUE_NULLABLE,.size=i + 1,.alignment=1,
            .nullable_element=i,.nullable_payload=1};
    XrtValueImage raw = {.types=rows,.type_count=COUNT};
    XrtModuleSpec module = {0}; XrtModuleSlotSpec slot = {0,COUNT,1,0,COUNT,1};
    XrtModuleLayoutSpec spec = {&raw,&module,1,NULL,0,&slot,1,COUNT,1};
    XrtModuleLayout *layout = NULL; OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    xr_free(rows); XrtModuleState *state = NULL; OK(xrt_module_state_new(layout,billing,&state));
    OK(xrt_module_begin(state,0)); uint8_t bytes[COUNT]; memset(bytes,1,sizeof(bytes)); bytes[COUNT - 1] = 0;
    XrtModuleRef *reference = NULL; OK(xrt_module_construct(state,0,bytes,&reference)); OK(xrt_module_publish(reference));
    OK(xrt_module_ready(state,0)); bytes[COUNT - 2] = 2; BAD(xrt_module_replace(reference,bytes));
    xrt_billing_owner_fail_after(billing,0); bytes[0] = 0; OK(xrt_module_replace(reference,bytes));
    const void *payload = NULL; OK(xrt_module_borrow(reference,&payload));
    for (size_t i = 0; i < sizeof(bytes); ++i) CHECK(!((const uint8_t *)payload)[i]);
    xrt_module_state_drop(&state); xrt_module_layout_drop(&layout); xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.blocks && !audit.bytes);
    puts("deep inline Nullable traversal is iterative and needs no managed frame");
}

static void string_map_state(bool record) {
    enum { STRING_MAP = 1, RECORD };
    const size_t leaf = 0;
    const XrtValueImageType rows[] = {
        {.kind=XRT_VALUE_MAP_STRING_STRING,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.field_count=1},
    };
    const XrtValueImageSlot field = {STRING_MAP,0,0,0,5};
    const XrtValueImage values = {.types=rows,.type_count=2,.slots=&field,.slot_count=1,
        .owned_offsets=&leaf,.owned_count=1,.names="words",.name_bytes=5};
    const XrtModuleSpec module = {0};
    const XrtModuleSlotSpec slot = {0,record ? RECORD : STRING_MAP,0,0,sizeof(void *),alignof(void *)};
    const XrtModuleLayoutSpec spec = {&values,&module,1,NULL,0,&slot,1,sizeof(void *),alignof(void *)};
    Audit audit = {0};
    XrtBillingOwner *billing = billing_new(&audit, SIZE_MAX);
    XrtModuleLayout *layout = NULL;
    OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    XrtModuleState *state = NULL;
    OK(xrt_module_state_new(layout,billing,&state));

    XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(billing,&root)); OK(xrt_managed_frame_enter(root,2,&frame));
    XrtBackingTypes backings = {0}; XrtManagedOps *strings = NULL;
    OK(xrt_backing_types_init(billing,&backings));
    OK(xrt_map_string_value_ops(billing,&strings));
    OK(xrt_map_string_create(frame,0,strings,NULL,NULL,0));
    OK(xrt_map_backing_create(frame,1,&backings,NULL,NULL,0));
    XrtManagedHeader *right = borrow(frame,0), *wrong = borrow(frame,1);
    OK(xrt_module_begin(state,0));
    XrtModuleRef *reference = NULL;
    BAD(xrt_module_initialize(state,0,&wrong));
    BAD(xrt_module_reference(state,0,&reference)); CHECK(!reference);
    OK(xrt_module_initialize(state,0,&right)); OK(xrt_module_ready(state,0));
    OK(xrt_module_reference(state,0,&reference));
    OK(xrt_managed_root_destroy(&root));
    XrtManagedHeader *copied = NULL;
    OK(xrt_module_copy(reference,&copied));
    CHECK(copied == right && xrt_map_string_value_matches(copied));
    xrt_managed_drop(copied);
    xrt_managed_ops_drop(strings); xrt_backing_types_drop(&backings);
    xrt_module_state_drop(&state); xrt_module_layout_drop(&layout); xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.blocks && !audit.bytes);
}

static void nullable_class_state(void) {
    typedef struct MaybeClass { uint8_t tag; XrtManagedHeader *value; } MaybeClass;
    enum { EMPTY_RECORD = 1, CLASS_A, CLASS_B, MAYBE_A };
    const size_t leaves[] = {0, offsetof(MaybeClass, value)};
    const XrtValueImageType rows[] = {
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=EMPTY_RECORD},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=EMPTY_RECORD},
        {.kind=XRT_VALUE_NULLABLE,.size=sizeof(MaybeClass),.alignment=alignof(MaybeClass),.first_owned=1,.owned_count=1,
            .nullable_element=CLASS_A,.nullable_payload=offsetof(MaybeClass, value)},
    };
    const XrtValueImage raw = {.types=rows,.type_count=4,.owned_offsets=leaves,.owned_count=2};
    const XrtModuleSpec module = {0};
    const XrtModuleSlotSpec slot = {0,MAYBE_A,XRT_MODULE_SLOT_MUTABLE,0,sizeof(MaybeClass),alignof(MaybeClass)};
    const XrtModuleLayoutSpec spec = {&raw,&module,1,NULL,0,&slot,1,sizeof(MaybeClass),alignof(MaybeClass)};
    Audit audit = {0}; XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtModuleLayout *layout = NULL; OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    XrtModuleState *state = NULL; OK(xrt_module_state_new(layout,billing,&state));
    XrtBoundClass a = {0}, b = {0};
    OK(xrt_module_layout_class(layout,CLASS_A,&a)); OK(xrt_module_layout_class(layout,CLASS_B,&b));
    XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(billing,&root)); OK(xrt_managed_frame_enter(root,2,&frame));
    uint8_t empty = 0;
    OK(xrt_class_create(frame,0,a.ops,&empty)); OK(xrt_class_create(frame,1,b.ops,&empty));
    XrtManagedHeader *right = borrow(frame,0), *wrong = borrow(frame,1);
    XrtModuleRef *reference = NULL;
    OK(xrt_module_begin(state,0));
    BAD(xrt_module_construct(state,0,&(MaybeClass){1,wrong},&reference));
    OK(xrt_module_construct(state,0,&(MaybeClass){1,right},&reference));
    OK(xrt_module_publish(reference)); OK(xrt_module_ready(state,0));
    BAD(xrt_module_replace(reference,&(MaybeClass){1,NULL}));
    BAD(xrt_module_replace(reference,&(MaybeClass){0,wrong}));
    BAD(xrt_module_replace(reference,&(MaybeClass){2,right}));
    MaybeClass snapshot = {0}; OK(xrt_module_copy(reference,&snapshot));
    CHECK(snapshot.tag == 1 && snapshot.value == right);
    OK(xrt_module_replace(reference,&(MaybeClass){0}));
    OK(xrt_managed_root_destroy(&root));
    CHECK(xrt_class_backing_matches(snapshot.value,a.plan));
    xrt_managed_drop(snapshot.value);
    xrt_module_state_drop(&state); xrt_module_layout_drop(&layout); xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.blocks && !audit.bytes);
}

/* Module constants are immortal for one execution. Each part is a
 * counterexample to one constraint on that: the State that marked a graph
 * frees it when it drops, so repeated States return the bill to zero; a
 * derived copy is an ordinary counted object; a mutable member keeps
 * counting and frees what it replaces. Identity objects are covered below. */
static void immortal_constraints(void) {
    Audit audit = {0}; XrtBillingOwner *billing = billing_new(&audit, SIZE_MAX);
    XrtBackingTypes setup = {0}; OK(xrt_backing_types_init(billing, &setup));
    XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(billing, &root)); OK(xrt_managed_frame_enter(root, 6, &frame));
    const XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    for (unsigned round = 0; round < 3; ++round) {
        OK(xrt_string_backing_create(frame, 0, &setup, "key", 3, 0));
        XrtStringBacking *key = (XrtStringBacking *)borrow(frame, 0);
        XrtStringBacking *items[] = {key, key};
        int64_t numbers[] = {7, 8};
        OK(xrt_array_backing_string_create(frame, 1, &setup, items, 2, 2));
        OK(xrt_array_backing_i64_create(frame, 2, &setup, numbers, 2, 2));
        XrtManagedHeader *text = borrow(frame, 0), *strings = borrow(frame, 1), *values = borrow(frame, 2);
        XrtModuleLayout *layout = layout_new(billing, (uint32_t[]){6, 1, 5}, 3, false);
        XrtModuleState *state = NULL; OK(xrt_module_state_new(layout, billing, &state));
        OK(xrt_module_begin(state, 0));
        OK(xrt_module_initialize(state, 0, &strings)); OK(xrt_module_initialize(state, 1, &text));
        OK(xrt_module_initialize(state, 2, &values)); OK(xrt_module_ready(state, 0));
        for (size_t slot = 0; slot < 3; ++slot) OK(xrt_managed_slot_drop(frame, slot));
        CHECK(xr_signed_rc_immortal(&strings->references) && xr_signed_rc_immortal(&text->references) &&
            xr_signed_rc_immortal(&values->references));
        /* A copy names the same object without counting it. */
        XrtModuleRef *constant = NULL; OK(xrt_module_reference(state, 2, &constant));
        XrtExternalOwner external = {0}; OK(xrt_module_external_owner(constant, 0, &external));
        XrtPlace frozen = {.external=&external, .nulls=XRT_PLACE_NONNULL};
        XrtPlace local = {.frame=frame, .slot=3, .nulls=XRT_PLACE_NONNULL};
        OK(xrt_place_copy_replace(local, frozen, NULL));
        CHECK(borrow(frame, 3) == values && xr_signed_rc_immortal(&values->references));
        /* An immortal object is never unique: the constant itself refuses the
         * write, and the first write through the copy makes a counted Array. */
        XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_SET, .index=0,
            .item={.kind=XRT_BACKING_ARRAY_I64, .value.i64=99}};
        BAD(xrt_array_update_place(frozen, XRT_BACKING_ARRAY_I64, frame, 4, &setup, &update));
        OK(xrt_array_update_place(local, XRT_BACKING_ARRAY_I64, frame, 4, &setup, &update));
        XrtManagedHeader *written = borrow(frame, 3);
        uint64_t before = 0, after = 0;
        OK(xrt_array_backing_read_bits((const XrtArrayBacking *)values, XRT_BACKING_ARRAY_I64, 0, &before));
        OK(xrt_array_backing_read_bits((const XrtArrayBacking *)written, XRT_BACKING_ARRAY_I64, 0, &after));
        CHECK(written != values && xr_signed_rc_read(&written->references) == 1 && before == 7 && after == 99);
        OK(xrt_managed_slot_drop(frame, 3));
        /* A mutable member is outside the decision: it counts and frees the
         * value it replaces. */
        XrtModuleLayout *mutable_layout = layout_new(billing, (uint32_t[]){5}, 1, true);
        XrtModuleState *variables = NULL; OK(xrt_module_state_new(mutable_layout, billing, &variables));
        OK(xrt_array_backing_i64_create(frame, 0, &setup, numbers, 2, 2));
        OK(xrt_array_backing_i64_create(frame, 1, &setup, numbers + 1, 1, 1));
        XrtManagedHeader *first = borrow(frame, 0), *second = borrow(frame, 1);
        XrtModuleRef *variable = NULL;
        OK(xrt_module_begin(variables, 0)); OK(xrt_module_construct(variables, 0, &first, &variable));
        OK(xrt_module_publish(variable)); OK(xrt_module_ready(variables, 0));
        CHECK(xr_signed_rc_read(&first->references) == 2);
        OK(xrt_module_replace(variable, &second));
        CHECK(xr_signed_rc_read(&first->references) == 1 && xr_signed_rc_read(&second->references) == 2);
        XrtBillingStats replaced = xrt_billing_owner_stats(billing);
        OK(xrt_managed_slot_drop(frame, 0));
        CHECK(xrt_billing_owner_stats(billing).blocks == replaced.blocks - 1);
        OK(xrt_managed_slot_drop(frame, 1));
        xrt_module_state_drop(&variables); xrt_module_layout_drop(&mutable_layout);
        xrt_module_state_drop(&state); xrt_module_layout_drop(&layout);
        same_bill(billing, baseline);
    }
    OK(xrt_managed_root_destroy(&root)); xrt_backing_types_drop(&setup);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.blocks && !audit.bytes);
    puts("immortal constants: released per State, copies counted, mutable members counted");
}
/* The marking walk stops at a class object, which an immutable member makes
 * shared and keeps counting. */
static void immortal_stops_at_class(void) {
    enum { EMPTY_RECORD = 1, CLASS_A };
    const size_t leaves[] = {0};
    const XrtValueImageType rows[] = {
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=EMPTY_RECORD},
    };
    const XrtValueImage raw = {.types=rows,.type_count=2,.owned_offsets=leaves,.owned_count=1};
    const XrtModuleSpec module = {0};
    const XrtModuleSlotSpec slot = {0,CLASS_A,0,0,sizeof(void *),alignof(void *)};
    const XrtModuleLayoutSpec spec = {&raw,&module,1,NULL,0,&slot,1,sizeof(void *),alignof(void *)};
    Audit audit = {0}; XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtModuleLayout *layout = NULL; OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    XrtModuleState *state = NULL; OK(xrt_module_state_new(layout,billing,&state));
    XrtBoundClass a = {0}; OK(xrt_module_layout_class(layout,CLASS_A,&a));
    XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(billing,&root)); OK(xrt_managed_frame_enter(root,1,&frame));
    uint8_t empty = 0; OK(xrt_class_create(frame,0,a.ops,&empty));
    XrtManagedHeader *object = borrow(frame,0);
    OK(xrt_module_begin(state,0)); OK(xrt_module_initialize(state,0,&object)); OK(xrt_module_ready(state,0));
    CHECK(xr_signed_rc_read(&object->references) == -2);
    XrtModuleRef *reference = NULL; OK(xrt_module_reference(state,0,&reference));
    XrtManagedHeader *copy = NULL; OK(xrt_module_copy(reference,&copy));
    CHECK(copy == object && xr_signed_rc_read(&object->references) == -3);
    xrt_managed_drop(copy); OK(xrt_managed_slot_drop(frame,0));
    CHECK(xr_signed_rc_read(&object->references) == -1);
    OK(xrt_managed_root_destroy(&root));
    xrt_module_state_drop(&state); xrt_module_layout_drop(&layout); xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.blocks && !audit.bytes);
    puts("immortal constants stop at class objects, which keep shared counts");
}

typedef struct FunctionCode {
    size_t references, *retirements;
    struct { uint32_t ordinal; } entries[2];
    char literal[8];
} FunctionCode;
static bool function_code_retain(void *context) {
    FunctionCode *code = context; CHECK(code->references); ++code->references; return true;
}
static void function_code_drop(void *context) {
    FunctionCode *code = context; CHECK(code->references);
    if (!--code->references) { ++*code->retirements; xr_free(code); }
}
static void check_function(const XrtFunction *value, XrtFunction expected) {
    CHECK(value->entry == expected.entry && value->environment == expected.environment && value->owner == expected.owner);
}
static void function_state(void) {
    Audit creator = {0}, receiver = {0}; size_t code_retirements = 0;
    XrtBillingOwner *cb = billing_new(&creator,SIZE_MAX), *rb = billing_new(&receiver,SIZE_MAX);
    FunctionCode *code = xr_malloc(sizeof(*code)); CHECK(code);
    *code = (FunctionCode){.references=1,.retirements=&code_retirements,.entries={{7},{8}},.literal="literal"};
    XrtManagedLease lease = {code,function_code_retain,function_code_drop};
    const size_t leaves[] = {offsetof(XrtFunction,owner),offsetof(XrtFunction,owner),0};
    const XrtValueImageSlot capture = {.type=1,.name_length=4};
    const XrtValueImageType rows[] = {
        {.kind=XRT_VALUE_I64,.size=8,.alignment=8},
        {.kind=XRT_VALUE_FUNCTION,.size=sizeof(XrtFunction),.alignment=alignof(XrtFunction),.owned_count=1,.result=1},
        {.kind=XRT_VALUE_FUNCTION,.size=sizeof(XrtFunction),.alignment=alignof(XrtFunction),
            .first_owned=1,.owned_count=1,.result=1,.flags=XRT_VALUE_NO_SUSPEND},
        {.kind=XRT_VALUE_ENVIRONMENT,.alignment=1,.entry_ordinal=7,.entry_signature=3},
        {.kind=XRT_VALUE_CELL,.size=8,.alignment=8,.first_owned=2,.owned_count=1,.element=1},
        {.kind=XRT_VALUE_ENVIRONMENT,.size=8,.alignment=8,.capture_count=1,.entry_ordinal=8,.entry_signature=3}};
    const XrtValueImage raw = {rows,6,&capture,1,NULL,0,leaves,3,"seed",4,NULL,0};
    XrtValueImagePlans *producer = NULL; OK(xrt_value_image_bind(cb,&raw,lease,&producer));
    const XrtValuePlan *source_signature = NULL,*zero_plan = NULL,*captured_plan = NULL,*cell_plan = NULL;
    OK(xrt_value_image_get(producer,3,&source_signature)); OK(xrt_value_image_get(producer,4,&zero_plan));
    OK(xrt_value_image_get(producer,6,&captured_plan)); OK(xrt_value_image_get(producer,5,&cell_plan));
    XrtCaptureType *zero_type = NULL,*captured_type = NULL,*cell_type = NULL;
    OK(xrt_capture_type_new(cb,zero_plan,&zero_type)); OK(xrt_capture_type_new(cb,captured_plan,&captured_type));
    OK(xrt_capture_type_new(cb,cell_plan,&cell_type));
    XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(cb,&root)); OK(xrt_managed_frame_enter(root,5,&frame));
    int64_t seed = 42;
    OK(xrt_environment_create(frame,0,zero_type,NULL)); OK(xrt_environment_create(frame,1,captured_type,&seed));
    OK(xrt_i64_cell_create(frame,2,cell_type,17));
    XrtBackingTypes foreign = {0}; OK(xrt_backing_types_init(cb,&foreign));
    OK(xrt_string_backing_create(frame,3,&foreign,"other",5,0));
    XrtFunction first = {&code->entries[0],(uintptr_t)(borrow(frame,0)+1),borrow(frame,0)};
    XrtFunction second = {&code->entries[1],(uintptr_t)(borrow(frame,1)+1),borrow(frame,1)};
    XrtModuleSpec module = {0};
    XrtModuleSlotSpec slots[] = {{0,2,XRT_MODULE_SLOT_MUTABLE,0,sizeof(XrtFunction),alignof(XrtFunction)},
        {0,2,0,sizeof(XrtFunction),sizeof(XrtFunction),alignof(XrtFunction)}};
    XrtModuleLayoutSpec spec = {&raw,&module,1,NULL,0,slots,2,sizeof(XrtFunction)*2,alignof(XrtFunction)};
    XrtModuleLayout *layout = NULL; XrtBillingStats baseline = xrt_billing_owner_stats(rb);
    size_t layout_sites = 0;
    for (;; ++layout_sites) {
        xrt_billing_owner_fail_after(rb,layout_sites);
        XrtManagedStatus status = xrt_module_layout_new(rb,&spec,(XrtManagedLease){0},&layout);
        if (status == XRT_MANAGED_OK) break;
        CHECK(status == XRT_MANAGED_OOM && !layout); same_bill(rb,baseline); CHECK(layout_sites < 100);
    }
    xrt_billing_owner_fail_after(rb,SIZE_MAX);
    const XrtValuePlan *state_signature = NULL; OK(xrt_module_layout_plan(layout,2,&state_signature));
    CHECK(state_signature != source_signature);
    for (uint32_t type = 4; type <= 5; ++type) {
        XrtModuleSlotSpec invalid = {0,type,0,0,rows[type-1].size,rows[type-1].alignment};
        XrtModuleLayoutSpec rejected = {&raw,&module,1,NULL,0,&invalid,1,invalid.size,invalid.alignment};
        XrtModuleLayout *empty = NULL; XrtBillingStats before = xrt_billing_owner_stats(rb);
        BAD(xrt_module_layout_new(rb,&rejected,(XrtManagedLease){0},&empty)); CHECK(!empty); same_bill(rb,before);
    }
    baseline = xrt_billing_owner_stats(rb); XrtModuleState *state = NULL; size_t state_sites = 0;
    for (;; ++state_sites) {
        xrt_billing_owner_fail_after(rb,state_sites);
        XrtManagedStatus status = xrt_module_state_new(layout,rb,&state);
        if (status == XRT_MANAGED_OK) break;
        CHECK(status == XRT_MANAGED_OOM && !state); same_bill(rb,baseline); CHECK(state_sites < 100);
    }
    xrt_billing_owner_fail_after(rb,0);
    const XrtValuePlan *paired = NULL; OK(xrt_module_state_plan(state,2,&paired)); CHECK(paired == state_signature);
    BAD(xrt_module_state_plan(state,2,&paired)); CHECK(paired == state_signature);
    paired = NULL; OK(xrt_module_state_plan(state,4,&paired)); CHECK(paired != zero_plan);
    XrtValuePlanSpec env_shape; OK(xrt_value_plan_view(paired,&env_shape)); CHECK(env_shape.kind == XRT_VALUE_ENVIRONMENT);
    paired = NULL; BAD(xrt_module_state_plan(NULL,2,&paired)); CHECK(!paired);
    BAD(xrt_module_state_plan(state,0,&paired)); BAD(xrt_module_state_plan(state,7,&paired)); CHECK(!paired);
    XrtModuleAccess access; OK(xrt_module_access(state,0,&access));
    size_t calls = receiver.calls + creator.calls;
    BAD(xrt_module_replace(access.reference,&first));
    OK(xrt_module_begin(state,0)); XrtModuleRef *reference = NULL;
    XrtFunction bad[] = {first,first,first,first,first};
    bad[0].entry = NULL; bad[1].owner = NULL; bad[2].owner = borrow(frame,2);
    bad[2].environment = (uintptr_t)(bad[2].owner+1); bad[3].environment = 0;
    bad[4].owner = borrow(frame,3); bad[4].environment = (uintptr_t)(bad[4].owner+1);
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        BAD(xrt_module_construct(state,0,&bad[i],&reference)); CHECK(!reference);
        CHECK(atomic_load(&first.owner->references) == 1);
    }
    /* The caller has already admitted NoSuspend weakening. Independent plans
     * and the actual stronger Env signature do not change this value's type. */
    OK(xrt_module_construct(state,0,&first,&reference)); OK(xrt_module_publish(reference));
    OK(xrt_module_initialize(state,1,&first)); OK(xrt_module_ready(state,0));
    const void *payload = NULL; OK(xrt_module_borrow(reference,&payload)); check_function(payload,first);
    XrtExternalOwner external = {0}; OK(xrt_module_external_owner(reference,0,&external));
    CHECK(external.owner == (XrtManagedHeader **)((uint8_t *)payload+offsetof(XrtFunction,owner)) &&
        *external.owner == first.owner);
    XrtExternalOwner absent = {0}; BAD(xrt_module_external_owner(reference,1,&absent)); CHECK(!absent.owner);
    XrtPlace temporary = {.frame=frame,.slot=4,.nulls=XRT_PLACE_NONNULL};
    XrtPlace state_owner = {.external=&external,.nulls=XRT_PLACE_NONNULL};
    BAD(xrt_place_move_replace(temporary,state_owner,NULL));
    /* The immutable member published the shared graph, so every thread
     * counts this owner atomically. */
    int32_t original_references = atomic_load(&first.owner->references);
    CHECK(original_references < 0 && original_references != XR_SIGNED_RC_IMMORTAL);
    OK(xrt_place_copy_replace(temporary,state_owner,NULL));
    CHECK(borrow(frame,4) == first.owner && atomic_load(&first.owner->references) == original_references-1);
    XrtEnvironmentBorrow pinned = {0}; OK(xrt_environment_borrow_owned(borrow(frame,4),&pinned));
    CHECK(pinned.payload == (const void *)first.environment);
    OK(xrt_managed_slot_drop(frame,4)); CHECK(atomic_load(&first.owner->references) == original_references);
    XrtModuleRef *immutable = NULL; OK(xrt_module_reference(state,1,&immutable)); BAD(xrt_module_replace(immutable,&second));
    /* An immutable member is frozen: readers on every thread borrow it without
     * any exclusion flag, while the mutable member keeps its own. */
    XrtExternalOwner shared = {0}; OK(xrt_module_external_owner(immutable,0,&shared));
    CHECK(!shared.busy && external.busy && *shared.owner == first.owner);
    ExternalBusy other = {immutable, (bool *)1}; xr_thread_t reader;
    CHECK(xr_thread_create(&reader,external_busy_of,&other)); CHECK(xr_thread_join(reader,NULL) == 0);
    CHECK(!other.busy);
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) { BAD(xrt_module_replace(reference,&bad[i])); check_function(payload,first); }
    int32_t held = atomic_load(&first.owner->references);
    const int32_t limits[] = {INT32_MAX,-INT32_MAX};
    for (size_t i = 0; i < sizeof(limits)/sizeof(*limits); ++i) {
        atomic_store(&first.owner->references,limits[i]);
        CHECK(xrt_module_replace(reference,&first) == XRT_MANAGED_REFCOUNT);
        CHECK(atomic_load(&first.owner->references) == limits[i]); check_function(payload,first);
    }
    atomic_store(&first.owner->references,held);
    XrtFunction snapshot = {0}; OK(xrt_module_copy(reference,&snapshot)); check_function(&snapshot,first);
    OK(xrt_module_replace(reference,&second)); check_function(payload,second); check_function(&snapshot,first);
    OK(xrt_managed_slot_drop(frame,1));
    creator.function_watched = second.owner; creator.function_payload = payload; creator.function_expected = first;
    creator.function_reference = reference; creator.function_state = state;
    OK(xrt_module_replace(reference,&snapshot)); CHECK(creator.function_checks == 1); check_function(payload,first);
    CHECK(calls == receiver.calls + creator.calls);
    xrt_capture_type_drop(&zero_type); xrt_capture_type_drop(&captured_type); xrt_capture_type_drop(&cell_type);
    xrt_backing_types_drop(&foreign); xrt_value_image_drop(&producer);
    OK(xrt_managed_root_destroy(&root)); xrt_billing_owner_drop(cb);
    CHECK(xrt_value_plan_retain((XrtValuePlan *)state_signature));
    xrt_module_layout_drop(&layout); function_code_drop(code);
    CHECK(!code_retirements && creator.leases && creator.blocks && creator.bytes);
    XrtEnvironmentBorrow recovered = {0}; OK(xrt_environment_borrow_owned(snapshot.owner,&recovered));
    XrtValuePlanSpec recovered_shape; OK(xrt_value_plan_view(recovered.plan,&recovered_shape));
    CHECK(recovered_shape.entry.ordinal == 7 && recovered_shape.code.context == code && !strcmp(code->literal,"literal"));
    xrt_module_state_drop(&state); xrt_billing_owner_drop(rb);
    CHECK(receiver.leases && receiver.bytes && receiver.blocks && !code_retirements);
    OK(xrt_value_plan_view(state_signature,&recovered_shape));
    xrt_value_drop(state_signature,&snapshot);
    xrt_value_plan_drop((XrtValuePlan *)state_signature);
    CHECK(!receiver.leases && !receiver.bytes && !receiver.blocks);
    CHECK(code_retirements == 1 && !creator.leases && !creator.bytes && !creator.blocks);
    printf("Function State: independent plans, Env/code retirement, guarded storage and OOM rollback %zu/%zu PASS\n",layout_sites,state_sites);
}
static void payloadless_sum_state(void) {
    static const XrtValueImageVariant variants[257] = {{0, 0}};
    static const XrtValueImageType enum_type = {.kind=XRT_VALUE_SUM, .size=2, .alignment=2,
        .sum_tag_size=2, .sum_payload=2, .variant_count=257};
    static const XrtValueImage values = {.types=&enum_type, .type_count=1,
        .variants=variants, .variant_count=257};
    static const XrtModuleSpec module = {0};
    static const XrtModuleSlotSpec slots[] = {
        {0,1,XRT_MODULE_SLOT_MUTABLE,0,2,2}, {0,1,0,2,2,2}
    };
    XrtModuleLayoutSpec spec = {&values,&module,1,NULL,0,slots,2,4,2};
    Audit audit = {0};
    XrtBillingOwner *billing = billing_new(&audit, SIZE_MAX);
    XrtModuleLayout *layout = NULL;
    XrtModuleState *state = NULL;
    OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    OK(xrt_module_state_new(layout,billing,&state));
    OK(xrt_module_begin(state,0));
    uint16_t first = 17, last = 256, invalid = 257;
    XrtModuleRef *reference = NULL;
    BAD(xrt_module_construct(state,0,&invalid,&reference));
    CHECK(!reference);
    OK(xrt_module_construct(state,0,&first,&reference));
    OK(xrt_module_publish(reference));
    BAD(xrt_module_initialize(state,1,&invalid));
    OK(xrt_module_initialize(state,1,&last));
    OK(xrt_module_ready(state,0));
    uint16_t snapshot = 0;
    OK(xrt_module_copy(reference,&snapshot));
    CHECK(snapshot == first);
    BAD(xrt_module_replace(reference,&invalid));
    OK(xrt_module_copy(reference,&snapshot));
    CHECK(snapshot == first);
    OK(xrt_module_replace(reference,&last));
    OK(xrt_module_copy(reference,&snapshot));
    CHECK(snapshot == last);

    xrt_module_state_drop(&state);
    xrt_module_layout_drop(&layout);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.bytes && !audit.blocks);
}
static void tagged_string_state(void) {
    const XrtValueImageType rows[] = {
        {.kind=XRT_VALUE_STRING,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_SUM,.size=sizeof(MaybeString),.alignment=alignof(MaybeString),
            .dynamic_owners=1,.field_count=1,.sum_tag_size=1,.sum_payload=offsetof(MaybeString,value),.variant_count=2}
    };
    const XrtValueImageSlot field = {.type=1,.offset=offsetof(MaybeString,value)};
    const XrtValueImageVariant variants[] = {{0,0},{0,1}};
    const size_t owner_offset = 0;
    const XrtValueImage values = {rows,2,&field,1,NULL,0,&owner_offset,1,NULL,0,variants,2};
    const XrtModuleSpec module = {0};
    const XrtModuleSlotSpec slot = {0,2,XRT_MODULE_SLOT_MUTABLE,0,sizeof(MaybeString),alignof(MaybeString)};
    const XrtModuleLayoutSpec spec = {&values,&module,1,NULL,0,&slot,1,sizeof(MaybeString),alignof(MaybeString)};
    Audit audit = {0};
    XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtModuleLayout *layout = NULL;
    XrtModuleState *state = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtBackingTypes setup = {0};
    OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    OK(xrt_module_state_new(layout,billing,&state));
    OK(xrt_backing_types_init(billing,&setup));
    OK(xrt_managed_root_new(billing,&root));
    OK(xrt_managed_frame_enter(root,3,&frame));
    OK(xrt_string_backing_create(frame,0,&setup,"old",3,0));
    OK(xrt_string_backing_create(frame,1,&setup,"new",3,0));
    MaybeString previous = {1,borrow(frame,0)}, next = {1,borrow(frame,1)}, invalid = {2,NULL};
    XrtModuleRef *ref = NULL;
    OK(xrt_module_begin(state,0));
    BAD(xrt_module_construct(state,0,&invalid,&ref));
    OK(xrt_module_construct(state,0,&previous,&ref));
    OK(xrt_module_publish(ref));
    OK(xrt_module_ready(state,0));
    BAD(xrt_module_replace(ref,&invalid));
    int64_t scalar = 9;
    OK(xrt_array_backing_i64_create(frame,2,&setup,&scalar,1,1));
    MaybeString wrong_family = {1,borrow(frame,2)};
    BAD(xrt_module_replace(ref,&wrong_family));
    CHECK(atomic_load(&wrong_family.value->references) == 1);
    int32_t before = atomic_exchange(&next.value->references,INT32_MAX);
    CHECK(xrt_module_replace(ref,&next) == XRT_MANAGED_REFCOUNT);
    atomic_store(&next.value->references,before);
    BAD(xrt_module_copy(ref,&next));
    CHECK(next.tag == 1 && next.value == borrow(frame,1));
    CHECK(atomic_load(&previous.value->references) == 2 && atomic_load(&next.value->references) == before);
    MaybeString snapshot = {0};
    OK(xrt_module_copy(ref,&snapshot));
    OK(xrt_module_replace(ref,&next));
    CHECK(snapshot.tag == 1 && snapshot.value == previous.value && atomic_load(&previous.value->references) == 2);
    const XrtValuePlan *plan = NULL;
    OK(xrt_module_layout_plan(layout,2,&plan));
    xrt_value_drop(plan,&snapshot);
    xrt_module_state_drop(&state);
    CHECK(atomic_load(&previous.value->references) == 1 && atomic_load(&next.value->references) == before);
    xrt_module_layout_drop(&layout);
    OK(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&setup);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.bytes && !audit.blocks);
}
static void recursive_sum_state_identity(void) {
    typedef struct RecursiveValue {
        uint8_t tag;
        union { int64_t number; XrtManagedHeader *children; } payload;
    } RecursiveValue;
    enum { LEAF, BRANCH };
    const XrtValueImageType rows[] = {
        {.kind=XRT_VALUE_I64,.size=sizeof(int64_t),.alignment=alignof(int64_t)},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=sizeof(XrtManagedHeader *),.alignment=alignof(XrtManagedHeader *),
            .owned_count=1,.element=3},
        {.kind=XRT_VALUE_SUM,.size=sizeof(RecursiveValue),.alignment=alignof(RecursiveValue),
            .dynamic_owners=1,.field_count=2,.sum_tag_size=1,.sum_payload=offsetof(RecursiveValue,payload),
            .variant_count=2}
    };
    const XrtValueImageSlot recursive_fields[] = {
        {.type=1,.offset=offsetof(RecursiveValue,payload)},
        {.type=2,.offset=offsetof(RecursiveValue,payload)}
    };
    const XrtValueImageVariant variants[] = {{0,1},{1,1}};
    const size_t recursive_owned_offset = 0;
    const XrtValueImage recursive_image = {.types=rows,.type_count=3,.slots=recursive_fields,.slot_count=2,
        .owned_offsets=&recursive_owned_offset,.owned_count=1,.variants=variants,.variant_count=2};
    const XrtModuleSpec module = {0};
    const XrtModuleSlotSpec slot = {0,3,XRT_MODULE_SLOT_MUTABLE,0,sizeof(RecursiveValue),alignof(RecursiveValue)};
    const XrtModuleLayoutSpec spec = {&recursive_image,&module,1,NULL,0,&slot,1,sizeof(RecursiveValue),alignof(RecursiveValue)};

    Audit audit = {0};
    XrtBillingOwner *billing = billing_new(&audit,SIZE_MAX);
    XrtModuleLayout *layout = NULL, *foreign_layout = NULL;
    XrtModuleState *state = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtBoundInlineArray own = {0}, foreign = {0};
    OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout));
    OK(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&foreign_layout));
    OK(xrt_module_layout_inline_array(layout,2,&own));
    OK(xrt_module_layout_inline_array(foreign_layout,2,&foreign));
    CHECK(own.element != foreign.element && own.ops != foreign.ops);
    OK(xrt_module_state_new(layout,billing,&state));
    OK(xrt_managed_root_new(billing,&root));
    OK(xrt_managed_frame_enter(root,3,&frame));

    const RecursiveValue old_leaf = {.tag=LEAF,.payload.number=17};
    const RecursiveValue new_leaf = {.tag=LEAF,.payload.number=29};
    OK(xrt_array_backing_inline_create(frame,0,own.ops,&old_leaf,1,1));
    OK(xrt_array_backing_inline_create(frame,1,foreign.ops,&new_leaf,1,1));
    OK(xrt_array_backing_inline_create(frame,2,own.ops,&new_leaf,1,1));
    const RecursiveValue previous = {.tag=BRANCH,.payload.children=borrow(frame,0)};
    const RecursiveValue wrong = {.tag=BRANCH,.payload.children=borrow(frame,1)};
    const RecursiveValue next = {.tag=BRANCH,.payload.children=borrow(frame,2)};
    XrtModuleRef *ref = NULL;
    OK(xrt_module_begin(state,0));
    OK(xrt_module_construct(state,0,&previous,&ref));
    OK(xrt_module_publish(ref));
    OK(xrt_module_ready(state,0));

    int32_t wrong_references = atomic_load(&wrong.payload.children->references);
    BAD(xrt_module_replace(ref,&wrong));
    CHECK(atomic_load(&wrong.payload.children->references) == wrong_references);
    RecursiveValue snapshot = {0}, updated = {0};
    OK(xrt_module_copy(ref,&snapshot));
    CHECK(snapshot.tag == BRANCH && snapshot.payload.children == previous.payload.children);
    OK(xrt_module_replace(ref,&next));
    OK(xrt_module_copy(ref,&updated));
    CHECK(updated.tag == BRANCH && updated.payload.children == next.payload.children);

    xrt_module_state_drop(&state);
    OK(xrt_managed_root_destroy(&root));
    const void *row = NULL;
    RecursiveValue observed;
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)snapshot.payload.children,own.element,0,&row));
    memcpy(&observed,row,sizeof(observed));
    CHECK(observed.tag == LEAF && observed.payload.number == old_leaf.payload.number);
    row = NULL;
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)updated.payload.children,own.element,0,&row));
    memcpy(&observed,row,sizeof(observed));
    CHECK(observed.tag == LEAF && observed.payload.number == new_leaf.payload.number);

    xrt_value_drop(own.element,&updated);
    xrt_value_drop(own.element,&snapshot);
    xrt_module_layout_drop(&foreign_layout);
    xrt_module_layout_drop(&layout);
    xrt_billing_owner_drop(billing);
    CHECK(!audit.leases && !audit.bytes && !audit.blocks);
}
int main(void) {
    recursive_sum_state_identity(); tagged_string_state(); payloadless_sum_state(); mixed_scalar_group(); optional_scalar_group();
    atomic_channel_pair(); atomic_i64_group_span(); atomic_record(); family_borrows(); array_state_guards();
    compact_array_state(false,false); compact_array_state(true,false);
    compact_array_state(false,true); compact_array_state(true,true);
    inline_array_state(); local_byte_sender_array_state();
    allocation_failures(); scalar_admission();
    metadata_and_rejection(); deep_nullable(); nullable_class_state();
    string_map_state(false); string_map_state(true); function_state();
    immortal_constraints(); immortal_stops_at_class();
    puts("fixed module State kernel passed"); return 0;
}
