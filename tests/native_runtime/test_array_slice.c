/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_array_slice.c - Real hidden keepers without an owning Slice value
 */
#include "runtime/native/xnative_array_slice.h"
#include "slot_support.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_host_nullable.h"
#include "runtime/native/xnative_value_image.h"
#include "runtime/native/xnative_value_plan.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_state.h"
#include "xray_native_values.h"
#include "base/xmalloc.h"
#include "runtime_entries.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)

/* Reads where the window says its elements are. */
static uint64_t element(const XrtReadonlyWindow *window, XrtBackingArrayKind kind, int64_t index) {
    CHECK(xrt_window_admitted(window, kind, false) && (uint64_t)index < window->count);
    return xrt_window_load_bits(window->data, kind, index);
}
/* `count` elements of an Array or String from `start` on, whether it has them or not. */
static XrtReadonlyWindow run(const XrtManagedHeader *owner, XrtBackingArrayKind kind, size_t start, size_t count) {
    const unsigned char *data = xrt_backing_string_matches(owner) ?
        (const unsigned char *)((const XrtStringBacking *)owner)->bytes : ((const XrtArrayBacking *)owner)->elements;
    return (XrtReadonlyWindow){owner, data + start * xrt_backing_array_stride(kind), count};
}
typedef struct SliceStorage { XrtReadonlyWindowBundle value, child; } SliceStorage;
static XrtInlineValueHome home(XrtManagedFrame *frame, SliceStorage *storage, bool child) {
    return (XrtInlineValueHome){frame, child ? &storage->child : &storage->value, child ? 1u : 0u};
}
static void kernel(XrtBackingArrayKind kind) {
    XrtBillingOwner *billing = NULL; XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    XrtBackingTypes types = {0};
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    XrtBillingStats initial = xrt_billing_owner_stats(billing);
    OK(xrt_backing_types_init(billing, &types));
    OK(xrt_managed_root_new(billing, &root));
    const size_t offsets[] = {offsetof(SliceStorage, value.hold), offsetof(SliceStorage, child.hold),
        SIZE_MAX, SIZE_MAX};
    XrtManagedFrameSpec layout = {.slot_count=4, .payload_size=sizeof(SliceStorage),
        .payload_alignment=_Alignof(SliceStorage), .owned_offsets=offsets};
    OK(xrt_managed_frame_enter_layout(root, &layout, &frame));
    SliceStorage *storage = NULL; void *payload = NULL; size_t bytes = 0;
    OK(xrt_managed_frame_payload(frame, &payload, &bytes)); storage = payload;
    CHECK(bytes == sizeof(*storage));
    int64_t integers[] = {11, 22, 33}; uint8_t octets[] = {11, 22, 33};
    if (kind == XRT_BACKING_ARRAY_I64) OK(SLOT_INTO(frame, 2, xrt_array_backing_i64_create(&types, integers, 3, 3, &slot_out)));
    else OK(SLOT_INTO(frame, 2, xrt_array_backing_u8_create(&types, octets, 3, 3, &slot_out)));
    XrtManagedHeader *header = NULL; OK(xrt_managed_slot_borrow(frame, 2, &header)); CHECK(header);
    XrtInlineValueHome primary = home(frame, storage, false), child = home(frame, storage, true);
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    OK(xrt_window_range_bind(&primary, kind, header, 1, 3));
    const XrtReadonlyWindow *window = &storage->value.value;
    CHECK(storage->value.hold == header && window->owner == header && window->count == 2 &&
        window->data == run(header, kind, 1, 2).data);
    CHECK(element(window, kind, 0) == 22 && element(window, kind, 1) == 33);
    const XrtBackingArrayKind other = kind == XRT_BACKING_ARRAY_I64 ? XRT_BACKING_ARRAY_U8 : XRT_BACKING_ARRAY_I64;
    CHECK(!xrt_window_admitted(window, other, false) && !xrt_window_admitted(NULL, kind, false));
    /* No window reaches before, past, or between the elements of its owner. */
    const size_t stride = xrt_backing_array_stride(kind);
    const XrtReadonlyWindow past = run(header, kind, 1, 3), beyond = run(header, kind, 4, 0),
        endless = run(header, kind, 1, SIZE_MAX), before_first = {header, run(header, kind, 0, 0).data - stride, 1},
        between = {header, run(header, kind, 0, 0).data + 1, 1}, last = run(header, kind, 3, 0);
    CHECK(!xrt_window_admitted(&past, kind, false) && !xrt_window_admitted(&beyond, kind, false) &&
        !xrt_window_admitted(&endless, kind, false) && !xrt_window_admitted(&before_first, kind, false));
    CHECK(xrt_window_admitted(&between, kind, false) == (stride == 1) && xrt_window_admitted(&last, kind, false));
    XrtReadonlyWindowBundle saved = storage->value;
    CHECK(xrt_window_range_bind(&primary, kind, header, 4, 4) == XRT_MANAGED_BOUNDS);
    CHECK(!memcmp(&saved, &storage->value, sizeof(saved)));
    CHECK(xrt_window_range_bind(&primary, kind, header, -1, 2) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_window_range_bind(&primary, other, header, 0, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_window_range_reborrow(&child, kind, window, 1, 0, false) == XRT_MANAGED_BOUNDS);
    int32_t references = atomic_load(&header->references);
    atomic_store(&header->references, -INT32_MAX);
    CHECK(xrt_window_range_bind(&primary, kind, header, 0, 1) == XRT_MANAGED_REFCOUNT);
    CHECK(!memcmp(&saved, &storage->value, sizeof(saved)));
    atomic_store(&header->references, references);
    OK(xrt_window_range_reborrow(&primary, kind, window, 0, 2, false));
    CHECK(!memcmp(&saved, &storage->value, sizeof(saved)));
    CHECK(atomic_load(&header->references) == references);
    OK(xrt_window_range_reborrow(&child, kind, window, 1, 0, true));
    CHECK(xrt_window_range_reborrow(&child, kind, window, 2, 3, false) == XRT_MANAGED_BOUNDS);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.allocations == after.allocations && before.bytes == after.bytes && before.blocks == after.blocks);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    OK(xrt_managed_slot_drop(frame, 2));
    CHECK(!memcmp(&saved,&storage->value,sizeof(saved)));
    XrtBillingStats clear_before=xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing,0);
    OK(xrt_window_clear(primary.frame,primary.value,primary.first_owner));
    CHECK(!storage->value.hold && !storage->value.value.owner && !storage->value.value.data);
    OK(xrt_window_clear(primary.frame,primary.value,primary.first_owner));
    XrtBillingStats clear_after=xrt_billing_owner_stats(billing);
    CHECK(clear_after.allocations==clear_before.allocations && clear_after.bytes==clear_before.bytes &&
        clear_after.blocks==clear_before.blocks);
    xrt_billing_owner_fail_after(billing,SIZE_MAX);
    CHECK(element(&storage->child.value, kind, 0) == 33);
    OK(SLOT_INTO(frame, 3, xrt_window_copy_create(&types, kind, &storage->child.value, &slot_out)));
    XrtManagedHeader *copy = NULL; OK(xrt_managed_slot_borrow(frame, 3, &copy)); CHECK(copy && copy != header);
    CHECK(array_bits(copy, kind, 0) == 33);
    xrt_backing_types_drop(&types);
    CHECK(element(&storage->child.value, kind, 0) == 33);
    OK(xrt_window_range_reborrow(&primary, kind, &storage->child.value, 0, 1, false));
    OK(xrt_window_clear(child.frame,child.value,child.first_owner));
    CHECK(storage->value.hold == header);
    OK(xrt_managed_root_destroy(&root));
    XrtBillingStats final = xrt_billing_owner_stats(billing);
    CHECK(final.bytes == initial.bytes && final.blocks == initial.blocks);
    xrt_billing_owner_drop(billing);
}

static XrtValuePlan *window_plan(XrtBillingOwner *billing, XrtValuePlanSpec spec) {
    XrtValuePlan *plan = NULL;
    CHECK(xrt_value_plan_admits(&spec));
    OK(xrt_value_plan_new(billing, &spec, &plan));
    return plan;
}

static void fixed_record_window(void) {
    typedef struct Row { int64_t id; XrtManagedHeader *title; int64_t views; } Row;
    typedef struct Storage { XrtReadonlyWindowBundle value, child; } Storage;
    XrtBillingOwner *billing = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtBackingTypes types = {0};
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    const XrtBillingStats initial = xrt_billing_owner_stats(billing);
    OK(xrt_backing_types_init(billing, &types));
    OK(xrt_managed_root_new(billing, &root));
    const size_t owners[] = {offsetof(Storage, value.hold), offsetof(Storage, child.hold), SIZE_MAX};
    const XrtManagedFrameSpec layout = {.slot_count=3, .payload_size=sizeof(Storage),
        .payload_alignment=_Alignof(Storage), .owned_offsets=owners};
    void *payload = NULL;
    OK(xrt_managed_frame_enter_payload(root, &layout, &frame, &payload));
    Storage *storage = payload;
    const XrtInlineValueHome primary = {frame, &storage->value, 0}, child = {frame, &storage->child, 1};
    const size_t zero = 0, title = offsetof(Row, title);
    XrtValuePlan *number = window_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_I64,
        .size=sizeof(int64_t), .alignment=_Alignof(int64_t)});
    XrtValuePlan *string = window_plan(billing, (XrtValuePlanSpec){.kind=XRT_VALUE_STRING,
        .size=sizeof(void *), .alignment=_Alignof(void *), .owned_offsets=&zero, .owned_count=1});
    const XrtValueSlotSpec fields[] = {{number,0,"id",2,0}, {string,title,"title",5,0},
        {number,offsetof(Row, views),"views",5,0}};
    const XrtValuePlanSpec record = {.kind=XRT_VALUE_RECORD, .size=sizeof(Row), .alignment=_Alignof(Row),
        .fields=fields, .field_count=3, .owned_offsets=&title, .owned_count=1};
    XrtValuePlan *row = window_plan(billing, record), *other = window_plan(billing, record);
    XrtValuePlanSpec slice = {.kind=XRT_VALUE_SLICE_RECORD, .size=sizeof(XrtReadonlyWindow),
        .alignment=_Alignof(XrtReadonlyWindow)};
    CHECK(!xrt_value_plan_admits(&slice));
    slice.element = number;
    CHECK(!xrt_value_plan_admits(&slice));
    slice.element = row;
    XrtValuePlan *view = window_plan(billing, slice);
    XrtValueImageType image_rows[] = {
        {.kind=XRT_VALUE_I64, .size=sizeof(int64_t), .alignment=_Alignof(int64_t)},
        {.kind=XRT_VALUE_RECORD, .size=1, .alignment=1},
        {.kind=XRT_VALUE_SLICE_RECORD, .size=sizeof(XrtReadonlyWindow), .alignment=_Alignof(XrtReadonlyWindow),
            .element=2}};
    const XrtValueImage image = {.types=image_rows, .type_count=3};
    OK(xrt_value_image_admit(billing, &image));
    image_rows[2].element = 1;
    CHECK(xrt_value_image_admit(billing, &image) == XRT_MANAGED_ARGUMENT);
    image_rows[2].element = 3;
    CHECK(xrt_value_image_admit(billing, &image) == XRT_MANAGED_ARGUMENT);
    XrtValueSlotSpec slots[] = {{.type=row}, {.type=row, .offset=sizeof(Row)}, {.type=row, .offset=2*sizeof(Row)}};
    const size_t offsets[] = {title, title + sizeof(Row), title + 2*sizeof(Row)};
    const XrtValuePlanSpec tuple = {.kind=XRT_VALUE_TUPLE, .size=3*sizeof(Row), .alignment=_Alignof(Row),
        .fields=slots, .field_count=3, .owned_offsets=offsets, .owned_count=3};
    XrtValuePlan *fixed = window_plan(billing, tuple);
    slots[1].type = other;
    XrtValuePlan *mixed = window_plan(billing, tuple);

    OK(SLOT_INTO(frame, 2, xrt_string_backing_create(&types, "kept", 4, 0, &slot_out)));
    XrtManagedHeader *text = NULL;
    OK(xrt_managed_slot_borrow(frame, 2, &text));
    const Row rows[] = {{10,text,20}, {11,text,21}, {12,text,22}};
    const int32_t refs = atomic_load(&text->references);
    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    const XrtInlineValueHome wrong_slot = {frame, &storage->value, 1};
    CHECK(xrt_fixed_window_bind(&wrong_slot, fixed, rows, 0, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_fixed_window_bind(&primary, mixed, rows, 0, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_fixed_window_bind(&primary, row, rows, 0, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_fixed_window_bind(&primary, fixed, (const unsigned char *)rows + 1, 0, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_fixed_window_bind(&primary, fixed, rows, -1, 1) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_fixed_window_bind(&primary, fixed, rows, 0, INT64_MAX) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_fixed_window_bind(&primary, fixed, rows, 2, 1) == XRT_MANAGED_BOUNDS);
    CHECK(!storage->value.hold && before.allocations == xrt_billing_owner_stats(billing).allocations);
    OK(xrt_fixed_window_bind(&primary, fixed, rows, 1, 3));
    const XrtReadonlyWindowBundle saved = storage->value;
    CHECK(saved.hold && saved.hold == saved.value.owner && saved.value.data == (const unsigned char *)&rows[1] && saved.value.count == 2);
    CHECK(atomic_load(&text->references) == refs && before.blocks + 1 == xrt_billing_owner_stats(billing).blocks);
    const void *borrow = NULL;
    OK(xrt_window_read_record(&saved.value, row, 0, &borrow));
    CHECK(borrow == &rows[1]);
    CHECK(xrt_window_read_record(&saved.value, other, 0, &borrow) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_window_read_record(&saved.value, row, -1, &borrow) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_window_read_record(&saved.value, row, 2, &borrow) == XRT_MANAGED_BOUNDS);
    const XrtReadonlyWindow forged = {saved.hold, (const unsigned char *)&rows[0], 1},
        overflow = {saved.hold, saved.value.data, SIZE_MAX}, foreign = run(text, XRT_BACKING_ARRAY_U8, 0, 1);
    CHECK(xrt_window_read_record(&forged, row, 0, &borrow) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_window_read_record(&foreign, row, 0, &borrow) == XRT_MANAGED_ARGUMENT);
    CHECK(borrow == &rows[1]);
    CHECK(!xrt_window_admitted(&saved.value, XRT_BACKING_ARRAY_I64, false) &&
        xrt_window_admitted(&saved.value, XRT_BACKING_ARRAY_COUNT, false) &&
        !xrt_window_admitted(&saved.value, XRT_BACKING_ARRAY_COUNT, true));
    CHECK(xrt_window_rebind(&child, XRT_BACKING_ARRAY_COUNT, &foreign) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_window_rebind(&child, XRT_BACKING_ARRAY_COUNT, &overflow) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_window_rebind(&child, XRT_BACKING_ARRAY_U8, &saved.value) == XRT_MANAGED_ARGUMENT);
    XrtManagedHeader *copy = NULL;
    CHECK(xrt_window_copy_create(&types, XRT_BACKING_ARRAY_COUNT, &saved.value, &copy) == XRT_MANAGED_ARGUMENT && !copy);
    const int32_t keepers = atomic_load(&saved.hold->references);
    atomic_store(&saved.hold->references, -INT32_MAX);
    CHECK(xrt_window_rebind(&child, XRT_BACKING_ARRAY_COUNT, &saved.value) == XRT_MANAGED_REFCOUNT);
    atomic_store(&saved.hold->references, keepers);
    CHECK(xrt_window_range_reborrow(&child, XRT_BACKING_ARRAY_COUNT, &saved.value, 1, 3, false) == XRT_MANAGED_BOUNDS);
    CHECK(!storage->child.hold);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_fixed_window_bind(&primary, fixed, rows, 0, 3) == XRT_MANAGED_OOM);
    CHECK(!memcmp(&saved, &storage->value, sizeof(saved)));
    OK(xrt_window_rebind(&child, XRT_BACKING_ARRAY_COUNT, &saved.value));
    OK(xrt_window_range_reborrow(&child, XRT_BACKING_ARRAY_COUNT, &storage->child.value, 1, 0, true));
    CHECK(storage->child.hold == saved.hold);
    OK(xrt_window_clear(frame, primary.value, primary.first_owner));
    xrt_value_plan_drop(mixed);
    xrt_value_plan_drop(fixed);
    xrt_value_plan_drop(view);
    xrt_value_plan_drop(row);
    OK(xrt_window_read_record(&storage->child.value, row, 0, &borrow));
    CHECK(borrow == &rows[2]);
    OK(xrt_window_range_reborrow(&child, XRT_BACKING_ARRAY_COUNT, &storage->child.value, 1, 1, false));
    CHECK(!storage->child.value.count && xrt_window_read_record(&storage->child.value, row, 0, &borrow) == XRT_MANAGED_BOUNDS);
    OK(xrt_window_clear(frame, child.value, child.first_owner));
    CHECK(!storage->child.hold && atomic_load(&text->references) == refs);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    xrt_value_plan_drop(number);
    xrt_value_plan_drop(string);
    xrt_value_plan_drop(other);
    OK(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&types);
    const XrtBillingStats final = xrt_billing_owner_stats(billing);
    CHECK(final.bytes == initial.bytes && final.blocks == initial.blocks);
    xrt_billing_owner_drop(billing);
}

static void string_window(void) {
    typedef struct WindowStorage {
        XrtReadonlyWindowBundle value, child;
    } WindowStorage;
    XrtBillingOwner *billing = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtBackingTypes types = {0};
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    XrtBillingStats initial = xrt_billing_owner_stats(billing);
    OK(xrt_backing_types_init(billing, &types));
    OK(xrt_managed_root_new(billing, &root));
    const size_t offsets[] = {offsetof(WindowStorage, value.hold), offsetof(WindowStorage, child.hold),
        SIZE_MAX, SIZE_MAX};
    const XrtManagedFrameSpec layout = {.slot_count=4, .payload_size=sizeof(WindowStorage),
        .payload_alignment=_Alignof(WindowStorage), .owned_offsets=offsets};
    void *payload = NULL;
    OK(xrt_managed_frame_enter_payload(root, &layout, &frame, &payload));
    WindowStorage *storage = payload;
    const unsigned char text[] = {'A', 0, 195, 169};
    OK(SLOT_INTO(frame, 2, xrt_string_backing_create(&types, (const char *)text, sizeof(text), 0, &slot_out)));
    XrtManagedHeader *owner = NULL;
    OK(xrt_managed_slot_borrow(frame, 2, &owner));

    XrtInlineValueHome whole = {frame, &storage->value, 0};
    XrtInlineValueHome child = {frame, &storage->child, 1};
    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    OK(xrt_string_bytes_bind(&whole, owner));
    CHECK(storage->value.value.owner == owner && storage->value.hold == owner);
    XrtReadonlyWindowBundle saved = storage->value;
    CHECK(!memcmp(&saved, &storage->value, sizeof(saved)));
    CHECK(saved.value.count == sizeof(text) && element(&saved.value, XRT_BACKING_ARRAY_U8, 3) == 169);
    CHECK(!xrt_window_admitted(&saved.value, XRT_BACKING_ARRAY_U8, true) &&
        !xrt_window_admitted(&saved.value, XRT_BACKING_ARRAY_I64, false));
    OK(xrt_window_range_reborrow(&child, XRT_BACKING_ARRAY_U8, &storage->value.value, 2, 0, true));
    CHECK(storage->child.hold == owner);
    OK(xrt_managed_slot_drop(frame, 2));
    OK(xrt_window_clear(whole.frame, whole.value, whole.first_owner));
    CHECK(element(&storage->child.value, XRT_BACKING_ARRAY_U8, 1) == 169);
    const XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.allocations == after.allocations && before.bytes == after.bytes && before.blocks == after.blocks);

    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    OK(xrt_managed_slot_drop(frame, 3));
    OK(SLOT_INTO(frame, 3, xrt_window_copy_create(&types, XRT_BACKING_ARRAY_U8, &storage->child.value, &slot_out)));
    XrtManagedHeader *copy = NULL;
    OK(xrt_managed_slot_borrow(frame, 3, &copy));
    CHECK(copy && copy != owner);
    OK(xrt_window_clear(child.frame, child.value, child.first_owner));
    CHECK(array_bits(copy, XRT_BACKING_ARRAY_U8, 0) == 195);
    OK(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&types);
    const XrtBillingStats final = xrt_billing_owner_stats(billing);
    CHECK(final.bytes == initial.bytes && final.blocks == initial.blocks);
    xrt_billing_owner_drop(billing);
}
typedef struct SliceFrameProbe {
    XrtModuleState *state;
    size_t leases, calls, bytes, blocks, cleared;
    bool armed;
} SliceFrameProbe;
typedef struct SliceReceiving { XrtReadonlyWindowBundle value; } SliceReceiving;
static bool slice_provider_retain(void *context) { ++((SliceFrameProbe *)context)->leases; return true; }
static void slice_provider_drop(void *context) {
    SliceFrameProbe *probe = context; CHECK(probe->leases); --probe->leases;
}
static void *slice_provider_allocate(void *context, size_t bytes) {
    SliceFrameProbe *probe = context; ++probe->calls;
    if (probe->armed) {
        CHECK(probe->state); probe->armed = false;
        xrt_module_state_clear(probe->state); ++probe->cleared;
    }
    void *memory = xr_malloc(bytes);
    if (memory) { probe->bytes += bytes; ++probe->blocks; }
    return memory;
}
static void slice_provider_free(void *context, void *memory, size_t bytes) {
    SliceFrameProbe *probe = context;
    CHECK(probe->blocks && probe->bytes >= bytes); --probe->blocks; probe->bytes -= bytes;
    xr_free(memory);
}
static XrtModuleLayout *slice_state_layout(XrtBillingOwner *billing, XrtBackingArrayKind kind) {
    size_t owned = 0;
    XrtValueImageType type = {.kind=kind == XRT_BACKING_ARRAY_I64 ? XRT_VALUE_ARRAY_I64 : XRT_VALUE_ARRAY_U8,
        .size=sizeof(XrtManagedHeader *),.alignment=_Alignof(XrtManagedHeader *),.owned_count=1};
    XrtValueImage image = {.types=&type,.type_count=1,.owned_offsets=&owned,.owned_count=1};
    XrtModuleSpec module = {0};
    XrtModuleSlotSpec slot = {.type=1,.flags=XRT_MODULE_SLOT_MUTABLE,.size=type.size,.alignment=type.alignment};
    XrtModuleLayoutSpec spec = {.values=&image,.modules=&module,.module_count=1,.slots=&slot,.slot_count=1,
        .payload_size=type.size,.payload_alignment=type.alignment};
    XrtModuleLayout *layout = NULL; OK(xrt_module_layout_new(billing, &spec, (XrtManagedLease){0}, &layout));
    return layout;
}
static XrtModuleRef *slice_ready_state(XrtModuleState *state, XrtManagedRoot *root,
    const XrtBackingTypes *types, XrtBackingArrayKind kind) {
    XrtManagedFrame *seed = NULL; OK(frame_enter(root, 1, &seed));
    int64_t integers[] = {41,42,43}; uint8_t octets[] = {41,42,43};
    if (kind == XRT_BACKING_ARRAY_I64) OK(SLOT_INTO(seed, 0, xrt_array_backing_i64_create(types, integers, 3, 3, &slot_out)));
    else OK(SLOT_INTO(seed, 0, xrt_array_backing_u8_create(types, octets, 3, 3, &slot_out)));
    XrtManagedHeader *owner = NULL; OK(xrt_managed_slot_borrow(seed, 0, &owner)); CHECK(owner);
    OK(xrt_module_begin(state, 0)); OK(xrt_module_initialize(state, 0, &owner));
    XrtModuleRef *reference = member_of(state, 0);
    OK(xrt_managed_slot_drop(seed, 0)); OK(xrt_module_ready(state, 0));
    return reference;
}
static void slice_provider_state_probe(XrtBackingArrayKind kind, bool published_hold) {
    SliceFrameProbe probe = {.leases=1}; XrtBillingOwner *frames = NULL, *data = NULL;
    XrtManagedAllocator allocator = {&probe,slice_provider_allocate,slice_provider_free,
        {&probe,slice_provider_retain,slice_provider_drop}};
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &frames)); OK(xrt_billing_owner_new(NULL, SIZE_MAX, &data));
    XrtBillingStats initial_frames = xrt_billing_owner_stats(frames), initial_data = xrt_billing_owner_stats(data);
    XrtManagedRoot *root = NULL, *seed_root = NULL;
    OK(xrt_managed_root_new(frames, &root)); OK(xrt_managed_root_new(data, &seed_root));
    XrtBackingTypes types = {0}; OK(xrt_backing_types_init(data, &types));
    XrtModuleLayout *layout = slice_state_layout(data, kind); OK(xrt_module_state_new(layout, data, &probe.state));
    XrtModuleRef *reference = slice_ready_state(probe.state, seed_root, &types, kind);
    xrt_module_layout_drop(&layout);
    const size_t offsets[] = {offsetof(SliceReceiving,value.hold)};
    XrtManagedFrameSpec spec = {.slot_count=1,.payload_size=sizeof(SliceReceiving),
        .payload_alignment=_Alignof(SliceReceiving),.owned_offsets=offsets};
    XrtManagedFrame *frame = NULL, *later = NULL;
    probe.armed = !published_hold; size_t calls = probe.calls;
    OK(xrt_managed_frame_enter_layout(root, &spec, &frame)); CHECK(probe.calls == calls + 1);
    void *payload = NULL; size_t bytes = 0; OK(xrt_managed_frame_payload(frame, &payload, &bytes));
    CHECK(bytes == sizeof(SliceReceiving)); SliceReceiving *storage = payload;
    XrtInlineValueHome receiving = {frame,&storage->value,0};
    if (published_hold) {
        CHECK(!probe.cleared); const void *value = NULL;
        XrtBillingStats before_frames = xrt_billing_owner_stats(frames), before_data = xrt_billing_owner_stats(data);
        xrt_billing_owner_fail_after(frames, 0); xrt_billing_owner_fail_after(data, 0);
        OK(xrt_module_borrow(reference, &value));
        XrtManagedHeader *backing = *(XrtManagedHeader *const *)value;
        OK(xrt_window_range_bind(&receiving, kind, backing, 1, 3));
        CHECK(storage->value.hold == backing);
        CHECK(xrt_billing_owner_stats(frames).allocations == before_frames.allocations &&
            xrt_billing_owner_stats(data).allocations == before_data.allocations);
        xrt_billing_owner_fail_after(frames, SIZE_MAX); xrt_billing_owner_fail_after(data, SIZE_MAX);
        probe.armed = true; calls = probe.calls;
        OK(xrt_managed_frame_enter_layout(root, &spec, &later)); CHECK(probe.calls == calls + 1);
    } else CHECK(!storage->value.hold);
    CHECK(probe.cleared == 1 && !probe.armed);
    xrt_module_state_drop(&probe.state); CHECK(!probe.state);
    xrt_backing_types_drop(&types); OK(xrt_managed_root_destroy(&seed_root));
    if (published_hold) {
        CHECK(element(&storage->value.value, kind, 0) == 42 && element(&storage->value.value, kind, 1) == 43);
    }
    OK(xrt_managed_root_destroy(&root));
    XrtBillingStats final_data = xrt_billing_owner_stats(data), final_frames = xrt_billing_owner_stats(frames);
    CHECK(final_data.bytes == initial_data.bytes && final_data.blocks == initial_data.blocks &&
        final_frames.bytes == initial_frames.bytes && final_frames.blocks == initial_frames.blocks);
    xrt_billing_owner_drop(data); xrt_billing_owner_drop(frames);
    CHECK(!probe.blocks && !probe.bytes && probe.leases == 1);
}

typedef struct StrictUtf8Storage { XrtHostNullableOwner result; } StrictUtf8Storage;

/* Like generated code: only a successful call stores the String or None. */
static XrtManagedStatus strict_utf8(StrictUtf8Storage *storage, const XrtReadonlyWindow *slice) {
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_window_strict_utf8(slice, 0, &made);
    CHECK(status == XRT_MANAGED_OK || !made);
    if (status == XRT_MANAGED_OK) {
        xrt_managed_home_replace(&storage->result.owner, made);
        storage->result.present = made != NULL;
    }
    return status;
}

static void strict_utf8_transaction(void *context) {
    XrtValueRoot *execution = context;
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    OK(xrt_native_values_prepare(execution, &billing));
    OK(xrt_native_values_backings(execution, &types));
    const size_t offsets[] = {offsetof(StrictUtf8Storage, result.owner), SIZE_MAX, SIZE_MAX, SIZE_MAX};
    const XrtManagedFrameSpec spec = {.slot_count=4, .payload_size=sizeof(StrictUtf8Storage),
        .payload_alignment=_Alignof(StrictUtf8Storage), .owned_offsets=offsets};
    XrtManagedRoot *root = xrt_native_managed_root(0);
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload));
    StrictUtf8Storage *storage = payload;
    const uint8_t content[] = {255, 'A', 0, 195, 169, 255};
    OK(SLOT_INTO(frame, 2, xrt_array_backing_u8_create(types, content, sizeof(content), sizeof(content), &slot_out)));
    OK(SLOT_INTO(frame, 0, xrt_string_backing_create(types, "old", 3, 0, &slot_out)));
    storage->result.present = 1;
    XrtManagedHeader *old = storage->result.owner;
    XrtManagedHeader *bytes = NULL;
    OK(xrt_managed_slot_borrow(frame, 2, &bytes));
    const XrtReadonlyWindow window = run(bytes, XRT_BACKING_ARRAY_U8, 1, 4);
    const XrtReadonlyWindow invalid = run(bytes, XRT_BACKING_ARRAY_U8, 0, 1);
    const XrtReadonlyWindow overflow = run(bytes, XRT_BACKING_ARRAY_U8, 2, SIZE_MAX);
    CHECK(strict_utf8(storage, &overflow) == XRT_MANAGED_BOUNDS);
    XrtManagedHeader *copy = NULL;
    CHECK(xrt_native_window_copy(XRT_BACKING_ARRAY_U8, &overflow, 0, &copy) == XRT_MANAGED_BOUNDS && !copy);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_native_window_copy(XRT_BACKING_ARRAY_U8, &window, 0, &copy) == XRT_MANAGED_OOM && !copy);
    CHECK(strict_utf8(storage, &window) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    OK(SLOT_INTO(frame, 1, xrt_native_window_copy(XRT_BACKING_ARRAY_U8, &window, 0, &slot_out)));
    OK(xrt_managed_slot_borrow(frame, 1, &copy));
    CHECK(copy && copy != bytes);
    OK(xrt_managed_slot_drop(frame, 1));
    CHECK(storage->result.present == 1 && storage->result.owner == old);

    OK(strict_utf8(storage, &invalid));
    CHECK(!storage->result.present && !storage->result.owner);
    OK(strict_utf8(storage, &window));
    OK(xrt_managed_slot_drop(frame, 2));
    const XrtStringBacking *text = (const XrtStringBacking *)storage->result.owner;
    CHECK(storage->result.present == 1 && text && text->length == 4 && text->runes == 3 &&
        !memcmp(text->bytes, content + 1, 4));
    OK(xrt_managed_frame_leave(root, frame));
}

static void strict_utf8_output(void) {
    XrtLocationOwner *locations = NULL;
    XrtExecutionFailure failure = {0};
    XrtValueRoot root = {0};
    CHECK(xrt_locations_create(NULL, 0, &locations) == XRT_LOCATION_OK);
    CHECK(run_embedded_with(locations, &failure, strict_utf8_transaction, &root, &root) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&root));
    xrt_execution_failure_drop(&failure);
    xrt_locations_release(locations);
}
typedef struct LossyUtf8Storage {
    XrtReadonlyWindowBundle input;
} LossyUtf8Storage;

static XrtManagedHeader *lossy_slot(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *owner = NULL;
    OK(xrt_managed_slot_borrow(frame, slot, &owner));
    CHECK(owner);
    return owner;
}

static void lossy_text(const XrtManagedHeader *owner, const void *bytes, size_t length, size_t runes) {
    CHECK(xrt_backing_string_matches(owner));
    const XrtStringBacking *text = (const XrtStringBacking *)owner;
    CHECK(text->length == length && text->runes == runes && text->bytes[length] == 0);
    CHECK(!memcmp(text->bytes, bytes, length));
}

/* Decode into a slot the way generated code does: the String is stored after
 * the decoder returns it. */
static XrtManagedStatus lossy_into(XrtManagedFrame *frame, size_t slot, const XrtReadonlyWindow *window) {
    return SLOT_INTO(frame, slot, xrt_window_lossy_utf8(window, 0, &slot_out));
}
static void lossy_utf8_transaction(void *context) {
    XrtValueRoot *execution = context;
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    OK(xrt_native_values_prepare(execution, &billing));
    OK(xrt_native_values_backings(execution, &types));
    enum { destination, copy, input, wrong_kind, keeper, slot_count };
    const size_t offsets[] = {SIZE_MAX, SIZE_MAX, SIZE_MAX, SIZE_MAX, offsetof(LossyUtf8Storage, input.hold)};
    const XrtManagedFrameSpec spec = {.slot_count=slot_count, .payload_size=sizeof(LossyUtf8Storage),
        .payload_alignment=_Alignof(LossyUtf8Storage), .owned_offsets=offsets};
    XrtManagedRoot *root = xrt_native_managed_root(0);
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload));
    LossyUtf8Storage *storage = payload;
    const XrtInlineValueHome home = {frame, &storage->input, keeper};

    static const uint8_t content[] = {255, 'A', 0, 195, 169, 'Z', 255};
    const int64_t integers[] = {65};
    OK(SLOT_INTO(frame, input, xrt_array_backing_u8_create(types, content, sizeof(content), sizeof(content), &slot_out)));
    OK(SLOT_INTO(frame, wrong_kind, xrt_array_backing_i64_create(types, integers, 1, 1, &slot_out)));
    OK(SLOT_INTO(frame, destination, xrt_string_backing_create(types, "old", 3, 0, &slot_out)));
    XrtManagedHeader *source = lossy_slot(frame, input);
    XrtManagedHeader *integer = lossy_slot(frame, wrong_kind);
    const XrtManagedHeader *old = lossy_slot(frame, destination);
    OK(xrt_window_range_bind(&home, XRT_BACKING_ARRAY_U8, source, 1, 6));
    const XrtReadonlyWindow *window = &storage->input.value;

    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    CHECK(lossy_into(frame, destination, &(XrtReadonlyWindow){source, window->data, SIZE_MAX}) == XRT_MANAGED_BOUNDS);
    CHECK(lossy_slot(frame, wrong_kind) == integer);
    CHECK(xrt_billing_owner_stats(billing).allocations == before.allocations);

    xrt_billing_owner_fail_after(billing, 0);
    CHECK(lossy_into(frame, destination, window) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(lossy_slot(frame, destination) == old && storage->input.hold == source);

    const size_t remaining = (size_t)execution->byte_limit - before.bytes;
    void *reservation = NULL;
    OK(xrt_managed_metadata_allocate(billing, remaining, &reservation));
    CHECK(lossy_into(frame, destination, window) == XRT_MANAGED_LIMIT);
    xrt_managed_metadata_free(billing, reservation, remaining);
    const XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    CHECK(lossy_slot(frame, destination) == old && storage->input.hold == source);
    lossy_text(old, "old", 3, 3);
    CHECK(lossy_slot(frame, input) == source &&
        !memcmp(((const XrtArrayBacking *)source)->elements, content, sizeof(content)));

    OK(lossy_into(frame, copy, window));
    const XrtManagedHeader *valid = lossy_slot(frame, copy);
    OK(xrt_managed_slot_drop(frame, input));
    OK(xrt_managed_slot_drop(frame, keeper));
    lossy_text(valid, content + 1, 5, 4);
    OK(xrt_string_bytes_bind(&home, valid));
    OK(lossy_into(frame, destination, &storage->input.value));
    CHECK(lossy_slot(frame, destination) != valid);
    OK(xrt_managed_slot_drop(frame, copy));
    OK(xrt_managed_slot_drop(frame, keeper));
    lossy_text(lossy_slot(frame, destination), content + 1, 5, 4);

    static const struct { uint8_t bytes[4]; size_t length, replacements; } malformed[] = {
        {{0xe2, 0x82}, 2, 1},
        {{0xc0, 0xaf}, 2, 2},
        {{0xed, 0xa0, 0x80}, 3, 3},
        {{0xf4, 0x90, 0x80, 0x80}, 4, 4},
    };
    static const char replacement[] = "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd";
    for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); ++i) {
        size_t length = malformed[i].length, runes = malformed[i].replacements;
        OK(SLOT_INTO(frame, input, xrt_array_backing_u8_create(types, malformed[i].bytes, length, length, &slot_out)));
        XrtManagedHeader *owner = lossy_slot(frame, input);
        const XrtReadonlyWindow invalid = run(owner, XRT_BACKING_ARRAY_U8, 0, length);
        OK(lossy_into(frame, destination, &invalid));
        lossy_text(lossy_slot(frame, destination), replacement, 3 * runes, runes);
    }
    const XrtReadonlyWindow empty = run(lossy_slot(frame, input), XRT_BACKING_ARRAY_U8, malformed[3].length, 0);
    OK(lossy_into(frame, destination, &empty));
    lossy_text(lossy_slot(frame, destination), "", 0, 0);
    static const XrtValueImageType rows[] = {
        {.kind=XRT_VALUE_U8, .size=1, .alignment=1},
        {.kind=XRT_VALUE_FIXED_INT, .size=sizeof(content), .alignment=1, .count=sizeof(content), .element=1}};
    static const XrtValueImage image = {.types=rows, .type_count=2};
    const XrtValuePlan *fixed = xrt_native_bound_plan(&image, 2, 0);
    CHECK(fixed && fixed == xrt_native_bound_plan(&image, 2, 0));
    OK(xrt_fixed_window_bind(&home, fixed, content, 1, 6));
    const XrtReadonlyWindowBundle saved = storage->input;
    const size_t reserved = (size_t)execution->byte_limit - xrt_billing_owner_stats(billing).bytes;
    reservation = NULL;
    OK(xrt_managed_metadata_allocate(billing, reserved, &reservation));
    CHECK(xrt_fixed_window_bind(&home, fixed, content, 0, 0) == XRT_MANAGED_LIMIT);
    xrt_managed_metadata_free(billing, reservation, reserved);
    CHECK(!memcmp(&saved, &storage->input, sizeof(saved)));
    CHECK(window->data == content + 1 && element(window, XRT_BACKING_ARRAY_U8, 2) == 195);
    CHECK(!xrt_window_admitted(window, XRT_BACKING_ARRAY_U32, false));
    /* A fixed array is lent for reading only. */
    uint8_t scratch[5] = {0};
    const XrtMutableWindow writable = {storage->input.hold, scratch, sizeof(scratch)};
    CHECK(!xrt_window_admitted(window, XRT_BACKING_ARRAY_U8, true) &&
        xrt_mutable_window_transfer(&home, XRT_BACKING_ARRAY_U8, &writable) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_window_range_bind(&home, XRT_BACKING_ARRAY_U8, window->owner, 1, 2) == XRT_MANAGED_ARGUMENT);
    OK(SLOT_INTO(frame, copy, xrt_native_window_copy(XRT_BACKING_ARRAY_U8, window, 0, &slot_out)));
    const XrtArrayBacking *array = (const XrtArrayBacking *)lossy_slot(frame, copy);
    CHECK(array->length == 5 && !memcmp(array->elements, content + 1, 5));
    OK(SLOT_INTO(frame, destination, xrt_window_strict_utf8(window, 0, &slot_out)));
    lossy_text(lossy_slot(frame, destination), content + 1, 5, 4);
    OK(lossy_into(frame, destination, window));
    lossy_text(lossy_slot(frame, destination), content + 1, 5, 4);
    OK(xrt_managed_frame_leave(root, frame));
}

static void lossy_utf8_output(void) {
    XrtLocationOwner *locations = NULL;
    XrtExecutionFailure failure = {0};
    XrtValueRoot root = {.byte_limit=65536};
    CHECK(xrt_locations_create(NULL, 0, &locations) == XRT_LOCATION_OK);
    CHECK(run_embedded_with(locations, &failure, lossy_utf8_transaction, &root, &root) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&root));
    xrt_execution_failure_drop(&failure);
    xrt_locations_release(locations);
}

int main(void) {
    strict_utf8_output();
    lossy_utf8_output();
    fixed_record_window();
    string_window();
    XrtInlineValueSpec spec = xrt_window_bundle_spec();
    CHECK(spec.size == sizeof(XrtReadonlyWindowBundle) && spec.owned_count == 1 &&
        spec.owned_offsets[0] == offsetof(XrtReadonlyWindowBundle, hold));
    kernel(XRT_BACKING_ARRAY_I64); kernel(XRT_BACKING_ARRAY_U8);
    slice_provider_state_probe(XRT_BACKING_ARRAY_I64, false); slice_provider_state_probe(XRT_BACKING_ARRAY_I64, true);
    slice_provider_state_probe(XRT_BACKING_ARRAY_U8, false); slice_provider_state_probe(XRT_BACKING_ARRAY_U8, true);
    puts("readonly natural Slice bytes and real hidden keeper transactions passed");
    return 0;
}
