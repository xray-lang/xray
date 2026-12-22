/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_backing.c - Typed fixed storage, pending rollback and independent leases
 *
 * KEY CONCEPT:
 *   Tests exercise real byte extents and real child references without an XIR
 *   value, guest registry or a linked product-family implementation.
 */
#include "xray_native_place.h"
#include "../native_runtime/proven_rejection.h"
#include "runtime/native/xnative_array_ops.h"
#include "slot_support.h"
#include "os/os_random.h"
#include "runtime/native/xnative_map_backing.h"
#include "runtime/native/xnative_value_image.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task.h"
#include "base/xhash.h"
#include "base/xmalloc.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)
#define BAD(c) CHECK((c) == XRT_MANAGED_ARGUMENT)

typedef struct Audit {
    _Atomic(size_t) leases, bytes, blocks, finalized;
    const XrtMapBacking *watched_map;
    const XrtStringBacking *watched_key;
    bool watched_empty;
    size_t watched_frees;
    unsigned char allocation_fill;
    void (*observe)(void *, void *, bool);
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
    atomic_fetch_add(&((Audit *)context)->leases, 1);
    return true;
}
static void provider_drop(void *context) {
    Audit *audit = context;
    size_t previous = atomic_fetch_sub(&audit->leases, 1);
    CHECK(previous);
    if (previous == 1) {
        CHECK(!atomic_load(&audit->bytes) && !atomic_load(&audit->blocks));
        atomic_fetch_add(&audit->finalized, 1);
    }
}
static void *provider_allocate(void *context, size_t bytes) {
    Audit *audit = context;
    if (audit->observe) audit->observe(audit->observer,NULL,true);
    void *memory = xr_malloc(bytes);
    if (memory) {
        if (audit->allocation_fill) memset(memory, audit->allocation_fill, bytes);
        atomic_fetch_add(&audit->bytes, bytes);
        atomic_fetch_add(&audit->blocks, 1);
    }
    return memory;
}
static void provider_free(void *context, void *memory, size_t bytes) {
    Audit *audit = context;
    if (audit->observe) audit->observe(audit->observer,memory,false);
    if (memory == audit->watched_key) {
        const XrtMapBacking *map = audit->watched_map;
        int64_t value = 99; bool found = true;
        OK(xrt_map_backing_get(map, audit->watched_key, &value, &found));
        CHECK(!found && !value);
        for (size_t i = 0; i < map->capacity; ++i) CHECK(map->rows[i].key != audit->watched_key);
        if (audit->watched_empty) CHECK(!map->length && !map->order_count);
        ++audit->watched_frees;
    }
    CHECK(atomic_fetch_sub(&audit->bytes, bytes) >= bytes);
    CHECK(atomic_fetch_sub(&audit->blocks, 1));
    xr_free(memory);
}
static void billing_new(Audit *audit, size_t limit, XrtBillingOwner **output) {
    *audit = (Audit){0};
    atomic_init(&audit->leases, 1);
    XrtManagedAllocator allocator = {audit, provider_allocate, provider_free,
        {audit, provider_retain, provider_drop}};
    OK(xrt_billing_owner_new(&allocator, limit, output));
}
static void fixture_init(Fixture *fixture, size_t limit) {
    *fixture = (Fixture){0};
    billing_new(&fixture->audit, limit, &fixture->billing);
    OK(xrt_backing_types_init(fixture->billing, &fixture->types));
    OK(xrt_managed_root_new(fixture->billing, &fixture->root));
    OK(xrt_managed_frame_enter(fixture->root, 16, &fixture->frame));
}
static void fixture_retire(Fixture *fixture) {
    OK(xrt_managed_root_destroy(&fixture->root));
    xrt_backing_types_drop(&fixture->types);
    xrt_billing_owner_drop(fixture->billing);
    fixture->billing = NULL;
    provider_drop(&fixture->audit);
}
static void fixture_done(Fixture *fixture) {
    fixture_retire(fixture);
    CHECK(atomic_load(&fixture->audit.finalized) == 1);
    CHECK(!atomic_load(&fixture->audit.bytes) && !atomic_load(&fixture->audit.blocks));
}
static XrtManagedHeader *borrow(Fixture *fixture, size_t slot) {
    XrtManagedHeader *value = NULL;
    OK(xrt_managed_slot_borrow(fixture->frame, slot, &value));
    return value;
}
static XrtManagedHeader *tail(const XrtArrayBacking *array, size_t index) {
    XrtManagedHeader *value = NULL;
    CHECK(index < array->capacity);
    memcpy(&value, array->elements + index * sizeof(value), sizeof(value));
    return value;
}
static void same_bill(XrtBillingOwner *billing, XrtBillingStats before) {
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
}
static void setup_failures(void) {
    Audit audit;
    XrtBillingOwner *billing = NULL;
    billing_new(&audit, SIZE_MAX, &billing);
    XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    // Each Array, String, Map and Set descriptor owns one plan and one Ops block.
    const size_t blocks = 2 * (XRT_BACKING_ARRAY_COUNT + 3);
    for (size_t allowed = 0; allowed < blocks; ++allowed) {
        XrtBackingTypes types = {0};
        xrt_billing_owner_fail_after(billing, allowed);
        CHECK(xrt_backing_types_init(billing, &types) == XRT_MANAGED_OOM);
        CHECK(!types.string && !types.map && !types.set);
        for (size_t i = 0; i < XRT_BACKING_ARRAY_COUNT; ++i) CHECK(!types.arrays[i]);
        xrt_backing_types_drop(&types);
        same_bill(billing, baseline);
    }
    xrt_billing_owner_fail_after(billing, blocks);
    XrtBackingTypes types = {0};
    OK(xrt_backing_types_init(billing, &types));
    CHECK(xrt_billing_owner_stats(billing).blocks == baseline.blocks + blocks && types.map && types.set);
    XrtManagedOps *stable = types.string;
    CHECK(types.string == stable);
    xrt_backing_types_drop(&types);
    xrt_backing_types_drop(&types);
    same_bill(billing, baseline);
    xrt_billing_owner_drop(billing);
    provider_drop(&audit);
    CHECK(atomic_load(&audit.finalized) == 1);
}
static void string_values(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "\303\251\0x", 4, 16, &slot_out)));
    XrtStringBacking *first = (XrtStringBacking *)borrow(&fixture, 0);
    CHECK(first->managed.ops == fixture.types.string && first->length == 4 && first->runes == 3);
    CHECK(first->capacity == 16 && !memcmp(first->bytes, "\303\251\0x", 5));
    XrtBillingStats after = xrt_billing_owner_stats(fixture.billing);
    CHECK(after.bytes == before.bytes + sizeof(*first) + 16 && after.blocks == before.blocks + 1);
    OK(SLOT_INTO(fixture.frame, 1, xrt_string_backing_create(&fixture.types, NULL, 0, 0, &slot_out)));
    XrtStringBacking *empty = (XrtStringBacking *)borrow(&fixture, 1);
    CHECK(!empty->length && !empty->runes && empty->capacity == 1 && !empty->bytes[0]);
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=2,.nulls=XRT_PLACE_NONNULL}, &first->managed));
    CHECK(xr_signed_rc_read(&first->managed.references) == 2);
    before = xrt_billing_owner_stats(fixture.billing);
    CHECK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "\300\200", 2, 0, &slot_out)) == XRT_MANAGED_BAD_UTF8);
    CHECK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "\355\240\200", 3, 0, &slot_out)) == XRT_MANAGED_BAD_UTF8);
    CHECK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "\303", 1, 0, &slot_out)) == XRT_MANAGED_BAD_UTF8);
    CHECK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "x", SIZE_MAX, 0, &slot_out)) == XRT_MANAGED_OVERFLOW);
    CHECK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "x", 1, SIZE_MAX, &slot_out)) == XRT_MANAGED_OVERFLOW);
    first->runes = SIZE_MAX;
    CHECK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_concat_create(&fixture.types, first, first, 0, &slot_out)) == XRT_MANAGED_OVERFLOW);
    first->runes = 3;
    CHECK(borrow(&fixture, 0) == &first->managed);
    same_bill(fixture.billing, before);
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_concat_create(&fixture.types, first, first, 0, &slot_out)));
    XrtStringBacking *joined = (XrtStringBacking *)borrow(&fixture, 0);
    CHECK(joined != first && joined->length == 8 && joined->runes == 6 && joined->capacity == 9);
    CHECK(!memcmp(joined->bytes, first->bytes, 4) && !memcmp(joined->bytes + 4, first->bytes, 4));
    CHECK(!joined->bytes[8] && xr_signed_rc_read(&first->managed.references) == 1);
    fixture_done(&fixture);
}
static void scalar_arrays(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const int64_t signed_values[] = {INT64_MIN, -1, INT64_MAX};
    const uint8_t bytes[] = {0, 255, 3};
    const uint64_t words[] = {UINT64_MAX, UINT64_C(1) << 63, 0};
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_i64_create(&fixture.types, signed_values, 3, 5, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_u8_create(&fixture.types, bytes, 3, 8, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_u64_create(&fixture.types, words, 3, 3, &slot_out)));
    const XrtBackingArrayKind kinds[] = {XRT_BACKING_ARRAY_I64, XRT_BACKING_ARRAY_U8, XRT_BACKING_ARRAY_U64};
    for (size_t slot = 0; slot < 3; ++slot) {
        const XrtArrayBacking *array = (const XrtArrayBacking *)borrow(&fixture, slot);
        CHECK(array->length == 3 && array->managed.ops == fixture.types.arrays[kinds[slot]]);
        for (size_t i = 0; i < 3; ++i) {
            uint64_t actual = 99, expected = 0;
            OK(xrt_array_backing_read_bits(array, kinds[slot], i, &actual));
            if (!slot) memcpy(&expected, &signed_values[i], sizeof(expected));
            else expected = slot == 1 ? bytes[i] : words[i];
            CHECK(actual == expected);
        }
    }
    const XrtArrayBacking *source = (const XrtArrayBacking *)borrow(&fixture, 2);
    OK(SLOT_INTO(fixture.frame, 3, xrt_array_backing_copy_create(&fixture.types, XRT_BACKING_ARRAY_U64, source, 7, &slot_out)));
    const XrtArrayBacking *copy = (const XrtArrayBacking *)borrow(&fixture, 3);
    CHECK(copy != source && copy->capacity == 7 && copy->length == 3 && !memcmp(copy->elements, words, sizeof(words)));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    CHECK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_u64_create(&fixture.types, NULL, 0, SIZE_MAX, &slot_out)) == XRT_MANAGED_OVERFLOW);
    same_bill(fixture.billing, baseline);
    fixture_done(&fixture);
}
static void rune_arrays(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const XrtBackingArrayKind kind = XRT_BACKING_ARRAY_RUNE;
    const uint64_t scalars[] = {0, UINT64_C(0xD7FF), UINT64_C(0xE000), UINT64_C(0x10FFFF)};
    const uint32_t compact[] = {0, UINT32_C(0xD7FF), UINT32_C(0xE000), UINT32_C(0x10FFFF)};
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_rune_create(&fixture.types, scalars, 4, 4, &slot_out)));
    const XrtArrayBacking *original = (const XrtArrayBacking *)borrow(&fixture, 0);
    CHECK(original->length == 4 && original->capacity == 4);
    CHECK(xrt_billing_owner_stats(fixture.billing).bytes == baseline.bytes + sizeof(*original) + sizeof(compact));
    CHECK(!memcmp(original->elements, compact, sizeof(compact)));
    CHECK(xrt_backing_collection_matches(&original->managed, XRT_VALUE_ARRAY_RUNE));
    CHECK(!xrt_backing_array_matches(&original->managed, XRT_BACKING_ARRAY_U64));
    XrtArrayItem item = {0};
    OK(xrt_array_backing_get(original, kind, 3, &item));
    CHECK(item.kind == kind && item.value.rune == scalars[3]);
    CHECK(xrt_array_backing_get(original, kind, -1, &item) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_array_backing_get(original, kind, 4, &item) == XRT_MANAGED_BOUNDS);
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_u64_create(&fixture.types, scalars, 4, 4, &slot_out)));

    baseline = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_rune_create(&fixture.types, scalars, 4, 4, &slot_out)) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    CHECK(!borrow(&fixture, 2));
    same_bill(fixture.billing, baseline);
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_copy_create(&fixture.types, kind, original, 8, &slot_out)));
    XrtArrayBacking *copy = (XrtArrayBacking *)borrow(&fixture, 2);
    CHECK(copy != original && copy->length == 4 && copy->capacity == 8);
    CHECK(!memcmp(copy->elements, compact, sizeof(compact)));
    const uint64_t invalid[] = {UINT64_C(0xd800), UINT64_C(0x110000), UINT64_C(0x100000041)};
    baseline = xrt_billing_owner_stats(fixture.billing);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        XrtManagedHeader *empty = NULL;
        const uint64_t rows[] = {0, invalid[i]};
        REJECT_PROVEN("an Array construction names its family, its live rows and a true-empty output",
            xrt_array_backing_rune_create(&fixture.types, rows, 2, 2, &empty));
        XrtArrayUpdate edit = {XRT_ARRAY_UPDATE_SET, 0, {.kind=kind, .value.rune=invalid[i]}};
        REJECT_PROVEN("callers reject a negative length; the fill is one admitted item",
            xrt_array_backing_repeat_create(&fixture.types, &edit.item, 1, &empty));
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            bool applied = true;
            REJECT_PROVEN("an element update carries one admitted item",
                xrt_array_backing_try_update(copy, &edit, &applied));
            REJECT_PROVEN("an element update carries one admitted item",
                xrt_array_backing_update_create(&fixture.types, copy, &edit, &empty));
            edit.operation = XRT_ARRAY_UPDATE_PUSH;
        }
    }
    /* A valid scalar at an invalid index is a runtime failure in every build. */
    for (int64_t index = -1; index <= 4; index += 5) {
        bool applied = true;
        XrtArrayUpdate edit = {XRT_ARRAY_UPDATE_SET, index, {.kind=kind, .value.rune=0x10ffff}};
        CHECK(xrt_array_backing_try_update(copy, &edit, &applied) == XRT_MANAGED_BOUNDS);
        CHECK(SLOT_INTO(fixture.frame, 3, xrt_array_backing_update_create(&fixture.types, copy, &edit, &slot_out)) ==
            XRT_MANAGED_BOUNDS);
        CHECK(!applied && !borrow(&fixture, 3) && copy->length == 4);
        CHECK(!memcmp(copy->elements, compact, sizeof(compact)));
        same_bill(fixture.billing, baseline);
    }
    XrtArrayUpdate append = {XRT_ARRAY_UPDATE_PUSH, 0, {.kind=kind, .value.rune=0x1f600}};
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 3, xrt_array_backing_update_create(&fixture.types, original, &append, &slot_out)) ==
        XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    CHECK(!borrow(&fixture, 3) && original->length == 4 && !memcmp(original->elements, compact, sizeof(compact)));
    same_bill(fixture.billing, baseline);
    fixture_done(&fixture);
}
static void string_arrays(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "hello", 5, 0, &slot_out)));
    XrtStringBacking *string = (XrtStringBacking *)borrow(&fixture, 0);
    XrtStringBacking *values[] = {string, string, string};
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_string_create(&fixture.types, values, 3, 7, &slot_out)));
    XrtArrayBacking *array = (XrtArrayBacking *)borrow(&fixture, 1);
    CHECK(array->capacity == 7 && array->length == 3 && xr_signed_rc_read(&string->managed.references) == 4);
    for (size_t i = 0; i < array->length; ++i) CHECK(tail(array, i) == &string->managed);
    const XrtStringBacking *borrowed = NULL;
    OK(xrt_array_backing_string_at(array, 2, &borrowed));
    CHECK(borrowed == string);
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_copy_create(&fixture.types, XRT_BACKING_ARRAY_STRING, array, 9, &slot_out)));
    CHECK(xr_signed_rc_read(&string->managed.references) == 7);
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=3,.nulls=XRT_PLACE_NONNULL}, &array->managed));
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_string_create(&fixture.types, NULL, 0, 4, &slot_out)));
    CHECK(borrow(&fixture, 3) == &array->managed && array->length == 3);
    XrtArrayBacking *empty = (XrtArrayBacking *)borrow(&fixture, 1);
    CHECK(empty->length == 0 && empty->capacity == 4);
    fixture_done(&fixture);
}
static void array_reserve_preserves_snapshots(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "a", 1, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_string_backing_create(&fixture.types, "b", 1, 0, &slot_out)));
    XrtStringBacking *first = (XrtStringBacking *)borrow(&fixture, 0);
    XrtStringBacking *second = (XrtStringBacking *)borrow(&fixture, 1);
    XrtStringBacking *values[] = {first, second};
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_string_create(&fixture.types, values, 2, 4, &slot_out)));
    const XrtManagedHeader *source = borrow(&fixture, 2);
    int64_t capacity = -1;
    OK(xrt_array_backing_capacity(source, XRT_BACKING_ARRAY_STRING, &capacity));
    CHECK(capacity == 4);
    OK(SLOT_INTO(fixture.frame, 3, xrt_array_backing_reserve_create(&fixture.types, XRT_BACKING_ARRAY_STRING, source, 1, &slot_out)));
    CHECK(borrow(&fixture, 3) == source);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    CHECK(SLOT_INTO(fixture.frame, 4, xrt_array_backing_reserve_create(&fixture.types, XRT_BACKING_ARRAY_STRING,
        source, INT64_MAX, &slot_out)) == XRT_MANAGED_OVERFLOW);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 4, xrt_array_backing_reserve_create(&fixture.types, XRT_BACKING_ARRAY_STRING,
        source, 8, &slot_out)) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    atomic_store(&second->managed.references, INT32_MAX);
    CHECK(SLOT_INTO(fixture.frame, 4, xrt_array_backing_reserve_create(&fixture.types, XRT_BACKING_ARRAY_STRING,
        source, 8, &slot_out)) == XRT_MANAGED_REFCOUNT);
    atomic_store(&second->managed.references, 2);
    CHECK(!borrow(&fixture, 4) && borrow(&fixture, 2) == source && xr_signed_rc_read(&first->managed.references) == 2);
    same_bill(fixture.billing, baseline);
    fixture.audit.allocation_fill = 0xa5;
    OK(SLOT_INTO(fixture.frame, 4, xrt_array_backing_reserve_create(&fixture.types, XRT_BACKING_ARRAY_STRING, source, 8, &slot_out)));
    XrtArrayBacking *grown = (XrtArrayBacking *)borrow(&fixture, 4);
    CHECK(&grown->managed != source && grown->capacity == 8 && grown->length == 2);
    CHECK(tail(grown, 0) == &first->managed && tail(grown, 1) == &second->managed);
    CHECK(grown->elements[7 * sizeof(XrtManagedHeader *)] == 0xa5);
    XrtArrayUpdate append = {.operation=XRT_ARRAY_UPDATE_PUSH,
        .item={.kind=XRT_BACKING_ARRAY_STRING,.value.string=second}};
    bool applied = false;
    OK(xrt_array_backing_try_update(grown,&append,&applied));
    CHECK(applied && grown->length == 3 && tail(grown, 2) == &second->managed);
    OK(xrt_array_backing_capacity(source, XRT_BACKING_ARRAY_STRING, &capacity));
    CHECK(capacity == 4 && xr_signed_rc_read(&first->managed.references) == 3);
    fixture_done(&fixture);
}
static void byte_append_place_preserves_snapshots(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const uint8_t bytes[] = {0, 255, 3};
    const uint8_t doubled[] = {0, 255, 3, 0, 255, 3};
    const uint8_t tripled[] = {0, 255, 3, 0, 255, 3, 0, 255, 3};
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_u8_create(&fixture.types, bytes, 3, 6, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_u8_create(&fixture.types, bytes, 3, 3, &slot_out)));
    const XrtManagedHeader *unique = borrow(&fixture, 0);
    const XrtArrayBacking *array = (const XrtArrayBacking *)unique;
    const XrtPlace place = {.frame=fixture.frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    XrtArrayUpdate append = {.operation=XRT_ARRAY_UPDATE_APPEND_BYTES,
        .item={.kind=XRT_BACKING_ARRAY_U8, .value.bytes=borrow(&fixture, 1)}};

    /* A unique receiver with room keeps its storage and allocates nothing. */
    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_array_update_place(place, XRT_BACKING_ARRAY_U8, &fixture.types, &append));
    CHECK(borrow(&fixture, 0) == unique && array->length == sizeof(doubled));
    CHECK(memcmp(array->elements, doubled, sizeof(doubled)) == 0);

    /* A full receiver stays whole when its replacement cannot be allocated. */
    CHECK(xrt_array_update_place(place, XRT_BACKING_ARRAY_U8, &fixture.types, &append) == XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 0) == unique && array->length == sizeof(doubled));
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);

    /* A shared receiver keeps its other owner's elements. */
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=2,.nulls=XRT_PLACE_NONNULL}, unique));
    OK(xrt_array_update_place(place, XRT_BACKING_ARRAY_U8, &fixture.types, &append));
    const XrtArrayBacking *result = (const XrtArrayBacking *)borrow(&fixture, 0);
    CHECK(result != array && result->length == sizeof(tripled) && result->capacity > result->length);
    CHECK(memcmp(result->elements, tripled, sizeof(tripled)) == 0);
    CHECK(borrow(&fixture, 2) == unique && array->length == sizeof(doubled) &&
        memcmp(array->elements, doubled, sizeof(doubled)) == 0);

    /* An Array may be its own source, and an empty source changes nothing. */
    append.item.value.bytes = unique;
    const XrtPlace other = {.frame=fixture.frame, .slot=2, .nulls=XRT_PLACE_NONNULL};
    OK(xrt_array_update_place(other, XRT_BACKING_ARRAY_U8, &fixture.types, &append));
    CHECK(((const XrtArrayBacking *)borrow(&fixture, 2))->length == 2 * sizeof(doubled));
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_u8_create(&fixture.types, NULL, 0, 0, &slot_out)));
    append.item.value.bytes = borrow(&fixture, 1);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_array_update_place(place, XRT_BACKING_ARRAY_U8, &fixture.types, &append));
    CHECK((const XrtArrayBacking *)borrow(&fixture, 0) == result && result->length == sizeof(tripled));
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    fixture_done(&fixture);
}
static void byte_repeat_place_preserves_snapshots(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const uint8_t prefix[] = {0, 255, 3};
    const uint8_t original[] = {0, 255, 3, 255, 3, 255};
    const uint8_t expected[] = {0, 255, 3, 255, 3, 255, 3, 255};
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_u8_create(&fixture.types, prefix, 3, 8, &slot_out)));
    const XrtManagedHeader *unique = borrow(&fixture, 0);
    const XrtPlace place = {.frame=fixture.frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    XrtArrayUpdate repeat = {.operation=XRT_ARRAY_UPDATE_REPEAT_BYTES, .index=2,
        .item={.kind=XRT_BACKING_ARRAY_U8, .value.i64=3}};
    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_array_update_place(place, XRT_BACKING_ARRAY_U8, &fixture.types, &repeat));
    CHECK(borrow(&fixture, 0) == unique && !borrow(&fixture, 1));
    const XrtArrayBacking *snapshot = (const XrtArrayBacking *)unique;
    CHECK(snapshot->length == sizeof(original) && memcmp(snapshot->elements, original, sizeof(original)) == 0);

    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=2,.nulls=XRT_PLACE_NONNULL}, unique));
    repeat.item.value.i64 = 2;
    CHECK(xrt_array_update_place(place, XRT_BACKING_ARRAY_U8, &fixture.types, &repeat) ==
        XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 0) == unique && borrow(&fixture, 2) == unique && !borrow(&fixture, 1));
    CHECK(snapshot->length == sizeof(original) && memcmp(snapshot->elements, original, sizeof(original)) == 0);
    repeat.item.value.i64 = 0;
    OK(xrt_array_update_place(place, XRT_BACKING_ARRAY_U8, &fixture.types, &repeat));
    CHECK(borrow(&fixture, 0) == unique && !borrow(&fixture, 1));

    repeat.item.value.i64 = 2;
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    OK(xrt_array_update_place(place, XRT_BACKING_ARRAY_U8, &fixture.types, &repeat));
    const XrtArrayBacking *result = (const XrtArrayBacking *)borrow(&fixture, 0);
    CHECK(result != snapshot && result->length == sizeof(expected));
    CHECK(memcmp(result->elements, expected, sizeof(expected)) == 0);
    CHECK(snapshot->length == sizeof(original) && memcmp(snapshot->elements, original, sizeof(original)) == 0);
    CHECK(!borrow(&fixture, 1));
    fixture_done(&fixture);
}
static void construction_failures(void) {
    Fixture fixture;
    fixture_init(&fixture, 16384);
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "a", 1, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_string_backing_create(&fixture.types, "b", 1, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_string_create(&fixture.types, NULL, 0, 2, &slot_out)));
    XrtStringBacking *first = (XrtStringBacking *)borrow(&fixture, 0);
    XrtStringBacking *second = (XrtStringBacking *)borrow(&fixture, 1);
    XrtManagedHeader *old = borrow(&fixture, 2);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "new", 3, 0, &slot_out)) == XRT_MANAGED_OOM);
    XrtStringBacking *values[] = {first, second, first};
    CHECK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_string_create(&fixture.types, values, 3, 8, &slot_out)) == XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 0) == &first->managed && borrow(&fixture, 2) == old);
    same_bill(fixture.billing, baseline);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    CHECK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_u64_create(&fixture.types, NULL, 0, 4096, &slot_out)) == XRT_MANAGED_LIMIT);
    atomic_store(&second->managed.references, INT32_MAX);
    CHECK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_string_create(&fixture.types, values, 3, 8, &slot_out)) == XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&first->managed.references) == 1 && borrow(&fixture, 2) == old);
    atomic_store(&second->managed.references, 1);
    same_bill(fixture.billing, baseline);
    xrt_billing_owner_close(fixture.billing);
    CHECK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "new", 3, 0, &slot_out)) == XRT_MANAGED_CLOSED);
    CHECK(borrow(&fixture, 0) == &first->managed);
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=3,.nulls=XRT_PLACE_NONNULL}, &first->managed));
    same_bill(fixture.billing, baseline);
    fixture_done(&fixture);
}
static void pending_capacity(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "owned", 5, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_string_create(&fixture.types, NULL, 0, 1, &slot_out)));
    XrtManagedHeader *old = borrow(&fixture, 1), *string = borrow(&fixture, 0);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    fixture.audit.allocation_fill = 0xa5;
    XrtManagedPending pending = {0};
    OK(xrt_managed_prepare(fixture.types.arrays[XRT_BACKING_ARRAY_STRING],
        sizeof(XrtArrayBacking) + 5 * sizeof(string), &pending));
    XrtArrayBacking *array = (XrtArrayBacking *)pending.value;
    CHECK(array->length == 0 && array->capacity == 5 && array->elements[0] == 0xa5);
    CHECK(xrt_managed_retain(string));
    memcpy(array->elements, &string, sizeof(string));
    array->length = 1;
    array->capacity = SIZE_MAX;
    xrt_managed_abort(&pending);
    CHECK(borrow(&fixture, 1) == old && xr_signed_rc_read(&string->references) == 1);
    same_bill(fixture.billing, baseline);
    fixture_done(&fixture);
}
/* A rejected replacement preserves both the previous Array and its
 * retained String. The caller drains both after the failed call returns. */
static XrtManagedStatus failed_array_replacement(Fixture *fixture) {
    XrtManagedHeader *owned = NULL, *string = borrow(fixture, 0);
    XrtManagedPending pending = {0};
    fixture->audit.allocation_fill = 0xa5;
    OK(xrt_managed_prepare(fixture->types.arrays[XRT_BACKING_ARRAY_STRING],
        sizeof(XrtArrayBacking) + 4 * sizeof(string), &pending));
    CHECK(xrt_managed_retain(string));
    XrtArrayBacking *array = (XrtArrayBacking *)pending.value;
    memcpy(array->elements, &string, sizeof(string));
    array->length = 1;
    OK(xrt_managed_commit(&pending, &owned));
    OK(xrt_managed_slot_replace(fixture->frame, 1, &owned));
    XrtBillingStats before = xrt_billing_owner_stats(fixture->billing);
    XrtStringBacking *values[] = {(XrtStringBacking *)string};
    xrt_billing_owner_fail_after(fixture->billing, 0);
    XrtManagedStatus status = SLOT_INTO(fixture->frame, 1,
        xrt_array_backing_string_create(&fixture->types, values, 1, 4, &slot_out));
    CHECK(!slot_out && borrow(fixture, 1) == &array->managed && tail(array, 0) == string);
    CHECK(xr_signed_rc_read(&string->references) == 2);
    same_bill(fixture->billing, before);
    return status;
}
static void failed_array_retirement(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "kept", 4, 0, &slot_out)));
    CHECK(failed_array_replacement(&fixture) == XRT_MANAGED_OOM);
    OK(xrt_managed_root_drain(fixture.root));
    fixture.frame = NULL;
    OK(xrt_managed_root_drain(fixture.root));
    fixture_done(&fixture);
}
static void independent_lifetimes(void) {
    Fixture strings, arrays;
    fixture_init(&strings, SIZE_MAX);
    fixture_init(&arrays, SIZE_MAX);
    OK(SLOT_INTO(strings.frame, 0, xrt_string_backing_create(&strings.types, "cross", 5, 0, &slot_out)));
    XrtManagedHeader *owned_string = NULL;
    OK(xrt_managed_slot_take(strings.frame, 0, &owned_string));
    XrtStringBacking *values[] = {(XrtStringBacking *)owned_string, (XrtStringBacking *)owned_string};
    OK(SLOT_INTO(arrays.frame, 0, xrt_array_backing_string_create(&arrays.types, values, 2, 8, &slot_out)));
    xrt_managed_drop(owned_string);
    XrtManagedHeader *owned_array = NULL;
    OK(xrt_managed_slot_take(arrays.frame, 0, &owned_array));
    fixture_retire(&strings);
    fixture_retire(&arrays);
    CHECK(!atomic_load(&strings.audit.finalized) && !atomic_load(&arrays.audit.finalized));
    const XrtStringBacking *borrowed = NULL;
    OK(xrt_array_backing_string_at((const XrtArrayBacking *)owned_array, 1, &borrowed));
    CHECK(borrowed->length == 5 && !memcmp(borrowed->bytes, "cross", 6));
    CHECK(xr_signed_rc_read(&borrowed->managed.references) == 2);
    xrt_managed_drop(owned_array);
    CHECK(atomic_load(&strings.audit.finalized) == 1 && atomic_load(&arrays.audit.finalized) == 1);
    CHECK(!atomic_load(&strings.audit.bytes) && !atomic_load(&arrays.audit.bytes));
}
static XrtArrayItem scalar_item(XrtBackingArrayKind kind, uint64_t bits) {
    XrtArrayItem item = {.kind=kind};
    if (kind == XRT_BACKING_ARRAY_I64) memcpy(&item.value.i64, &bits, sizeof(bits));
    else if (kind == XRT_BACKING_ARRAY_U8 || kind == XRT_BACKING_ARRAY_BOOL) item.value.u8 = (uint8_t)bits;
    else if (kind == XRT_BACKING_ARRAY_U32) item.value.u32 = (uint32_t)bits;
    else if (kind == XRT_BACKING_ARRAY_F64) memcpy(&item.value.f64, &bits, sizeof(bits));
    else if (kind == XRT_BACKING_ARRAY_RUNE) item.value.rune = bits;
    else item.value.u64 = bits;
    return item;
}
static uint64_t scalar_at(const XrtArrayBacking *array, XrtBackingArrayKind kind, size_t index) {
    uint64_t value = 0;
    OK(xrt_array_backing_read_bits(array, kind, index, &value));
    return value;
}
static void bool_array_checked_replacement(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const uint8_t flags[] = {0, 1};
    const XrtBackingArrayKind kind = XRT_BACKING_ARRAY_BOOL;
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_bool_create(&fixture.types, flags, 2, 2, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_u8_create(&fixture.types, flags, 2, 2, &slot_out)));
    const XrtManagedHeader *snapshot = borrow(&fixture, 0);
    CHECK(xrt_backing_array_matches(snapshot, kind) && !xrt_backing_array_matches(snapshot, XRT_BACKING_ARRAY_U8));
    CHECK(!xrt_backing_array_matches(borrow(&fixture, 1), kind));
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=2,.nulls=XRT_PLACE_NONNULL}, snapshot));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    XrtArrayUpdate edit = {XRT_ARRAY_UPDATE_SET, 0, scalar_item(kind, 2)};
    XrtPlace place = {.frame=fixture.frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    CHECK(borrow(&fixture, 0) == snapshot && borrow(&fixture, 2) == snapshot);
    same_bill(fixture.billing, baseline);
    edit.item = scalar_item(kind, 1);
    OK(xrt_array_update_place(place, kind, &fixture.types, &edit));
    const XrtManagedHeader *updated = borrow(&fixture, 0);
    CHECK(updated != snapshot && scalar_at((const XrtArrayBacking *)snapshot, kind, 0) == 0);
    CHECK(scalar_at((const XrtArrayBacking *)updated, kind, 0) == 1);
    fixture_done(&fixture);
}
static void scalar_updates(void) {
    const XrtBackingArrayKind kinds[] = {XRT_BACKING_ARRAY_I64, XRT_BACKING_ARRAY_U8, XRT_BACKING_ARRAY_U64};
    for (size_t family = 0; family < 3; ++family) {
        Fixture fixture;
        fixture_init(&fixture, SIZE_MAX);
        XrtBackingArrayKind kind = kinds[family];
        if (kind == XRT_BACKING_ARRAY_I64) OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_i64_create(&fixture.types, NULL, 0, 2, &slot_out)));
        else if (kind == XRT_BACKING_ARRAY_U8) OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_u8_create(&fixture.types, NULL, 0, 2, &slot_out)));
        else OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_u64_create(&fixture.types, NULL, 0, 2, &slot_out)));
        XrtManagedHeader *owned = NULL;
        OK(xrt_managed_slot_take(fixture.frame, 0, &owned));
        XrtArrayBacking *binding = (XrtArrayBacking *)owned;
        XrtArrayUpdate edit = {XRT_ARRAY_UPDATE_PUSH, 0, scalar_item(kind, 17)};
        bool applied = false;
        XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
        xrt_billing_owner_fail_after(fixture.billing, 0);
        OK(xrt_array_backing_try_update(binding, &edit, &applied));
        CHECK(applied && binding->length == 1 && scalar_at(binding, kind, 0) == 17);
        edit.item = scalar_item(kind, 23);
        OK(xrt_array_backing_try_update(binding, &edit, &applied));
        CHECK(applied && binding->length == 2);
        edit.item = scalar_item(kind, 29);
        OK(xrt_array_backing_try_update(binding, &edit, &applied));
        CHECK(!applied && binding->length == 2);
        same_bill(fixture.billing, baseline);
        xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
        OK(xrt_managed_slot_adopt(fixture.frame, 0, &owned));
        OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=1,.nulls=XRT_PLACE_NONNULL}, &binding->managed));
        edit.operation = XRT_ARRAY_UPDATE_SET; edit.index = 0;
        OK(xrt_array_backing_try_update(binding, &edit, &applied));
        CHECK(!applied && scalar_at(binding, kind, 0) == 17);
        OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_update_create(&fixture.types, binding, &edit, &slot_out)));
        XrtArrayBacking *next = (XrtArrayBacking *)borrow(&fixture, 0);
        CHECK(next != binding && next->length == 2 && scalar_at(next, kind, 0) == 29);
        CHECK(scalar_at(next, kind, 1) == 23);
        CHECK(scalar_at(binding, kind, 0) == 17 && scalar_at(binding, kind, 1) == 23);
        edit.operation = XRT_ARRAY_UPDATE_PUSH; edit.item = scalar_item(kind, UINT64_MAX);
        OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_update_create(&fixture.types, next, &edit, &slot_out)));
        next = (XrtArrayBacking *)borrow(&fixture, 0);
        CHECK(next->length == 3 && next->capacity == 4);
        CHECK(scalar_at(next, kind, 0) == 29 && scalar_at(next, kind, 1) == 23);
        CHECK(scalar_at(next, kind, 2) == (kind == XRT_BACKING_ARRAY_U8 ? 255 : UINT64_MAX));
        baseline = xrt_billing_owner_stats(fixture.billing);
        edit.operation = XRT_ARRAY_UPDATE_SET; edit.index = -1;
        CHECK(xrt_array_backing_try_update(next, &edit, &applied) == XRT_MANAGED_BOUNDS && !applied);
        CHECK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_update_create(&fixture.types, next, &edit, &slot_out)) == XRT_MANAGED_BOUNDS);
        edit.index = 3;
        CHECK(xrt_array_backing_try_update(next, &edit, &applied) == XRT_MANAGED_BOUNDS && !applied);
        CHECK(borrow(&fixture, 0) == &next->managed && next->length == 3);
        same_bill(fixture.billing, baseline);
        atomic_store(&next->managed.references, -1);
        edit.index = 1;
        OK(xrt_array_backing_try_update(next, &edit, &applied));
        CHECK(applied && xr_signed_rc_read(&next->managed.references) == 1);
        size_t saved_capacity = next->capacity;
        next->length = next->capacity = INT64_MAX;
        edit.operation = XRT_ARRAY_UPDATE_PUSH;
        CHECK(xrt_array_backing_try_update(next, &edit, &applied) == XRT_MANAGED_OVERFLOW && !applied);
        CHECK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_update_create(&fixture.types, next, &edit, &slot_out)) == XRT_MANAGED_OVERFLOW);
        next->length = 3; next->capacity = saved_capacity;
        fixture_done(&fixture);
    }
}
/* This standalone ownership test supplies a deterministic provider. The
 * production archive links the platform implementation for generated C and VM. */
static size_t entropy_calls, entropy_size;
static uint8_t entropy_byte;
void xr_random_bytes(unsigned char *bytes, size_t size) {
    ++entropy_calls;
    entropy_size = size;
    memset(bytes, entropy_byte, size);
}
static void array_random_updates(void) {
    Fixture caller, callee;
    fixture_init(&caller, SIZE_MAX);
    fixture_init(&callee, SIZE_MAX);
    const uint8_t initial[] = {17, 23, 29};
    const size_t capacity = 8;
    const int64_t other_value = 71;
    OK(SLOT_INTO(caller.frame, 0, xrt_array_backing_u8_create(&caller.types, initial, sizeof(initial), capacity, &slot_out)));
    OK(SLOT_INTO(caller.frame, 3, xrt_array_backing_i64_create(&caller.types, &other_value, 1, 1, &slot_out)));
    OK(SLOT_INTO(caller.frame, 4, xrt_array_backing_u8_create(&caller.types, NULL, 0, capacity, &slot_out)));
    XrtArrayBacking *original = (XrtArrayBacking *)borrow(&caller, 0);
    XrtArrayBacking *empty = (XrtArrayBacking *)borrow(&caller, 4);
    memset(original->elements + sizeof(initial), 0xa5, capacity - sizeof(initial));
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=caller.frame,.slot=5,.nulls=XRT_PLACE_NONNULL}, &empty->managed));
    const XrtPlace binding = {.frame=caller.frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    const XrtArrayUpdate fill = {.operation=XRT_ARRAY_UPDATE_RANDOM_BYTES, .item={.kind=XRT_BACKING_ARRAY_U8}};
    XrtBillingStats caller_before = xrt_billing_owner_stats(caller.billing);
    XrtBillingStats callee_before = xrt_billing_owner_stats(callee.billing);
    xrt_billing_owner_fail_after(callee.billing, 0);

    entropy_byte = 0xd3;
    OK(xrt_array_update_place(binding, XRT_BACKING_ARRAY_U8,&callee.types, &fill));
    CHECK(entropy_calls == 1 && entropy_size == sizeof(initial));
    CHECK(borrow(&caller, 0) == &original->managed && !borrow(&callee, 1));
    CHECK(original->length == sizeof(initial) && original->capacity == capacity);
    const uint8_t filled[] = {0xd3, 0xd3, 0xd3, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5};
    CHECK(!memcmp(original->elements, filled, capacity));
    same_bill(caller.billing, caller_before);
    same_bill(callee.billing, callee_before);
    CHECK(xrt_billing_owner_stats(callee.billing).allocations == callee_before.allocations);

    OK(xrt_place_copy_borrowed((XrtPlace){.frame=caller.frame,.slot=2,.nulls=XRT_PLACE_NONNULL}, &original->managed));
    CHECK(xrt_array_update_place(binding, XRT_BACKING_ARRAY_U8,&callee.types, &fill)
        == XRT_MANAGED_OOM);
    CHECK(entropy_calls == 1 && borrow(&caller, 0) == &original->managed &&
        borrow(&caller, 2) == &original->managed && !borrow(&callee, 1));
    CHECK(!memcmp(original->elements, filled, capacity));
    same_bill(caller.billing, caller_before);
    same_bill(callee.billing, callee_before);

    XrtPlace other = binding;
    CHECK(scalar_at((XrtArrayBacking *)borrow(&caller, 3), XRT_BACKING_ARRAY_I64, 0) == 71);
    other.slot = 4;
    OK(xrt_array_update_place(other, XRT_BACKING_ARRAY_U8,&callee.types, &fill));
    CHECK(entropy_calls == 1 && borrow(&caller, 4) == &empty->managed && !borrow(&callee, 1));
    CHECK(!empty->length && empty->capacity == capacity);

    xrt_billing_owner_fail_after(callee.billing, SIZE_MAX);
    callee.audit.allocation_fill = 0xa5;
    entropy_byte = 0x4c;
    OK(xrt_array_update_place(binding, XRT_BACKING_ARRAY_U8,&callee.types, &fill));
    XrtArrayBacking *replacement = (XrtArrayBacking *)borrow(&caller, 0);
    CHECK(replacement && replacement != original && replacement->length == sizeof(initial) &&
        replacement->capacity == capacity && !borrow(&callee, 1));
    CHECK(entropy_calls == 2 && entropy_size == sizeof(initial));
    const uint8_t refilled[] = {0x4c, 0x4c, 0x4c, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5};
    CHECK(!memcmp(replacement->elements, refilled, capacity));
    CHECK(borrow(&caller, 2) == &original->managed && !memcmp(original->elements, filled, capacity));
    CHECK(xrt_billing_owner_stats(callee.billing).allocations == callee_before.allocations + 1);
    OK(xrt_managed_slot_drop(caller.frame, 0));
    same_bill(callee.billing, callee_before);
    fixture_done(&callee);
    fixture_done(&caller);
}
/* A held push through the owner's home: in-place growth of a unique scalar
 * backing, copy-on-write while a snapshot shares it, and a refused billing
 * limit that leaves the owner and its workspace unchanged. */
static XrtManagedStatus held_push(XrtPlace place, const XrtBackingTypes *types, XrtBackingArrayKind kind,
    uint64_t bits) {
    XrtArrayUpdate update = {XRT_ARRAY_UPDATE_PUSH, 0, {.kind=kind}};
    if (kind == XRT_BACKING_ARRAY_U8) update.item.value.u8 = (uint8_t)bits;
    else memcpy(&update.item.value.i64, &bits, sizeof(bits));
    XrtPlaceUpdate receiver = {0};
    OK(xrt_place_update_begin(place, &receiver));
    XrtManagedStatus status = xrt_array_held_update_owner(receiver.domain.owner, kind, types, &update);
    xrt_place_update_end(&receiver);
    return status;
}
/* A local receiver owns a single reference even if its backing is shared.
 * A rejected edit preserves both aliases and incurs no pending charge. */
static void held_local_receiver(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtBillingStats empty = xrt_billing_owner_stats(fixture.billing);
    XrtManagedHeader *owner = NULL;
    const int64_t initial[] = {11, 19};
    OK(xrt_array_backing_i64_create(&fixture.types, initial, 2, 2, &owner));
    XrtManagedHeader *snapshot = owner;
    CHECK(xrt_managed_retain(snapshot));
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    XrtArrayUpdate edit = {.operation=XRT_ARRAY_UPDATE_SET, .index=2,
        .item={.kind=XRT_BACKING_ARRAY_I64, .value.i64=29}};
    CHECK(xrt_array_held_update_owner(&owner, XRT_BACKING_ARRAY_I64, &fixture.types, &edit) == XRT_MANAGED_BOUNDS);
    edit.index = 1;
    CHECK(xrt_array_held_update_owner(&owner, XRT_BACKING_ARRAY_U8, &fixture.types, &edit) == XRT_MANAGED_ARGUMENT);
    edit.item.kind = XRT_BACKING_ARRAY_U8;
    CHECK(xrt_array_held_update_owner(&owner, XRT_BACKING_ARRAY_U8, &fixture.types, &edit) == XRT_MANAGED_ARGUMENT);
    edit.item.kind = XRT_BACKING_ARRAY_I64;
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_array_held_update_owner(&owner, XRT_BACKING_ARRAY_I64, &fixture.types, &edit) == XRT_MANAGED_OOM);
    CHECK(owner == snapshot && xr_signed_rc_read(&snapshot->references) == 2);
    CHECK(!memcmp(((XrtArrayBacking *)owner)->elements, initial, sizeof(initial)));
    same_bill(fixture.billing, before);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    OK(xrt_array_held_update_owner(&owner, XRT_BACKING_ARRAY_I64, &fixture.types, &edit));
    CHECK(owner != snapshot && xr_signed_rc_read(&snapshot->references) == 1);
    CHECK(!memcmp(((XrtArrayBacking *)snapshot)->elements, initial, sizeof(initial)));
    CHECK(scalar_at((XrtArrayBacking *)owner, XRT_BACKING_ARRAY_I64, 1) == 29);
    xrt_managed_drop(snapshot);
    xrt_managed_home_clear(&owner);
    same_bill(fixture.billing, empty);
    fixture_done(&fixture);
}
static void held_scalar_growth(void) {
    size_t full_bytes = 0;
    const size_t old_extent = sizeof(XrtArrayBacking) + 4 * sizeof(int64_t);
    const size_t new_extent = sizeof(XrtArrayBacking) + 8 * sizeof(int64_t);
    const int64_t initial[] = {11, 13, 17, 19};
    for (unsigned mode = 0; mode < 3; ++mode) {
        Fixture fixture = {0};
        OK(xrt_billing_owner_new(NULL, mode == 2 ? full_bytes + new_extent - old_extent : SIZE_MAX,
            &fixture.billing));
        XrtBillingStats empty = xrt_billing_owner_stats(fixture.billing);
        OK(xrt_backing_types_init(fixture.billing, &fixture.types));
        OK(xrt_managed_root_new(fixture.billing, &fixture.root));
        OK(xrt_managed_frame_enter(fixture.root, 2, &fixture.frame));
        OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_i64_create(&fixture.types, initial, 4, 4, &slot_out)));
        XrtPlace place = {.frame=fixture.frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
        XrtManagedHeader *snapshot = mode == 1 ? borrow(&fixture, 0) : NULL;
        if (snapshot) CHECK(xrt_managed_retain(snapshot));
        XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
        if (!mode) {
            full_bytes = before.bytes;
            XrtManagedHeader *old = borrow(&fixture, 0);
            xrt_billing_owner_fail_after(fixture.billing, 0);
            CHECK(held_push(place, &fixture.types, XRT_BACKING_ARRAY_I64, 23) == XRT_MANAGED_OOM);
            CHECK(borrow(&fixture, 0) == old && ((XrtArrayBacking *)old)->length == 4);
            CHECK(!memcmp(((XrtArrayBacking *)old)->elements, initial, sizeof(initial)));
            same_bill(fixture.billing, before);
            CHECK(xrt_billing_owner_stats(fixture.billing).allocations == before.allocations);
            xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
        }
        XrtManagedStatus status = held_push(place, &fixture.types, XRT_BACKING_ARRAY_I64, (uint64_t)INT64_MIN);
        CHECK(status == (mode == 2 ? XRT_MANAGED_LIMIT : XRT_MANAGED_OK));
        XrtArrayBacking *array = (XrtArrayBacking *)borrow(&fixture, 0);
        CHECK(!memcmp(array->elements, initial, sizeof(initial)));
        if (mode == 2) {
            CHECK(array->length == 4 && array->capacity == 4);
            same_bill(fixture.billing, before);
        } else {
            CHECK(array->length == 5 && array->capacity == 8 &&
                scalar_at(array, XRT_BACKING_ARRAY_I64, 4) == (uint64_t)INT64_MIN);
            if (snapshot) {
                XrtArrayBacking *old = (XrtArrayBacking *)snapshot;
                CHECK(old != array && old->length == 4 && old->capacity == 4);
                CHECK(!memcmp(old->elements, initial, sizeof(initial)));
                xrt_managed_drop(snapshot);
            }
            XrtBillingStats final = xrt_billing_owner_stats(fixture.billing);
            CHECK(final.blocks == before.blocks && final.bytes == before.bytes + new_extent - old_extent &&
                final.allocations == before.allocations + 1);
        }
        XrtManagedSlotLocation workspace = {0};
        OK(xrt_managed_slot_location(fixture.frame, 1, &workspace));
        CHECK(!*workspace.owner);
        OK(xrt_managed_root_destroy(&fixture.root));
        xrt_backing_types_drop(&fixture.types);
        same_bill(fixture.billing, empty);
        xrt_billing_owner_drop(fixture.billing);
    }
    Fixture custom;
    fixture_init(&custom, SIZE_MAX);
    OK(SLOT_INTO(custom.frame, 0, xrt_array_backing_i64_create(&custom.types, initial, 4, 4, &slot_out)));
    XrtBillingStats before = xrt_billing_owner_stats(custom.billing);
    XrtPlace place = {.frame=custom.frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    OK(held_push(place, &custom.types, XRT_BACKING_ARRAY_I64, 23));
    XrtArrayBacking *array = (XrtArrayBacking *)borrow(&custom, 0);
    CHECK(array->length == 5 && array->capacity == 8 && !memcmp(array->elements, initial, sizeof(initial)));
    CHECK(scalar_at(array, XRT_BACKING_ARRAY_I64, 4) == 23);
    CHECK(atomic_load(&custom.audit.bytes) == before.bytes + new_extent - old_extent &&
        atomic_load(&custom.audit.blocks) == before.blocks);
    fixture_done(&custom);
    Fixture bytes;
    fixture_init(&bytes, SIZE_MAX);
    const uint8_t small[] = {1, 2, 3, 4};
    OK(SLOT_INTO(bytes.frame, 0, xrt_array_backing_u8_create(&bytes.types, small, 4, 4, &slot_out)));
    XrtPlace byte_place = {.frame=bytes.frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    OK(held_push(byte_place, &bytes.types, XRT_BACKING_ARRAY_U8, 250));
    XrtArrayBacking *grown = (XrtArrayBacking *)borrow(&bytes, 0);
    CHECK(grown->length == 5 && grown->capacity == 8 && !memcmp(grown->elements, small, sizeof(small)) &&
        scalar_at(grown, XRT_BACKING_ARRAY_U8, 4) == 250);
    fixture_done(&bytes);
}
static void string_updates(void) {
    Fixture fixture;
    fixture_init(&fixture, 16384);
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "old", 3, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_string_backing_create(&fixture.types, "new", 3, 0, &slot_out)));
    XrtStringBacking *old = (XrtStringBacking *)borrow(&fixture, 0);
    XrtStringBacking *fresh = (XrtStringBacking *)borrow(&fixture, 1);
    XrtStringBacking *values[] = {old, old};
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_string_create(&fixture.types, values, 2, 4, &slot_out)));
    XrtArrayBacking *array = (XrtArrayBacking *)borrow(&fixture, 2);
    XrtArrayUpdate edit = {.operation=XRT_ARRAY_UPDATE_SET, .index=0,
        .item={.kind=XRT_BACKING_ARRAY_STRING, .value.string=old}};
    bool applied = false;
    OK(xrt_array_backing_try_update(array, &edit, &applied));
    CHECK(applied && tail(array, 0) == &old->managed && xr_signed_rc_read(&old->managed.references) == 3);
    edit.item.value.string = fresh;
    atomic_store(&fresh->managed.references, INT32_MAX);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    CHECK(xrt_array_backing_try_update(array, &edit, &applied) == XRT_MANAGED_REFCOUNT && !applied);
    CHECK(tail(array, 0) == &old->managed && array->length == 2);
    atomic_store(&fresh->managed.references, 1);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_array_backing_try_update(array, &edit, &applied));
    CHECK(applied && tail(array, 0) == &fresh->managed && xr_signed_rc_read(&old->managed.references) == 2);
    CHECK(xr_signed_rc_read(&fresh->managed.references) == 2);
    same_bill(fixture.billing, baseline);
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=3,.nulls=XRT_PLACE_NONNULL}, &array->managed));
    edit.operation = XRT_ARRAY_UPDATE_PUSH; edit.item.value.string = old;
    OK(xrt_array_backing_try_update(array, &edit, &applied));
    CHECK(!applied && array->length == 2);
    CHECK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_update_create(&fixture.types, array, &edit, &slot_out)) == XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 2) == &array->managed && tail(array, 0) == &fresh->managed);
    same_bill(fixture.billing, baseline);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    atomic_store(&old->managed.references, INT32_MAX);
    CHECK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_update_create(&fixture.types, array, &edit, &slot_out)) == XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&fresh->managed.references) == 2 && borrow(&fixture, 2) == &array->managed);
    same_bill(fixture.billing, baseline);
    atomic_store(&old->managed.references, 2);
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_update_create(&fixture.types, array, &edit, &slot_out)));
    XrtArrayBacking *next = (XrtArrayBacking *)borrow(&fixture, 2);
    CHECK(next != array && next->length == 3 && array->length == 2);
    CHECK(tail(next, 0) == &fresh->managed && tail(next, 1) == &old->managed && tail(next, 2) == &old->managed);
    // Replacing the sole old element does not retain a child that is discarded.
    edit.operation = XRT_ARRAY_UPDATE_SET; edit.index = 0; edit.item.value.string = old;
    atomic_store(&fresh->managed.references, INT32_MAX);
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_update_create(&fixture.types, next, &edit, &slot_out)));
    atomic_store(&fresh->managed.references, 2);
    CHECK(tail((XrtArrayBacking *)borrow(&fixture, 2), 0) == &old->managed);
    fixture_done(&fixture);
}
static void sole_child_updates(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "sole", 4, 0, &slot_out)));
    XrtStringBacking *child = (XrtStringBacking *)borrow(&fixture, 0);
    XrtStringBacking *values[] = {child};
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_string_create(&fixture.types, values, 1, 1, &slot_out)));
    OK(xrt_managed_slot_drop(fixture.frame, 0));
    CHECK(xr_signed_rc_read(&child->managed.references) == 1);
    XrtArrayBacking *array = (XrtArrayBacking *)borrow(&fixture, 1);
    XrtArrayItem rhs = {0};
    OK(xrt_array_backing_get(array, XRT_BACKING_ARRAY_STRING, 0, &rhs));
    XrtArrayUpdate edit = {XRT_ARRAY_UPDATE_PUSH, 0, rhs};
    bool applied = false;
    OK(xrt_array_backing_try_update(array, &edit, &applied));
    CHECK(!applied && xr_signed_rc_read(&child->managed.references) == 1);
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_update_create(&fixture.types, array, &edit, &slot_out)));
    array = (XrtArrayBacking *)borrow(&fixture, 1);
    CHECK(array->length == 2 && array->capacity == 4 && xr_signed_rc_read(&child->managed.references) == 2);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_array_backing_try_update(array, &edit, &applied));
    CHECK(applied && array->length == 3 && xr_signed_rc_read(&child->managed.references) == 3);
    edit.operation = XRT_ARRAY_UPDATE_SET; edit.index = 0;
    OK(xrt_array_backing_try_update(array, &edit, &applied));
    CHECK(applied && xr_signed_rc_read(&child->managed.references) == 3);
    same_bill(fixture.billing, baseline);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    fixture_done(&fixture);
}
static void repeat_and_get(void) {
    Fixture fixture;
    fixture_init(&fixture, 16384);
    for (unsigned family = 0; family < XRT_BACKING_ARRAY_COUNT; ++family) {
        XrtBackingArrayKind kind = (XrtBackingArrayKind)family;
        XrtArrayItem fill = scalar_item(kind, kind == XRT_BACKING_ARRAY_F64 ? UINT64_C(0x8000000000000000) :
            kind == XRT_BACKING_ARRAY_BOOL ? 1 : kind == XRT_BACKING_ARRAY_RUNE ? UINT64_C(0x10FFFF) : UINT64_MAX);
        if (kind == XRT_BACKING_ARRAY_STRING) {
            OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "\303\251", 2, 0, &slot_out)));
            fill.value.string = (XrtStringBacking *)borrow(&fixture, 0);
        }
        OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_repeat_create(&fixture.types, &fill, 5, &slot_out)));
        XrtArrayBacking *array = (XrtArrayBacking *)borrow(&fixture, 1);
        CHECK(array->length == 5 && array->capacity == 8);
        for (int64_t i = 0; i < 5; ++i) {
            XrtArrayItem item = {.kind=XRT_BACKING_ARRAY_COUNT};
            OK(xrt_array_backing_get(array, kind, i, &item));
            CHECK(item.kind == kind);
            if (kind == XRT_BACKING_ARRAY_STRING) {
                CHECK(item.value.string == fill.value.string && xr_signed_rc_read(&item.value.string->managed.references) == 6);
            } else if (kind == XRT_BACKING_ARRAY_I64) CHECK(item.value.i64 == -1);
            else if (kind == XRT_BACKING_ARRAY_U8) CHECK(item.value.u8 == UINT8_MAX);
            else if (kind == XRT_BACKING_ARRAY_U32) CHECK(item.value.u32 == UINT32_MAX);
            else if (kind == XRT_BACKING_ARRAY_BOOL) CHECK(item.value.u8 == 1);
            else if (kind == XRT_BACKING_ARRAY_F64) CHECK(!memcmp(&item.value.f64, &fill.value.f64, sizeof(double)));
            else if (kind == XRT_BACKING_ARRAY_RUNE) CHECK(item.value.rune == fill.value.rune);
            else CHECK(item.value.u64 == UINT64_MAX);
        }
        XrtArrayItem unchanged = scalar_item(XRT_BACKING_ARRAY_U64, 37);
        CHECK(xrt_array_backing_get(array, kind, -1, &unchanged) == XRT_MANAGED_BOUNDS);
        CHECK(xrt_array_backing_get(array, kind, 5, &unchanged) == XRT_MANAGED_BOUNDS);
        CHECK(unchanged.kind == XRT_BACKING_ARRAY_U64 && unchanged.value.u64 == 37);
        if (kind == XRT_BACKING_ARRAY_F64) {
            CHECK(xrt_backing_array_matches(&array->managed, XRT_BACKING_ARRAY_F64));
            CHECK(!xrt_backing_array_matches(&array->managed, XRT_BACKING_ARRAY_U64));
        }
        CHECK(borrow(&fixture, 1) == &array->managed && array->length == 5);
        if (kind == XRT_BACKING_ARRAY_STRING) {
            XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
            atomic_store(&fill.value.string->managed.references, INT32_MAX - 2);
            CHECK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_repeat_create(&fixture.types, &fill, 3, &slot_out)) == XRT_MANAGED_REFCOUNT);
            CHECK(xr_signed_rc_read(&fill.value.string->managed.references) == INT32_MAX - 2);
            atomic_store(&fill.value.string->managed.references, 6);
            CHECK(borrow(&fixture, 1) == &array->managed);
            same_bill(fixture.billing, baseline);
            XrtArrayItem borrowed = {0};
            OK(xrt_array_backing_get(array, kind, 4, &borrowed));
            OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=2,.nulls=XRT_PLACE_NONNULL}, &borrowed.value.string->managed));
        }
        OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_repeat_create(&fixture.types, &fill, 0, &slot_out)));
        array = (XrtArrayBacking *)borrow(&fixture, 1);
        CHECK(!array->length && !array->capacity);
        if (kind == XRT_BACKING_ARRAY_STRING) OK(xrt_managed_slot_drop(fixture.frame, 0));
    }
    XrtArrayItem fill = scalar_item(XRT_BACKING_ARRAY_I64, 7);
    CHECK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_repeat_create(&fixture.types, &fill, INT64_MAX, &slot_out)) == XRT_MANAGED_OVERFLOW);
    fill.kind = XRT_BACKING_ARRAY_U8; fill.value.u8 = 7;
    CHECK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_repeat_create(&fixture.types, &fill, INT64_MAX, &slot_out)) == XRT_MANAGED_LIMIT);
    CHECK(((const XrtStringBacking *)borrow(&fixture, 2))->length == 2);
    fixture_done(&fixture);
}
static void array_displays(void) {
    static const char *const expected[] = {
        "[-9223372036854775808, 9223372036854775807]",
        "[\"a\"b\\c\n\", \"\344\275\240\345\245\275\360\237\214\215\"]",
        "[0, 255]", "[9223372036854775808, 18446744073709551615]", "[-0.0, 2.25]", "[false, true]",
        [XRT_BACKING_ARRAY_U32] = "[2147483648, 4294967295]",
        [XRT_BACKING_ARRAY_RUNE] = NULL
    };
    _Static_assert(sizeof(expected) / sizeof(*expected) == XRT_BACKING_ARRAY_COUNT,
        "cover all scalar Array backing families");
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    for (unsigned family = 0; family < XRT_BACKING_ARRAY_COUNT; ++family) {
        XrtBackingArrayKind kind = (XrtBackingArrayKind)family;
        if (kind == XRT_BACKING_ARRAY_RUNE) continue;
        CHECK(expected[family]);
        if (kind == XRT_BACKING_ARRAY_I64) {
            const int64_t values[] = {INT64_MIN, INT64_MAX};
            OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_i64_create(&fixture.types, values, 2, 2, &slot_out)));
        } else if (kind == XRT_BACKING_ARRAY_STRING) {
            OK(SLOT_INTO(fixture.frame, 2, xrt_string_backing_create(&fixture.types, "a\"b\\c\n", 6, 0, &slot_out)));
            OK(SLOT_INTO(fixture.frame, 3, xrt_string_backing_create(&fixture.types, "\344\275\240\345\245\275\360\237\214\215", 10, 0, &slot_out)));
            XrtStringBacking *values[] = {(XrtStringBacking *)borrow(&fixture, 2), (XrtStringBacking *)borrow(&fixture, 3)};
            OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_string_create(&fixture.types, values, 2, 2, &slot_out)));
        } else if (kind == XRT_BACKING_ARRAY_U8) {
            const uint8_t values[] = {0, UINT8_MAX};
            OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_u8_create(&fixture.types, values, 2, 2, &slot_out)));
        } else if (kind == XRT_BACKING_ARRAY_U32) {
            const uint32_t values[] = {UINT32_C(1) << 31, UINT32_MAX};
            OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_u32_create(&fixture.types, values, 2, 2, &slot_out)));
        } else if (kind == XRT_BACKING_ARRAY_F64) {
            const double values[] = {-0.0, 2.25};
            OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_f64_create(&fixture.types, values, 2, 2, &slot_out)));
        } else if (kind == XRT_BACKING_ARRAY_BOOL) {
            const uint8_t values[] = {0, 1};
            OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_bool_create(&fixture.types, values, 2, 2, &slot_out)));
        } else {
            const uint64_t values[] = {UINT64_C(1) << 63, UINT64_MAX};
            OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_u64_create(&fixture.types, values, 2, 2, &slot_out)));
        }
        const XrtArrayBacking *array = (const XrtArrayBacking *)borrow(&fixture, 0);
        OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_display_create(&fixture.types, array, kind, &slot_out)));
        const XrtStringBacking *text = (const XrtStringBacking *)borrow(&fixture, 1);
        size_t length = strlen(expected[family]);
        CHECK(text->length == length && text->capacity == length + 1 && !memcmp(text->bytes, expected[family], length + 1));
        CHECK(text->runes == length - (kind == XRT_BACKING_ARRAY_STRING ? 7 : 0));
        XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
        xrt_billing_owner_fail_after(fixture.billing, 0);
        CHECK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_display_create(&fixture.types, array, kind, &slot_out)) == XRT_MANAGED_OOM);
        CHECK(borrow(&fixture, 1) == &text->managed && borrow(&fixture, 0) == &array->managed);
        same_bill(fixture.billing, baseline);
        xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
        // The source stays alive while its very slot is replaced by display text.
        OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_display_create(&fixture.types, array, kind, &slot_out)));
        text = (const XrtStringBacking *)borrow(&fixture, 0);
        CHECK(text->length == length && !memcmp(text->bytes, expected[family], length + 1));
    }
    XrtArrayItem fill = scalar_item(XRT_BACKING_ARRAY_I64, 7);
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_repeat_create(&fixture.types, &fill, 35, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_display_create(&fixture.types,
        (const XrtArrayBacking *)borrow(&fixture, 0), fill.kind, &slot_out)));
    const XrtStringBacking *text = (const XrtStringBacking *)borrow(&fixture, 1);
    CHECK(text->length == 109 && !memcmp(text->bytes + 95, ", ...(3 more)]", 14));
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_repeat_create(&fixture.types, &fill, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_display_create(&fixture.types,
        (const XrtArrayBacking *)borrow(&fixture, 0), fill.kind, &slot_out)));
    text = (const XrtStringBacking *)borrow(&fixture, 1);
    CHECK(text->length == 2 && text->runes == 2 && !memcmp(text->bytes, "[]", 3));
    OK(SLOT_INTO(fixture.frame, 2, xrt_string_backing_create(&fixture.types, "a\0b", 3, 0, &slot_out)));
    fill = (XrtArrayItem){.kind=XRT_BACKING_ARRAY_STRING, .value.string=(XrtStringBacking *)borrow(&fixture, 2)};
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_repeat_create(&fixture.types, &fill, 1, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_display_create(&fixture.types,
        (const XrtArrayBacking *)borrow(&fixture, 0), fill.kind, &slot_out)));
    text = (const XrtStringBacking *)borrow(&fixture, 1);
    CHECK(text->length == 7 && text->runes == 7 && !memcmp(text->bytes, "[\"a\0b\"]", 8));
    fixture_done(&fixture);
}
static XrtStringBacking *map_key(Fixture *fixture, size_t slot, const char *bytes, size_t length) {
    OK(SLOT_INTO(fixture->frame, slot, xrt_string_backing_create(&fixture->types, bytes, length, 0, &slot_out)));
    return (XrtStringBacking *)borrow(fixture, slot);
}
static void map_value(const XrtMapBacking *map, const XrtStringBacking *key, bool expected_found, int64_t expected) {
    int64_t value = 99; bool found = !expected_found;
    OK(xrt_map_backing_get(map, key, &value, &found));
    CHECK(found == expected_found && value == expected);
}
static void map_check(const XrtMapBacking *map, XrtStringBacking *const *ordered, size_t count) {
    CHECK(map->length == count && count <= map->capacity / 2 && map->order_count <= map->capacity);
    size_t buckets = 0, order = 0;
    for (size_t i = 0; i < map->capacity; ++i) {
        if (i < count) {
            CHECK(map->rows[i].key && map->rows[i].hash == xr_hash_bytes64(map->rows[i].key->bytes, map->rows[i].key->length));
            map_value(map, map->rows[i].key, true, map->rows[i].value);
        } else CHECK(!map->rows[i].key);
        if (map->rows[i].bucket) { CHECK(map->rows[i].bucket <= count); ++buckets; }
        if (map->rows[i].order) {
            CHECK(i < map->order_count && map->rows[i].order <= count && order < count);
            size_t entry = map->rows[i].order - 1;
            CHECK(map->rows[entry].entry_order == i);
            if (ordered) CHECK(map->rows[entry].key == ordered[order]);
            ++order;
        }
        size_t rank = 0;
        for (size_t p = i & (i + 1); p <= i; ++p) rank += map->rows[p].order != 0;
        CHECK(map->rows[i].rank == rank);
    }
    CHECK(buckets == count && order == count);
}
static void map_construction_and_updates(void) {
    Fixture fixture;
    fixture_init(&fixture, 16384);
    XrtStringBacking *first = map_key(&fixture, 0, "same", 4);
    XrtStringBacking *other = map_key(&fixture, 1, "other", 5);
    XrtStringBacking *equal = map_key(&fixture, 2, "same", 4);
    XrtStringBacking *missing = map_key(&fixture, 3, "missing", 7);
    XrtStringBacking *keys[] = {first, other, equal};
    const int64_t values[] = {1, 7, 42};
    atomic_store(&equal->managed.references, INT32_MAX);
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    OK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_create(&fixture.types, keys, values, 3, &slot_out)));
    atomic_store(&equal->managed.references, 1);
    XrtMapBacking *map = (XrtMapBacking *)borrow(&fixture, 4);
    CHECK(map->capacity == 8 && map->order_count == 2);
    CHECK(xrt_billing_owner_stats(fixture.billing).bytes == before.bytes + 40 + 8 * 56);
    XrtStringBacking *ordered[] = {first, other};
    map_check(map, ordered, 2);
    CHECK(!atomic_load(&missing->cached_hash));
    map_value(map, equal, true, 42); map_value(map, missing, false, 0);
    CHECK(atomic_load(&first->cached_hash) == xr_hash_bytes64("same", 4));
    CHECK(first != equal && atomic_load(&equal->cached_hash) == atomic_load(&first->cached_hash));
    CHECK(atomic_load(&missing->cached_hash) == xr_hash_bytes64("missing", 7));
    CHECK(xr_signed_rc_read(&first->managed.references) == 2 && xr_signed_rc_read(&equal->managed.references) == 1);
    before = xrt_billing_owner_stats(fixture.billing);
    CHECK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_create(&fixture.types, keys, values, SIZE_MAX, &slot_out)) == XRT_MANAGED_OVERFLOW);
    same_bill(fixture.billing, before);
    XrtManagedHeader *owned = NULL;
    OK(xrt_managed_slot_take(fixture.frame, 4, &owned));
    XrtMapUpdate update = {XRT_MAP_UPDATE_SET, equal, 91};
    bool applied = false, removed = true;
    xrt_billing_owner_fail_after(fixture.billing, 0);
    atomic_store(&equal->managed.references, INT32_MAX);
    OK(xrt_map_backing_try_update(map, &update, &applied, &removed));
    CHECK(applied && !removed && map->rows[0].key == first);
    atomic_store(&equal->managed.references, 1);
    map_value(map, first, true, 91);
    update = (XrtMapUpdate){XRT_MAP_UPDATE_SET, missing, -9};
    atomic_store(&missing->managed.references, INT32_MAX);
    CHECK(xrt_map_backing_try_update(map, &update, &applied, &removed) == XRT_MANAGED_REFCOUNT && !applied);
    atomic_store(&missing->managed.references, 1);
    OK(xrt_map_backing_try_update(map, &update, &applied, &removed));
    CHECK(applied && !removed && xr_signed_rc_read(&missing->managed.references) == 2);
    update = (XrtMapUpdate){XRT_MAP_UPDATE_REMOVE, equal, 0};
    OK(xrt_map_backing_try_update(map, &update, &applied, &removed));
    CHECK(applied && removed && xr_signed_rc_read(&first->managed.references) == 1);
    ordered[0] = other; ordered[1] = missing;
    map_check(map, ordered, 2);
    update = (XrtMapUpdate){XRT_MAP_UPDATE_SET, first, 12};
    OK(xrt_map_backing_try_update(map, &update, &applied, &removed));
    XrtStringBacking *reordered[] = {other, missing, first};
    for (size_t i = 0; i < 32; ++i) {
        update.operation = XRT_MAP_UPDATE_REMOVE;
        OK(xrt_map_backing_try_update(map, &update, &applied, &removed)); CHECK(applied && removed);
        update.operation = XRT_MAP_UPDATE_SET;
        OK(xrt_map_backing_try_update(map, &update, &applied, &removed)); CHECK(applied && !removed);
        map_check(map, reordered, 3);
    }
    same_bill(fixture.billing, before);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    OK(xrt_managed_slot_adopt(fixture.frame, 4, &owned));
    fixture_done(&fixture);
}
static void map_cow_and_failures(void) {
    Fixture fixture;
    fixture_init(&fixture, 16384);
    XrtStringBacking *a = map_key(&fixture, 0, "a", 1), *b = map_key(&fixture, 1, "b", 1);
    XrtStringBacking *equal = map_key(&fixture, 2, "a", 1), *absent = map_key(&fixture, 3, "absent", 6);
    XrtStringBacking *keys[] = {a, b}; const int64_t values[] = {1, 2};
    OK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_create(&fixture.types, keys, values, 2, &slot_out)));
    XrtMapBacking *source = (XrtMapBacking *)borrow(&fixture, 4);
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=5,.nulls=XRT_PLACE_NONNULL}, &source->managed));
    XrtMapUpdate update = {XRT_MAP_UPDATE_REMOVE, absent, 0};
    bool applied = false, removed = true;
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_map_backing_try_update(source, &update, &applied, &removed));
    CHECK(applied && !removed && xr_signed_rc_read(&source->managed.references) == 2);
    update = (XrtMapUpdate){XRT_MAP_UPDATE_SET, equal, 99};
    OK(xrt_map_backing_try_update(source, &update, &applied, &removed)); CHECK(!applied);
    removed = true;
    CHECK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_update_create(&fixture.types, source, &update, &removed, &slot_out)) == XRT_MANAGED_OOM);
    CHECK(removed && borrow(&fixture, 4) == &source->managed);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    atomic_store(&b->managed.references, INT32_MAX);
    CHECK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_update_create(&fixture.types, source, &update, &removed, &slot_out)) == XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&a->managed.references) == 2 && borrow(&fixture, 4) == &source->managed);
    atomic_store(&b->managed.references, 2);
    same_bill(fixture.billing, before);
    atomic_store(&equal->managed.references, INT32_MAX);
    OK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_update_create(&fixture.types, source, &update, &removed, &slot_out)));
    atomic_store(&equal->managed.references, 1);
    XrtMapBacking *next = (XrtMapBacking *)borrow(&fixture, 4);
    CHECK(next != source && !removed && next->rows[0].key == a);
    map_check(next, keys, 2); map_value(source, a, true, 1); map_value(next, a, true, 99);
    update = (XrtMapUpdate){XRT_MAP_UPDATE_REMOVE, a, 0};
    atomic_store(&a->managed.references, INT32_MAX);
    OK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_update_create(&fixture.types, next, &update, &removed, &slot_out)));
    atomic_store(&a->managed.references, 2);
    CHECK(removed);
    next = (XrtMapBacking *)borrow(&fixture, 4);
    map_check(next, &b, 1); map_value(source, a, true, 1);
    before = xrt_billing_owner_stats(fixture.billing);
    XrtStringBacking *many[256]; int64_t numbers[256];
    for (size_t i = 0; i < 256; ++i) { many[i] = b; numbers[i] = (int64_t)i; }
    CHECK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_create(&fixture.types, many, numbers, 256, &slot_out)) == XRT_MANAGED_LIMIT);
    CHECK(borrow(&fixture, 4) == &next->managed); same_bill(fixture.billing, before);
    update = (XrtMapUpdate){XRT_MAP_UPDATE_CLEAR, NULL, 0};
    atomic_store(&b->managed.references, INT32_MAX);
    OK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_update_create(&fixture.types, next, &update, &removed, &slot_out)));
    atomic_store(&b->managed.references, 2);
    next = (XrtMapBacking *)borrow(&fixture, 4);
    CHECK(!next->capacity && !next->length && !removed);
    map_check(source, keys, 2);
    fixture_done(&fixture);
}
static void map_snapshot_ownership(void) {
    Fixture fixture;
    fixture_init(&fixture, 16384);
    XrtStringBacking *a = map_key(&fixture, 0, "a", 1), *b = map_key(&fixture, 1, "b", 1);
    XrtStringBacking *keys[] = {a, b};
    const int64_t values[] = {95, 92};
    OK(SLOT_INTO(fixture.frame, 2, xrt_map_backing_create(&fixture.types, keys, values, 2, &slot_out)));
    XrtMapBacking *map = (XrtMapBacking *)borrow(&fixture, 2);
    CHECK(xrt_managed_retain(&map->managed));
    OK(SLOT_INTO(fixture.frame, 3, xrt_array_backing_i64_create(&fixture.types, values, 1, 1, &slot_out)));
    XrtManagedHeader *old = borrow(&fixture, 3);
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 3, xrt_map_backing_snapshot_held(&fixture.types, map, true, &slot_out)) == XRT_MANAGED_OOM);
    CHECK(SLOT_INTO(fixture.frame, 3, xrt_map_backing_display_held(&fixture.types, map, &slot_out)) == XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 3) == old && xr_signed_rc_read(&map->managed.references) == 2);
    same_bill(fixture.billing, before);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    atomic_store(&b->managed.references, INT32_MAX);
    CHECK(SLOT_INTO(fixture.frame, 3, xrt_map_backing_snapshot_held(&fixture.types, map, true, &slot_out)) == XRT_MANAGED_REFCOUNT);
    CHECK(borrow(&fixture, 3) == old && xr_signed_rc_read(&a->managed.references) == 2 &&
        xr_signed_rc_read(&map->managed.references) == 2);
    atomic_store(&b->managed.references, 2);
    same_bill(fixture.billing, before);
    OK(SLOT_INTO(fixture.frame, 3, xrt_map_backing_snapshot_held(&fixture.types, map, true, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_snapshot_held(&fixture.types, map, false, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 5, xrt_map_backing_display_held(&fixture.types, map, &slot_out)));
    xrt_managed_drop(&map->managed);
    for (size_t n = 0; n < 3; ++n) OK(xrt_managed_slot_drop(fixture.frame, n));
    const XrtArrayBacking *key_snapshot = (const XrtArrayBacking *)borrow(&fixture, 3);
    const XrtArrayBacking *value_snapshot = (const XrtArrayBacking *)borrow(&fixture, 4);
    const XrtStringBacking *display = (const XrtStringBacking *)borrow(&fixture, 5);
    const char expected[] = "{\"a\": 95, \"b\": 92}";
    CHECK(display->length == sizeof(expected) - 1 && display->runes == display->length &&
        !memcmp(display->bytes, expected, sizeof(expected)));
    CHECK(key_snapshot->length == 2 && value_snapshot->length == 2);
    for (size_t n = 0; n < 2; ++n) {
        const XrtStringBacking *key = NULL;
        uint64_t bits = 0;
        OK(xrt_array_backing_string_at(key_snapshot, n, &key));
        OK(xrt_array_backing_read_bits(value_snapshot, XRT_BACKING_ARRAY_I64, n, &bits));
        CHECK(key == keys[n] && bits == (uint64_t)values[n] && xr_signed_rc_read(&key->managed.references) == 1);
    }
    fixture_done(&fixture);
}
static void map_collisions_and_growth(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtStringBacking *keys[5]; int64_t values[] = {1, 2, 3, 4, 5};
    size_t count = 0;
    for (unsigned candidate = 0; count < 5; ++candidate) {
        char text[24]; int length = snprintf(text, sizeof(text), "key%u", candidate);
        CHECK(length > 0 && (size_t)length < sizeof(text));
        if ((xr_hash_bytes64(text, (size_t)length) & 15) != 15) continue;
        keys[count] = map_key(&fixture, count, text, (size_t)length); ++count;
    }
    OK(SLOT_INTO(fixture.frame, 8, xrt_map_backing_create(&fixture.types, keys, values, 4, &slot_out)));
    XrtMapBacking *map = (XrtMapBacking *)borrow(&fixture, 8);
    CHECK(map->capacity == 8);
    XrtMapUpdate update = {XRT_MAP_UPDATE_SET, keys[4], 5};
    bool applied = false, removed = true;
    OK(xrt_map_backing_try_update(map, &update, &applied, &removed)); CHECK(!applied);
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 8, xrt_map_backing_update_create(&fixture.types, map, &update, &removed, &slot_out)) == XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 8) == &map->managed && map->length == 4); same_bill(fixture.billing, before);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    OK(SLOT_INTO(fixture.frame, 8, xrt_map_backing_update_create(&fixture.types, map, &update, &removed, &slot_out)));
    map = (XrtMapBacking *)borrow(&fixture, 8);
    CHECK(map->capacity == 16); map_check(map, keys, 5);
    update = (XrtMapUpdate){XRT_MAP_UPDATE_REMOVE, keys[1], 0};
    OK(xrt_map_backing_try_update(map, &update, &applied, &removed)); CHECK(applied && removed);
    XrtStringBacking *ordered[] = {keys[0], keys[2], keys[3], keys[4]};
    map_check(map, ordered, 4); map_value(map, keys[1], false, 0);
    update = (XrtMapUpdate){XRT_MAP_UPDATE_SET, keys[1], -2};
    OK(xrt_map_backing_try_update(map, &update, &applied, &removed)); CHECK(applied && !removed);
    XrtStringBacking *reordered[] = {keys[0], keys[2], keys[3], keys[4], keys[1]};
    map_check(map, reordered, 5);
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=9,.nulls=XRT_PLACE_NONNULL}, &map->managed));
    update = (XrtMapUpdate){XRT_MAP_UPDATE_CLEAR, NULL, 0};
    OK(xrt_map_backing_try_update(map, &update, &applied, &removed)); CHECK(!applied);
    OK(SLOT_INTO(fixture.frame, 8, xrt_map_backing_update_create(&fixture.types, map, &update, &removed, &slot_out)));
    map_check(map, reordered, 5);
    CHECK(!((XrtMapBacking *)borrow(&fixture, 8))->capacity);
    fixture_done(&fixture);
}
static void map_retirement_and_lifetimes(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtStringBacking *key = map_key(&fixture, 0, "a\0\303\251", 4);
    XrtStringBacking *keys[] = {key}; int64_t values[] = {7};
    OK(SLOT_INTO(fixture.frame, 1, xrt_map_backing_create(&fixture.types, keys, values, 1, &slot_out)));
    XrtMapBacking *map = (XrtMapBacking *)borrow(&fixture, 1);
    OK(xrt_managed_slot_drop(fixture.frame, 0));
    fixture.audit.watched_map = map; fixture.audit.watched_key = key; fixture.audit.watched_empty = true;
    XrtMapUpdate update = {XRT_MAP_UPDATE_REMOVE, key, 0};
    bool applied = false, removed = false;
    OK(xrt_map_backing_try_update(map, &update, &applied, &removed));
    CHECK(applied && removed && fixture.audit.watched_frees == 1); map_check(map, NULL, 0);
    fixture.audit.watched_key = NULL;
    key = map_key(&fixture, 0, "clear", 5); keys[0] = key;
    OK(SLOT_INTO(fixture.frame, 1, xrt_map_backing_create(&fixture.types, keys, values, 1, &slot_out)));
    map = (XrtMapBacking *)borrow(&fixture, 1);
    OK(xrt_managed_slot_drop(fixture.frame, 0));
    fixture.audit.watched_map = map; fixture.audit.watched_key = key;
    update = (XrtMapUpdate){XRT_MAP_UPDATE_CLEAR, NULL, 0};
    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_map_backing_try_update(map, &update, &applied, &removed));
    CHECK(applied && !removed && fixture.audit.watched_frees == 2); map_check(map, NULL, 0);
    fixture.audit.watched_key = NULL;
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    key = map_key(&fixture, 0, "pending", 7);
    XrtManagedPending token = {0};
    OK(xrt_managed_prepare(fixture.types.map, 40 + 8 * 56, &token));
    XrtMapBacking *pending = (XrtMapBacking *)token.value;
    CHECK(xrt_managed_retain(&key->managed)); pending->rows[7].key = key;
    pending->capacity = SIZE_MAX;
    xrt_managed_abort(&token);
    CHECK(xr_signed_rc_read(&key->managed.references) == 1 && borrow(&fixture, 1) == &map->managed);
    fixture_done(&fixture);
    Fixture strings, maps;
    fixture_init(&strings, SIZE_MAX); fixture_init(&maps, SIZE_MAX);
    key = map_key(&strings, 0, "cross", 5); keys[0] = key;
    OK(SLOT_INTO(maps.frame, 0, xrt_map_backing_create(&maps.types, keys, values, 1, &slot_out)));
    XrtManagedHeader *owned = NULL;
    OK(xrt_managed_slot_take(maps.frame, 0, &owned));
    fixture_retire(&strings); fixture_retire(&maps);
    CHECK(!atomic_load(&strings.audit.finalized) && !atomic_load(&maps.audit.finalized));
    map = (XrtMapBacking *)owned; map_value(map, map->rows[0].key, true, 7);
    xrt_managed_drop(owned);
    CHECK(atomic_load(&strings.audit.finalized) == 1 && atomic_load(&maps.audit.finalized) == 1);
    CHECK(!atomic_load(&strings.audit.bytes) && !atomic_load(&maps.audit.bytes));
}
#include "backing_place_cases.h"
#include "backing_map_literal_cases.h"
#include "backing_array_inline_cases.h"
#include "backing_map_json_cases.h"
#include "backing_map_record_cases.h"
#include "backing_set_cases.h"
static void bool_map_literals_and_owner(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtManagedOps *ops = NULL;
    OK(xrt_map_bool_value_ops(fixture.billing, &ops));
    CHECK(xrt_map_bool_ops_match(ops) && !xrt_map_scalar_ops_match(ops));
    CHECK(!xrt_map_bool_ops_match(fixture.types.map));
    XrtStringBacking *a = map_key(&fixture, 0, "a", 1);
    XrtStringBacking *b = map_key(&fixture, 1, "b", 1);
    XrtStringBacking *miss = map_key(&fixture, 2, "missing", 7);
    const XrtMapLiteralOrigin origins[] = {{0,1,1}, {0,1,2}};
    const XrtMapLiteral literal = {.items=origins,.count=2};
    XrtMapLiteralInput entries[] = {{.source.key=a,.value=0}, {.source.key=b,.value=1}};
    XrtMapLiteralDuplicate duplicate = {7,8};
    OK(SLOT_INTO(fixture.frame, 3, xrt_map_bool_literal_create(ops, &literal, entries, &duplicate, &slot_out)));
    const XrtMapBacking *map = (const XrtMapBacking *)borrow(&fixture, 3);
    CHECK(xrt_backing_collection_matches(&map->managed, XRT_VALUE_MAP_STRING_BOOL));
    CHECK(!xrt_backing_collection_matches(&map->managed, XRT_VALUE_MAP_STRING_I64));
    bool value = true, found = false;
    OK(xrt_map_bool_get(map, a, &value, &found)); CHECK(!value && found);
    OK(xrt_map_bool_get(map, b, &value, &found)); CHECK(value && found);
    OK(xrt_map_bool_get(map, miss, &value, &found)); CHECK(!value && !found);
    OK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_snapshot_held(&fixture.types, map, false, &slot_out)));
    const XrtArrayBacking *array = (const XrtArrayBacking *)borrow(&fixture, 4);
    CHECK(xrt_backing_array_matches(&array->managed, XRT_BACKING_ARRAY_BOOL));
    CHECK(array->length == 2 && !array->elements[0] && array->elements[1] == 1);
    OK(SLOT_INTO(fixture.frame, 5, xrt_map_backing_snapshot_held(&fixture.types, map, true, &slot_out)));
    const XrtArrayBacking *keys = (const XrtArrayBacking *)borrow(&fixture, 5);
    const XrtStringBacking *first = NULL;
    memcpy(&first, keys->elements, sizeof(first));
    CHECK(keys->length == 2 && first == a);

    const size_t offset = 0;
    XrtValuePlanSpec spec = {.kind=XRT_VALUE_MAP_STRING_BOOL,.size=sizeof(XrtManagedHeader *),
        .alignment=_Alignof(XrtManagedHeader *),.owned_count=1,.owned_offsets=&offset};
    XrtValuePlan *bool_plan = NULL, *int_plan = NULL;
    OK(xrt_value_plan_new(fixture.billing, &spec, &bool_plan));
    spec.kind = XRT_VALUE_MAP_STRING_I64;
    OK(xrt_value_plan_new(fixture.billing, &spec, &int_plan));
    XrtManagedHeader *bool_owner = (XrtManagedHeader *)map;
    XrtManagedHeader *output = NULL;
    OK(xrt_value_copy_empty(bool_plan, &bool_owner, &output));
    CHECK(output == bool_owner);
    xrt_managed_drop(output);
    xrt_value_plan_drop(int_plan);
    xrt_value_plan_drop(bool_plan);
    const XrtMapLiteralOrigin spread_origin = {1,1,1};
    const XrtMapLiteral spread = {.items=&spread_origin,.count=1};
    const XrtMapLiteralInput input = {.source.spread=map};
    const XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 3, xrt_map_bool_literal_create(ops, &literal, entries, &duplicate, &slot_out)) == XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 3) == &map->managed);
    same_bill(fixture.billing, baseline);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    OK(SLOT_INTO(fixture.frame, 7, xrt_map_bool_literal_create(ops, &spread, &input, &duplicate, &slot_out)));
    const XrtMapBacking *copy = (const XrtMapBacking *)borrow(&fixture, 7);
    OK(xrt_map_bool_get(copy, b, &value, &found)); CHECK(value && found);
    xrt_managed_ops_drop(ops);
    fixture_done(&fixture);
}
static void f64_map_preserves_every_bit(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtManagedOps *ops = NULL;
    OK(xrt_map_f64_value_ops(fixture.billing, &ops));
    CHECK(xrt_map_f64_ops_match(ops) && !xrt_map_bool_ops_match(ops) && !xrt_map_scalar_ops_match(ops));
    const XrtMapLiteralOrigin origins[] = {{0,1,1}, {0,1,2}, {0,1,3}, {0,1,4}};
    const XrtMapLiteral literal = {.items=origins,.count=4};
    const uint64_t patterns[] = {UINT64_C(0x8000000000000000), UINT64_C(0x7ff0000000000000),
        UINT64_C(0xfff0000000000000), UINT64_C(0x7ff81ab23456c789)};
    const char *names[] = {"zero", "pos", "neg", "nan"};
    XrtMapLiteralInput entries[4] = {0};
    XrtStringBacking *keys[4] = {0};
    for (size_t i = 0; i < 4; ++i) {
        keys[i] = map_key(&fixture, i, names[i], strlen(names[i]));
        entries[i].source.key = keys[i];
        memcpy(&entries[i].value, &patterns[i], sizeof(entries[i].value));
    }
    XrtMapLiteralDuplicate duplicate = {0};
    OK(SLOT_INTO(fixture.frame, 4, xrt_map_f64_literal_create(ops, &literal, entries, &duplicate, &slot_out)));
    const XrtMapBacking *map = (const XrtMapBacking *)borrow(&fixture, 4);
    CHECK(xrt_backing_collection_matches(&map->managed, XRT_VALUE_MAP_STRING_F64));
    CHECK(!xrt_backing_collection_matches(&map->managed, XRT_VALUE_MAP_STRING_I64) &&
        !xrt_backing_collection_matches(&map->managed, XRT_VALUE_MAP_STRING_BOOL));

    OK(SLOT_INTO(fixture.frame, 5, xrt_map_backing_snapshot_held(&fixture.types, map, false, &slot_out)));
    const XrtArrayBacking *snapshot = (const XrtArrayBacking *)borrow(&fixture, 5);
    CHECK(xrt_backing_array_matches(&snapshot->managed, XRT_BACKING_ARRAY_F64) && snapshot->length == 4);
    for (size_t i = 0; i < 4; ++i) {
        uint64_t bits = 0;
        OK(xrt_array_backing_read_bits(snapshot, XRT_BACKING_ARRAY_F64, i, &bits));
        CHECK(bits == patterns[i]);
        int64_t value = 0;
        bool found = false;
        OK(xrt_map_f64_get_bits(map, entries[i].source.key, &value, &found));
        CHECK(found && (uint64_t)value == patterns[i]);
    }

    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 4, xrt_map_f64_literal_create(ops, &literal, entries, &duplicate, &slot_out)) == XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 4) == &map->managed && borrow(&fixture, 5) == &snapshot->managed);
    same_bill(fixture.billing, baseline);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    xrt_managed_ops_drop(ops);
    fixture_done(&fixture);
}
static void f64_map_set_local_is_failure_atomic(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtManagedOps *float_ops = NULL, *bool_ops = NULL;
    OK(xrt_map_f64_value_ops(fixture.billing, &float_ops));
    OK(xrt_map_bool_value_ops(fixture.billing, &bool_ops));
    XrtStringBacking *a = map_key(&fixture, 0, "a", 1), *b = map_key(&fixture, 1, "b", 1);
    const XrtMapLiteral empty = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    OK(SLOT_INTO(fixture.frame, 2, xrt_map_f64_literal_create(float_ops, &empty, NULL, &duplicate, &slot_out)));
    const int64_t negative_zero = xrt_map_f64_literal_bits(-0.0);
    const uint64_t nan_payload = UINT64_C(0x7ff81a2b3c4d5e6f);
    int64_t nan_bits;
    memcpy(&nan_bits, &nan_payload, sizeof(nan_bits));
    OK(xrt_map_f64_set_bits_local(fixture.frame, 2, fixture.billing, a, negative_zero));
    XrtManagedHeader *old_owner = borrow(&fixture, 2);
    CHECK(old_owner && xrt_managed_retain(old_owner) && !borrow(&fixture, 3));
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_map_f64_set_bits_local(fixture.frame, 2, fixture.billing, a, nan_bits) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    int32_t count = xr_signed_rc_read(&b->managed.references);
    atomic_store(&b->managed.references, INT32_MAX);
    CHECK(xrt_map_f64_set_bits_local(fixture.frame, 2, fixture.billing, b, nan_bits) == XRT_MANAGED_REFCOUNT);
    atomic_store(&b->managed.references, count);
    CHECK(borrow(&fixture, 2) == old_owner && !borrow(&fixture, 3) &&
        xr_signed_rc_read(&a->managed.references) == 2 && xr_signed_rc_read(&old_owner->references) == 2);
    same_bill(fixture.billing, before);

    OK(xrt_map_f64_set_bits_local(fixture.frame, 2, fixture.billing, a, nan_bits));
    const XrtMapBacking *current = (const XrtMapBacking *)borrow(&fixture, 2);
    CHECK(&current->managed != old_owner && !borrow(&fixture, 3));
    bool found = false;
    int64_t bits = 0;
    OK(xrt_map_f64_get_bits((const XrtMapBacking *)old_owner, a, &bits, &found));
    CHECK(found && bits == negative_zero);
    OK(xrt_map_f64_get_bits(current, a, &bits, &found)); CHECK(found && bits == nan_bits);
    xrt_managed_drop(old_owner);

    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_map_f64_set_bits_local(fixture.frame, 2, fixture.billing, a, 0));
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    CHECK(borrow(&fixture, 2) == &current->managed && !borrow(&fixture, 3));
    OK(SLOT_INTO(fixture.frame, 4, xrt_map_bool_literal_create(bool_ops, &empty, NULL, &duplicate, &slot_out)));
    const XrtManagedHeader *boolean = borrow(&fixture, 4);
    CHECK(borrow(&fixture, 2) == &current->managed && borrow(&fixture, 4) == boolean && !borrow(&fixture, 3));
    OK(xrt_map_f64_get_bits(current, a, &bits, &found)); CHECK(found && bits == 0);
    xrt_managed_ops_drop(bool_ops);
    xrt_managed_ops_drop(float_ops);
    fixture_done(&fixture);
}
static void bool_map_set_local_is_failure_atomic(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtManagedOps *ops = NULL;
    OK(xrt_map_bool_value_ops(fixture.billing, &ops));
    XrtStringBacking *a = map_key(&fixture, 0, "a", 1);
    XrtStringBacking *b = map_key(&fixture, 1, "b", 1);
    const XrtMapLiteral empty = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    OK(SLOT_INTO(fixture.frame, 2, xrt_map_bool_literal_create(ops, &empty, NULL, &duplicate, &slot_out)));

    OK(xrt_map_bool_set_local(fixture.frame, 2, fixture.billing, a, false));
    XrtManagedHeader *old = borrow(&fixture, 2);
    CHECK(old && xrt_managed_retain(old) && !borrow(&fixture, 3));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_map_bool_set_local(fixture.frame, 2, fixture.billing, b, true) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    int32_t references = xr_signed_rc_read(&b->managed.references);
    atomic_store(&b->managed.references, INT32_MAX);
    CHECK(xrt_map_bool_set_local(fixture.frame, 2, fixture.billing, b, true) == XRT_MANAGED_REFCOUNT);
    atomic_store(&b->managed.references, references);
    CHECK(borrow(&fixture, 2) == old && !borrow(&fixture, 3) &&
        xr_signed_rc_read(&old->references) == 2 && xr_signed_rc_read(&a->managed.references) == 2);
    same_bill(fixture.billing, baseline);

    OK(xrt_map_bool_set_local(fixture.frame, 2, fixture.billing, b, true));
    const XrtMapBacking *now = (const XrtMapBacking *)borrow(&fixture, 2);
    CHECK(&now->managed != old && !borrow(&fixture, 3));
    bool value = false, found = false;
    OK(xrt_map_bool_get((const XrtMapBacking *)old, b, &value, &found)); CHECK(!value && !found);
    OK(xrt_map_bool_get(now, b, &value, &found)); CHECK(value && found);
    xrt_managed_drop(old);

    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_map_bool_set_local(fixture.frame, 2, fixture.billing, a, true));
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    CHECK(borrow(&fixture, 2) == &now->managed && !borrow(&fixture, 3));
    OK(xrt_map_bool_get(now, a, &value, &found)); CHECK(value && found);
    CHECK(now->length == 2 && now->rows[0].key == a && now->rows[1].key == b);

    XrtStringBacking *keys[] = {a};
    const int64_t values[] = {7};
    OK(SLOT_INTO(fixture.frame, 4, xrt_map_backing_create(&fixture.types, keys, values, 1, &slot_out)));
    const XrtMapBacking *integers = (const XrtMapBacking *)borrow(&fixture, 4);
    CHECK(borrow(&fixture, 4) == &integers->managed && borrow(&fixture, 2) == &now->managed &&
        !borrow(&fixture, 3));
    int64_t result = 0;
    OK(xrt_map_backing_get(integers, a, &result, &found)); CHECK(result == 7 && found);
    OK(xrt_map_bool_get(now, a, &value, &found)); CHECK(value && found);
    xrt_managed_ops_drop(ops);
    fixture_done(&fixture);
}
static void string_map_set_transactions(void) {
    enum { KEY, SECOND, OLD, EMPTY, MAP, COPY, STAGE, READ };
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtManagedOps *ops = NULL;
    OK(xrt_map_string_value_ops(fixture.billing, &ops));
    OK(SLOT_INTO(fixture.frame, KEY, xrt_string_backing_create(&fixture.types, "key", 3, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, SECOND, xrt_string_backing_create(&fixture.types, "second", 6, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, OLD, xrt_string_backing_create(&fixture.types, "old", 3, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, EMPTY, xrt_string_backing_create(&fixture.types, "", 0, 0, &slot_out)));
    XrtStringBacking *key = (XrtStringBacking *)borrow(&fixture, KEY);
    XrtStringBacking *second = (XrtStringBacking *)borrow(&fixture, SECOND);
    XrtStringBacking *old = (XrtStringBacking *)borrow(&fixture, OLD);
    XrtStringBacking *empty = (XrtStringBacking *)borrow(&fixture, EMPTY);
    OK(SLOT_INTO(fixture.frame, MAP, xrt_map_string_create(ops, &key, &old, 1, &slot_out)));
    XrtManagedHeader *snapshot = borrow(&fixture, MAP);
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=COPY,.nulls=XRT_PLACE_NONNULL}, snapshot));
    const XrtPlace place = {.frame=fixture.frame, .slot=MAP, .nulls=XRT_PLACE_NONNULL};
    const XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_map_string_set_place(place, fixture.billing, key, empty) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    CHECK(borrow(&fixture, MAP) == snapshot && !borrow(&fixture, STAGE));
    same_bill(fixture.billing, baseline);

    OK(xrt_map_string_set_place(place, fixture.billing, key, empty));
    const XrtMapBacking *updated = (const XrtMapBacking *)borrow(&fixture, MAP);
    CHECK(&updated->managed != snapshot && !borrow(&fixture, STAGE));
    bool found = false;
    OK(SLOT_INTO(fixture.frame, READ, xrt_map_string_get((const XrtMapBacking *)snapshot, key, &found, &slot_out)));
    CHECK(found && borrow(&fixture, READ) == &old->managed);
    OK(xrt_managed_slot_drop(fixture.frame, READ));
    OK(SLOT_INTO(fixture.frame, READ, xrt_map_string_get(updated, key, &found, &slot_out)));
    CHECK(found && borrow(&fixture, READ) == &empty->managed);

    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_map_string_set_place(place, fixture.billing, second, old));
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    CHECK(borrow(&fixture, MAP) == &updated->managed && !borrow(&fixture, STAGE));
    CHECK(updated->length == 2 && updated->rows[0].key == key && updated->rows[1].key == second);
    OK(xrt_managed_slot_drop(fixture.frame, READ));
    OK(SLOT_INTO(fixture.frame, READ, xrt_map_string_get(updated, second, &found, &slot_out)));
    CHECK(found && borrow(&fixture, READ) == &old->managed);
    xrt_managed_ops_drop(ops);
    fixture_done(&fixture);
}

static void string_map_lifetimes(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtManagedOps *ops = NULL;
    OK(xrt_map_string_value_ops(fixture.billing, &ops));
    CHECK(ops != fixture.types.map && xrt_map_string_ops_match(ops));
    CHECK(!xrt_map_string_ops_match(fixture.types.map));
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "key", 3, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_string_backing_create(&fixture.types, "key", 3, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 2, xrt_string_backing_create(&fixture.types, "old", 3, 0, &slot_out)));
    static const char value[] = "x\0\xe4\xb8\x96";
    const size_t value_length = sizeof(value) - 1;
    OK(SLOT_INTO(fixture.frame, 3, xrt_string_backing_create(&fixture.types, value, value_length, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 4, xrt_string_backing_create(&fixture.types, "", 0, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 5, xrt_string_backing_create(&fixture.types, "miss", 4, 0, &slot_out)));
    XrtStringBacking *key = (XrtStringBacking *)borrow(&fixture, 0);
    XrtStringBacking *replacement_key = (XrtStringBacking *)borrow(&fixture, 1);
    XrtStringBacking *old = (XrtStringBacking *)borrow(&fixture, 2);
    XrtStringBacking *next = (XrtStringBacking *)borrow(&fixture, 3);
    XrtStringBacking *empty = (XrtStringBacking *)borrow(&fixture, 4);
    XrtStringBacking *miss = (XrtStringBacking *)borrow(&fixture, 5);
    XrtStringBacking *keys[] = {key, replacement_key, empty};
    XrtStringBacking *values[] = {old, next, empty};
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 6, xrt_map_string_create(ops, keys, values, 3, &slot_out)) == XRT_MANAGED_OOM);
    same_bill(fixture.billing, baseline);
    CHECK(xr_signed_rc_read(&key->managed.references) == 1);
    CHECK(xr_signed_rc_read(&next->managed.references) == 1);
    CHECK(xr_signed_rc_read(&empty->managed.references) == 1);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    for (int32_t reserve = INT32_MAX; reserve >= INT32_MAX - 1; --reserve) {
        atomic_store(&next->managed.references, reserve);
        CHECK(SLOT_INTO(fixture.frame, 6, xrt_map_string_create(ops, keys, values, 3, &slot_out)) == XRT_MANAGED_REFCOUNT);
        same_bill(fixture.billing, baseline);
        CHECK(xr_signed_rc_read(&next->managed.references) == reserve);
        CHECK(xr_signed_rc_read(&key->managed.references) == 1);
        CHECK(xr_signed_rc_read(&old->managed.references) == 1);
    }
    atomic_store(&next->managed.references, 1);
    OK(SLOT_INTO(fixture.frame, 6, xrt_map_string_create(ops, keys, values, 3, &slot_out)));
    const XrtMapBacking *map = (XrtMapBacking *)borrow(&fixture, 6);
    CHECK(xrt_map_string_value_matches(&map->managed));
    CHECK(map->length == 2 && map->rows[0].key == key && map->rows[0].string_value == next);
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    XrtMapBacking *forged = (XrtMapBacking *)borrow(&fixture, 6);
    XrtManagedHeader *rejected_snapshot = NULL;
    REJECT_PROVEN("a snapshot index is within the live rows",
        (forged->rows[0].order = forged->capacity + 1,
         xrt_map_backing_snapshot_held(&fixture.types, map, true, &rejected_snapshot)));
    REJECT_PROVEN("a live String column holds an owner",
        (forged->rows[0].string_value = NULL,
         xrt_map_backing_snapshot_held(&fixture.types, map, false, &rejected_snapshot)));
#endif
    CHECK(map->rows[1].key == empty && map->rows[1].string_value == empty);
    CHECK(xr_signed_rc_read(&old->managed.references) == 1);
    CHECK(xr_signed_rc_read(&empty->managed.references) == 3);
    const XrtMapLiteralOrigin origins[] = {{0, 1, 5}, {1, 1, 8}, {0, 1, 15}};
    const XrtMapLiteral literal = {.items=origins, .count=3};
    XrtMapStringLiteralInput entries[] = {
        {.source.key=key, .value=old},
        {.source.spread=map},
        {.source.key=replacement_key, .value=next}
    };
    XrtMapLiteralDuplicate duplicate = {99, 99};
    XrtBillingStats before_literal = xrt_billing_owner_stats(fixture.billing);
    CHECK(SLOT_INTO(fixture.frame, 9, xrt_map_string_literal_create(ops, &literal, entries, &duplicate, &slot_out)) == XRT_MANAGED_DUPLICATE_KEY);
    CHECK(duplicate.first == 0 && duplicate.second == 2);
    same_bill(fixture.billing, before_literal);
    const XrtMapLiteral spread = {.items=origins + 1, .count=2};
    entries[2].value = old;
    OK(SLOT_INTO(fixture.frame, 9, xrt_map_string_literal_create(ops, &spread, entries + 1, &duplicate, &slot_out)));
    const XrtMapBacking *spread_map = (XrtMapBacking *)borrow(&fixture, 9);
    CHECK(spread_map->length == 2 && spread_map->rows[0].key == key && spread_map->rows[0].string_value == old);
    CHECK(map->rows[0].string_value == next && spread_map->rows[1].string_value == empty);
    OK(xrt_managed_slot_drop(fixture.frame, 9));
    same_bill(fixture.billing, before_literal);
    XrtStringBacking *old_keys[] = {key};
    int64_t old_values[] = {17};
    OK(SLOT_INTO(fixture.frame, 11, xrt_map_backing_create(&fixture.types, old_keys, old_values, 1, &slot_out)));
    const XrtMapBacking *scalar = (XrtMapBacking *)borrow(&fixture, 11);
    bool found = true;
    int64_t result = 83;
    OK(xrt_map_backing_get(scalar, key, &result, &found));
    CHECK(found && result == 17);
    OK(xrt_managed_slot_drop(fixture.frame, 11));
    OK(SLOT_INTO(fixture.frame, 7, xrt_map_string_get(map, key, &found, &slot_out)));
    CHECK(found && borrow(&fixture, 7) == &next->managed);
    slot_out = NULL;
    OK(xrt_map_string_get(map, miss, &found, &slot_out));
    CHECK(!found && !slot_out);
    OK(SLOT_INTO(fixture.frame, 8, xrt_map_string_get(map, empty, &found, &slot_out)));
    CHECK(found && borrow(&fixture, 8) == &empty->managed);
    XrtBillingStats before_snapshot = xrt_billing_owner_stats(fixture.billing);
    int32_t empty_refs = xr_signed_rc_read(&empty->managed.references);
    int32_t next_refs = xr_signed_rc_read(&next->managed.references);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 11, xrt_map_backing_snapshot_held(&fixture.types, map, false, &slot_out)) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    atomic_store(&empty->managed.references, INT32_MAX);
    CHECK(SLOT_INTO(fixture.frame, 10, xrt_map_backing_snapshot_held(&fixture.types, map, true, &slot_out)) == XRT_MANAGED_REFCOUNT);
    CHECK(SLOT_INTO(fixture.frame, 11, xrt_map_backing_snapshot_held(&fixture.types, map, false, &slot_out)) == XRT_MANAGED_REFCOUNT);
    atomic_store(&empty->managed.references, empty_refs);
    CHECK(xr_signed_rc_read(&key->managed.references) == 2);
    CHECK(xr_signed_rc_read(&next->managed.references) == next_refs);
    same_bill(fixture.billing, before_snapshot);
    OK(SLOT_INTO(fixture.frame, 10, xrt_map_backing_snapshot_held(&fixture.types, map, true, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 11, xrt_map_backing_snapshot_held(&fixture.types, map, false, &slot_out)));
    for (size_t i = 0; i < 7; ++i) OK(xrt_managed_slot_drop(fixture.frame, i));
    const XrtStringBacking *out = (XrtStringBacking *)borrow(&fixture, 7);
    CHECK(out->length == value_length && !memcmp(out->bytes, value, value_length));
    CHECK(xr_signed_rc_read(&out->managed.references) == 2);
    CHECK(((XrtStringBacking *)borrow(&fixture, 8))->length == 0);
    const XrtArrayBacking *snapshot = (const XrtArrayBacking *)borrow(&fixture, 10);
    const XrtStringBacking *item = NULL;
    CHECK(snapshot->length == 2);
    OK(xrt_array_backing_string_at(snapshot, 0, &item));
    CHECK(item == key && xr_signed_rc_read(&item->managed.references) == 1);
    item = NULL;
    OK(xrt_array_backing_string_at(snapshot, 1, &item));
    CHECK(item == empty && item->length == 0);
    snapshot = (const XrtArrayBacking *)borrow(&fixture, 11);
    CHECK(snapshot->length == 2);
    item = NULL;
    OK(xrt_array_backing_string_at(snapshot, 0, &item));
    CHECK(item == out && !memcmp(item->bytes, value, value_length));
    item = NULL;
    OK(xrt_array_backing_string_at(snapshot, 1, &item));
    CHECK(item == empty);
    xrt_managed_ops_drop(ops);
    fixture_done(&fixture);
}
static void string_map_arrays_transaction(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtManagedOps *ops = NULL;
    OK(xrt_map_string_value_ops(fixture.billing, &ops));
    XrtStringBacking *a = map_key(&fixture, 0, "a", 1), *b = map_key(&fixture, 1, "b", 1);
    XrtStringBacking *x = map_key(&fixture, 2, "x", 1), *y = map_key(&fixture, 3, "y", 1);
    XrtStringBacking *keys[] = {b, a};
    XrtStringBacking *values[] = {x, y};
    OK(SLOT_INTO(fixture.frame, 4, xrt_array_backing_string_create(&fixture.types, keys, 2, 4, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 5, xrt_array_backing_string_create(&fixture.types, values, 2, 2, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 8, xrt_map_string_create(ops, NULL, NULL, 0, &slot_out)));
    XrtManagedHeader *old = borrow(&fixture, 8);
    XrtManagedHeader *key_array = borrow(&fixture, 4), *value_array = borrow(&fixture, 5);
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 8, xrt_map_string_from_arrays_held(ops, key_array, value_array, &slot_out)) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    int32_t y_refs = xr_signed_rc_read(&y->managed.references);
    atomic_store(&y->managed.references, INT32_MAX);
    CHECK(SLOT_INTO(fixture.frame, 8, xrt_map_string_from_arrays_held(ops, key_array, value_array, &slot_out)) == XRT_MANAGED_REFCOUNT);
    atomic_store(&y->managed.references, y_refs);
    CHECK(borrow(&fixture, 8) == old && xr_signed_rc_read(&b->managed.references) == 2 &&
        xr_signed_rc_read(&x->managed.references) == 2);
    same_bill(fixture.billing, before);

    OK(SLOT_INTO(fixture.frame, 8, xrt_map_string_from_arrays_held(ops, key_array, value_array, &slot_out)));
    const XrtMapBacking *map = (const XrtMapBacking *)borrow(&fixture, 8);
    CHECK(xrt_map_string_value_matches(&map->managed) && map->length == 2);
    for (size_t i = 0; i < 8; ++i) OK(xrt_managed_slot_drop(fixture.frame, i));
    bool found = false;
    OK(SLOT_INTO(fixture.frame, 9, xrt_map_string_get(map, a, &found, &slot_out)));
    CHECK(found && borrow(&fixture, 9) == &y->managed);
    CHECK(map->rows[0].key == b && map->rows[0].string_value == x &&
        xr_signed_rc_read(&b->managed.references) == 1 && xr_signed_rc_read(&x->managed.references) == 1);
    xrt_managed_ops_drop(ops);
    fixture_done(&fixture);
}
static void f64_map_arrays_transaction(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtManagedOps *ops = NULL;
    OK(xrt_map_f64_value_ops(fixture.billing, &ops));
    XrtStringBacking *a = map_key(&fixture, 0, "a", 1), *b = map_key(&fixture, 1, "b", 1);
    XrtStringBacking *keys[] = {b, a, b};
    const uint64_t bits[] = {UINT64_C(0x7ff8111111111111), UINT64_C(0x8000000000000000),
        UINT64_C(0x7ff8222222222222)};
    double floats[3];
    memcpy(floats, bits, sizeof(floats));
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_string_create(&fixture.types, keys, 3, 4, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 3, xrt_array_backing_f64_create(&fixture.types, floats, 3, 3, &slot_out)));
    const XrtMapLiteral empty = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    OK(SLOT_INTO(fixture.frame, 6, xrt_map_f64_literal_create(ops, &empty, NULL, &duplicate, &slot_out)));
    const XrtManagedHeader *old = borrow(&fixture, 6);
    const XrtManagedHeader *key_array = borrow(&fixture, 2), *value_array = borrow(&fixture, 3);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 6, xrt_map_f64_from_arrays_held(ops, key_array, value_array, &slot_out)) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    int32_t count = xr_signed_rc_read(&a->managed.references);
    atomic_store(&a->managed.references, INT32_MAX);
    CHECK(SLOT_INTO(fixture.frame, 6, xrt_map_f64_from_arrays_held(ops, key_array, value_array, &slot_out)) == XRT_MANAGED_REFCOUNT);
    atomic_store(&a->managed.references, count);
    CHECK(borrow(&fixture, 6) == old && xr_signed_rc_read(&b->managed.references) == 3);
    same_bill(fixture.billing, baseline);

    OK(SLOT_INTO(fixture.frame, 6, xrt_map_f64_from_arrays_held(ops, key_array, value_array, &slot_out)));
    for (size_t i = 0; i < 6; ++i) OK(xrt_managed_slot_drop(fixture.frame, i));
    const XrtMapBacking *map = (const XrtMapBacking *)borrow(&fixture, 6);
    CHECK(map->length == 2 && map->rows[0].key == b && map->rows[1].key == a);
    CHECK(xr_signed_rc_read(&b->managed.references) == 1 && xr_signed_rc_read(&a->managed.references) == 1 &&
        (uint64_t)map->rows[0].value == bits[2] && (uint64_t)map->rows[1].value == bits[1]);
    xrt_managed_ops_drop(ops);
    fixture_done(&fixture);
}
static void bool_map_arrays_transaction(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtManagedOps *ops = NULL;
    OK(xrt_map_bool_value_ops(fixture.billing, &ops));
    XrtStringBacking *a = map_key(&fixture, 0, "a", 1), *b = map_key(&fixture, 1, "b", 1);
    XrtStringBacking *keys[] = {b, a, b};
    const uint8_t values[] = {0, 0, 1};
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_string_create(&fixture.types, keys, 3, 4, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 3, xrt_array_backing_bool_create(&fixture.types, values, 3, 3, &slot_out)));
    const XrtMapLiteral literal = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    OK(SLOT_INTO(fixture.frame, 6, xrt_map_bool_literal_create(ops, &literal, NULL, &duplicate, &slot_out)));
    XrtManagedHeader *old = borrow(&fixture, 6);
    XrtManagedHeader *key_array = borrow(&fixture, 2), *value_array = borrow(&fixture, 3);
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 6, xrt_map_bool_from_arrays_held(ops, key_array, value_array, &slot_out)) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    int32_t references = xr_signed_rc_read(&a->managed.references);
    atomic_store(&a->managed.references, INT32_MAX);
    CHECK(SLOT_INTO(fixture.frame, 6, xrt_map_bool_from_arrays_held(ops, key_array, value_array, &slot_out)) == XRT_MANAGED_REFCOUNT);
    atomic_store(&a->managed.references, references);
    CHECK(borrow(&fixture, 6) == old && xr_signed_rc_read(&b->managed.references) == 3);
    same_bill(fixture.billing, before);

    OK(SLOT_INTO(fixture.frame, 6, xrt_map_bool_from_arrays_held(ops, key_array, value_array, &slot_out)));
    const XrtMapBacking *map = (const XrtMapBacking *)borrow(&fixture, 6);
    CHECK(map->length == 2 && map->rows[0].key == b && map->rows[1].key == a);
    bool value = false, found = false;
    OK(xrt_map_bool_get(map, b, &value, &found)); CHECK(value && found);
    OK(xrt_map_bool_get(map, a, &value, &found)); CHECK(!value && found);
    xrt_managed_ops_drop(ops);
    fixture_done(&fixture);
}

typedef struct StringMapWatch {
    Fixture *source, *destination;
    uintptr_t replaced_address;
    const XrtStringBacking *replacement;
    const XrtManagedHeader *prior;
    size_t allocations, retired_replaced;
} StringMapWatch;

static void string_map_observe(void *context, void *memory, bool allocating) {
    StringMapWatch *watch = context;
    if (allocating) {
        /* A frameless construction leaves the destination slot untouched and
         * has published nothing before its one allocation. */
        CHECK(borrow(watch->destination, 0) == watch->prior && !slot_out && !watch->allocations);
        ++watch->allocations;
        OK(xrt_managed_root_drain(watch->source->root));
    } else if ((uintptr_t)memory == watch->replaced_address) {
        /* The replaced input retires only after the Map has been committed. */
        const XrtMapBacking *map = (const XrtMapBacking *)slot_out;
        CHECK(map);
        CHECK(map->length == 1);
        CHECK(map->rows[0].string_value == watch->replacement);
        ++watch->retired_replaced;
    }
}

static void string_map_callback_lifetimes(void) {
    Fixture source, destination;
    fixture_init(&source, SIZE_MAX);
    fixture_init(&destination, SIZE_MAX);
    XrtManagedOps *ops = NULL;
    OK(xrt_map_string_value_ops(destination.billing, &ops));
    OK(SLOT_INTO(destination.frame, 0, xrt_map_string_create(ops, NULL, NULL, 0, &slot_out)));
    XrtStringBacking *key = map_key(&source, 0, "key", 3);
    XrtStringBacking *old = map_key(&source, 1, "old", 3);
    XrtStringBacking *next = map_key(&source, 2, "new", 3);
    XrtStringBacking *keys[] = {key, key};
    XrtStringBacking *values[] = {old, next};
    StringMapWatch watch = {&source, &destination, (uintptr_t)old, next, borrow(&destination, 0), 0, 0};
    destination.audit.observe = source.audit.observe = string_map_observe;
    destination.audit.observer = source.audit.observer = &watch;
    OK(SLOT_INTO(destination.frame, 0, xrt_map_string_create(ops, keys, values, 2, &slot_out)));
    source.audit.observe = destination.audit.observe = NULL;
    CHECK(watch.allocations == 1 && watch.retired_replaced == 1);
    const XrtMapBacking *map = (const XrtMapBacking *)borrow(&destination, 0);
    bool present = false;
    OK(SLOT_INTO(destination.frame, 1, xrt_map_string_get(map, key, &present, &slot_out)));
    CHECK(present && borrow(&destination, 1) == &next->managed);
    xrt_managed_ops_drop(ops);
    fixture_retire(&source);
    CHECK(!atomic_load(&source.audit.finalized));
    fixture_done(&destination);
    CHECK(atomic_load(&source.audit.finalized) == 1);
}

static void i64_array_shift_transaction(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const int64_t items[] = {INT64_MIN, 7, 21};
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_i64_create(&fixture.types, items, 3, 5, &slot_out)));
    XrtManagedHeader *snapshot = borrow(&fixture, 0);
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=2,.nulls=XRT_PLACE_NONNULL}, snapshot));
    const XrtPlace place = {.frame=fixture.frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    XrtArrayI64Shift result = {.value=73,.present=true};
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);

    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_array_shift_i64_place(place, &fixture.types, &result) == XRT_MANAGED_OOM);
    CHECK(result.value == 73 && result.present);
    CHECK(borrow(&fixture, 0) == snapshot && borrow(&fixture, 2) == snapshot && !borrow(&fixture, 1));
    same_bill(fixture.billing, before);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);

    for (size_t i = 0; i < XR_COUNTOF(items); ++i) {
        OK(xrt_array_shift_i64_place(place, &fixture.types, &result));
        CHECK(result.present && result.value == items[i]);
        const XrtArrayBacking *current = (const XrtArrayBacking *)borrow(&fixture, 0);
        CHECK(&current->managed != snapshot && current->length == XR_COUNTOF(items) - i - 1);
        CHECK(!borrow(&fixture, 1));
    }
    const XrtArrayBacking *old = (const XrtArrayBacking *)borrow(&fixture, 2);
    CHECK(&old->managed == snapshot && old->length == XR_COUNTOF(items) &&
        !memcmp(old->elements, items, sizeof(items)));
    XrtManagedHeader *empty = borrow(&fixture, 0);
    before = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_array_shift_i64_place(place, &fixture.types, &result));
    CHECK(!result.present && !result.value && borrow(&fixture, 0) == empty);
    CHECK(!borrow(&fixture, 1));
    same_bill(fixture.billing, before);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    fixture_done(&fixture);
}

typedef struct ShiftCancellation {
    XrtTaskHandle task;
    XrtManagedHeader *original;
    Fixture *fixture;
    unsigned requests;
} ShiftCancellation;

static void cancel_shift_allocation(void *context, void *memory, bool allocating) {
    (void)memory;
    ShiftCancellation *probe = context;
    if (allocating) {
        ++probe->requests;
        OK(xrt_sched_cancel(xrt_execution_tasks(), probe->task, 1));
    }
}
static XrtTaskStep cancel_shift_worker(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker;
    (void)args;
    CHECK(!count);
    ShiftCancellation *probe = context;
    Fixture *fixture = probe->fixture;
    const XrtPlace place = {.frame=fixture->frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    XrtArrayI64Shift result = {0};
    fixture->audit.observe = cancel_shift_allocation;
    fixture->audit.observer = probe;
    OK(xrt_array_shift_i64_place(place, &fixture->types, &result));
    fixture->audit.observe = NULL;
    /* A shift is synchronous: the request waits for the next checkpoint. */
    CHECK(probe->requests == 1 && result.present && result.value == 8);
    CHECK(borrow(fixture, 0) != probe->original && borrow(fixture, 2) == probe->original && !borrow(fixture, 1));
    CHECK(xrt_native_task_checkpoint_status(1) == XRT_STATUS_CANCEL);
    return (XrtTaskStep){.failed=true};
}
static void cancel_during_shift(void *context) {
    (void)context;
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const int64_t items[] = {8, 13};
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_i64_create(&fixture.types, items, 2, 4, &slot_out)));
    ShiftCancellation probe = {.fixture=&fixture,.original=borrow(&fixture, 0)};
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=2,.nulls=XRT_PLACE_NONNULL}, probe.original));
    XrtScheduler *scheduler = xrt_execution_tasks();
    /* The main-affine Task receives its authenticated handle before the root awaits it. */
    OK(xrt_sched_spawn_main_at(scheduler, cancel_shift_worker, &probe, 0, NULL, 0, 1, NULL, 0, NULL, &probe.task));
    XrtTaskResult result = {0};
    OK(xrt_sched_await(scheduler, probe.task, &result));
    CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 1 && probe.requests == 1);
    const XrtArrayBacking *backing = (const XrtArrayBacking *)borrow(&fixture, 0);
    CHECK(&backing->managed != probe.original && backing->length == 1 && !memcmp(backing->elements, items + 1, sizeof(items[1])));
    OK(xrt_sched_release(scheduler, probe.task));
    fixture_done(&fixture);
}
static void i64_array_shift_cancel_transaction(void) {
    const XrtSourceLocation site = {.path="shift.xr",.path_length=8,.line=1,.column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&site, 1, &locations) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, cancel_during_shift, NULL) == XRT_EXECUTION_COMPLETED);
    xrt_locations_release(locations);
}

int main(int argc, char **argv) {
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (argc == 2 && rejection_probe(argv[1])) {
        rune_arrays();
        string_map_lifetimes();
        return 1;
    }
#endif
    (void)argv;
    CHECK(argc == 1);
    record_map_order_and_replacement();
    record_map_box_snapshots_before_allocator();
    record_map_literal_holds_foreign_inputs();
    record_map_raw_set_owns_values();
    json_map_literals_and_lifetimes();
    json_map_record_owners();
    json_array_string_inputs_stay_live();
    json_array_set_keeps_snapshot_on_failure();
    json_map_binding_writes();
    json_map_cold_write();
    string_map_lifetimes();
    string_map_set_transactions();
    string_map_arrays_transaction();
    bool_map_arrays_transaction();
    f64_map_arrays_transaction();
    string_map_callback_lifetimes();
    setup_failures();
    string_values();
    scalar_arrays();
    rune_arrays();
    string_arrays();
    inline_array_rows();
    construction_failures();
    array_reserve_preserves_snapshots();
    byte_append_place_preserves_snapshots();
    byte_repeat_place_preserves_snapshots();
    pending_capacity();
    failed_array_retirement();
    independent_lifetimes();
    scalar_updates();
    bool_array_checked_replacement();
    array_random_updates();
    held_scalar_growth();
    held_local_receiver();
    string_updates();
    sole_child_updates();
    repeat_and_get();
    array_displays();
    array_place_updates();
    i64_array_shift_transaction();
    i64_array_shift_cancel_transaction();
    array_place_guards();
    array_place_update_domain();
    map_place_updates();
    map_local_edits();
    map_place_guards();
    map_construction_and_updates();
    map_cow_and_failures();
    map_snapshot_ownership();
    map_collisions_and_growth();
    map_retirement_and_lifetimes();
    map_literal_semantics();
    map_literal_rejections();
    map_literal_callback_lifetimes();
    map_literal_large_inputs();
    bool_map_literals_and_owner();
    bool_map_set_local_is_failure_atomic();
    f64_map_set_local_is_failure_atomic();
    f64_map_preserves_every_bit();
    set_values_and_transactions();
    set_growth_and_lifetimes();
    puts("fixed String, Array, Map and Set backings: operations, rollback, order and retirement passed");
    return 0;
}
