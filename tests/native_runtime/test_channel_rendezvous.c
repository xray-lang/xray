/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_channel.h"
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
    OK(xrt_channel_new(types, element, 0, &p));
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
    OK(xrt_channel_new(types, element, capacity, &p));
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
        OK(xrt_channel_new(types, element, 0, &p));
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
    OK(xrt_channel_new(types, element, 0, &p));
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

static void select_watch_cases(const XrtChannelTypes *types, XrtValuePlan *element) {
    XrtChannelPair a = {0}, b = {0};
    OK(xrt_channel_new(types, element, 1, &a));
    OK(xrt_channel_new(types, element, 0, &b));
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

void channel_wait_cases(const XrtChannelTypes *types, XrtValuePlan *element) {
    select_watch_cases(types, element);
    exchange(types, element, false);
    exchange(types, element, true);
    cancellation_fifo(types, element, 0);
    cancellation_fifo(types, element, 1);
    close_waiters(types, element);
    select_rendezvous(types, element, false);
    select_rendezvous(types, element, true);
}
