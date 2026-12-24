/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_managed_root.c - Stable activation owners, publication and status-driven drain
 *
 * KEY CONCEPT:
 *   A failed callee leaves the frame chain available for the caller to drain.
 */
#include "runtime/native/xnative_managed_frame.h"
#include "runtime/native/xnative_managed_root.h"
#include "slot_support.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_string_backing.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_values.h"
#include "base/xmalloc.h"
#include "base/xmax_align.h"
#include "xray_native_place.h"
#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../vm/vm_death.h"
#define FIXED_FAILURE(status) VM_VALUE_FAILURE(status, "fixed-values.xr:7:4-7:5")
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)
#define BAD(c) CHECK((c) == XRT_MANAGED_ARGUMENT)

typedef struct Audit {
    size_t bytes, blocks, finalized, count, events[64];
    XrtManagedFrame *watch;
    XrtManagedHeader *replacement;
    XrtManagedHeader **input_owner;
    size_t watch_id;
    bool published;
    const XrtManagedFrameLocations *locations_watch;
    XrtManagedRoot *locations_root;
    size_t locations_callbacks;
    bool locations_allocate, locations_drop;
} Audit;

static void locations_callback(Audit *);
typedef struct Provider { _Atomic(int32_t) references; Audit *audit; } Provider;
typedef struct Payload {
    XrtManagedHeader header;
    XrtManagedHeader *child;
    size_t capacity, id;
} Payload;
typedef struct Fixture {
    Audit audit;
    Provider *provider;
    XrtBillingOwner *billing;
    XrtRuntimeTypePlan *plan;
    XrtManagedOps *ops;
} Fixture;

static bool provider_retain(void *context) {
    return xr_signed_rc_retain(&((Provider *)context)->references);
}
static void provider_drop(void *context) {
    Provider *provider = context;
    XrSignedRcRelease released = xr_signed_rc_release(&provider->references);
    CHECK(released != XR_SIGNED_RC_INVALID);
    if (released == XR_SIGNED_RC_LAST) {
        CHECK(!provider->audit->bytes && !provider->audit->blocks);
        ++provider->audit->finalized;
        xr_free(provider);
    }
}
static void *provider_allocate(void *context, size_t bytes) {
    Audit *audit = ((Provider *)context)->audit;
    if (audit->locations_watch && audit->locations_allocate) locations_callback(audit);
    void *memory = xr_malloc(bytes);
    if (memory) { audit->bytes += bytes; ++audit->blocks; }
    return memory;
}
static void provider_free(void *context, void *memory, size_t bytes) {
    Audit *audit = ((Provider *)context)->audit;
    CHECK(audit->bytes >= bytes && audit->blocks);
    audit->bytes -= bytes;
    --audit->blocks;
    xr_free(memory);
}
static void payload_drop(XrtManagedHeader *value, void *context) {
    Payload *payload = (Payload *)value;
    Audit *audit = ((Provider *)context)->audit;
    if (audit->locations_watch && audit->locations_drop) locations_callback(audit);
    CHECK(!payload->child && audit->count < 64);
    audit->events[audit->count++] = payload->id;
    if (audit->watch && payload->id == audit->watch_id) {
        XrtManagedHeader *current = NULL;
        OK(xrt_managed_slot_borrow(audit->watch, 0, &current));
        CHECK(current == audit->replacement);
        if (audit->input_owner) CHECK(!*audit->input_owner);
        audit->published = true;
    }
}
static void fixture_init(Fixture *fixture) {
    *fixture = (Fixture){0};
    Provider *provider = xr_malloc(sizeof(*provider));
    CHECK(provider);
    atomic_init(&provider->references, -1);
    provider->audit = &fixture->audit;
    fixture->provider = provider;
    XrtManagedAllocator allocator = {provider, provider_allocate, provider_free,
        {provider, provider_retain, provider_drop}};
    OK(xrt_billing_owner_new(&allocator, SIZE_MAX, &fixture->billing));
    size_t child = offsetof(Payload, child);
    XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(Payload), .alignment=alignof(Payload),
        .capacity_offset=offsetof(Payload, capacity), .stride=1, .child_offsets=&child,
        .child_count=1, .drop_payload=payload_drop, .code={provider, provider_retain, provider_drop}};
    OK(xrt_runtime_type_plan_new(fixture->billing, &spec, &fixture->plan));
    OK(xrt_managed_ops_bind(fixture->billing, fixture->plan, &fixture->ops));
}
static void fixture_finish(Fixture *fixture) {
    xrt_managed_ops_drop(fixture->ops);
    xrt_runtime_type_plan_drop(fixture->plan);
    xrt_billing_owner_drop(fixture->billing);
    provider_drop(fixture->provider);
    CHECK(fixture->audit.finalized == 1);
}
static void same_storage(XrtBillingStats before, XrtBillingStats after) {
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
}
static XrtManagedHeader *make_value(Fixture *fixture, size_t id) {
    XrtManagedPending pending = {0};
    OK(xrt_managed_prepare(fixture->ops, sizeof(Payload) + 7, &pending));
    ((Payload *)pending.value)->id = id;
    XrtManagedHeader *owned = NULL;
    OK(xrt_managed_commit(&pending, &owned));
    return owned;
}
/* A value is built in the caller's own pending allocation and published into
 * one slot, retiring that slot's previous owner. A rejected commit leaves the
 * slot and the pending allocation intact. */
static Payload *prepare_value(Fixture *fixture, XrtManagedPending *pending, size_t id) {
    OK(xrt_managed_prepare(fixture->ops, sizeof(Payload) + 11, pending));
    ((Payload *)pending->value)->id = id;
    return (Payload *)pending->value;
}
static XrtManagedStatus publish_value(XrtManagedPending *pending, XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_managed_commit(pending, &made);
    return slot_store(frame, slot, status, made);
}
static size_t event_position(const Audit *audit, size_t id) {
    for (size_t i = 0; i < audit->count; ++i) if (audit->events[i] == id) return i;
    CHECK(false);
    return SIZE_MAX;
}

static void aliases_and_return(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtBillingStats root_only = xrt_billing_owner_stats(fixture.billing);
    XrtManagedFrame *caller = NULL, *callee = NULL;
    OK(xrt_managed_frame_enter(root, 3, &caller));
    XrtManagedHeader *owned = make_value(&fixture, 1), *alias = owned;
    CHECK(xrt_managed_retain(alias));
    OK(xrt_managed_slot_adopt(caller, 0, &owned));
    CHECK(!owned);
    OK(xrt_managed_slot_adopt(caller, 1, &alias));
    OK(xrt_managed_slot_drop(caller, 0));
    CHECK(!fixture.audit.count);
    OK(xrt_managed_slot_drop(caller, 1));
    CHECK(fixture.audit.count == 1 && fixture.audit.events[0] == 1);
    OK(xrt_managed_frame_enter(root, 2, &callee));
    owned = make_value(&fixture, 2);
    OK(xrt_managed_slot_adopt(callee, 0, &owned));
    XrtManagedHeader *moved = NULL;
    OK(xrt_managed_slot_take(callee, 0, &moved));
    OK(xrt_managed_slot_adopt(caller, 0, &moved));
    XrtManagedHeader *borrowed = NULL;
    OK(xrt_managed_slot_borrow(callee, 0, &borrowed));
    CHECK(!borrowed);
    OK(xrt_managed_frame_leave(root, callee));
    callee = NULL; /* A retired frame handle is never an admissible argument. */
    CHECK(fixture.audit.count == 1);
    OK(xrt_managed_slot_borrow(caller, 0, &borrowed));
    CHECK(borrowed && ((Payload *)borrowed)->id == 2);
    OK(xrt_managed_frame_leave(root, caller));
    caller = NULL;
    CHECK(fixture.audit.count == 2 && fixture.audit.events[1] == 2);
    same_storage(root_only, xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_root_drain(root));
    OK(xrt_managed_root_drain(root));
    OK(xrt_managed_root_destroy(&root));
    OK(xrt_managed_root_destroy(&root));
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    fixture_finish(&fixture);
}
static void independent_taken_owner(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    OK(xrt_managed_frame_enter(root, 3, &frame));
    XrtManagedHeader *value = make_value(&fixture, 41), *alias = value, *output = NULL;
    CHECK(xrt_managed_retain(alias) && xr_signed_rc_read(&value->references) == 2);
    OK(xrt_managed_slot_adopt(frame, 0, &value));
    OK(xrt_managed_slot_adopt(frame, 1, &alias));
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_managed_slot_take(frame, 0, &output));
    CHECK(output && ((Payload *)output)->id == 41 && xr_signed_rc_read(&output->references) == 2);
    same_storage(before, xrt_billing_owner_stats(fixture.billing));
    CHECK(before.allocations == xrt_billing_owner_stats(fixture.billing).allocations);
    XrtManagedHeader *borrowed = NULL;
    OK(xrt_managed_slot_borrow(frame, 0, &borrowed));
    CHECK(!borrowed);
    OK(xrt_managed_slot_borrow(frame, 1, &borrowed));
    CHECK(borrowed == output);
    CHECK(xr_signed_rc_read(&output->references) == 2);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    XrtManagedPending staged = {0};
    Payload *pending = prepare_value(&fixture, &staged, 42);
    pending->capacity = SIZE_MAX;
    XrtManagedHeader *other = NULL;
    borrowed = NULL;
    OK(xrt_managed_slot_borrow(frame, 1, &borrowed));
    CHECK(borrowed == output && xr_signed_rc_read(&borrowed->references) == 2);
    xrt_managed_abort(&staged);
    CHECK(fixture.audit.count == 1 && fixture.audit.events[0] == 42);
    same_storage(before, xrt_billing_owner_stats(fixture.billing));
    xrt_billing_owner_close(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    before = xrt_billing_owner_stats(fixture.billing);
    OK(xrt_managed_slot_take(frame, 1, &other));
    CHECK(other == output && xr_signed_rc_read(&output->references) == 2);
    same_storage(before, xrt_billing_owner_stats(fixture.billing));
    CHECK(before.allocations == xrt_billing_owner_stats(fixture.billing).allocations);
    xrt_managed_drop(other);
    CHECK(xr_signed_rc_read(&output->references) == 1 && fixture.audit.count == 1);
    OK(xrt_managed_root_destroy(&root));
    xrt_managed_ops_drop(fixture.ops);
    xrt_runtime_type_plan_drop(fixture.plan);
    xrt_billing_owner_drop(fixture.billing);
    provider_drop(fixture.provider);
    fixture.ops = NULL; fixture.plan = NULL; fixture.billing = NULL; fixture.provider = NULL;
    CHECK(!fixture.audit.finalized && fixture.audit.bytes && fixture.audit.blocks);
    CHECK(((Payload *)output)->id == 41 && !((Payload *)output)->child);
    xrt_managed_drop(output);
    CHECK(fixture.audit.finalized == 1 && fixture.audit.count == 2 && fixture.audit.events[1] == 41);
    CHECK(!fixture.audit.bytes && !fixture.audit.blocks);
    puts("Taken real owner survives closed billing, Root and creator retirement PASS");
}
static void replacement_and_extent(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    OK(xrt_managed_frame_enter(root, 2, &frame));
    XrtManagedHeader *old = make_value(&fixture, 3);
    OK(xrt_managed_slot_adopt(frame, 0, &old));
    XrtBillingStats old_storage = xrt_billing_owner_stats(fixture.billing);
    XrtManagedPending staged = {0};
    Payload *pending = prepare_value(&fixture, &staged, 4);
    pending->capacity = SIZE_MAX;
    XrtManagedHeader *borrowed = NULL;
    OK(xrt_managed_slot_borrow(frame, 0, &borrowed));
    CHECK(((Payload *)borrowed)->id == 3 && !fixture.audit.count);
    xrt_managed_abort(&staged);
    same_storage(old_storage, xrt_billing_owner_stats(fixture.billing));
    CHECK(fixture.audit.count == 1 && fixture.audit.events[0] == 4);
    pending = prepare_value(&fixture, &staged, 5);
    fixture.audit.watch = frame;
    fixture.audit.watch_id = 3;
    fixture.audit.replacement = &pending->header;
    OK(publish_value(&staged, frame, 0));
    CHECK(fixture.audit.published && fixture.audit.events[1] == 3);
    fixture.audit.watch = NULL;
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_managed_prepare(fixture.ops, sizeof(Payload), &staged) == XRT_MANAGED_OOM);
    CHECK(!staged.value);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    prepare_value(&fixture, &staged, 6);
    xrt_managed_abort(&staged);
    borrowed = NULL;
    OK(xrt_managed_slot_borrow(frame, 0, &borrowed));
    CHECK(((Payload *)borrowed)->id == 5);
    OK(xrt_managed_frame_leave(root, frame));
    CHECK(fixture.audit.count == 4 && fixture.audit.events[3] == 5);
    OK(xrt_managed_root_destroy(&root));
    fixture_finish(&fixture);
}
static void committed_owner_replacement(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    OK(xrt_managed_frame_enter(root, 2, &frame));
    XrtManagedHeader *old = make_value(&fixture, 51), *owned = make_value(&fixture, 52);
    OK(xrt_managed_slot_adopt(frame, 0, &old));
    CHECK(owned && ((Payload *)owned)->id == 52 && !fixture.audit.count);
    fixture.audit.watch = frame;
    fixture.audit.watch_id = 51;
    fixture.audit.replacement = owned;
    fixture.audit.input_owner = &owned;
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_close(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    OK(xrt_managed_slot_replace(frame, 0, &owned));
    CHECK(!owned && fixture.audit.published && fixture.audit.count == 1 && fixture.audit.events[0] == 51);
    XrtBillingStats after = xrt_billing_owner_stats(fixture.billing);
    CHECK(after.allocations == before.allocations && after.blocks + 1 == before.blocks &&
        after.bytes + sizeof(Payload) + 7 == before.bytes);
    fixture.audit.watch = NULL;
    fixture.audit.input_owner = NULL;
    OK(xrt_managed_slot_borrow(frame, 0, &owned));
    CHECK(xrt_managed_retain(owned) && xr_signed_rc_read(&owned->references) == 2);
    OK(xrt_managed_slot_replace(frame, 0, &owned));
    CHECK(!owned && fixture.audit.count == 1);
    same_storage(after, xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_slot_take(frame, 0, &owned));
    CHECK(((Payload *)owned)->id == 52 && xr_signed_rc_read(&owned->references) == 1);
    OK(xrt_managed_slot_replace(frame, 1, &owned));
    CHECK(!owned && after.allocations == xrt_billing_owner_stats(fixture.billing).allocations);
    OK(xrt_managed_root_destroy(&root));
    CHECK(fixture.audit.count == 2 && fixture.audit.events[1] == 52);
    fixture_finish(&fixture);
    puts("Committed owner replacement publishes before retirement without allocation PASS");
}
static void partial_children(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    OK(xrt_managed_frame_enter(root, 1, &frame));
    XrtManagedHeader *owned = make_value(&fixture, 31);
    OK(xrt_managed_slot_adopt(frame, 0, &owned));
    owned = make_value(&fixture, 34);
    CHECK(owned && ((Payload *)owned)->id == 34);
    xrt_managed_drop(owned);
    XrtBillingStats old_storage = xrt_billing_owner_stats(fixture.billing);
    XrtManagedPending staged = {0};
    Payload *pending = prepare_value(&fixture, &staged, 32);
    pending->child = make_value(&fixture, 33);
    pending->capacity = SIZE_MAX;
    xrt_managed_abort(&staged);
    same_storage(old_storage, xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_root_destroy(&root));
    CHECK(fixture.audit.count == 4);
    CHECK(event_position(&fixture.audit, 33) < event_position(&fixture.audit, 32));
    CHECK(event_position(&fixture.audit, 32) < event_position(&fixture.audit, 31));
    fixture_finish(&fixture);
}

/* Failure to allocate a deeper frame leaves the two published owners
 * live until the caller drains the root, even while allocations fail. */
static XrtManagedStatus nested_frame_failure(Fixture *fixture, XrtManagedRoot *root) {
    XrtManagedFrame *parent = NULL, *child = NULL, *failed = NULL;
    OK(xrt_managed_frame_enter(root, 2, &parent));
    XrtManagedHeader *owned = make_value(fixture, 10);
    OK(xrt_managed_slot_adopt(parent, 0, &owned));
    OK(xrt_managed_frame_enter(root, 2, &child));
    owned = make_value(fixture, 20);
    OK(xrt_managed_slot_adopt(child, 0, &owned));
    XrtBillingStats before = xrt_billing_owner_stats(fixture->billing);
    xrt_billing_owner_fail_after(fixture->billing, 0);
    XrtManagedStatus status = xrt_managed_frame_enter(root, 2, &failed);
    CHECK(!failed && !fixture->audit.count);
    same_storage(before, xrt_billing_owner_stats(fixture->billing));
    return status;
}
static void failed_frame_cleanup(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    CHECK(nested_frame_failure(&fixture, root) == XRT_MANAGED_OOM);
    OK(xrt_managed_root_drain(root));
    OK(xrt_managed_root_drain(root));
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    /* Drain retires the abandoned chain from its newest frame. */
    CHECK(fixture.audit.count == 2);
    CHECK(event_position(&fixture.audit, 20) < event_position(&fixture.audit, 10));
    same_storage(before, xrt_billing_owner_stats(fixture.billing));
    XrtManagedFrame *recovered = NULL;
    OK(xrt_managed_frame_enter(root, 1, &recovered));
    XrtManagedPending staged = {0};
    prepare_value(&fixture, &staged, 22);
    OK(publish_value(&staged, recovered, 0));
    OK(xrt_managed_frame_leave(root, recovered));
    CHECK(fixture.audit.count == 3 && fixture.audit.events[2] == 22);
    same_storage(before, xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_root_destroy(&root));
    fixture_finish(&fixture);
}
static void metadata_failures(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    size_t failures = 0;
    for (size_t site = 0; site < 12; ++site) {
        XrtManagedRoot *root = NULL;
        xrt_billing_owner_fail_after(fixture.billing, site);
        XrtManagedStatus status = xrt_managed_root_new(fixture.billing, &root);
        xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
        if (status == XRT_MANAGED_OK) {
            OK(xrt_managed_root_destroy(&root));
            same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
            break;
        }
        CHECK(status == XRT_MANAGED_OOM && !root);
        ++failures;
        same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
        OK(xrt_managed_root_new(fixture.billing, &root));
        OK(xrt_managed_root_destroy(&root));
        same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    }
    /* A Root is one allocation: its descriptors belong to the owner. */
    CHECK(failures == 1);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *parent = NULL, *child = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    OK(xrt_managed_frame_enter(root, 1, &parent));
    XrtBillingStats parent_storage = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_managed_frame_enter(root, 9, &child) == XRT_MANAGED_OOM && !child);
    CHECK(xrt_managed_frame_enter(root, SIZE_MAX, &child) == XRT_MANAGED_OVERFLOW && !child);
    same_storage(parent_storage, xrt_billing_owner_stats(fixture.billing));
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    OK(xrt_managed_frame_enter(root, 9, &child));
    CHECK(xrt_billing_owner_stats(fixture.billing).allocations == parent_storage.allocations + 1);
    OK(xrt_managed_frame_leave(root, child));
    same_storage(parent_storage, xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_frame_leave(root, parent));
    OK(xrt_managed_root_destroy(&root));
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    fixture_finish(&fixture);
    printf("Root metadata OOM sites: %zu; frame OOM and recovery: PASS\n", failures);
}
static size_t scalar_call(size_t input) { return input * 3 + 1; }
static void scalar_and_closed(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    CHECK(scalar_call(7) == 22);
    CHECK(xrt_billing_owner_stats(fixture.billing).allocations == before.allocations);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    OK(xrt_managed_frame_enter(root, 2, &frame));
    XrtManagedPending staged = {0}, refused = {0};
    prepare_value(&fixture, &staged, 30);
    OK(publish_value(&staged, frame, 0));
    prepare_value(&fixture, &staged, 31);
    xrt_billing_owner_close(fixture.billing);
    CHECK(xrt_managed_prepare(fixture.ops, sizeof(Payload), &refused) == XRT_MANAGED_CLOSED && !refused.value);
    xrt_managed_abort(&staged);
    OK(xrt_managed_root_destroy(&root));
    CHECK(fixture.audit.count == 2 && fixture.audit.events[0] == 31 && fixture.audit.events[1] == 30);
    fixture_finish(&fixture);
}
typedef struct InlineHomes {
    int64_t tag;
    XrtManagedHeader *first;
    double scalar;
    XrtManagedHeader *second;
} InlineHomes;
static void inline_payload_homes(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL, *child = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    size_t offsets[] = {offsetof(InlineHomes, first), offsetof(InlineHomes, second), SIZE_MAX, SIZE_MAX};
    XrtManagedFrameSpec spec = {.slot_count=4, .payload_size=sizeof(InlineHomes),
        .payload_alignment=alignof(XrMaxAlignment), .owned_offsets=offsets};
    void *memory = NULL, *observed = NULL;
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &memory));
    CHECK(xrt_billing_owner_stats(fixture.billing).allocations == baseline.allocations + 1);
    size_t bytes = 0;
    OK(xrt_managed_frame_payload(frame, &observed, &bytes));
    CHECK(memory == observed && memory && bytes == sizeof(InlineHomes) &&
        (uintptr_t)memory % alignof(XrMaxAlignment) == 0);
    InlineHomes *homes = memory;
    CHECK(!homes->first && !homes->second);
    homes->tag = 17;
    homes->scalar = 1.25;
    /* Neither the spec nor its borrowed vector remains in the stable frame. */
    offsets[0] = offsets[1] = SIZE_MAX;
    spec = (XrtManagedFrameSpec){0};
    XrtManagedSlotLocation first, second;
    OK(xrt_managed_slot_location(frame, 0, &first));
    OK(xrt_managed_slot_location(frame, 1, &second));
    CHECK(first.owner == &homes->first && second.owner == &homes->second);
    XrtManagedPending staged = {0};
    Payload *old = prepare_value(&fixture, &staged, 40);
    CHECK(!homes->first);
    OK(publish_value(&staged, frame, 0));
    CHECK(homes->first == &old->header);
    Payload *replacement = prepare_value(&fixture, &staged, 41);
    fixture.audit.watch = frame;
    fixture.audit.watch_id = 40;
    fixture.audit.replacement = &replacement->header;
    OK(publish_value(&staged, frame, 0));
    CHECK(fixture.audit.published && homes->first == &replacement->header);
    fixture.audit.watch = NULL;
    XrtManagedHeader *moved = NULL;
    OK(xrt_managed_slot_take(frame, 0, &moved));
    OK(xrt_managed_slot_adopt(frame, 1, &moved));
    CHECK(!homes->first && homes->second == &replacement->header);
    XrtBillingStats with_frame = xrt_billing_owner_stats(fixture.billing);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    size_t child_offsets[] = {offsetof(InlineHomes, first)};
    XrtManagedFrameSpec child_spec = {.slot_count=1, .payload_size=sizeof(InlineHomes),
        .payload_alignment=alignof(InlineHomes), .owned_offsets=child_offsets};
    CHECK(xrt_managed_frame_enter_layout(root, &child_spec, &child) == XRT_MANAGED_OOM && !child);
    same_storage(with_frame, xrt_billing_owner_stats(fixture.billing));
    CHECK(homes->tag == 17 && homes->scalar == 1.25 && homes->second == &replacement->header);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    OK(xrt_managed_frame_enter_layout(root, &child_spec, &child));
    OK(xrt_managed_slot_take(frame, 1, &moved));
    OK(xrt_managed_slot_adopt(child, 0, &moved));
    CHECK(!homes->second);
    OK(xrt_managed_frame_leave(root, child));
    CHECK(fixture.audit.count == 2);
    OK(xrt_managed_frame_leave(root, frame));
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_root_destroy(&root));
    fixture_finish(&fixture);
    puts("inline frame homes: real Header fields, one allocation, atomic publication and source retirement PASS");
}
/* A left frame parks and serves the next entry of the same extent. The same
 * layout keeps its slot metadata and only clears its payload; another layout
 * of the same extent, here one owner held in slot metadata, is initialized
 * anew. Either way the entry observes a
 * fresh frame and the billing returns to its baseline after each leave. */
static void parked_frame_layouts(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    size_t straight[] = {offsetof(InlineHomes, first), offsetof(InlineHomes, second)};
    size_t metadata[] = {offsetof(InlineHomes, first), SIZE_MAX};
    XrtManagedFrameSpec first_spec = {.slot_count=2, .payload_size=sizeof(InlineHomes),
        .payload_alignment=alignof(XrMaxAlignment), .owned_offsets=straight};
    XrtManagedFrameSpec second_spec = {.slot_count=2, .payload_size=sizeof(InlineHomes),
        .payload_alignment=alignof(XrMaxAlignment), .owned_offsets=metadata};
    XrtManagedFrame *frame = NULL;
    void *memory = NULL;
    OK(xrt_managed_frame_enter_payload(root, &first_spec, &frame, &memory));
    XrtManagedFrame *parked = frame;
    InlineHomes *homes = memory;
    homes->tag = 9;
    homes->scalar = 2.5;
    XrtManagedPending staged = {0};
    (void)prepare_value(&fixture, &staged, 50);
    OK(publish_value(&staged, frame, 0));
    (void)prepare_value(&fixture, &staged, 51);
    OK(publish_value(&staged, frame, 1));
    OK(xrt_managed_frame_leave(root, frame));
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    CHECK(fixture.audit.count == 2);
    for (int round = 0; round < 3; ++round) {
        const XrtManagedFrameSpec *spec = round == 1 ? &second_spec : &first_spec;
        frame = NULL; memory = NULL;
        OK(xrt_managed_frame_enter_payload(root, spec, &frame, &memory));
        CHECK(frame == parked);
        homes = memory;
        CHECK(!homes->tag && !homes->scalar && !homes->first && !homes->second);
        XrtManagedSlotLocation slot0, slot1;
        OK(xrt_managed_slot_location(frame, 0, &slot0));
        OK(xrt_managed_slot_location(frame, 1, &slot1));
        CHECK(slot0.owner == &homes->first && (round == 1 ? slot1.owner != &homes->second :
            slot1.owner == &homes->second) && !*slot0.owner && !*slot1.owner);
        (void)prepare_value(&fixture, &staged, 60 + (size_t)round);
        OK(publish_value(&staged, frame, 1));
        CHECK(*slot1.owner && !*slot0.owner && (round == 1) == !homes->second);
        homes->tag = 10 + round;
        OK(xrt_managed_frame_leave(root, frame));
        same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
        CHECK(fixture.audit.count == 3 + (size_t)round);
    }
    OK(xrt_managed_root_destroy(&root));
    fixture_finish(&fixture);
    puts("parked frames: same layout clears its payload, another layout initializes anew, billing returns PASS");
}
/* More shapes than the list holds pass through one Root first. The frame that
 * parked first makes room, so the shape in use still finds its own memory. */
static void parked_frame_eviction(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    XrtManagedFrame *frame = NULL, *used = NULL;
    void *memory = NULL;
    for (size_t shape = 1; shape <= XRT_ROOT_PARKED_FRAMES + 4; ++shape) {
        XrtManagedFrameSpec spec = {.payload_size=shape * 64, .payload_alignment=alignof(XrMaxAlignment)};
        used = NULL;
        for (int entry = 0; entry < 3; ++entry) {
            frame = NULL; memory = NULL;
            OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &memory));
            CHECK(!entry || frame == used);
            for (size_t i = 0; i < spec.payload_size; ++i) CHECK(!((unsigned char *)memory)[i]);
            memset(memory, 0x5a, spec.payload_size);
            used = frame;
            OK(xrt_managed_frame_leave(root, frame));
            same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
            size_t kept = shape < XRT_ROOT_PARKED_FRAMES ? shape : XRT_ROOT_PARKED_FRAMES;
            CHECK(root->parked_count == kept && root->parked[kept - 1] == used);
        }
    }
    OK(xrt_managed_root_destroy(&root));
    fixture_finish(&fixture);
    puts("parked frames: a full list frees its oldest frame and keeps the shape in use PASS");
}
static void combined_frame_boundary(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    XrtManagedFrameSpec spec = {.slot_count=1, .payload_alignment=1};
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload) == XRT_MANAGED_OOM);
    CHECK(!frame && !payload);
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload));
    CHECK(frame && !payload);
    OK(xrt_managed_frame_leave(root, frame));
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_root_destroy(&root));
    fixture_finish(&fixture);
}
/* An admitted spec's layout is proven; only a size past what memory can
 * represent is refused, and it allocates nothing. */
static void frame_extent_overflow(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    XrtManagedFrameSpec spec;
    spec = (XrtManagedFrameSpec){.slot_count=SIZE_MAX, .payload_alignment=1};
    CHECK(xrt_managed_frame_enter_layout(root, &spec, &frame) == XRT_MANAGED_OVERFLOW);
    spec = (XrtManagedFrameSpec){.slot_count=1, .payload_size=SIZE_MAX, .payload_alignment=1};
    CHECK(xrt_managed_frame_enter_layout(root, &spec, &frame) == XRT_MANAGED_OVERFLOW);
    CHECK(!frame);
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_root_destroy(&root));
    fixture_finish(&fixture);
}
static XrtManagedStatus inline_copy_failure(Fixture *fixture, XrtManagedRoot *root) {
    size_t offsets[] = {offsetof(InlineHomes, first), offsetof(InlineHomes, second)};
    XrtManagedFrameSpec spec = {.slot_count=2, .payload_size=sizeof(InlineHomes),
        .payload_alignment=alignof(InlineHomes), .owned_offsets=offsets};
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_frame_enter_layout(root, &spec, &frame));
    XrtManagedPending staged = {0};
    Payload *parent = prepare_value(fixture, &staged, 50);
    OK(publish_value(&staged, frame, 0));
    XrtManagedFrame *callee = NULL;
    OK(xrt_managed_frame_enter_layout(root, &spec, &callee));
    Payload *child = prepare_value(fixture, &staged, 51);
    CHECK(xrt_managed_retain(&parent->header));
    child->child = &parent->header;
    OK(publish_value(&staged, callee, 0));
    CHECK(xr_signed_rc_read(&parent->header.references) == 2);
    atomic_store(&parent->header.references, INT32_MAX);
    XrtManagedStatus status = xrt_place_copy_borrowed(
        (XrtPlace){.frame=callee,.slot=0,.nulls=XRT_PLACE_NONNULL}, &parent->header);
    CHECK(xr_signed_rc_read(&parent->header.references) == INT32_MAX && !fixture->audit.count);
    atomic_store(&parent->header.references, 2);
    XrtManagedHeader *current = NULL;
    OK(xrt_managed_slot_borrow(callee, 0, &current));
    CHECK(current == &child->header && child->child == &parent->header);
    return status;
}
static void inline_payload_failure(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    CHECK(inline_copy_failure(&fixture, root) == XRT_MANAGED_REFCOUNT);
    OK(xrt_managed_root_drain(root));
    CHECK(fixture.audit.count == 2 && fixture.audit.events[0] == 51 && fixture.audit.events[1] == 50);
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    OK(xrt_managed_root_destroy(&root));
    fixture_finish(&fixture);
    puts("Inline frame drain after a rejected copy retires the newest aggregate first PASS");
}

typedef struct ExecutionValues {
    Fixture *fixture;
    XrtLocationOwner *locations;
    XrtValueRoot *owner;
    XrtManagedRoot *outer_root;
    bool fail, nested, fatal;
    size_t after;
} ExecutionValues;

static void require_managed(XrtManagedStatus status) {
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, 1);
}

static void fixed_execution_root(void *context) {
    ExecutionValues *call = context;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    CHECK(root);
    CHECK(root == xrt_native_managed_root(1) && call->owner->managed);
    CHECK(root != call->outer_root);
    XrtManagedFrame *parent = NULL, *child = NULL;
    require_managed(xrt_managed_frame_enter(root, 3, &parent));
    XrtManagedHeader *value = make_value(call->fixture, 70);
    OK(xrt_managed_slot_adopt(parent, 0, &value)); CHECK(!value);
    XrtManagedHeader *original = xrt_native_string_create("fixed\0text", 10, 1);
    if (!original) return;
    slot_keep(parent, 1, original);
    XrtManagedHeader *header = NULL;
    OK(xrt_managed_slot_borrow(parent, 1, &header));
    const XrtStringBacking *text = (const XrtStringBacking *)header;
    CHECK(text->length == 10 && text->runes == 10 && !memcmp(text->bytes, "fixed\0text", 10));
    XrtExec *exec = xrt_exec_boundary();
    XrtManagedHeader *made = xrt_native_string_concat_create(exec, header, header, 1);
    CHECK(exec->status == XRT_STATUS_OK);
    slot_keep(parent, 2, made);
    XrtManagedHeader *concatenated = NULL;
    OK(xrt_managed_slot_borrow(parent, 2, &concatenated));
    const XrtStringBacking *joined = (const XrtStringBacking *)concatenated;
    CHECK(joined->length == 20 && joined->runes == 20 && !memcmp(joined->bytes, text->bytes, 10));
    CHECK(!memcmp(joined->bytes + 10, text->bytes, 10) && text->length == 10);
    if (call->nested) {
        XrtValueRoot inner_owner = {0}; XrtExecutionFailure inner_failure = {0};
        ExecutionValues inner = {.fixture=call->fixture, .locations=call->locations,
            .owner=&inner_owner, .outer_root=root};
        CHECK(xrt_run_embedded_owned(call->locations, &inner_failure, fixed_execution_root,
            &inner, &inner_owner) == XRT_EXECUTION_COMPLETED);
        CHECK(inner.after == 1 && xrt_value_root_empty(&inner_owner));
        CHECK(xrt_native_managed_root(1) == root);
    }
    if (call->fail) {
        require_managed(xrt_managed_frame_enter(root, 1, &child));
        XrtManagedHeader *child_value = make_value(call->fixture, 71), *parent_owner = NULL;
        OK(xrt_managed_slot_borrow(parent, 0, &parent_owner));
        CHECK(xrt_managed_retain(parent_owner)); ((Payload *)child_value)->child = parent_owner;
        OK(xrt_managed_slot_adopt(child, 0, &child_value));
        static const unsigned char invalid[] = {0xff};
        if (call->fatal) {
            (void)xrt_native_string_create((const char *)invalid, sizeof(invalid), 1);
            CHECK(false);
        }
        CHECK(xrt_fail_cancel(exec, 1) == XRT_STATUS_CANCEL);
        XrtManagedHeader *previous = NULL;
        OK(xrt_managed_slot_borrow(parent, 1, &previous));
        CHECK(previous == header);
        return;
    }
    ++call->after;
}

static void explicit_managed_failure(void *context) {
    XrtManagedStatus *status = context;
    xrt_fatal_managed(xrt_exec_current(), *status, 1);
}

static void fixed_scalar_root(void *context) {
    ExecutionValues *call = context;
    CHECK(!call->owner->managed && !call->owner->draining);
    ++call->after;
}

static void cold_owner_reentry(void *context) {
    ExecutionValues *call = context;
    XrtExecutionFailure failure, before;
    memset(&failure, 0xa5, sizeof(failure)); before = failure;
    CHECK(xrt_native_values_prepared(call->owner));
    CHECK(xrt_run_embedded_owned(call->locations, &failure, fixed_scalar_root,
        call, call->owner) == XRT_EXECUTION_INVALID);
    CHECK(!memcmp(&failure, &before, sizeof(failure)) && !call->after);
    ++call->after;
}

static void fixed_cold_setup(void) {
    XrtValueRoot owner = {0}; XrtBillingOwner *billing = NULL, *again = NULL;
    OK(xrt_native_values_prepare(&owner, &billing));
    CHECK(billing && owner.managed && !xrt_value_root_empty(&owner) && xrt_native_values_prepared(&owner));
    XrtBillingStats setup = xrt_billing_owner_stats(billing);
    OK(xrt_native_values_prepare(&owner, &again)); CHECK(again == billing);
    same_storage(setup, xrt_billing_owner_stats(billing));
    CHECK(xrt_billing_owner_retain(billing));
    XrtSourceLocation location = {"cold-state.xr", 13, 1, 1, 0, 0};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&location, 1, &locations) == XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    ExecutionValues call = {.locations=locations, .owner=&owner};
    CHECK(xrt_run_embedded_owned(locations, &failure, cold_owner_reentry, &call, &owner) == XRT_EXECUTION_COMPLETED);
    CHECK(call.after == 1 && xrt_value_root_empty(&owner));
    CHECK(xrt_billing_owner_stats(billing).blocks == 1);
    xrt_billing_owner_drop(billing); billing = NULL;
    OK(xrt_native_values_prepare(&owner, &billing));
    CHECK(xrt_billing_owner_retain(billing));
    xrt_billing_owner_close(billing);
    Fixture fixture; fixture_init(&fixture); call.fixture = &fixture; call.after = 0;
    VM_FATAL(xrt_run_embedded_owned(locations, &failure, fixed_execution_root, &call, &owner),
        VM_VALUE_FAILURE(1,"cold-state.xr:1:1"));
    CHECK(!call.after && xrt_value_root_drain(&owner) == XR_OS_IO_OK && xrt_value_root_empty(&owner));
    CHECK(xrt_billing_owner_stats(billing).blocks == 1);
    xrt_billing_owner_drop(billing); fixture_finish(&fixture);
    billing = NULL;
    OK(xrt_native_values_prepare(&owner, &billing)); CHECK(xrt_billing_owner_retain(billing));
    const XrtBackingTypes *types = NULL, *ready = NULL;
    OK(xrt_native_values_backings(&owner, &types));
    XrtBillingStats initialized = xrt_billing_owner_stats(billing);
    OK(xrt_native_values_backings(&owner, &ready)); CHECK(ready == types);
    same_storage(initialized, xrt_billing_owner_stats(billing));
    xrt_value_root_drain(&owner);
    CHECK(xrt_value_root_empty(&owner) && xrt_billing_owner_stats(billing).blocks == 1);
    xrt_billing_owner_drop(billing); xrt_locations_release(locations);
    puts("cold execution billing: real setup owner, failed setup drain and active ancestor rejection PASS");
}

static void execution_live_values(void) {
    XrtManagedLiveValues counts = {.bytes=123,.objects=45};
    XrtValueRoot local = {.track_live_values=true};
    CHECK(!xrt_native_values_live_counters(&local, &counts));
    CHECK(counts.bytes == 123 && counts.objects == 45);

    XrtBillingOwner *billing = NULL;
    OK(xrt_native_values_prepare(&local, &billing));
    CHECK(xrt_native_values_live_counters(&local, &counts) && !counts.bytes && !counts.objects);
    XrtValueRoot worker = {0};
    OK(xrt_native_values_prepare_shared_billing(&worker, billing));
    XrtBillingOwner *worker_billing = NULL;
    OK(xrt_native_values_prepare(&worker, &worker_billing));
    CHECK(worker_billing == billing);

    XrtBillingOwner *other_billing = NULL;
    XrtValueRoot other = {0};
    OK(xrt_native_values_prepare(&other, &other_billing));
    CHECK(!xrt_native_values_live_counters(&other, &counts));

    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(worker_billing, &root));
    XrtManagedFrame *frame = NULL;
    OK(xrt_managed_frame_enter(root, 1, &frame));
    const XrtBackingTypes *types = NULL;
    OK(xrt_native_values_backings(&worker, &types));
    OK(SLOT_INTO(frame, 0, xrt_string_backing_create(types, "live", 4, 0, &slot_out)));
    CHECK(xrt_native_values_live_counters(&worker, &counts) && counts.bytes > 4 && counts.objects == 1);

    XrtManagedLiveValues observed = {0};
    CHECK(xrt_native_values_live_counters(&local, &observed));
    CHECK(counts.bytes == observed.bytes && counts.objects == observed.objects);
    CHECK(!xrt_native_values_live_counters(&other, &counts) && counts.objects == 1);
    OK(xrt_managed_root_destroy(&root));
    CHECK(xrt_native_values_live_counters(&local, &counts) && !counts.bytes && !counts.objects);
    CHECK(xrt_value_root_drain(&worker) == XR_OS_IO_OK);
    CHECK(!xrt_native_values_live_counters(&worker, &counts));
    CHECK(xrt_value_root_drain(&other) == XR_OS_IO_OK);
    CHECK(xrt_value_root_drain(&local) == XR_OS_IO_OK);
}

static void fixed_execution_boundary(void) {
    Fixture fixture; fixture_init(&fixture);
    XrtSourceLocation location = {"fixed-values.xr", 15, 7, 4, 7, 5};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&location, 1, &locations) == XRT_LOCATION_OK);
    XrtValueRoot owner = {0}; XrtExecutionFailure failure = {0};
    ExecutionValues call = {.fixture=&fixture, .locations=locations, .owner=&owner};
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    CHECK(xrt_run_embedded_owned(locations, &failure, fixed_execution_root, &call, &owner) == XRT_EXECUTION_COMPLETED);
    CHECK(call.after == 1 && xrt_value_root_empty(&owner));
    CHECK(fixture.audit.count == 1 && fixture.audit.events[0] == 70);
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    call.after = 0; call.fail = true; call.fatal = true;
    VM_FATAL(xrt_run_embedded_owned(locations, &failure, fixed_execution_root, &call, &owner), FIXED_FAILURE(2));
    call.fatal = false;
    CHECK(xrt_run_embedded_owned(locations, &failure, fixed_execution_root, &call, &owner) == XRT_EXECUTION_FAILURE);
    CHECK(!call.after && xrt_value_root_empty(&owner));
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
    CHECK(failure.detail.value.source_id == 1 && fixture.audit.count == 3);
    CHECK(fixture.audit.events[1] == 71 && fixture.audit.events[2] == 70);
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    call.fail = false; call.nested = true;
    CHECK(xrt_run_embedded_owned(locations, &failure, fixed_execution_root, &call, &owner) == XRT_EXECUTION_COMPLETED);
    CHECK(call.after == 1 && xrt_value_root_empty(&owner));
    CHECK(fixture.audit.count == 5);
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    XrtManagedStatus status = XRT_MANAGED_OOM;
    VM_FATAL(xrt_run_embedded_owned(locations, &failure, explicit_managed_failure, &status, &owner),
        FIXED_FAILURE(3));
    CHECK(xrt_value_root_empty(&owner));
    owner.byte_limit = 1;
    call.after = 0;
    VM_FATAL(xrt_run_embedded_owned(locations, &failure, fixed_execution_root, &call, &owner), FIXED_FAILURE(8));
    call.nested = false;
    for (uint64_t limit = 64; limit <= 4096; limit *= 2) {
        char budget[32];
        snprintf(budget,sizeof(budget),"%u",(unsigned)limit);
        if (!vm_death_name) {
            VmDeathReport report;
            vm_death_capture(__func__, "budget", budget, &report);
            CHECK(!report.written);
            if (report.status == 1) {
                CHECK(report.length == sizeof(FIXED_FAILURE(8))-1 &&
                    !memcmp(report.error,FIXED_FAILURE(8),report.length));
            } else CHECK(!report.status && !report.length);
            continue;
        }
        if (strcmp(vm_death_site, "budget") || strcmp(vm_death_argument,budget)) continue;
        owner.byte_limit = limit; call.after = 0;
        XrtExecutionStatus result = xrt_run_embedded_owned(locations, &failure, fixed_execution_root, &call, &owner);
        CHECK(xrt_value_root_empty(&owner) && owner.byte_limit == limit);
        CHECK(result == XRT_EXECUTION_COMPLETED && call.after == 1);
        same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
        xrt_locations_release(locations);
        fixture_finish(&fixture);
        exit(0);
    }
    owner.byte_limit = 1; call.after = 0;
    CHECK(xrt_run_embedded_owned(locations, &failure, fixed_scalar_root, &call, &owner) == XRT_EXECUTION_COMPLETED);
    CHECK(call.after == 1 && xrt_value_root_empty(&owner));
    xrt_locations_release(locations); fixture_finish(&fixture);
    puts("fixed execution: normal, nested and failing roots drain actual stable owners PASS");
}
#include "managed_frame_locations_cases.h"
#include "managed_frame_forwarding_cases.h"
#include "managed_frame_local_cases.h"
/* A payload above the fundamental alignment is placed from the actual frame
 * address rather than a static offset, while fundamental alignments keep their
 * exact static placement. The shared limit refuses anything larger. */
static void explicit_payload_alignment(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtManagedFrameSpec spec = {.slot_count=1, .payload_size=128, .payload_alignment=128};
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload));
    CHECK(payload && ((uintptr_t)payload % 128) == 0);
    memset(payload, 0xA5, 128);
    OK(xrt_managed_frame_leave(root, frame));
    frame = NULL;
    OK(xrt_managed_root_destroy(&root));
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    fixture_finish(&fixture);
    puts("explicit frame payload alignment PASS");
}

/* A value home holds a tag word and, when the tag is zero, one owner. The fake
 * plan stands in for the value plan's owner walk, which this target does not
 * link; the Frame only stores the row and calls the drop it was given. */
typedef struct ValueHomes {
    XrtManagedHeader *owner;
    uint64_t tag;
    XrtManagedHeader *held;
} ValueHomes;
typedef struct FakePlan { size_t calls; } FakePlan;
static void fake_value_drop(const void *plan, void *home) {
    FakePlan *fake = (FakePlan *)(uintptr_t)plan;
    ValueHomes *homes = (ValueHomes *)((unsigned char *)home - offsetof(ValueHomes, tag));
    ++fake->calls;
    XrtManagedHeader *held = homes->held;
    homes->held = NULL;
    if (!homes->tag && held) xrt_managed_drop(held);
    homes->tag = 0;
}
static XrtManagedFrameSpec value_home_spec(const size_t *owners, const XrtManagedValueHome *homes) {
    return (XrtManagedFrameSpec){.slot_count=1, .payload_size=sizeof(ValueHomes),
        .payload_alignment=alignof(ValueHomes), .owned_offsets=owners, .value_homes=homes,
        .value_home_count=1, .value_drop=fake_value_drop};
}
static void value_home_lifetimes(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    FakePlan plan = {0}, other = {0};
    size_t owner = offsetof(ValueHomes, owner);
    size_t offset = offsetof(ValueHomes, tag), extent = sizeof(ValueHomes) - offset;
    XrtManagedValueHome row = {offset, extent, &plan}, other_row = {offset, extent, &other};
    XrtManagedFrameSpec spec = value_home_spec(&owner, &row);
    XrtManagedFrame *frame = NULL;
    void *memory = NULL;
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &memory));
    XrtManagedFrame *parked = frame;
    ValueHomes *homes = memory;
    CHECK(!homes->owner && !homes->tag && !homes->held);
    /* The Frame keeps its own copy of the row. */
    row = (XrtManagedValueHome){0};
    XrtManagedPending staged = {0};
    (void)prepare_value(&fixture, &staged, 70);
    OK(publish_value(&staged, frame, 0));
    homes->held = make_value(&fixture, 71);
    OK(xrt_managed_frame_leave(root, frame));
    CHECK(plan.calls == 1 && fixture.audit.count == 2 && event_position(&fixture.audit, 70) == 0 &&
        event_position(&fixture.audit, 71) == 1);
    same_storage(baseline, xrt_billing_owner_stats(fixture.billing));
    /* A parked frame with the same rows is reused with a zeroed payload; an
     * empty home still gets its drop, which finds nothing to retire. */
    row = (XrtManagedValueHome){offset, extent, &plan};
    frame = NULL; memory = NULL;
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &memory));
    homes = memory;
    CHECK(frame == parked && !homes->owner && !homes->tag && !homes->held);
    OK(xrt_managed_frame_leave(root, frame));
    CHECK(plan.calls == 2 && fixture.audit.count == 2);
    /* Another plan in the same extent reinitializes the stored row. */
    XrtManagedFrameSpec other_spec = value_home_spec(&owner, &other_row);
    frame = NULL; memory = NULL;
    OK(xrt_managed_frame_enter_payload(root, &other_spec, &frame, &memory));
    homes = memory;
    CHECK(frame == parked && !homes->held);
    homes->held = make_value(&fixture, 72);
    OK(xrt_managed_frame_leave(root, frame));
    CHECK(other.calls == 1 && plan.calls == 2 && fixture.audit.count == 3);
    /* Drain and Root destruction retire value homes of every live frame. */
    XrtManagedFrame *child = NULL;
    frame = NULL; memory = NULL;
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &memory));
    ((ValueHomes *)memory)->held = make_value(&fixture, 73);
    OK(xrt_managed_frame_enter_layout(root, &other_spec, &child));
    OK(xrt_managed_root_drain(root));
    CHECK(plan.calls == 3 && other.calls == 2 && fixture.audit.count == 4 && event_position(&fixture.audit, 73) == 3);
    frame = NULL; memory = NULL;
    OK(xrt_managed_frame_enter_payload(root, &spec, &frame, &memory));
    ((ValueHomes *)memory)->held = make_value(&fixture, 74);
    OK(xrt_managed_root_destroy(&root));
    CHECK(plan.calls == 4 && fixture.audit.count == 5 && event_position(&fixture.audit, 74) == 4);
    fixture_finish(&fixture);
    puts("frame value homes: row validation, leave after slots, parked reuse, drain and destroy PASS");
}

static void stopped_frame_chains(void) {
    Fixture fixture;
    fixture_init(&fixture);
    XrtManagedRoot *root = NULL;
    OK(xrt_managed_root_new(fixture.billing, &root));
    XrtManagedFrameSpec slot = {.slot_count=1,.payload_alignment=1};
    XrtManagedFrameLocations first = {0}, second = {0};
    XrtManagedFrame *parent = NULL, *child = NULL;
    XrtManagedStrand original = {0}, spare = {0};

    OK(xrt_managed_frame_enter(root, 1, &parent));
    XrtManagedPending staged = {0};
    (void)prepare_value(&fixture, &staged, 80);
    OK(publish_value(&staged, parent, 0));
    OK(xrt_managed_frame_enter_locations(root, &slot, &first));
    Payload *first_value = prepare_value(&fixture, &staged, 81);
    OK(publish_value(&staged, first.frame, 0));
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    OK(xrt_managed_strand_detach(root, &original));
    CHECK(xrt_billing_owner_stats(fixture.billing).allocations == before.allocations);
    same_storage(before, xrt_billing_owner_stats(fixture.billing));

    OK(xrt_managed_frame_enter_locations(root, &slot, &second));
    (void)prepare_value(&fixture, &staged, 82);
    OK(publish_value(&staged, second.frame, 0));
    OK(xrt_managed_frame_enter(root, 1, &child));
    (void)prepare_value(&fixture, &staged, 83);
    OK(publish_value(&staged, child, 0));
    CHECK(first.frame != second.frame && first.slots != second.slots);
    OK(xrt_managed_strand_detach(root, &spare));

    before = xrt_billing_owner_stats(fixture.billing);
    OK(xrt_managed_strand_reattach(&original));
    CHECK(!original.root && !original.top && !original.next);
    CHECK(first.slots[0].committed == &first_value->header);
    XrtManagedSlotLocation location = {0};
    OK(xrt_managed_slot_location(first.frame, 0, &location));
    CHECK(location.owner == &first.slots[0].committed && !location.busy && !location.cell_domain);
    OK(xrt_managed_strand_discard(&spare));
    CHECK(!spare.root && !spare.top && !spare.next);
    CHECK(fixture.audit.count == 2 && fixture.audit.events[0] == 83 && fixture.audit.events[1] == 82);
    CHECK(xrt_billing_owner_stats(fixture.billing).allocations == before.allocations);
    CHECK(first.slots[0].committed == &first_value->header);
    OK(xrt_managed_frame_leave(root, first.frame));
    OK(xrt_managed_frame_leave(root, parent));
    CHECK(fixture.audit.count == 4 && fixture.audit.events[2] == 81 && fixture.audit.events[3] == 80);

    OK(xrt_managed_strand_detach(root, &original));
    CHECK(original.root == root && !original.top);
    OK(xrt_managed_strand_reattach(&original));
    OK(xrt_managed_root_destroy(&root));
    fixture_finish(&fixture);
}

int main(int argc, char **argv) {
    if (vm_death_child(argc,argv)) {
        VM_REPLAY(fixed_execution_boundary());
        VM_REPLAY(fixed_cold_setup());
        return 2;
    }
    aliases_and_return();
    independent_taken_owner();
    replacement_and_extent();
    committed_owner_replacement();
    partial_children();
    failed_frame_cleanup();
    metadata_failures();
    scalar_and_closed();
    inline_payload_homes();
    parked_frame_layouts();
    parked_frame_eviction();
    value_home_lifetimes();
    stopped_frame_chains();
    combined_frame_boundary();
    canonical_frame_locations();
    managed_frame_forwarding();
    managed_frame_local_transactions();
    frame_extent_overflow();
    inline_payload_failure();
    explicit_payload_alignment();
    fixed_execution_boundary();
    fixed_cold_setup();
    execution_live_values();
    puts("Stable managed Root/Frame aliases, publication, extent rollback and failure drain PASS");
    return 0;
}
