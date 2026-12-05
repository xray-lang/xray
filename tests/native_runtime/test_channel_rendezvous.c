/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_channel.h"
#include "os/os_thread.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)

typedef struct Note {
    XrtManagedHeader *endpoint;
    unsigned calls, references;
} Note;
static bool retain_note(void *arg) { ++((Note *)arg)->references; return true; }
static void drop_note(void *arg) { CHECK(((Note *)arg)->references-- == 1); }
static void notify(void *arg) {
    Note *note = arg;
    bool closed;
    CHECK(note->references == 1);
    OK(xrt_channel_is_closed(note->endpoint, &closed)); /* callbacks run after unlocking */
    ++note->calls;
}
static XrtChannelWake observe(Note *note) {
    return (XrtChannelWake){.ready = notify, .lease = {note, retain_note, drop_note}};
}
static XrtChannelResult take(XrtChannelWait *wait, XrtValuePlan *element, int64_t *output) {
    XrtChannelResult result;
    bool ready = false;
    OK(xrt_channel_wait_take(wait, element, output, &ready, &result)); CHECK(ready);
    CHECK(xrt_channel_wait_take(wait, element, output, &ready, &result) == XRT_MANAGED_ARGUMENT);
    xrt_channel_wait_drop(wait);
    return result;
}

static void exchange(const XrtChannelTypes *types, XrtValuePlan *element, bool reader_first) {
    XrtChannelPair p = {0};
    OK(xrt_channel_new(types, element, 0, 0, &p));
    Note read_note = {.endpoint=p.receiver}, send_note = {.endpoint=p.sender};
    XrtChannelWait *receiver = NULL, *sender = NULL;
    XrtChannelResult result;
    bool ready = true;
    int64_t sent = 81, received = 0;
    if (reader_first) {
        OK(xrt_channel_wait_recv(p.receiver, element, observe(&read_note), &receiver));
        OK(xrt_channel_wait_take(receiver, element, &received, &ready, &result));
        CHECK(!ready && !read_note.calls && read_note.references == 1);
        OK(xrt_channel_wait_send(p.sender, element, &sent, observe(&send_note), &sender));
    } else {
        OK(xrt_channel_wait_send(p.sender, element, &sent, observe(&send_note), &sender));
        sent = -1;
        OK(xrt_channel_wait_take(sender, element, NULL, &ready, &result));
        CHECK(!ready && !send_note.calls && send_note.references == 1);
        OK(xrt_channel_wait_recv(p.receiver, element, observe(&read_note), &receiver));
    }
    CHECK(read_note.calls == 1 && send_note.calls == 1);
    CHECK(!xrt_channel_wait_cancel(sender) && !xrt_channel_wait_cancel(receiver));
    CHECK(take(receiver, element, &received) == XRT_CHANNEL_VALUE && received == 81);
    CHECK(take(sender, element, NULL) == XRT_CHANNEL_SENT);
    CHECK(!read_note.references && !send_note.references);
    xrt_managed_drop(p.receiver); xrt_managed_drop(p.sender);
}

static void cancellation_fifo(const XrtChannelTypes *types, XrtValuePlan *element, uint32_t capacity) {
    XrtChannelPair p = {0};
    OK(xrt_channel_new(types, element, capacity, 0, &p));
    XrtChannelWait *senders[3] = {0};
    Note notes[3] = {0};
    int64_t message = 9;
    XrtChannelResult result;
    if (capacity) {
        OK(xrt_channel_try_send(p.sender, element, &message, &result)); CHECK(result == XRT_CHANNEL_SENT);
    }
    for (int64_t i = 0; i < 3; ++i) {
        notes[i].endpoint = p.sender;
        OK(xrt_channel_wait_send(p.sender, element, &i, observe(&notes[i]), senders+i));
    }
    CHECK(xrt_channel_wait_cancel(senders[1]) && !xrt_channel_wait_cancel(senders[1]));
    CHECK(take(senders[1], element, NULL) == XRT_CHANNEL_CANCELLED);
    const int64_t expected[] = {9, 0, 2};
    for (size_t i = capacity ? 0 : 1; i < 3; ++i) {
        int64_t read = -1;
        OK(xrt_channel_try_recv(p.receiver, element, &read, &result));
        CHECK(result == XRT_CHANNEL_VALUE && read == expected[i]);
    }
    CHECK(take(senders[0], element, NULL) == XRT_CHANNEL_SENT);
    CHECK(take(senders[2], element, NULL) == XRT_CHANNEL_SENT);
    for (size_t i = 0; i < 3; ++i) CHECK(notes[i].calls == 1 && !notes[i].references);
    xrt_managed_drop(p.receiver); xrt_managed_drop(p.sender);
}

static void close_waiters(const XrtChannelTypes *types, XrtValuePlan *element) {
    for (int sender = 0; sender < 2; ++sender) {
        XrtChannelPair p = {0};
        OK(xrt_channel_new(types, element, 0, 0, &p));
        XrtChannelWait *w[2] = {0};
        int64_t message = 55;
        for (unsigned i = 0; i < 2; ++i) {
            if (sender) OK(xrt_channel_wait_send(p.sender, element, &message, (XrtChannelWake){0}, w+i));
            else OK(xrt_channel_wait_recv(p.receiver, element, (XrtChannelWake){0}, w+i));
        }
        xrt_managed_drop(sender ? p.receiver : p.sender);
        for (unsigned i = 0; i < 2; ++i)
            CHECK(take(w[i], element, &message) == (sender ? XRT_CHANNEL_NO_RECEIVERS : XRT_CHANNEL_CLOSED));
        xrt_managed_drop(sender ? p.sender : p.receiver);
    }
}

static void select_rendezvous(const XrtChannelTypes *types, XrtValuePlan *element, bool select_sends) {
    XrtChannelPair p = {0};
    OK(xrt_channel_new(types, element, 0, 0, &p));
    int64_t message = 121, received = 0;
    XrtChannelArm arm = {select_sends ? XRT_CHANNEL_ARM_SEND : XRT_CHANNEL_ARM_RECEIVE,
        select_sends ? p.sender : p.receiver, element, select_sends ? &message : NULL};
    XrtChannelSelection *s = NULL;
    OK(xrt_channel_select_new(types->billing, &arm, 1, XRT_CHANNEL_WAIT, &s));
    XrtChannelWinner winner;
    OK(xrt_channel_select_poll(s, 0, false, &winner));
    CHECK(winner.choice == XRT_CHANNEL_PENDING);
    XrtChannelWait *peer = NULL;
    if (select_sends) OK(xrt_channel_wait_recv(p.receiver, element, (XrtChannelWake){0}, &peer));
    else OK(xrt_channel_wait_send(p.sender, element, &message, (XrtChannelWake){0}, &peer));
    OK(xrt_channel_select_poll(s, 0, false, &winner));
    CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == 0 &&
          winner.result == (select_sends ? XRT_CHANNEL_SENT : XRT_CHANNEL_VALUE));
    if (select_sends) CHECK(take(peer, element, &received) == XRT_CHANNEL_VALUE);
    else {
        CHECK(take(peer, element, NULL) == XRT_CHANNEL_SENT);
        OK(xrt_channel_select_take(s, element, &received));
    }
    CHECK(received == message);
    xrt_channel_select_drop(s);
    xrt_managed_drop(p.receiver); xrt_managed_drop(p.sender);
}

typedef struct SelectSender {
    XrtManagedHeader *sender;
    XrtValuePlan *element;
    _Atomic(unsigned) *arrived;
    _Atomic(bool) *release;
    int64_t message;
    XrtChannelResult result;
} SelectSender;

static void *send_to_selection(void *context) {
    SelectSender *sender = context;
    atomic_fetch_add_explicit(sender->arrived, 1, memory_order_release);
    while (!atomic_load_explicit(sender->release, memory_order_acquire)) xr_thread_yield();
    OK(xrt_channel_try_send(sender->sender, sender->element, &sender->message, &sender->result));
    return NULL;
}

static void parallel_select_peers(const XrtChannelTypes *types, XrtValuePlan *element) {
    XrtBillingStats before = xrt_billing_owner_stats(types->billing);
    XrtChannelPair pairs[2] = {0};
    for (unsigned i = 0; i < 2; ++i) OK(xrt_channel_new(types, element, 0, 0, pairs + i));
    XrtChannelArm arms[] = {{XRT_CHANNEL_ARM_RECEIVE, pairs[0].receiver, element, NULL},
        {XRT_CHANNEL_ARM_RECEIVE, pairs[1].receiver, element, NULL}};
    for (unsigned attempt = 0; attempt < 128; ++attempt) {
        XrtChannelSelection *selection = NULL;
        XrtChannelWinner winner;
        OK(xrt_channel_select_new(types->billing, arms, 2, XRT_CHANNEL_AFTER, &selection));
        OK(xrt_channel_select_poll(selection, attempt, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_PENDING);
        XrtChannelSelectWatch *watches[2] = {0};
        Note notes[] = {{.endpoint=pairs[0].receiver}, {.endpoint=pairs[1].receiver}};
        for (unsigned i = 0; i < 2; ++i) OK(xrt_channel_select_watch(selection, observe(notes + i), watches + i));

        _Atomic(unsigned) arrived = 0;
        _Atomic(bool) release = false;
        SelectSender senders[] = {{pairs[0].sender, element, &arrived, &release, 41, XRT_CHANNEL_EMPTY},
            {pairs[1].sender, element, &arrived, &release, 42, XRT_CHANNEL_EMPTY}};
        xr_thread_t threads[2] = {0};
        for (unsigned i = 0; i < 2; ++i) CHECK(xr_thread_create(threads + i, send_to_selection, senders + i));
        while (atomic_load_explicit(&arrived, memory_order_acquire) != 2) xr_thread_yield();
        atomic_store_explicit(&release, true, memory_order_release);
        bool cancel = attempt % 2 != 0;
        if (cancel) OK(xrt_channel_select_deadline(selection, 0, XRT_CHANNEL_DEADLINE_CANCELLED, &winner));
        for (unsigned i = 0; i < 2; ++i) CHECK(xr_thread_join(threads[i], NULL) == 0);
        if (!cancel) OK(xrt_channel_select_poll(selection, 0, false, &winner));

        if (winner.choice == XRT_CHANNEL_STOPPED) {
            CHECK(cancel && winner.result == XRT_CHANNEL_CANCELLED);
            CHECK(senders[0].result == XRT_CHANNEL_FULL && senders[1].result == XRT_CHANNEL_FULL);
        } else {
            CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm < 2 && winner.result == XRT_CHANNEL_VALUE);
            CHECK(senders[winner.arm].result == XRT_CHANNEL_SENT);
            CHECK(senders[1 - winner.arm].result == XRT_CHANNEL_FULL);
            int64_t value = 0;
            OK(xrt_channel_select_take(selection, element, &value));
            CHECK(value == senders[winner.arm].message);
        }
        CHECK(xrt_channel_select_poll(selection, 0, false, &winner) == XRT_MANAGED_ARGUMENT);
        xrt_channel_select_drop(selection);
        for (unsigned i = 0; i < 2; ++i) {
            xrt_channel_select_watch_drop(watches[i]);
            CHECK(!notes[i].references);
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        xrt_managed_drop(pairs[i].sender);
        xrt_managed_drop(pairs[i].receiver);
    }
    XrtBillingStats after = xrt_billing_owner_stats(types->billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
}

static void select_watch_cases(const XrtChannelTypes *types, XrtValuePlan *element) {
    XrtChannelPair a = {0}, b = {0};
    OK(xrt_channel_new(types, element, 1, 0, &a));
    OK(xrt_channel_new(types, element, 1, 0, &b));
    XrtChannelArm arms[] = {{XRT_CHANNEL_ARM_RECEIVE, a.receiver, element, NULL},
        {XRT_CHANNEL_ARM_CLOSED, a.receiver, element, NULL}, {XRT_CHANNEL_ARM_RECEIVE, b.receiver, element, NULL}};
    XrtChannelSelection *s = NULL;
    OK(xrt_channel_select_new(types->billing, arms, 3, XRT_CHANNEL_WAIT, &s));
    XrtChannelWinner winner;
    OK(xrt_channel_select_poll(s, 0, false, &winner)); CHECK(winner.choice == XRT_CHANNEL_PENDING);
    XrtChannelSelectWatch *watch = NULL;
    Note event = {.endpoint=a.receiver};
    XrtBillingStats baseline = xrt_billing_owner_stats(types->billing);
    for (size_t allowance = 0; allowance < 5; ++allowance) {
        xrt_billing_owner_fail_after(types->billing, allowance);
        XrtManagedStatus status = xrt_channel_select_watch(s, observe(&event), &watch);
        xrt_billing_owner_fail_after(types->billing, SIZE_MAX);
        if (status == XRT_MANAGED_OK) { CHECK(allowance == 3); break; } /* group + two unique queues */
        XrtBillingStats after = xrt_billing_owner_stats(types->billing);
        CHECK(status == XRT_MANAGED_OOM && !watch && !event.references && !event.calls);
        CHECK(after.bytes == baseline.bytes && after.blocks == baseline.blocks);
    }
    CHECK(watch && event.references == 1 && !event.calls);
    xrt_channel_select_watch_drop(watch);
    CHECK(!event.references && !event.calls);
    watch = NULL;
    OK(xrt_channel_select_watch(s, observe(&event), &watch));
    int64_t message = 17, received = 0;
    XrtChannelWait *sender = NULL;
    OK(xrt_channel_wait_send(b.sender, element, &message, (XrtChannelWake){0}, &sender));
    CHECK(event.calls == 1);
    OK(xrt_channel_close(a.sender)); /* two queues changed before the continuation runs */
    CHECK(event.calls == 1);
    xrt_channel_select_watch_drop(watch);
    CHECK(!event.references);
    watch = NULL;
    OK(xrt_channel_select_watch(s, observe(&event), &watch)); /* already ready before registration */
    CHECK(event.calls == 2);
    xrt_channel_select_watch_drop(watch);
    OK(xrt_channel_select_poll(s, 1, false, &winner));
    CHECK(winner.arm == 2 && winner.result == XRT_CHANNEL_VALUE);
    OK(xrt_channel_select_take(s, element, &received)); CHECK(received == message);
    CHECK(take(sender, element, NULL) == XRT_CHANNEL_SENT);
    xrt_channel_select_drop(s);
    xrt_managed_drop(a.sender); xrt_managed_drop(a.receiver);
    xrt_managed_drop(b.sender); xrt_managed_drop(b.receiver);
}

static void select_to_select(const XrtChannelTypes *types, XrtValuePlan *element) {
    unsigned chosen = 0;
    for (unsigned seed = 0; seed < 16; ++seed) {
        XrtChannelPair p = {0};
        OK(xrt_channel_new(types, element, 0, 0, &p));
        int64_t message = 37, own_message = -49, received = 0;
        XrtChannelArm mixed[] = {{XRT_CHANNEL_ARM_SEND, p.sender, element, &own_message},
            {XRT_CHANNEL_ARM_RECEIVE, p.receiver, element, NULL},
            {XRT_CHANNEL_ARM_RECEIVE, p.receiver, element, NULL}};
        XrtChannelSelection *a = NULL, *b = NULL;
        OK(xrt_channel_select_new(types->billing, mixed, 3, XRT_CHANNEL_WAIT, &a));
        XrtChannelWinner winner;
        OK(xrt_channel_select_poll(a, seed, false, &winner)); CHECK(winner.choice == XRT_CHANNEL_PENDING);
        XrtChannelSelectWatch *watch = NULL;
        Note event = {.endpoint=p.receiver};
        XrtBillingStats before = xrt_billing_owner_stats(types->billing);
        for (size_t n = 0; n < 8; ++n) {
            xrt_billing_owner_fail_after(types->billing, n);
            XrtManagedStatus status = xrt_channel_select_watch(a, observe(&event), &watch);
            xrt_billing_owner_fail_after(types->billing, SIZE_MAX);
            if (status == XRT_MANAGED_OK) break;
            XrtBillingStats after = xrt_billing_owner_stats(types->billing);
            CHECK(status == XRT_MANAGED_OOM && !watch && !event.references && !event.calls);
            CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
        }
        CHECK(watch && event.references == 1 && !event.calls);
        OK(xrt_channel_select_poll(a, seed, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_PENDING && !event.calls); /* cannot satisfy itself */
        XrtChannelArm sending = {XRT_CHANNEL_ARM_SEND, p.sender, element, &message};
        OK(xrt_channel_select_new(types->billing, &sending, 1, XRT_CHANNEL_WAIT, &b));
        OK(xrt_channel_select_poll(b, seed, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == 0 && winner.result == XRT_CHANNEL_SENT);
        CHECK(event.calls == 1);
        XrtChannelResult result;
        OK(xrt_channel_try_recv(p.receiver, element, &received, &result));
        CHECK(result == XRT_CHANNEL_EMPTY); /* the losing send offer was already withdrawn */
        xrt_channel_select_drop(b);
        xrt_channel_select_watch_drop(watch);
        OK(xrt_channel_select_poll(a, seed, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && (winner.arm == 1 || winner.arm == 2));
        chosen |= 1u << winner.arm;
        OK(xrt_channel_select_take(a, element, &received)); CHECK(received == message);
        CHECK(xrt_channel_select_poll(a, seed, false, &winner) == XRT_MANAGED_ARGUMENT);
        xrt_channel_select_drop(a);
        xrt_managed_drop(p.receiver); xrt_managed_drop(p.sender);
        CHECK(event.calls == 1 && !event.references);
    }
    CHECK(chosen == 6); /* each aliased arm can be selected */
}

static void parked_select_send(const XrtChannelTypes *types, XrtValuePlan *element, bool expire) {
    XrtChannelPair p = {0};
    OK(xrt_channel_new(types, element, 0, 0, &p));
    int64_t value = 63, received = 0;
    XrtChannelArm offer = {XRT_CHANNEL_ARM_SEND, p.sender, element, &value};
    XrtChannelSelection *s = NULL;
    OK(xrt_channel_select_new(types->billing, &offer, 1, XRT_CHANNEL_AFTER, &s));
    XrtChannelWinner winner;
    OK(xrt_channel_select_poll(s, 15, false, &winner)); CHECK(winner.choice == XRT_CHANNEL_PENDING);
    Note event = {.endpoint=p.receiver};
    XrtChannelSelectWatch *watch = NULL;
    OK(xrt_channel_select_watch(s, observe(&event), &watch));
    XrtChannelResult result;
    if (expire) {
        OK(xrt_channel_select_poll(s, 0, true, &winner)); CHECK(winner.choice == XRT_CHANNEL_TIMEOUT);
        OK(xrt_channel_try_recv(p.receiver, element, &received, &result)); CHECK(result == XRT_CHANNEL_EMPTY);
        CHECK(event.calls == 0);
    } else {
        OK(xrt_channel_try_recv(p.receiver, element, &received, &result)); CHECK(result == XRT_CHANNEL_VALUE && received == value);
        CHECK(event.calls == 1);
        OK(xrt_channel_select_poll(s, 0, true, &winner));
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.result == XRT_CHANNEL_SENT);
    }
    xrt_channel_select_watch_drop(watch);
    xrt_channel_select_drop(s);
    xrt_managed_drop(p.receiver); xrt_managed_drop(p.sender);
}

/* Raising a record's alignment also raises the embedded waiter payload's
 * alignment. A single reservation must carry its owner and full tail. */
static void aligned_wait_payload(const XrtChannelTypes *types, XrtValuePlan *integer) {
    XrtValueSlotSpec field = {.name="n", .name_length=1, .type=integer};
    XrtValuePlanSpec spec = {.kind=XRT_VALUE_RECORD, .size=128, .alignment=128, .fields=&field, .field_count=1};
    XrtValuePlan *record = NULL;
    OK(xrt_value_plan_new(types->billing, &spec, &record));
    XrtChannelPair pair = {0};
    OK(xrt_channel_new(types, record, 0, 0, &pair));
    _Alignas(128) int64_t input[16] = {INT64_MIN}, output[16] = {0};
    XrtBillingStats before = xrt_billing_owner_stats(types->billing);
    XrtChannelWait *wait = NULL;
    xrt_billing_owner_fail_after(types->billing, 1);
    OK(xrt_channel_wait_send(pair.sender, record, input, (XrtChannelWake){0}, &wait));
    xrt_billing_owner_fail_after(types->billing, SIZE_MAX);
    XrtBillingStats pending = xrt_billing_owner_stats(types->billing);
    CHECK(pending.blocks == before.blocks + 1 && pending.allocations == before.allocations + 1);
    XrtChannelResult result;
    OK(xrt_channel_try_recv(pair.receiver, record, output, &result));
    CHECK(result == XRT_CHANNEL_VALUE && output[0] == INT64_MIN);
    CHECK(take(wait, record, NULL) == XRT_CHANNEL_SENT);
    XrtBillingStats after = xrt_billing_owner_stats(types->billing);
    CHECK(after.blocks == before.blocks && after.bytes == before.bytes);
    xrt_managed_drop(pair.sender);
    xrt_managed_drop(pair.receiver);
    xrt_value_plan_drop(record);
}

void channel_wait_cases(const XrtChannelTypes *types, XrtValuePlan *element) {
    aligned_wait_payload(types, element);
    parked_select_send(types, element, false);
    parked_select_send(types, element, true);
    select_to_select(types, element);
    parallel_select_peers(types, element);
    select_watch_cases(types, element);
    exchange(types, element, false);
    exchange(types, element, true);
    cancellation_fifo(types, element, 0);
    cancellation_fifo(types, element, 1);
    close_waiters(types, element);
    select_rendezvous(types, element, false);
    select_rendezvous(types, element, true);
}
