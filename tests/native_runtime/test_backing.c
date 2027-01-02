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
#include "runtime/native/xnative_hash_table.h"
#include "runtime/native/xnative_map_backing.h"
#include "runtime/native/xnative_value_image.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task.h"
#include "base/xhash.h"
#include "base/xmalloc.h"
#include "runtime_entries.h"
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
        int64_t value = 99;
        CHECK(!xrt_map_lookup_i64(&map->managed, audit->watched_key, &value));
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
    OK(frame_enter(fixture->root, 16, &fixture->frame));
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
    // Each Array, String and Map descriptor owns one plan and one Ops block.
    const size_t blocks = 2 * (XRT_BACKING_ARRAY_COUNT + 2);
    for (size_t allowed = 0; allowed < blocks; ++allowed) {
        XrtBackingTypes types = {0};
        xrt_billing_owner_fail_after(billing, allowed);
        CHECK(xrt_backing_types_init(billing, &types) == XRT_MANAGED_OOM);
        CHECK(!types.string && !types.map);
        for (size_t i = 0; i < XRT_BACKING_ARRAY_COUNT; ++i) CHECK(!types.arrays[i]);
        xrt_backing_types_drop(&types);
        same_bill(billing, baseline);
    }
    xrt_billing_owner_fail_after(billing, blocks);
    XrtBackingTypes types = {0};
    OK(xrt_backing_types_init(billing, &types));
    CHECK(xrt_billing_owner_stats(billing).blocks == baseline.blocks + blocks && types.map);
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
            uint64_t actual = array_bits(&array->managed, kinds[slot], (int64_t)i), expected = 0;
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
static XrtManagedStatus any_action(void *context, XrtPlaceAction action) {
    (void)context;
    (void)action;
    return XRT_MANAGED_OK;
}
/* The Array that an edit makes of one that is shared. */
static XrtManagedStatus array_updated(const XrtBackingTypes *types, const XrtArrayBacking *source,
    const XrtArrayUpdate *edit, XrtManagedHeader **empty) {
    XrtManagedHeader *owner = (XrtManagedHeader *)&source->managed;
    bool busy = false;
    CHECK(xrt_managed_retain(owner));
    const XrtExternalOwner home = {.owner=&owner, .busy=&busy, .preflight=any_action};
    XrtManagedStatus status = xrt_array_update_place((XrtPlace){.external=&home, .nulls=XRT_PLACE_NONNULL},
        edit->item.kind, types, edit);
    CHECK((owner != &source->managed) == (status == XRT_MANAGED_OK));
    if (status == XRT_MANAGED_OK) *empty = owner;
    else xrt_managed_drop(owner);
    return status;
}
static void rune_arrays(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const XrtBackingArrayKind kind = XRT_BACKING_ARRAY_RUNE;
    const uint32_t scalars[] = {0, UINT32_C(0xD7FF), UINT32_C(0xE000), UINT32_C(0x10FFFF)};
    const uint64_t numbers[] = {0, UINT64_C(0xD7FF), UINT64_C(0xE000), UINT64_C(0x10FFFF)};
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_values_create(&fixture.types, kind, scalars, 4, &slot_out)));
    const XrtArrayBacking *original = (const XrtArrayBacking *)borrow(&fixture, 0);
    CHECK(original->length == 4 && original->capacity == 4);
    CHECK(xrt_billing_owner_stats(fixture.billing).bytes == baseline.bytes + sizeof(*original) + sizeof(scalars));
    CHECK(!memcmp(original->elements, scalars, sizeof(scalars)));
    CHECK(xrt_backing_array_matches(&original->managed, XRT_BACKING_ARRAY_RUNE));
    CHECK(!xrt_backing_array_matches(&original->managed, XRT_BACKING_ARRAY_U64));
    XrtArrayItem item = {0};
    OK(xrt_array_backing_get(original, kind, 3, &item));
    CHECK(item.kind == kind && item.value.rune == scalars[3]);
    CHECK(xrt_array_backing_get(original, kind, -1, &item) == XRT_MANAGED_BOUNDS);
    CHECK(xrt_array_backing_get(original, kind, 4, &item) == XRT_MANAGED_BOUNDS);
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_u64_create(&fixture.types, numbers, 4, 4, &slot_out)));

    baseline = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_values_create(&fixture.types, kind, scalars, 4, &slot_out)) ==
        XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    CHECK(!borrow(&fixture, 2));
    same_bill(fixture.billing, baseline);
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_copy_create(&fixture.types, kind, original, 8, &slot_out)));
    XrtArrayBacking *copy = (XrtArrayBacking *)borrow(&fixture, 2);
    CHECK(copy != original && copy->length == 4 && copy->capacity == 8);
    CHECK(!memcmp(copy->elements, scalars, sizeof(scalars)));
    const uint32_t invalid[] = {UINT32_C(0xd800), UINT32_C(0x110000)};
    baseline = xrt_billing_owner_stats(fixture.billing);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        XrtManagedHeader *empty = NULL;
        const uint32_t rows[] = {0, invalid[i]};
        REJECT_PROVEN("an Array construction names its family, its live rows and a true-empty output",
            xrt_array_backing_values_create(&fixture.types, kind, rows, 2, &empty));
        XrtArrayUpdate edit = {XRT_ARRAY_UPDATE_SET, 0, {.kind=kind, .value.rune=invalid[i]}};
        REJECT_PROVEN("callers reject a negative length; the fill is one admitted item",
            xrt_array_backing_repeat_create(&fixture.types, &edit.item, 1, &empty));
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            bool applied = true;
            REJECT_PROVEN("an element update carries one admitted item",
                xrt_array_backing_try_update(copy, &edit, &applied));
            REJECT_PROVEN("an element update carries one admitted item",
                array_updated(&fixture.types, copy, &edit, &empty));
            edit.operation = XRT_ARRAY_UPDATE_PUSH;
        }
    }
    /* A valid scalar at an invalid index is a runtime failure in every build. */
    for (int64_t index = -1; index <= 4; index += 5) {
        bool applied = true;
        XrtArrayUpdate edit = {XRT_ARRAY_UPDATE_SET, index, {.kind=kind, .value.rune=0x10ffff}};
        CHECK(xrt_array_backing_try_update(copy, &edit, &applied) == XRT_MANAGED_BOUNDS);
        CHECK(SLOT_INTO(fixture.frame, 3, array_updated(&fixture.types, copy, &edit, &slot_out)) ==
            XRT_MANAGED_BOUNDS);
        CHECK(!applied && !borrow(&fixture, 3) && copy->length == 4);
        CHECK(!memcmp(copy->elements, scalars, sizeof(scalars)));
        same_bill(fixture.billing, baseline);
    }
    XrtArrayUpdate append = {XRT_ARRAY_UPDATE_PUSH, 0, {.kind=kind, .value.rune=0x1f600}};
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(SLOT_INTO(fixture.frame, 3, array_updated(&fixture.types, original, &append, &slot_out)) ==
        XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    CHECK(!borrow(&fixture, 3) && original->length == 4 && !memcmp(original->elements, scalars, sizeof(scalars)));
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
    XrtManagedOps *ops = fixture.types.arrays[XRT_BACKING_ARRAY_STRING];
    const XrtPlace edited = {.frame=fixture.frame,.slot=4,.nulls=XRT_PLACE_NONNULL};
    OK(xrt_place_copy_borrowed(edited, &array->managed));
    CHECK(xrt_array_backing_vacate(edited, ops, 3) == XRT_MANAGED_BOUNDS);
    OK(xrt_array_backing_vacate(edited, ops, 1));
    const XrtArrayBacking *vacated = (const XrtArrayBacking *)borrow(&fixture, 4);
    CHECK(vacated != array && vacated->length == 3 && !tail(vacated, 1) && tail(vacated, 2) == &string->managed);
    CHECK(tail(array, 1) == &string->managed);
    OK(xrt_place_copy_borrowed(edited, &array->managed));
    const int32_t held = xr_signed_rc_read(&string->managed.references);
    CHECK(xrt_array_backing_cut(edited, ops, XRT_BACKING_ARRAY_STRING, 2, 2) == XRT_MANAGED_BOUNDS);
    OK(xrt_array_backing_cut(edited, ops, XRT_BACKING_ARRAY_STRING, 2, 1));
    const XrtArrayBacking *rest = (const XrtArrayBacking *)borrow(&fixture, 4);
    CHECK(rest != array && rest->length == 2 && rest->capacity == 7 && !tail(rest, 2) && array->length == 3);
    CHECK(xr_signed_rc_read(&string->managed.references) == held + 2);
    OK(xrt_array_backing_cut(edited, ops, XRT_BACKING_ARRAY_STRING, 0, 2));
    CHECK((const XrtArrayBacking *)borrow(&fixture, 4) == rest && !rest->length && !tail(rest, 0) && !tail(rest, 1));
    CHECK(xr_signed_rc_read(&string->managed.references) == held);
    fixture_done(&fixture);
}
static void array_cut_moves_scalars_down(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const int64_t values[] = {1, 2, 3, 4, 5};
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_i64_create(&fixture.types, values, 5, 8, &slot_out)));
    XrtManagedOps *ops = fixture.types.arrays[XRT_BACKING_ARRAY_I64];
    const XrtPlace edited = {.frame=fixture.frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    const XrtArrayBacking *array = (const XrtArrayBacking *)borrow(&fixture, 0);
    CHECK(xrt_array_backing_cut(edited, ops, XRT_BACKING_ARRAY_I64, 0, INT64_MAX) == XRT_MANAGED_BOUNDS);
    OK(xrt_array_backing_cut(edited, ops, XRT_BACKING_ARRAY_I64, 5, 0));
    OK(xrt_array_backing_cut(edited, ops, XRT_BACKING_ARRAY_I64, 1, 2));
    const int64_t kept[] = {1, 4, 5};
    CHECK((const XrtArrayBacking *)borrow(&fixture, 0) == array && array->length == 3 && array->capacity == 8);
    CHECK(!memcmp(array->elements, kept, sizeof(kept)));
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
    OK(xrt_managed_frame_unwind(fixture.root, NULL));
    fixture.frame = NULL;
    OK(xrt_managed_frame_unwind(fixture.root, NULL));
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
    else if (kind == XRT_BACKING_ARRAY_RUNE) item.value.rune = (uint32_t)bits;
    else if (kind == XRT_BACKING_ARRAY_I8) item.value.i8 = (int8_t)bits;
    else if (kind == XRT_BACKING_ARRAY_I16) item.value.i16 = (int16_t)bits;
    else if (kind == XRT_BACKING_ARRAY_U16) item.value.u16 = (uint16_t)bits;
    else if (kind == XRT_BACKING_ARRAY_I32) item.value.i32 = (int32_t)bits;
    else if (kind == XRT_BACKING_ARRAY_F32) item.value.f32 = (float)(int64_t)bits;
    else item.value.u64 = bits;
    return item;
}
static uint64_t scalar_at(const XrtArrayBacking *array, XrtBackingArrayKind kind, size_t index) {
    return array_bits(&array->managed, kind, (int64_t)index);
}
static void bool_array_checked_replacement(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const uint8_t flags[] = {0, 1};
    const XrtBackingArrayKind kind = XRT_BACKING_ARRAY_BOOL;
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_values_create(&fixture.types, kind, flags, 2, &slot_out)));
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
        OK(xrt_managed_slot_replace(fixture.frame, 0, &owned));
        OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=1,.nulls=XRT_PLACE_NONNULL}, &binding->managed));
        edit.operation = XRT_ARRAY_UPDATE_SET; edit.index = 0;
        OK(xrt_array_backing_try_update(binding, &edit, &applied));
        CHECK(!applied && scalar_at(binding, kind, 0) == 17);
        OK(SLOT_INTO(fixture.frame, 0, array_updated(&fixture.types, binding, &edit, &slot_out)));
        XrtArrayBacking *next = (XrtArrayBacking *)borrow(&fixture, 0);
        CHECK(next != binding && next->length == 2 && scalar_at(next, kind, 0) == 29);
        CHECK(scalar_at(next, kind, 1) == 23);
        CHECK(scalar_at(binding, kind, 0) == 17 && scalar_at(binding, kind, 1) == 23);
        edit.operation = XRT_ARRAY_UPDATE_PUSH; edit.item = scalar_item(kind, UINT64_MAX);
        OK(SLOT_INTO(fixture.frame, 0, array_updated(&fixture.types, next, &edit, &slot_out)));
        next = (XrtArrayBacking *)borrow(&fixture, 0);
        CHECK(next->length == 3 && next->capacity == 4);
        CHECK(scalar_at(next, kind, 0) == 29 && scalar_at(next, kind, 1) == 23);
        CHECK(scalar_at(next, kind, 2) == (kind == XRT_BACKING_ARRAY_U8 ? 255 : UINT64_MAX));
        baseline = xrt_billing_owner_stats(fixture.billing);
        edit.operation = XRT_ARRAY_UPDATE_SET; edit.index = -1;
        CHECK(xrt_array_backing_try_update(next, &edit, &applied) == XRT_MANAGED_BOUNDS && !applied);
        CHECK(SLOT_INTO(fixture.frame, 0, array_updated(&fixture.types, next, &edit, &slot_out)) == XRT_MANAGED_BOUNDS);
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
        CHECK(SLOT_INTO(fixture.frame, 0, array_updated(&fixture.types, next, &edit, &slot_out)) ==
            XRT_MANAGED_OVERFLOW);
        next->length = 3; next->capacity = saved_capacity;
        fixture_done(&fixture);
    }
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
/* An Array of owners never grows in place: a push into a full backing leaves
 * the old one to its last alias and holds each String once more. */
static void held_local_strings(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtBillingStats empty = xrt_billing_owner_stats(fixture.billing);
    XrtStringBacking *first = NULL, *second = NULL;
    OK(xrt_string_backing_create(&fixture.types, "one", 3, 3, (XrtManagedHeader **)(void *)&first));
    OK(xrt_string_backing_create(&fixture.types, "two", 3, 3, (XrtManagedHeader **)(void *)&second));
    XrtManagedHeader *owner = NULL;
    OK(xrt_array_backing_string_create(&fixture.types, &first, 1, 1, &owner));
    XrtManagedHeader *snapshot = owner;
    CHECK(xrt_managed_retain(snapshot));
    XrtArrayUpdate edit = {.operation=XRT_ARRAY_UPDATE_PUSH,
        .item={.kind=XRT_BACKING_ARRAY_STRING, .value.string=second}};
    OK(xrt_array_held_update_owner(&owner, XRT_BACKING_ARRAY_STRING, &fixture.types, &edit));
    CHECK(owner != snapshot && xr_signed_rc_read(&snapshot->references) == 1);
    CHECK(((XrtArrayBacking *)owner)->length == 2 && ((XrtArrayBacking *)snapshot)->length == 1);
    CHECK(xr_signed_rc_read(&first->managed.references) == 3 && xr_signed_rc_read(&second->managed.references) == 2);
    XrtManagedHeader *held = owner;
    edit.operation = XRT_ARRAY_UPDATE_SET;
    OK(xrt_array_held_update_owner(&owner, XRT_BACKING_ARRAY_STRING, &fixture.types, &edit));
    CHECK(owner == held && xr_signed_rc_read(&first->managed.references) == 2 &&
        xr_signed_rc_read(&second->managed.references) == 3);
    edit.index = 2;
    CHECK(xrt_array_held_update_owner(&owner, XRT_BACKING_ARRAY_STRING, &fixture.types, &edit) == XRT_MANAGED_BOUNDS);
    CHECK(owner == held);
    xrt_managed_drop(snapshot);
    xrt_managed_home_clear(&owner);
    xrt_managed_drop(&first->managed);
    xrt_managed_drop(&second->managed);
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
        OK(frame_enter(fixture.root, 2, &fixture.frame));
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
    CHECK(SLOT_INTO(fixture.frame, 2, array_updated(&fixture.types, array, &edit, &slot_out)) == XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 2) == &array->managed && tail(array, 0) == &fresh->managed);
    same_bill(fixture.billing, baseline);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    atomic_store(&old->managed.references, INT32_MAX);
    CHECK(SLOT_INTO(fixture.frame, 2, array_updated(&fixture.types, array, &edit, &slot_out)) == XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&fresh->managed.references) == 2 && borrow(&fixture, 2) == &array->managed);
    same_bill(fixture.billing, baseline);
    atomic_store(&old->managed.references, 2);
    OK(SLOT_INTO(fixture.frame, 2, array_updated(&fixture.types, array, &edit, &slot_out)));
    XrtArrayBacking *next = (XrtArrayBacking *)borrow(&fixture, 2);
    CHECK(next != array && next->length == 3 && array->length == 2);
    CHECK(tail(next, 0) == &fresh->managed && tail(next, 1) == &old->managed && tail(next, 2) == &old->managed);
    // Replacing the sole old element does not retain a child that is discarded.
    edit.operation = XRT_ARRAY_UPDATE_SET; edit.index = 0; edit.item.value.string = old;
    atomic_store(&fresh->managed.references, INT32_MAX);
    OK(SLOT_INTO(fixture.frame, 2, array_updated(&fixture.types, next, &edit, &slot_out)));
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
    OK(SLOT_INTO(fixture.frame, 1, array_updated(&fixture.types, array, &edit, &slot_out)));
    array = (XrtArrayBacking *)borrow(&fixture, 1);
    CHECK(array->length == 2 && array->capacity == 4 && xr_signed_rc_read(&child->managed.references) == 2);
    /* The Strings of a full Array that nobody else holds move to the longer one. */
    OK(SLOT_INTO(fixture.frame, 2, xrt_string_backing_create(&fixture.types, "other", 5, 0, &slot_out)));
    XrtStringBacking *other = (XrtStringBacking *)borrow(&fixture, 2), *full[] = {child, child};
    OK(SLOT_INTO(fixture.frame, 3, xrt_array_backing_string_create(&fixture.types, full, 2, 2, &slot_out)));
    const XrtArrayUpdate last = {XRT_ARRAY_UPDATE_PUSH, 0, {.kind=XRT_BACKING_ARRAY_STRING, .value.string=other}};
    atomic_store(&child->managed.references, INT32_MAX);
    OK(xrt_array_update_place((XrtPlace){.frame=fixture.frame, .slot=3, .nulls=XRT_PLACE_NONNULL},
        XRT_BACKING_ARRAY_STRING, &fixture.types, &last));
    CHECK(xr_signed_rc_read(&child->managed.references) == INT32_MAX);
    atomic_store(&child->managed.references, 4);
    const XrtArrayBacking *longer = (const XrtArrayBacking *)borrow(&fixture, 3);
    CHECK(longer->length == 3 && tail(longer, 0) == &child->managed && tail(longer, 1) == &child->managed);
    CHECK(tail(longer, 2) == &other->managed && xr_signed_rc_read(&other->managed.references) == 2);
    OK(xrt_managed_slot_drop(fixture.frame, 3));
    OK(xrt_managed_slot_drop(fixture.frame, 2));
    CHECK(xr_signed_rc_read(&child->managed.references) == 2);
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
            else if (kind == XRT_BACKING_ARRAY_I8) CHECK(item.value.i8 == -1);
            else if (kind == XRT_BACKING_ARRAY_I16) CHECK(item.value.i16 == -1);
            else if (kind == XRT_BACKING_ARRAY_U16) CHECK(item.value.u16 == UINT16_MAX);
            else if (kind == XRT_BACKING_ARRAY_I32) CHECK(item.value.i32 == -1);
            else if (kind == XRT_BACKING_ARRAY_F32) CHECK(item.value.f32 == -1.0f);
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
        [XRT_BACKING_ARRAY_RUNE] = NULL,
        [XRT_BACKING_ARRAY_I8] = "[-128, 127]", [XRT_BACKING_ARRAY_I16] = "[-32768, 32767]",
        [XRT_BACKING_ARRAY_U16] = "[0, 65535]", [XRT_BACKING_ARRAY_I32] = "[-2147483648, 2147483647]",
        [XRT_BACKING_ARRAY_F32] = "[-0.0, 0.1]"
    };
    static const int8_t bytes[] = {INT8_MIN, INT8_MAX};
    static const int16_t shorts[] = {INT16_MIN, INT16_MAX};
    static const uint16_t unsigned_shorts[] = {0, UINT16_MAX};
    static const int32_t words[] = {INT32_MIN, INT32_MAX};
    static const float singles[] = {-0.0f, 0.1f};
    static const void *const narrow[] = {
        [XRT_BACKING_ARRAY_I8] = bytes, [XRT_BACKING_ARRAY_I16] = shorts, [XRT_BACKING_ARRAY_U16] = unsigned_shorts,
        [XRT_BACKING_ARRAY_I32] = words, [XRT_BACKING_ARRAY_F32] = singles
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
            OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_values_create(&fixture.types, kind, values, 2,
                &slot_out)));
        } else if (narrow[family]) {
            OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_values_create(&fixture.types, kind, narrow[family], 2, &slot_out)));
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
    int64_t value = 0;
    CHECK(xrt_map_lookup_i64(&map->managed, key, &value) == expected_found && value == expected);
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
    OK(xrt_managed_slot_replace(fixture.frame, 4, &owned));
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
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    XrtManagedHeader *rejected_snapshot = NULL;
    REJECT_PROVEN("a snapshot index is within the live rows",
        (map->rows[0].order = map->capacity + 1,
         xrt_map_backing_snapshot_held(&fixture.types, map, true, &rejected_snapshot)));
#endif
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
        OK(xrt_array_backing_string_at(key_snapshot, n, &key));
        const uint64_t bits = array_bits(&value_snapshot->managed, XRT_BACKING_ARRAY_I64, (int64_t)n);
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
#include "backing_copy_cases.h"
#include "backing_json_array_cases.h"
#include "backing_hash_cases.h"
typedef struct EditCancellation {
    XrtTaskHandle task;
    XrtManagedHeader *original;
    Fixture *fixture;
    unsigned requests;
} EditCancellation;

static void cancel_edit_allocation(void *context, void *memory, bool allocating) {
    (void)memory;
    EditCancellation *probe = context;
    if (allocating) {
        ++probe->requests;
        OK(xrt_sched_cancel(xrt_execution_tasks(), probe->task, 1));
    }
}
static XrtTaskStep cancel_edit_worker(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker;
    (void)args;
    CHECK(!count);
    EditCancellation *probe = context;
    Fixture *fixture = probe->fixture;
    const XrtPlace place = {.frame=fixture->frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    const XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_SET,.item={.kind=XRT_BACKING_ARRAY_I64,.value.i64=21}};
    fixture->audit.observe = cancel_edit_allocation;
    fixture->audit.observer = probe;
    OK(xrt_array_update_place(place, XRT_BACKING_ARRAY_I64, &fixture->types, &update));
    fixture->audit.observe = NULL;
    /* An edit is synchronous: the request waits for the next checkpoint. */
    CHECK(probe->requests == 1);
    CHECK(borrow(fixture, 0) != probe->original && borrow(fixture, 2) == probe->original && !borrow(fixture, 1));
    CHECK(xrt_native_task_checkpoint_status(1) == XRT_STATUS_CANCEL);
    return (XrtTaskStep){.failed=true};
}
static void cancel_during_edit(void *context) {
    (void)context;
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    const int64_t items[] = {8, 13};
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_i64_create(&fixture.types, items, 2, 4, &slot_out)));
    EditCancellation probe = {.fixture=&fixture,.original=borrow(&fixture, 0)};
    OK(xrt_place_copy_borrowed((XrtPlace){.frame=fixture.frame,.slot=2,.nulls=XRT_PLACE_NONNULL}, probe.original));
    XrtScheduler *scheduler = xrt_execution_tasks();
    /* The main-affine Task receives its authenticated handle before the root awaits it. */
    OK(xrt_sched_spawn_main_at(scheduler, cancel_edit_worker, &probe, 0, NULL, 0, 1, NULL, 0, NULL, &probe.task));
    XrtTaskResult result = {0};
    OK(xrt_sched_await(scheduler, probe.task, &result));
    CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 1 && probe.requests == 1);
    const XrtArrayBacking *backing = (const XrtArrayBacking *)borrow(&fixture, 0);
    const int64_t edited[] = {21, 13};
    CHECK(&backing->managed != probe.original && backing->length == 2 && !memcmp(backing->elements, edited, sizeof(edited)));
    CHECK(!memcmp(((const XrtArrayBacking *)probe.original)->elements, items, sizeof(items)));
    OK(xrt_sched_release(scheduler, probe.task));
    fixture_done(&fixture);
}
static void edit_cancel_transaction(void) {
    const XrtSourceLocation site = {.path="edit.xr",.path_length=7,.line=1,.column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&site, 1, &locations) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    CHECK(run_embedded(locations, &failure, cancel_during_edit, NULL) == XRT_EXECUTION_COMPLETED);
    xrt_locations_release(locations);
}

int main(int argc, char **argv) {
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (argc == 2 && rejection_probe(argv[1])) {
        rune_arrays();
        map_snapshot_ownership();
        return 1;
    }
#endif
    (void)argv;
    CHECK(argc == 1);
    hash_tables();
    json_array_string_inputs_stay_live();
    json_array_set_keeps_snapshot_on_failure();
    setup_failures();
    string_values();
    scalar_arrays();
    rune_arrays();
    string_arrays();
    inline_array_rows();
    values_get_storage_of_their_own();
    construction_failures();
    array_cut_moves_scalars_down();
    array_reserve_preserves_snapshots();
    byte_append_place_preserves_snapshots();
    byte_repeat_place_preserves_snapshots();
    pending_capacity();
    failed_array_retirement();
    independent_lifetimes();
    scalar_updates();
    bool_array_checked_replacement();
    held_scalar_growth();
    held_local_receiver();
    held_local_strings();
    string_updates();
    sole_child_updates();
    repeat_and_get();
    array_displays();
    array_place_updates();
    edit_cancel_transaction();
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
    puts("fixed String, Array, Map and Set backings: operations, rollback, order and retirement passed");
    return 0;
}
