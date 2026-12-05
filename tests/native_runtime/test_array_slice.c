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
#include "runtime/native/xnative_values.h"
#include "xray_native_state.h"
#include "xray_native_values.h"
#include "base/xmalloc.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)

typedef struct SliceStorage { XrtArraySliceBundle value, temporary, child, child_temporary; } SliceStorage;
static XrtInlineValueHome home(XrtManagedFrame *frame, SliceStorage *storage, bool child) {
    return (XrtInlineValueHome){frame, child ? &storage->child : &storage->value,
        child ? &storage->child_temporary : &storage->temporary, child ? 2u : 0u, child ? 3u : 1u};
}
static void kernel(XrtBackingArrayKind kind) {
    XrtBillingOwner *billing = NULL; XrtManagedRoot *root = NULL; XrtManagedFrame *frame = NULL;
    XrtBackingTypes types = {0};
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    XrtBillingStats initial = xrt_billing_owner_stats(billing);
    OK(xrt_backing_types_init(billing, &types));
    OK(xrt_managed_root_new(billing, &root));
    const size_t offsets[] = {offsetof(SliceStorage, value.hold), offsetof(SliceStorage, temporary.hold),
        offsetof(SliceStorage, child.hold), offsetof(SliceStorage, child_temporary.hold), SIZE_MAX, SIZE_MAX};
    XrtManagedFrameSpec layout = {.slot_count=6, .payload_size=sizeof(SliceStorage),
        .payload_alignment=_Alignof(SliceStorage), .owned_offsets=offsets};
    OK(xrt_managed_frame_enter_layout(root, &layout, &frame));
    SliceStorage *storage = NULL; void *payload = NULL; size_t bytes = 0;
    OK(xrt_managed_frame_payload(frame, &payload, &bytes)); storage = payload;
    CHECK(bytes == sizeof(*storage));
    int64_t integers[] = {11, 22, 33}; uint8_t octets[] = {11, 22, 33};
    if (kind == XRT_BACKING_ARRAY_I64) OK(SLOT_INTO(frame, 4, xrt_array_backing_i64_create(&types, integers, 3, 3, &slot_out)));
    else OK(SLOT_INTO(frame, 4, xrt_array_backing_u8_create(&types, octets, 3, 3, &slot_out)));
    XrtManagedHeader *header = NULL; OK(xrt_managed_slot_borrow(frame, 4, &header)); CHECK(header);
    XrtInlineValueHome primary = home(frame, storage, false), child = home(frame, storage, true);
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    OK(xrt_array_slice_bind(&primary, kind, (const XrtArrayBacking *)header, 1, 2));
    CHECK(storage->value.hold == header && storage->value.value.backing == (const XrtArrayBacking *)header &&
        storage->value.value.backing->length == 3);
    CHECK(!storage->temporary.hold);
    int64_t length = -1; uint64_t bits = 0;
    OK(xrt_array_slice_length(&storage->value.value, &length)); CHECK(length == 2);
    OK(xrt_array_slice_read_bits(&storage->value.value, kind, 0, &bits)); CHECK(bits == 22);
    bits = 99;
    CHECK(xrt_array_slice_read_bits(&storage->value.value, kind, -1, &bits) == XRT_MANAGED_BOUNDS && bits == 99);
    CHECK(xrt_array_slice_read_bits(&storage->value.value, kind, 2, &bits) == XRT_MANAGED_BOUNDS && bits == 99);
    XrtArraySliceBundle saved = storage->value;
    CHECK(xrt_array_slice_bind(&primary, kind, (const XrtArrayBacking *)header, 4, 0) == XRT_MANAGED_BOUNDS);
    CHECK(!memcmp(&saved, &storage->value, sizeof(saved)));
    CHECK(xrt_array_slice_range_bind(&primary, kind, (const XrtArrayBacking *)header, -1, 2) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_array_slice_range_reborrow(&child, kind, &storage->value.value, 1, 0, false) == XRT_MANAGED_BOUNDS);
    int32_t references = atomic_load(&header->references);
    atomic_store(&header->references, -INT32_MAX);
    CHECK(xrt_array_slice_bind(&primary, kind, (const XrtArrayBacking *)header, 0, 1) == XRT_MANAGED_REFCOUNT);
    CHECK(!memcmp(&saved, &storage->value, sizeof(saved)) && !storage->temporary.hold);
    atomic_store(&header->references, references);
    OK(xrt_array_slice_reborrow(&primary, kind, &storage->value.value, 0, 2));
    CHECK(!memcmp(&saved, &storage->value, sizeof(saved)) && !storage->temporary.hold);
    CHECK(atomic_load(&header->references) == references);
    OK(xrt_array_slice_range_reborrow(&child, kind, &storage->value.value, 1, 0, true));
    CHECK(xrt_array_slice_reborrow(&child, kind, &storage->value.value, 2, 1) == XRT_MANAGED_BOUNDS);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.allocations == after.allocations && before.bytes == after.bytes && before.blocks == after.blocks);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    OK(xrt_managed_slot_drop(frame, 4));
    CHECK(xrt_array_slice_clear(NULL,primary.value,primary.temporary,primary.first_owner,
        primary.temporary_first_owner)==XRT_MANAGED_ARGUMENT);
    CHECK(xrt_array_slice_clear(primary.frame,primary.value,primary.temporary,primary.temporary_first_owner,
        primary.first_owner)==XRT_MANAGED_ARGUMENT);
    CHECK(!memcmp(&saved,&storage->value,sizeof(saved)) && !storage->temporary.hold);
    XrtBillingStats clear_before=xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing,0);
    OK(xrt_array_slice_clear(primary.frame,primary.value,primary.temporary,primary.first_owner,
        primary.temporary_first_owner)); CHECK(!storage->value.hold && !storage->value.value.backing);
    OK(xrt_array_slice_clear(primary.frame,primary.value,primary.temporary,primary.first_owner,
        primary.temporary_first_owner));
    XrtBillingStats clear_after=xrt_billing_owner_stats(billing);
    CHECK(clear_after.allocations==clear_before.allocations && clear_after.bytes==clear_before.bytes &&
        clear_after.blocks==clear_before.blocks);
    xrt_billing_owner_fail_after(billing,SIZE_MAX);
    OK(xrt_array_slice_read_bits(&storage->child.value, kind, 0, &bits)); CHECK(bits == 33);
    OK(SLOT_INTO(frame, 5, xrt_array_slice_copy_create(&types, kind, &storage->child.value, &slot_out)));
    XrtManagedHeader *copy = NULL; OK(xrt_managed_slot_borrow(frame, 5, &copy)); CHECK(copy && copy != header);
    uint64_t copied = 0; OK(xrt_array_backing_read_bits((const XrtArrayBacking *)copy, kind, 0, &copied)); CHECK(copied == 33);
    xrt_backing_types_drop(&types);
    xrt_billing_owner_close(billing);
    OK(xrt_array_slice_read_bits(&storage->child.value, kind, 0, &bits)); CHECK(bits == 33);
    OK(xrt_array_slice_reborrow(&primary, kind, &storage->child.value, 0, 1));
    OK(xrt_array_slice_clear(child.frame,child.value,child.temporary,child.first_owner,
        child.temporary_first_owner));
    CHECK(xrt_array_slice_length(&storage->child.value, &length) == XRT_MANAGED_ARGUMENT);
    CHECK(storage->value.hold == header);
    OK(xrt_managed_root_destroy(&root));
    XrtBillingStats final = xrt_billing_owner_stats(billing);
    CHECK(final.bytes == initial.bytes && final.blocks == initial.blocks);
    xrt_billing_owner_drop(billing);
}

static void string_window(void) {
    typedef struct WindowStorage {
        XrtReadonlyWindowBundle value, temporary, child, child_temporary;
    } WindowStorage;
    XrtBillingOwner *billing = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtBackingTypes types = {0};
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    XrtBillingStats initial = xrt_billing_owner_stats(billing);
    OK(xrt_backing_types_init(billing, &types));
    OK(xrt_managed_root_new(billing, &root));
    const size_t offsets[] = {offsetof(WindowStorage, value.hold), offsetof(WindowStorage, temporary.hold),
        offsetof(WindowStorage, child.hold), offsetof(WindowStorage, child_temporary.hold), SIZE_MAX, SIZE_MAX};
    const XrtManagedFrameSpec layout = {.slot_count=6, .payload_size=sizeof(WindowStorage),
        .payload_alignment=_Alignof(WindowStorage), .owned_offsets=offsets};
    void *payload = NULL;
    OK(xrt_managed_frame_enter_payload(root, &layout, &frame, &payload));
    WindowStorage *storage = payload;
    const unsigned char text[] = {'A', 0, 195, 169};
    OK(SLOT_INTO(frame, 4, xrt_string_backing_create(&types, (const char *)text, sizeof(text), 0, &slot_out)));
    XrtManagedHeader *owner = NULL;
    OK(xrt_managed_slot_borrow(frame, 4, &owner));

    /* This live managed object has identical String geometry and content but
     * was created through a different descriptor. Shape is not authority. */
    const XrtRuntimeTypeSpec geometry = {.fixed_size=sizeof(XrtStringBacking),
        .alignment=_Alignof(XrtStringBacking), .capacity_offset=offsetof(XrtStringBacking, capacity), .stride=1};
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    OK(xrt_runtime_type_plan_new(billing, &geometry, &plan));
    OK(xrt_managed_ops_bind(billing, plan, &ops));
    XrtManagedHeader *lookalike = NULL;
    OK(xrt_managed_slot_prepare(frame, 5, ops, sizeof(XrtStringBacking) + sizeof(text) + 1, &lookalike));
    XrtStringBacking *shaped = (XrtStringBacking *)lookalike;
    shaped->length = sizeof(text);
    shaped->runes = 3;
    memcpy(shaped->bytes, text, sizeof(text));
    shaped->bytes[sizeof(text)] = 0;
    OK(xrt_managed_slot_commit(frame, 5));
    xrt_managed_ops_drop(ops);
    xrt_runtime_type_plan_drop(plan);

    XrtInlineValueHome whole = {frame, &storage->value, &storage->temporary, 0, 1};
    XrtInlineValueHome child = {frame, &storage->child, &storage->child_temporary, 2, 3};
    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    OK(xrt_string_bytes_bind(&whole, owner));
    CHECK(storage->value.value.owner == owner && storage->value.hold == owner && !storage->temporary.hold);
    XrtReadonlyWindowBundle saved = storage->value;
    CHECK(xrt_string_bytes_bind(&whole, lookalike) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_array_slice_bind(&whole, XRT_BACKING_ARRAY_U8,
        (const XrtArrayBacking *)owner, 0, 1) == XRT_MANAGED_ARGUMENT);
    CHECK(!memcmp(&saved, &storage->value, sizeof(saved)) && !storage->temporary.hold);
    uint64_t bits = 99;
    CHECK(xrt_window_read_bits(&(XrtReadonlyWindow){lookalike, 0, 1},
        XRT_BACKING_ARRAY_U8, 0, &bits) == XRT_MANAGED_ARGUMENT && bits == 99);
    CHECK(xrt_window_read_bits(&storage->value.value,
        XRT_BACKING_ARRAY_I64, 0, &bits) == XRT_MANAGED_ARGUMENT && bits == 99);
    CHECK(xrt_window_read_bits(&storage->value.value,
        XRT_BACKING_ARRAY_U8, 4, &bits) == XRT_MANAGED_BOUNDS && bits == 99);
    OK(xrt_window_range_reborrow(&child, XRT_BACKING_ARRAY_U8, &storage->value.value, 2, 0, true));
    CHECK(storage->child.hold == owner && !storage->child_temporary.hold);
    OK(xrt_managed_slot_drop(frame, 4));
    OK(xrt_array_slice_clear(whole.frame, whole.value, whole.temporary, whole.first_owner, whole.temporary_first_owner));
    OK(xrt_window_read_bits(&storage->child.value, XRT_BACKING_ARRAY_U8, 1, &bits));
    CHECK(bits == 169);
    const XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.allocations == after.allocations && before.bytes == after.bytes && before.blocks == after.blocks);

    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    OK(xrt_managed_slot_drop(frame, 5));
    OK(SLOT_INTO(frame, 5, xrt_window_copy_create(&types, XRT_BACKING_ARRAY_U8, &storage->child.value, &slot_out)));
    XrtManagedHeader *copy = NULL;
    OK(xrt_managed_slot_borrow(frame, 5, &copy));
    CHECK(copy && copy != owner);
    OK(xrt_array_slice_clear(child.frame, child.value, child.temporary, child.first_owner, child.temporary_first_owner));
    OK(xrt_array_backing_read_bits((const XrtArrayBacking *)copy, XRT_BACKING_ARRAY_U8, 0, &bits));
    CHECK(bits == 195);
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
typedef struct SliceReceiving { XrtArraySliceBundle value, temporary; } SliceReceiving;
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
    XrtManagedFrame *seed = NULL; OK(xrt_managed_frame_enter(root, 1, &seed));
    int64_t integers[] = {41,42,43}; uint8_t octets[] = {41,42,43};
    if (kind == XRT_BACKING_ARRAY_I64) OK(SLOT_INTO(seed, 0, xrt_array_backing_i64_create(types, integers, 3, 3, &slot_out)));
    else OK(SLOT_INTO(seed, 0, xrt_array_backing_u8_create(types, octets, 3, 3, &slot_out)));
    XrtManagedHeader *owner = NULL; OK(xrt_managed_slot_borrow(seed, 0, &owner)); CHECK(owner);
    XrtModuleRef *reference = NULL; OK(xrt_module_begin(state, 0));
    OK(xrt_module_construct(state, 0, &owner, &reference)); OK(xrt_module_publish(reference));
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
    const size_t offsets[] = {offsetof(SliceReceiving,value.hold),offsetof(SliceReceiving,temporary.hold)};
    XrtManagedFrameSpec spec = {.slot_count=2,.payload_size=sizeof(SliceReceiving),
        .payload_alignment=_Alignof(SliceReceiving),.owned_offsets=offsets};
    XrtManagedFrame *frame = NULL, *later = NULL;
    probe.armed = !published_hold; size_t calls = probe.calls;
    OK(xrt_managed_frame_enter_layout(root, &spec, &frame)); CHECK(probe.calls == calls + 1);
    void *payload = NULL; size_t bytes = 0; OK(xrt_managed_frame_payload(frame, &payload, &bytes));
    CHECK(bytes == sizeof(SliceReceiving)); SliceReceiving *storage = payload;
    XrtInlineValueHome receiving = {frame,&storage->value,&storage->temporary,0,1};
    if (published_hold) {
        CHECK(!probe.cleared); const void *value = NULL;
        XrtBillingStats before_frames = xrt_billing_owner_stats(frames), before_data = xrt_billing_owner_stats(data);
        xrt_billing_owner_fail_after(frames, 0); xrt_billing_owner_fail_after(data, 0);
        OK(xrt_module_borrow(reference, &value));
        XrtManagedHeader *backing = *(XrtManagedHeader *const *)value;
        OK(xrt_array_slice_bind(&receiving, kind, (const XrtArrayBacking *)backing, 1, 2));
        CHECK(storage->value.hold == backing && !storage->temporary.hold);
        CHECK(xrt_billing_owner_stats(frames).allocations == before_frames.allocations &&
            xrt_billing_owner_stats(data).allocations == before_data.allocations);
        xrt_billing_owner_fail_after(frames, SIZE_MAX); xrt_billing_owner_fail_after(data, SIZE_MAX);
        probe.armed = true; calls = probe.calls;
        OK(xrt_managed_frame_enter_layout(root, &spec, &later)); CHECK(probe.calls == calls + 1);
    } else CHECK(!storage->value.hold && !storage->temporary.hold);
    CHECK(probe.cleared == 1 && !probe.armed);
    const void *unchanged = &probe;
    CHECK(xrt_module_borrow(reference, &unchanged) == XRT_MANAGED_ARGUMENT && unchanged == &probe);
    xrt_module_state_drop(&probe.state); CHECK(!probe.state);
    xrt_backing_types_drop(&types); OK(xrt_managed_root_destroy(&seed_root)); xrt_billing_owner_close(data);
    if (published_hold) {
        uint64_t bits = 0; OK(xrt_array_slice_read_bits(&storage->value.value, kind, 0, &bits)); CHECK(bits == 42);
        OK(xrt_array_slice_read_bits(&storage->value.value, kind, 1, &bits)); CHECK(bits == 43);
    }
    OK(xrt_managed_root_destroy(&root));
    XrtBillingStats final_data = xrt_billing_owner_stats(data), final_frames = xrt_billing_owner_stats(frames);
    CHECK(final_data.bytes == initial_data.bytes && final_data.blocks == initial_data.blocks &&
        final_frames.bytes == initial_frames.bytes && final_frames.blocks == initial_frames.blocks);
    xrt_billing_owner_drop(data); xrt_billing_owner_drop(frames);
    CHECK(!probe.blocks && !probe.bytes && probe.leases == 1);
}

typedef struct StrictUtf8Storage { XrtHostNullableOwner result, temporary; } StrictUtf8Storage;

static XrtManagedStatus strict_utf8(XrtManagedFrame *frame, size_t temporary,
    const XrtReadonlyArraySlice *slice) {
    return xrt_array_slice_strict_utf8(frame, 0, temporary, offsetof(StrictUtf8Storage, result),
        offsetof(StrictUtf8Storage, temporary.owner), slice, 0);
}

static void strict_utf8_transaction(void *context) {
    XrtValueRoot *execution = context;
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    OK(xrt_native_values_prepare(execution, &billing));
    OK(xrt_native_values_backings(execution, &types));
    const size_t offsets[] = {offsetof(StrictUtf8Storage, result.owner),
        offsetof(StrictUtf8Storage, temporary.owner), SIZE_MAX, SIZE_MAX};
    const XrtManagedFrameSpec spec = {.slot_count=4, .payload_size=sizeof(StrictUtf8Storage),
        .payload_alignment=_Alignof(StrictUtf8Storage), .owned_offsets=offsets};
    XrtManagedRoot *root = xrt_native_managed_root(0);
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload));
    StrictUtf8Storage *storage = payload;
    const uint8_t content[] = {255, 'A', 0, 195, 169, 255};
    const int64_t integers[] = {65};
    OK(SLOT_INTO(frame, 2, xrt_array_backing_u8_create(types, content, sizeof(content), sizeof(content), &slot_out)));
    OK(SLOT_INTO(frame, 3, xrt_array_backing_i64_create(types, integers, 1, 1, &slot_out)));
    OK(SLOT_INTO(frame, 0, xrt_string_backing_create(types, "old", 3, 0, &slot_out)));
    storage->result.present = 1;
    XrtManagedHeader *old = storage->result.owner;
    XrtManagedHeader *bytes = NULL, *wrong = NULL;
    OK(xrt_managed_slot_borrow(frame, 2, &bytes));
    OK(xrt_managed_slot_borrow(frame, 3, &wrong));
    const XrtReadonlyArraySlice valid = {(const XrtArrayBacking *)bytes, 1, 4};
    const XrtReadonlyArraySlice invalid = {(const XrtArrayBacking *)bytes, 0, 1};
    CHECK(strict_utf8(frame, 1, &(XrtReadonlyArraySlice){(const XrtArrayBacking *)wrong, 0, 1}) == XRT_MANAGED_ARGUMENT);
    CHECK(strict_utf8(frame, 1, &(XrtReadonlyArraySlice){(const XrtArrayBacking *)bytes, 2, SIZE_MAX}) == XRT_MANAGED_BOUNDS);
    CHECK(strict_utf8(frame, 0, &valid) == XRT_MANAGED_ARGUMENT);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(strict_utf8(frame, 1, &valid) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(storage->result.present == 1 && storage->result.owner == old && !storage->temporary.owner);

    OK(strict_utf8(frame, 1, &invalid));
    CHECK(!storage->result.present && !storage->result.owner && !storage->temporary.owner);
    OK(strict_utf8(frame, 1, &valid));
    OK(xrt_managed_slot_drop(frame, 2));
    const XrtStringBacking *text = (const XrtStringBacking *)storage->result.owner;
    CHECK(storage->result.present == 1 && text && text->length == 4 && text->runes == 3 &&
        !memcmp(text->bytes, content + 1, 4) && !storage->temporary.owner);
    OK(xrt_managed_frame_leave(root, frame));
}

static void strict_utf8_output(void) {
    XrtLocationOwner *locations = NULL;
    XrtExecutionFailure failure = {0};
    XrtValueRoot root = {0};
    CHECK(xrt_locations_create(NULL, 0, &locations) == XRT_LOCATION_OK);
    CHECK(xrt_run_embedded_owned(locations, &failure, strict_utf8_transaction, &root, &root) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&root));
    xrt_execution_failure_drop(&failure);
    xrt_locations_release(locations);
}
typedef struct LossyUtf8Storage {
    XrtReadonlyWindowBundle input, temporary;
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

static void lossy_utf8_transaction(void *context) {
    XrtValueRoot *execution = context;
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    OK(xrt_native_values_prepare(execution, &billing));
    OK(xrt_native_values_backings(execution, &types));
    enum { destination, copy, input, wrong_kind, keeper, temporary, slot_count };
    const size_t offsets[] = {SIZE_MAX, SIZE_MAX, SIZE_MAX, SIZE_MAX,
        offsetof(LossyUtf8Storage, input.hold), offsetof(LossyUtf8Storage, temporary.hold)};
    const XrtManagedFrameSpec spec = {.slot_count=slot_count, .payload_size=sizeof(LossyUtf8Storage),
        .payload_alignment=_Alignof(LossyUtf8Storage), .owned_offsets=offsets};
    XrtManagedRoot *root = xrt_native_managed_root(0);
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload));
    LossyUtf8Storage *storage = payload;
    const XrtInlineValueHome home = {frame, &storage->input, &storage->temporary, keeper, temporary};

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
    XrtManagedRoot *foreign_root = NULL;
    XrtManagedFrame *foreign_frame = NULL;
    OK(xrt_managed_root_new(billing, &foreign_root));
    OK(xrt_managed_frame_enter(foreign_root, 1, &foreign_frame));
    OK(SLOT_INTO(foreign_frame, 0, xrt_string_backing_create(types, "foreign", 7, 0, &slot_out)));
    CHECK(xrt_window_lossy_utf8(foreign_frame, 0, window, 0) == XRT_MANAGED_ARGUMENT);
    lossy_text(lossy_slot(foreign_frame, 0), "foreign", 7, 7);
    OK(xrt_managed_frame_leave(foreign_root, foreign_frame));
    OK(xrt_managed_root_destroy(&foreign_root));

    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    CHECK(xrt_window_lossy_utf8(frame, destination, NULL, 0) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_window_lossy_utf8(frame, destination, &(XrtReadonlyWindow){integer, 0, 1}, 0) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_window_lossy_utf8(frame, destination, &(XrtReadonlyWindow){source, 2, SIZE_MAX}, 0) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_window_lossy_utf8(NULL, destination, window, 0) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_window_lossy_utf8(frame, slot_count, window, 0) == XRT_MANAGED_ARGUMENT);
    CHECK(xrt_window_lossy_utf8(frame, wrong_kind, window, 0) == XRT_MANAGED_ARGUMENT);
    CHECK(lossy_slot(frame, wrong_kind) == integer);
    CHECK(xrt_billing_owner_stats(billing).allocations == before.allocations);

    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_window_lossy_utf8(frame, destination, window, 0) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(lossy_slot(frame, destination) == old && storage->input.hold == source);

    const size_t remaining = (size_t)execution->byte_limit - before.bytes;
    void *reservation = NULL;
    OK(xrt_managed_metadata_allocate(billing, remaining, &reservation));
    CHECK(xrt_window_lossy_utf8(frame, destination, window, 0) == XRT_MANAGED_LIMIT);
    xrt_managed_metadata_free(billing, reservation, remaining);
    const XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    CHECK(lossy_slot(frame, destination) == old && storage->input.hold == source && !storage->temporary.hold);
    lossy_text(old, "old", 3, 3);
    CHECK(lossy_slot(frame, input) == source &&
        !memcmp(((const XrtArrayBacking *)source)->elements, content, sizeof(content)));

    OK(xrt_window_lossy_utf8(frame, copy, window, 0));
    const XrtManagedHeader *valid = lossy_slot(frame, copy);
    OK(xrt_managed_slot_drop(frame, input));
    OK(xrt_managed_slot_drop(frame, keeper));
    lossy_text(valid, content + 1, 5, 4);
    OK(xrt_string_bytes_bind(&home, valid));
    OK(xrt_window_lossy_utf8(frame, destination, &storage->input.value, 0));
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
        const XrtReadonlyWindow invalid = {owner, 0, length};
        OK(xrt_window_lossy_utf8(frame, destination, &invalid, 0));
        lossy_text(lossy_slot(frame, destination), replacement, 3 * runes, runes);
    }
    const XrtReadonlyWindow empty = {lossy_slot(frame, input), malformed[3].length, 0};
    OK(xrt_window_lossy_utf8(frame, destination, &empty, 0));
    lossy_text(lossy_slot(frame, destination), "", 0, 0);
    OK(xrt_managed_frame_leave(root, frame));
}

static void lossy_utf8_output(void) {
    XrtLocationOwner *locations = NULL;
    XrtExecutionFailure failure = {0};
    XrtValueRoot root = {.byte_limit=65536};
    CHECK(xrt_locations_create(NULL, 0, &locations) == XRT_LOCATION_OK);
    CHECK(xrt_run_embedded_owned(locations, &failure, lossy_utf8_transaction, &root, &root) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&root));
    xrt_execution_failure_drop(&failure);
    xrt_locations_release(locations);
}

int main(void) {
    strict_utf8_output();
    lossy_utf8_output();
    string_window();
    XrtInlineValueSpec spec = xrt_array_slice_bundle_spec();
    CHECK(spec.size == sizeof(XrtArraySliceBundle) && spec.owned_count == 1 &&
        spec.owned_offsets[0] == offsetof(XrtArraySliceBundle, hold));
    kernel(XRT_BACKING_ARRAY_I64); kernel(XRT_BACKING_ARRAY_U8);
    slice_provider_state_probe(XRT_BACKING_ARRAY_I64, false); slice_provider_state_probe(XRT_BACKING_ARRAY_I64, true);
    slice_provider_state_probe(XRT_BACKING_ARRAY_U8, false); slice_provider_state_probe(XRT_BACKING_ARRAY_U8, true);
    puts("readonly natural Slice bytes and real hidden keeper transactions passed");
    return 0;
}
