/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_channel.h"
#include "runtime/native/xnative_managed_plan.h"
#include "slot_support.h"
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_string_backing_ops.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_value.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_values.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)

typedef struct Fixture {
    XrtBillingOwner *billing;
    XrtChannelTypes types;
    XrtValuePlan *i64, *unit;
} Fixture;

static void check_usage(Fixture *f, XrtBillingStats before) {
    XrtBillingStats after = xrt_billing_owner_stats(f->billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
}
static XrtChannelPair make_pair(Fixture *f, XrtValuePlan *element, int64_t capacity) {
    XrtChannelPair p = {0};
    OK(xrt_channel_new(&f->types, element, capacity, 0, &p));
    CHECK(p.sender && p.receiver && p.sender != p.receiver);
    return p;
}
static void drop_pair(XrtChannelPair p) {
    xrt_managed_drop(p.sender);
    xrt_managed_drop(p.receiver);
}
static XrtChannelResult fixture_send(Fixture *f, XrtManagedHeader *tx, int64_t message) {
    XrtChannelResult result;
    OK(xrt_channel_try_send(tx, f->i64, &message, &result));
    return result;
}
static XrtChannelResult receive(Fixture *f, XrtManagedHeader *rx, int64_t *output) {
    XrtChannelResult result;
    OK(xrt_channel_try_recv(rx, f->i64, output, &result));
    return result;
}

static void endpoint_identity(Fixture *f) {
    static unsigned char other;
    XrtChannelPair pair = make_pair(f, f->i64, 1);
    CHECK(!xrt_channel_endpoint_plan(NULL, XRT_VALUE_SENDER_I64));
    CHECK(!xrt_channel_endpoint_matches(pair.sender, XRT_VALUE_RECEIVER_I64));
    CHECK(!xrt_channel_endpoint_matches(pair.sender, XRT_VALUE_SENDER_STRING));
    CHECK(xrt_channel_endpoint_plan(pair.sender, XRT_VALUE_SENDER_I64) == f->i64);
    CHECK(xrt_channel_endpoint_plan(pair.receiver, XRT_VALUE_RECEIVER_I64) == f->i64);
    CHECK(!xrt_managed_synchronized_matches(pair.sender, &other));
    const XrtRuntimeTypeSpec *spec = &pair.sender->ops->plan->spec;
    for (int identified = 0; identified < 2; ++identified) {
        XrtRuntimeTypePlan *plan = NULL;
        if (identified) OK(xrt_runtime_type_plan_new_identified(f->billing, spec, &other, &plan));
        else OK(xrt_runtime_type_plan_new_synchronized(f->billing, spec, &plan));
        XrtManagedOps *ops = NULL;
        OK(xrt_managed_ops_bind(f->billing, plan, &ops));
        xrt_runtime_type_plan_drop(plan);
        XrtManagedPending pending = {0};
        OK(xrt_managed_prepare(ops, spec->fixed_size, &pending));
        xrt_managed_ops_drop(ops);
        XrtManagedHeader *copy = NULL;
        OK(xrt_managed_commit(&pending, &copy));
        CHECK(xrt_managed_layout_matches(copy, spec));
        CHECK(xrt_managed_synchronized_matches(copy, &other) == (identified != 0));
        /* Borrow the sender's payload for the query only. Even an exact
         * layout and callback copy cannot grant the producer's identity. */
        size_t bytes = spec->fixed_size - sizeof(*copy);
        memcpy(copy + 1, pair.sender + 1, bytes);
        CHECK(!xrt_channel_endpoint_matches(copy, XRT_VALUE_SENDER_I64));
        memset(copy + 1, 0, bytes);
        xrt_managed_drop(copy);
    }
    XrtManagedPublication publication = {.billing=f->billing};
    OK(xrt_managed_publication_add(&publication, pair.sender));
    OK(xrt_managed_publication_add(&publication, pair.receiver));
    OK(xrt_managed_publication_commit(&publication));
    CHECK(xrt_channel_endpoint_plan(pair.sender, XRT_VALUE_SENDER_I64) == f->i64);
    drop_pair(pair);
}

static void shared_storage(Fixture *f) {
    uint64_t before = xrt_runtime_shared_sync_bytes();
    XrtBillingStats initial = xrt_billing_owner_stats(f->billing);
    XrtChannelPair pair = make_pair(f, f->i64, 3);
    uint64_t open = xrt_runtime_shared_sync_bytes();
    XrtBillingStats buffered = xrt_billing_owner_stats(f->billing);
    CHECK(open > before && open - before == buffered.bytes - initial.bytes);
    CHECK(xrt_managed_retain(pair.receiver));
    xrt_managed_drop(pair.receiver);
    CHECK(xrt_runtime_shared_sync_bytes() == open);
    OK(xrt_channel_close(pair.receiver));
    CHECK(xrt_runtime_shared_sync_bytes() == open - 3 * sizeof(int64_t));
    OK(xrt_channel_close(pair.receiver));
    CHECK(xrt_runtime_shared_sync_bytes() == open - 3 * sizeof(int64_t));
    xrt_managed_drop(pair.receiver);
    uint64_t remaining = xrt_runtime_shared_sync_bytes();
    XrtBillingStats half = xrt_billing_owner_stats(f->billing);
    CHECK(remaining > before && remaining < open - 3 * sizeof(int64_t));
    CHECK(remaining - before == half.bytes - initial.bytes);
    xrt_managed_drop(pair.sender);
    CHECK(xrt_runtime_shared_sync_bytes() == before);
    check_usage(f, initial);
}

static void endpoints(Fixture *f) {
    XrtChannelPair pair = make_pair(f, f->i64, 2);
    int64_t value = 0, capacity = 0;
    bool closed = true;
    OK(xrt_channel_capacity(pair.receiver, &capacity)); CHECK(capacity == 2);
    OK(xrt_channel_is_closed(pair.receiver, &closed)); CHECK(!closed);
    CHECK(receive(f, pair.receiver, &value) == XRT_CHANNEL_EMPTY);
    CHECK(fixture_send(f, pair.sender, 7) == XRT_CHANNEL_SENT);
    CHECK(fixture_send(f, pair.sender, 11) == XRT_CHANNEL_SENT);
    CHECK(fixture_send(f, pair.sender, 12) == XRT_CHANNEL_FULL);
    CHECK(receive(f, pair.receiver, &value) == XRT_CHANNEL_VALUE && value == 7);
    CHECK(fixture_send(f, pair.sender, 13) == XRT_CHANNEL_SENT);
    CHECK(xrt_managed_retain(pair.sender));
    xrt_managed_drop(pair.sender);
    OK(xrt_channel_is_closed(pair.receiver, &closed)); CHECK(!closed);
    xrt_managed_drop(pair.sender);
    OK(xrt_channel_is_closed(pair.receiver, &closed)); CHECK(closed);
    CHECK(receive(f, pair.receiver, &value) == XRT_CHANNEL_VALUE && value == 11);
    CHECK(receive(f, pair.receiver, &value) == XRT_CHANNEL_VALUE && value == 13);
    CHECK(receive(f, pair.receiver, &value) == XRT_CHANNEL_CLOSED);
    xrt_managed_drop(pair.receiver);

    pair = make_pair(f, f->i64, 1);
    CHECK(fixture_send(f, pair.sender, 2) == XRT_CHANNEL_SENT);
    OK(xrt_channel_close(pair.receiver));
    OK(xrt_channel_close(pair.receiver));
    CHECK(receive(f, pair.receiver, &value) == XRT_CHANNEL_CLOSED);
    xrt_managed_drop(pair.receiver);
    CHECK(fixture_send(f, pair.sender, 4) == XRT_CHANNEL_NO_RECEIVERS);
    OK(xrt_channel_close(pair.sender)); OK(xrt_channel_close(pair.sender));
    CHECK(fixture_send(f, pair.sender, 4) == XRT_CHANNEL_CLOSED);
    xrt_managed_drop(pair.sender);
}

static XrtChannelSelection *prepare(Fixture *f, XrtChannelArm *arms, uint32_t count, XrtChannelFallback mode) {
    XrtChannelSelection *selection = NULL;
    OK(xrt_channel_select_new(f->billing, arms, count, mode, &selection));
    return selection;
}
static XrtChannelWinner fixture_select_poll(XrtChannelSelection *s, uint64_t entropy, bool due) {
    XrtChannelWinner winner;
    OK(xrt_channel_select_poll(s, entropy, due, &winner));
    return winner;
}

static void select_aliases(Fixture *f) {
    for (uint32_t pick = 0; pick < 3; ++pick) {
        XrtChannelPair first = make_pair(f, f->i64, 1), second = make_pair(f, f->i64, 1);
        CHECK(fixture_send(f, first.sender, 11) == XRT_CHANNEL_SENT);
        CHECK(fixture_send(f, second.sender, 17) == XRT_CHANNEL_SENT);
        XrtChannelArm arms[] = {{XRT_CHANNEL_ARM_RECEIVE, first.receiver, f->i64, NULL},
            {XRT_CHANNEL_ARM_RECEIVE, first.receiver, f->i64, NULL},
            {XRT_CHANNEL_ARM_RECEIVE, second.receiver, f->i64, NULL}};
        XrtChannelSelection *s = prepare(f, arms, 3, XRT_CHANNEL_WAIT);
        drop_pair(first); drop_pair(second);
        CHECK(fixture_select_poll(s, 0, false).choice == XRT_CHANNEL_REROLL);
        XrtChannelWinner winner = fixture_select_poll(s, pick + 3, false);
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == pick && winner.result == XRT_CHANNEL_VALUE);
        int64_t output = 0;
        OK(xrt_channel_select_take(s, f->i64, &output));
        CHECK(output == (pick == 2 ? 17 : 11));
        xrt_channel_select_drop(s);
    }
}

static void select_closed(Fixture *f) {
    XrtChannelPair p = make_pair(f, f->i64, 1);
    XrtChannelArm arms[] = {{XRT_CHANNEL_ARM_CLOSED, p.receiver, f->i64, NULL},
        {XRT_CHANNEL_ARM_RECEIVE, p.receiver, f->i64, NULL}};
    XrtChannelSelection *s = prepare(f, arms, 2, XRT_CHANNEL_OTHERWISE);
    CHECK(fixture_select_poll(s, 0, false).choice == XRT_CHANNEL_DEFAULT);
    xrt_channel_select_drop(s);
    s = prepare(f, arms, 2, XRT_CHANNEL_WAIT);
    CHECK(fixture_select_poll(s, 0, false).choice == XRT_CHANNEL_PENDING);
    CHECK(fixture_send(f, p.sender, 61) == XRT_CHANNEL_SENT);
    xrt_managed_drop(p.sender);
    XrtChannelWinner winner = fixture_select_poll(s, 0, false);
    CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == 1 && winner.result == XRT_CHANNEL_VALUE);
    int64_t value = 0;
    OK(xrt_channel_select_take(s, f->i64, &value)); CHECK(value == 61);
    xrt_channel_select_drop(s);
    s = prepare(f, arms, 2, XRT_CHANNEL_WAIT);
    winner = fixture_select_poll(s, 0, false);
    CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == 0 && winner.result == XRT_CHANNEL_CLOSED);
    xrt_channel_select_drop(s);
    s = prepare(f, arms + 1, 1, XRT_CHANNEL_WAIT);
    CHECK(fixture_select_poll(s, 0, false).choice == XRT_CHANNEL_IMPOSSIBLE);
    xrt_channel_select_drop(s);
    s = prepare(f, arms + 1, 1, XRT_CHANNEL_AFTER);
    CHECK(fixture_select_poll(s, 0, false).choice == XRT_CHANNEL_PENDING);
    CHECK(fixture_select_poll(s, 0, true).choice == XRT_CHANNEL_TIMEOUT);
    xrt_channel_select_drop(s);
    xrt_managed_drop(p.receiver);
}

static void select_send(Fixture *f) {
    XrtChannelPair p = make_pair(f, f->i64, 1);
    int64_t message = 9, value = 0;
    XrtChannelArm arm = {XRT_CHANNEL_ARM_SEND, p.sender, f->i64, &message};
    XrtChannelSelection *s = prepare(f, &arm, 1, XRT_CHANNEL_WAIT);
    message = 18;
    CHECK(fixture_select_poll(s, 0, false).result == XRT_CHANNEL_SENT);
    CHECK(receive(f, p.receiver, &value) == XRT_CHANNEL_VALUE && value == 9);
    xrt_channel_select_drop(s);
    /* A closed channel takes no message: only the closed arm of the sender is
     * ready, whichever end closed, and a send alone can never complete. */
    XrtChannelArm arms[] = {arm, {XRT_CHANNEL_ARM_CLOSED, p.sender, f->i64, NULL}};
    s = prepare(f, arms, 2, XRT_CHANNEL_WAIT);
    CHECK(fixture_select_poll(s, 0, false).arm == 0);
    xrt_channel_select_drop(s);
    s = prepare(f, arms, 2, XRT_CHANNEL_WAIT);
    CHECK(fixture_select_poll(s, 0, false).choice == XRT_CHANNEL_PENDING);
    xrt_managed_drop(p.receiver);
    for (int end = 0; end < 2; ++end) {
        XrtChannelWinner winner = fixture_select_poll(s, 0, false);
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == 1 && winner.result == XRT_CHANNEL_CLOSED);
        xrt_channel_select_drop(s);
        s = prepare(f, &arm, 1, XRT_CHANNEL_WAIT);
        CHECK(fixture_select_poll(s, 0, false).choice == XRT_CHANNEL_IMPOSSIBLE);
        xrt_channel_select_drop(s);
        OK(xrt_channel_close(p.sender));
        s = prepare(f, arms, 2, XRT_CHANNEL_WAIT);
    }
    xrt_channel_select_drop(s);
    xrt_managed_drop(p.sender);
}

static void ready_string_exchange(Fixture *f, XrtValuePlan *plan, XrtManagedHeader *text) {
    XrtChannelPair pair = make_pair(f, plan, 1);
    XrtValueRoot values = {0};
    XrtScheduler scheduler = {.values=&values};
    OK(xrt_sched_init(&scheduler));
    XrtChannelI64Wait wait = {0};
    XrtBillingStats before = xrt_billing_owner_stats(f->billing);

    xrt_billing_owner_fail_after(f->billing, 0);
    CHECK(xrt_managed_retain(text));
    XrtChannelOwnerResult sent = xrt_channel_owner_begin(xrt_exec_current(), &scheduler, pair.sender, true, text, &wait, 0);
    CHECK(!sent.tag && !sent.value && !wait.ready && !wait.operation && !scheduler.last_id);
    OK(xrt_channel_close(pair.sender));
    XrtChannelOwnerResult received = xrt_channel_owner_begin(xrt_exec_current(), &scheduler, pair.receiver, false, NULL, &wait, 0);
    CHECK(!received.tag && received.value == text && !wait.ready && !wait.operation && !scheduler.last_id);
    xrt_managed_drop(received.value);
    XrtChannelOwnerResult closed = xrt_channel_owner_begin(xrt_exec_current(), &scheduler, pair.receiver, false, NULL, &wait, 0);
    CHECK(closed.tag == 3 && !closed.value && !wait.ready && !wait.operation && !scheduler.last_id);
    xrt_billing_owner_fail_after(f->billing, SIZE_MAX);
    check_usage(f, before);
    drop_pair(pair);
    xrt_sched_dispose(&scheduler);
}

static void count_select_wake(void *context) {
    ++*(unsigned *)context;
}

static void select_send_transfer(Fixture *f, XrtValuePlan *plan, XrtManagedHeader *text) {
    XrtBillingStats before = xrt_billing_owner_stats(f->billing);
    XrtChannelPair pair = make_pair(f, plan, 0);
    XrtChannelArm arm = {XRT_CHANNEL_ARM_SEND, pair.sender, plan, &text};
    XrtChannelSelection *selection = prepare(f, &arm, 1, XRT_CHANNEL_WAIT);
    CHECK(fixture_select_poll(selection, 0, false).choice == XRT_CHANNEL_PENDING);
    XrtChannelSelectWatch *watch = NULL;
    unsigned wakes = 0;
    XrtChannelWake wake = {.ready=count_select_wake, .lease={.context=&wakes}};
    OK(xrt_channel_select_watch(selection, wake, &watch));

    XrtManagedHeader *received = NULL;
    XrtChannelResult result;
    OK(xrt_channel_try_recv(pair.receiver, plan, &received, &result));
    CHECK(result == XRT_CHANNEL_VALUE && received == text && wakes == 1);
    XrtChannelWinner winner = fixture_select_poll(selection, 0, false);
    CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.result == XRT_CHANNEL_SENT);
    xrt_managed_drop(received);
    xrt_channel_select_watch_drop(watch);
    xrt_channel_select_drop(selection);
    drop_pair(pair);
    check_usage(f, before);
}

static void owned_payload(Fixture *f) {
    XrtBackingTypes types = {0};
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtManagedHeader *text = NULL;
    XrtValuePlan *plan = NULL;
    size_t owner = 0;
    XrtValuePlanSpec spec = {.kind = XRT_VALUE_STRING, .size = sizeof(void *), .alignment = _Alignof(void *),
        .owned_offsets = &owner, .owned_count = 1};
    OK(xrt_value_plan_new(f->billing, &spec, &plan));
    OK(xrt_backing_types_init(f->billing, &types));
    OK(xrt_managed_root_new(f->billing, &root));
    OK(xrt_managed_frame_enter(root, 1, &frame));
    OK(SLOT_INTO(frame, 0, xrt_string_backing_create(&types, "owned", 5, 0, &slot_out)));
    OK(xrt_managed_slot_borrow(frame, 0, &text));
    ready_string_exchange(f, plan, text);
    select_send_transfer(f, plan, text);

    XrtChannelPair p = make_pair(f, plan, 1);
    XrtChannelArm input = {XRT_CHANNEL_ARM_SEND, p.sender, plan, &text};
    XrtBillingStats baseline = xrt_billing_owner_stats(f->billing);
    XrtChannelSelection *s = NULL;
    for (size_t n = 0; n < 4; ++n) {
        xrt_billing_owner_fail_after(f->billing, n);
        XrtManagedStatus status = xrt_channel_select_new(f->billing, &input, 1, XRT_CHANNEL_WAIT, &s);
        xrt_billing_owner_fail_after(f->billing, SIZE_MAX);
        if (status == XRT_MANAGED_OK) break;
        CHECK(status == XRT_MANAGED_OOM && !s);
        check_usage(f, baseline);
    }
    CHECK(s != NULL);
    OK(xrt_managed_root_destroy(&root)); /* selection has the only string reference */
    CHECK(fixture_select_poll(s, 0, false).result == XRT_CHANNEL_SENT);
    xrt_channel_select_drop(s); /* FIFO now has the only string reference */
    XrtChannelArm recv_arm = {XRT_CHANNEL_ARM_RECEIVE, p.receiver, plan, NULL};
    s = prepare(f, &recv_arm, 1, XRT_CHANNEL_WAIT);
    drop_pair(p);
    CHECK(fixture_select_poll(s, 0, false).result == XRT_CHANNEL_VALUE);
    text = NULL;
    OK(xrt_channel_select_take(s, plan, &text));
    xrt_channel_select_drop(s);
    CHECK(xr_signed_rc_read(&text->references) == -1);
    size_t bytes = 0, runes = 0;
    OK(xrt_string_backing_counts((XrtStringBacking *)text, &bytes, &runes));
    CHECK(bytes == 5 && runes == 5);
    xrt_managed_drop(text);
    xrt_backing_types_drop(&types);
    xrt_value_plan_drop(plan);
}

static void full_channel_skips_publication(Fixture *f) {
    enum { ITEMS = 24 };
    XrtBackingTypes types = {0};
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtValuePlan *plan = NULL;
    const size_t field = 0;
    const XrtValuePlanSpec spec = {.kind=XRT_VALUE_ARRAY_STRING,.size=sizeof(void *),
        .alignment=_Alignof(void *),.owned_offsets=&field,.owned_count=1};
    OK(xrt_value_plan_new(f->billing,&spec,&plan));
    OK(xrt_backing_types_init(f->billing,&types));
    OK(xrt_managed_root_new(f->billing,&root));
    OK(xrt_managed_frame_enter(root,ITEMS+2,&frame));
    XrtStringBacking *strings[ITEMS];
    for (size_t i = 0; i < ITEMS; ++i) {
        XrtManagedHeader *string = NULL;
        OK(SLOT_INTO(frame, i, xrt_string_backing_create(&types,"row",3,0, &slot_out)));
        OK(xrt_managed_slot_borrow(frame,i,&string));
        strings[i] = (XrtStringBacking *)string;
    }
    OK(SLOT_INTO(frame, ITEMS, xrt_array_backing_string_create(&types,strings,ITEMS,ITEMS, &slot_out)));
    OK(SLOT_INTO(frame, ITEMS+1, xrt_array_backing_string_create(&types,NULL,0,0, &slot_out)));
    XrtManagedHeader *graph = NULL, *first = NULL, *received = NULL;
    OK(xrt_managed_slot_borrow(frame,ITEMS,&graph));
    OK(xrt_managed_slot_borrow(frame,ITEMS+1,&first));
    XrtChannelPair pair = make_pair(f,plan,1);
    XrtChannelResult result = XRT_CHANNEL_EMPTY;
    OK(xrt_channel_try_send(pair.sender,plan,&first,&result));
    CHECK(result == XRT_CHANNEL_SENT);

    xrt_billing_owner_fail_after(f->billing,0);
    OK(xrt_channel_try_send(pair.sender,plan,&graph,&result));
    CHECK(result == XRT_CHANNEL_FULL);
    OK(xrt_channel_try_recv(pair.receiver,plan,&received,&result));
    CHECK(result == XRT_CHANNEL_VALUE && received == first);
    xrt_managed_drop(received);
    received = NULL;
    CHECK(xrt_channel_try_send(pair.sender,plan,&graph,&result) == XRT_MANAGED_OOM);
    CHECK(xr_signed_rc_read(&graph->references) == 1 &&
        xr_signed_rc_read(&strings[0]->managed.references) == 2);
    OK(xrt_channel_try_recv(pair.receiver,plan,&received,&result));
    CHECK(result == XRT_CHANNEL_EMPTY && !received);
    OK(xrt_channel_close(pair.sender));
    OK(xrt_channel_try_send(pair.sender,plan,&graph,&result));
    CHECK(result == XRT_CHANNEL_CLOSED && xr_signed_rc_read(&graph->references) == 1);
    xrt_billing_owner_fail_after(f->billing,SIZE_MAX);
    drop_pair(pair);
    OK(xrt_managed_root_destroy(&root));
    xrt_backing_types_drop(&types);
    xrt_value_plan_drop(plan);
}

static void typed_pair_transfer(Fixture *f) {
    const size_t owners[]={offsetof(XrtChannelPair,sender),offsetof(XrtChannelPair,receiver)};
    XrtValuePlanSpec leaf={.kind=XRT_VALUE_SENDER_I64,.size=sizeof(XrtManagedHeader *),
        .alignment=_Alignof(XrtManagedHeader *),.owned_offsets=owners,.owned_count=1};
    XrtValuePlan *tx=NULL, *rx=NULL, *pair=NULL;
    OK(xrt_value_plan_new(f->billing,&leaf,&tx));
    leaf.kind=XRT_VALUE_RECEIVER_I64;
    OK(xrt_value_plan_new(f->billing,&leaf,&rx));
    const XrtValueSlotSpec fields[]={{.type=tx,.offset=owners[0]},{.type=rx,.offset=owners[1]}};
    XrtValuePlanSpec tuple={.kind=XRT_VALUE_TUPLE,.size=sizeof(XrtChannelPair),.alignment=_Alignof(XrtChannelPair),
        .fields=fields,.field_count=2,.owned_offsets=owners,.owned_count=2};
    OK(xrt_value_plan_new(f->billing,&tuple,&pair));
    XrtChannelPair channels=make_pair(f,f->i64,1), unit=make_pair(f,f->unit,1), copy={0};
    CHECK(!copy.sender && !copy.receiver && unit.sender && unit.receiver);
    OK(xrt_value_copy_empty(pair,&channels,&copy));
    drop_pair(channels);
    CHECK(fixture_send(f,copy.sender,42)==XRT_CHANNEL_SENT);
    int64_t result=0;
    CHECK(receive(f,copy.receiver,&result)==XRT_CHANNEL_VALUE && result==42);
    xrt_value_drop(pair,&copy);
    drop_pair(unit);
    xrt_value_plan_drop(pair);
    xrt_value_plan_drop(tx);
    xrt_value_plan_drop(rx);
}

static void unit_and_failures(Fixture *f) {
    XrtChannelPair p = make_pair(f, f->unit, 1);
    XrtChannelResult state;
    OK(xrt_channel_try_send(p.sender, f->unit, NULL, &state)); CHECK(state == XRT_CHANNEL_SENT);
    OK(xrt_channel_try_recv(p.receiver, f->unit, NULL, &state)); CHECK(state == XRT_CHANNEL_VALUE);
    drop_pair(p);
    XrtBillingStats baseline = xrt_billing_owner_stats(f->billing);
    for (size_t n = 0; n < 8; ++n) {
        p = (XrtChannelPair){0};
        xrt_billing_owner_fail_after(f->billing, n);
        XrtManagedStatus status = xrt_channel_new(&f->types, f->i64, 2, 0, &p);
        xrt_billing_owner_fail_after(f->billing, SIZE_MAX);
        if (status == XRT_MANAGED_OK) {
            drop_pair(p);
            check_usage(f, baseline);
            CHECK(n != 0); return;
        }
        CHECK(status == XRT_MANAGED_OOM && !p.sender && !p.receiver);
        check_usage(f, baseline);
    }
    CHECK(false);
}

static void checked_channel_constructor(XrtValueKind kind) {
    XrtValueRoot values = {0};
    XrtValueBinding previous = xrt_value_root_bind((XrtValueBinding){.root=&values});
    XrtBillingOwner *billing = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    OK(xrt_native_values_prepare(&values, &billing));
    OK(xrt_native_managed_root_checked(&root));
    OK(xrt_managed_frame_enter(root, 2, &frame));
    XrtManagedHeader *ends[2] = {0};
    /* A message that no builtin channel carries comes with its plan. */
    XrtValuePlan *element = NULL;
    if (kind == XRT_VALUE_ARRAY_U8) {
        const size_t owned = 0;
        const XrtValuePlanSpec spec = {.kind=kind, .size=sizeof(void *), .alignment=_Alignof(void *),
            .owned_offsets=&owned, .owned_count=1};
        OK(xrt_value_plan_new(billing, &spec, &element));
    }
    OK(xrt_native_values_channel_new(&values, kind, element, 2, 1, &ends[0], &ends[1]));
    CHECK(ends[0] && ends[1]);
    if (element) {
        CHECK(xrt_channel_endpoint_matches(ends[0], XRT_VALUE_SENDER));
        CHECK(xrt_channel_endpoint_matches(ends[1], XRT_VALUE_RECEIVER));
        CHECK(!xrt_channel_endpoint_matches(ends[0], XRT_VALUE_RECEIVER));
        CHECK(!xrt_channel_endpoint_matches(ends[0], XRT_VALUE_SENDER_STRING));
    }
    for (size_t end = 0; end < 2; ++end) xrt_managed_drop(ends[end]);

    XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    uint64_t shared = xrt_runtime_shared_sync_bytes();
    /* Each endpoint, the queue, and the rows have independent allocations. */
    for (size_t fail = 0; fail < 4; ++fail) {
        XrtManagedHeader *failed[2] = {0};
        xrt_billing_owner_fail_after(billing, fail);
        CHECK(xrt_native_values_channel_new(&values, kind, element, 3, 1, &failed[0], &failed[1]) == XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        CHECK(!failed[0] && !failed[1]);
        XrtBillingStats after = xrt_billing_owner_stats(billing);
        CHECK(after.bytes == baseline.bytes && after.blocks == baseline.blocks);
        CHECK(xrt_runtime_shared_sync_bytes() == shared);
    }
    XrtManagedHeader *held = NULL, *other = NULL;
    CHECK(xrt_native_values_channel_new(&values, kind, element, -1, 1, &held, &other) == XRT_MANAGED_BOUNDS && !held && !other);
    OK(xrt_native_values_channel_new(&values, kind, element, 3, 1, &held, &other));
    CHECK(held && xrt_native_channel_capacity(held, 0) == 3);
    xrt_managed_drop(held); xrt_managed_drop(other);
    xrt_value_plan_drop(element);
    OK(xrt_managed_frame_leave(root, frame));
    CHECK(xrt_value_root_drain(&values) == XR_OS_IO_OK);
    (void)xrt_value_root_bind(previous);
}

void channel_i64_suspend_cases(const XrtChannelTypes *, XrtValuePlan *, int, char **);
void channel_timeout_cases(const XrtChannelTypes *, XrtValuePlan *, int, char **);
void channel_scheduler_cases(const XrtChannelTypes *, XrtValuePlan *);
void channel_wait_cases(const XrtChannelTypes *, XrtValuePlan *);
void channel_byte_suspend_cases(void);

int main(int argc, char **argv) {
    checked_channel_constructor(XRT_VALUE_I64);
    checked_channel_constructor(XRT_VALUE_STRING);
    checked_channel_constructor(XRT_VALUE_ARRAY_U8);
    Fixture f = {0};
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &f.billing));
    XrtBillingStats initial = xrt_billing_owner_stats(f.billing);
    OK(xrt_channel_types_init(f.billing, &f.types));
    XrtValuePlanSpec i64 = {.kind = XRT_VALUE_I64, .size = 8, .alignment = 8};
    XrtValuePlanSpec unit = {.kind = XRT_VALUE_UNIT, .alignment = 1};
    OK(xrt_value_plan_new(f.billing, &i64, &f.i64));
    OK(xrt_value_plan_new(f.billing, &unit, &f.unit));
    XrtBillingStats before = xrt_billing_owner_stats(f.billing);
    channel_byte_suspend_cases(); check_usage(&f, before);
    channel_i64_suspend_cases(&f.types, f.i64, argc, argv); check_usage(&f, before);
    channel_timeout_cases(&f.types, f.i64, argc, argv); check_usage(&f, before);
    channel_scheduler_cases(&f.types, f.i64); check_usage(&f, before);
    channel_wait_cases(&f.types, f.i64); check_usage(&f, before);
    uint64_t shared = xrt_runtime_shared_sync_bytes();
    endpoint_identity(&f); check_usage(&f, before);
    shared_storage(&f);
    endpoints(&f); check_usage(&f, before);
    select_aliases(&f); check_usage(&f, before);
    select_closed(&f); check_usage(&f, before);
    select_send(&f); check_usage(&f, before);
    owned_payload(&f); check_usage(&f, before);
    full_channel_skips_publication(&f); check_usage(&f, before);
    typed_pair_transfer(&f); check_usage(&f, before);
    unit_and_failures(&f); check_usage(&f, before);
    CHECK(xrt_runtime_shared_sync_bytes() == shared && shared == 0);
    xrt_value_plan_drop(f.unit); xrt_value_plan_drop(f.i64);
    xrt_channel_types_drop(&f.types);
    check_usage(&f, initial);
    xrt_billing_owner_drop(f.billing);
    return 0;
}
