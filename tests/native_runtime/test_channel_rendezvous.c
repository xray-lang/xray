/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_channel.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_value.h"
#include "os/os_thread.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)

/* One party that waits: the root of a scheduler of its own. Nothing runs on
 * the scheduler, so a wake only shows in it. */
typedef struct Parker {
    XrtValueRoot values;
    XrtScheduler scheduler;
    XrtChannelI64Wait wait;
} Parker;
static void parker_init(Parker *p, const XrtChannelTypes *types) {
    *p = (Parker){.scheduler={.values=&p->values, .billing=types->billing, .requested_workers=1}};
    OK(xrt_sched_init(&p->scheduler));
}
static void parker_done(Parker *p) {
    CHECK(!p->wait.operation);
    xrt_sched_dispose(&p->scheduler);
    CHECK(xrt_value_root_empty(&p->values));
}
static bool woken(const Parker *p) { return p->scheduler.root_woken; }
/* Begins one blocking operation. It parks unless a peer completes it here. */
static XrtChannelI64Result begin(Parker *p, XrtManagedHeader *endpoint, bool sending, int64_t value) {
    XrtScheduler *outer = xrt_bound_tasks;
    xrt_bound_tasks = &p->scheduler;
    XrtChannelI64Result result = xrt_channel_i64_begin(NULL, endpoint, sending, value, &p->wait, 1);
    xrt_bound_tasks = outer;
    return result;
}
static void park(Parker *p, XrtManagedHeader *endpoint, bool sending, int64_t value) {
    (void)begin(p, endpoint, sending, value);
    CHECK(p->wait.operation && p->wait.ready == XRT_TASK_PARKED && !woken(p));
}
/* The outcome of the operation that woke its party. */
static XrtChannelResult take(Parker *p, int64_t *output) {
    XrtChannelResult result;
    bool sending = false;
    CHECK(woken(p));
    CHECK(xrt_channel_held_take(p->wait.operation, output, &sending, &result));
    p->wait = (XrtChannelI64Wait){0};
    return result;
}

static void exchange(const XrtChannelTypes *types, XrtValuePlan *element, bool reader_first) {
    XrtChannelPair p = {0};
    OK(xrt_channel_new(types, element, 0, 0, &p));
    Parker first, second;
    parker_init(&first, types); parker_init(&second, types);
    bool sending = false;
    XrtChannelResult result;
    int64_t received = 0;
    park(&first, reader_first ? p.receiver : p.sender, !reader_first, 81);
    CHECK(!xrt_channel_held_take(first.wait.operation, &received, &sending, &result) && !received);
    const XrtChannelI64Result met = begin(&second, reader_first ? p.sender : p.receiver, reader_first, 81);
    CHECK(!met.tag && !second.wait.operation && woken(&first) && !woken(&second));
    CHECK(!xrt_channel_wait_cancel(first.wait.operation));
    if (reader_first) CHECK(take(&first, &received) == XRT_CHANNEL_VALUE);
    else {
        CHECK(take(&first, &received) == XRT_CHANNEL_SENT && !received);
        received = met.value;
    }
    CHECK(received == 81);
    parker_done(&first); parker_done(&second);
    xrt_managed_drop(p.receiver); xrt_managed_drop(p.sender);
}

static void cancellation_fifo(const XrtChannelTypes *types, XrtValuePlan *element, uint32_t capacity) {
    XrtChannelPair p = {0};
    OK(xrt_channel_new(types, element, capacity, 0, &p));
    Parker senders[3];
    int64_t message = 9;
    XrtChannelResult result;
    if (capacity) {
        OK(xrt_channel_try_send(p.sender, element, &message, &result)); CHECK(result == XRT_CHANNEL_SENT);
    }
    for (int64_t i = 0; i < 3; ++i) {
        parker_init(senders + i, types);
        park(senders + i, p.sender, true, i);
    }
    CHECK(xrt_channel_wait_cancel(senders[1].wait.operation) && !xrt_channel_wait_cancel(senders[1].wait.operation));
    CHECK(take(senders + 1, &message) == XRT_CHANNEL_CANCELLED);
    const int64_t expected[] = {9, 0, 2};
    for (size_t i = capacity ? 0 : 1; i < 3; ++i) {
        int64_t read = -1;
        OK(xrt_channel_try_recv(p.receiver, element, &read, &result));
        CHECK(result == XRT_CHANNEL_VALUE && read == expected[i]);
    }
    CHECK(take(senders, &message) == XRT_CHANNEL_SENT && take(senders + 2, &message) == XRT_CHANNEL_SENT);
    for (size_t i = 0; i < 3; ++i) parker_done(senders + i);
    xrt_managed_drop(p.receiver); xrt_managed_drop(p.sender);
}

static void close_waiters(const XrtChannelTypes *types, XrtValuePlan *element) {
    for (int sender = 0; sender < 2; ++sender) {
        XrtChannelPair p = {0};
        OK(xrt_channel_new(types, element, 0, 0, &p));
        Parker w[2];
        int64_t message = 55;
        for (unsigned i = 0; i < 2; ++i) {
            parker_init(w + i, types);
            park(w + i, sender ? p.sender : p.receiver, sender != 0, message);
        }
        xrt_managed_drop(sender ? p.receiver : p.sender);
        for (unsigned i = 0; i < 2; ++i) {
            CHECK(take(w + i, &message) == (sender ? XRT_CHANNEL_NO_RECEIVERS : XRT_CHANNEL_CLOSED) && message == 55);
            parker_done(w + i);
        }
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
    Parker peer;
    parker_init(&peer, types);
    park(&peer, select_sends ? p.receiver : p.sender, !select_sends, message);
    OK(xrt_channel_select_poll(s, 0, false, &winner));
    CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == 0 &&
          winner.result == (select_sends ? XRT_CHANNEL_SENT : XRT_CHANNEL_VALUE));
    if (select_sends) CHECK(take(&peer, &received) == XRT_CHANNEL_VALUE);
    else {
        CHECK(take(&peer, &received) == XRT_CHANNEL_SENT);
        OK(xrt_channel_select_take(s, element, &received));
    }
    CHECK(received == message);
    parker_done(&peer);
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
    Parker chooser;
    parker_init(&chooser, types);
    XrtChannelArm arms[] = {{XRT_CHANNEL_ARM_RECEIVE, pairs[0].receiver, element, NULL},
        {XRT_CHANNEL_ARM_RECEIVE, pairs[1].receiver, element, NULL}};
    for (unsigned attempt = 0; attempt < 128; ++attempt) {
        XrtChannelSelection *selection = NULL;
        XrtChannelWinner winner;
        OK(xrt_channel_select_new(types->billing, arms, 2, XRT_CHANNEL_AFTER, &selection));
        OK(xrt_channel_select_poll(selection, attempt, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_PENDING);
        XrtChannelDeadline *deadline = NULL;
        OK(xrt_channel_deadline_new(&chooser.scheduler, 3600000, &deadline));
        XrtChannelSelectWatch *watch = NULL;
        OK(xrt_channel_select_park(&chooser.scheduler, selection, deadline, &watch));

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
            CHECK(!woken(&chooser));
        } else {
            CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm < 2 && winner.result == XRT_CHANNEL_VALUE);
            CHECK(senders[winner.arm].result == XRT_CHANNEL_SENT && woken(&chooser));
            CHECK(senders[1 - winner.arm].result == XRT_CHANNEL_FULL);
            int64_t value = 0;
            OK(xrt_channel_select_take(selection, element, &value));
            CHECK(value == senders[winner.arm].message);
        }
        xrt_channel_select_watch_drop(watch);
        xrt_channel_deadline_drop(deadline);
        xrt_channel_select_drop(selection);
    }
    parker_done(&chooser);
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
    Parker chooser;
    parker_init(&chooser, types);
    XrtChannelSelectWatch *watch = NULL;
    XrtBillingStats baseline = xrt_billing_owner_stats(types->billing);
    for (size_t allowance = 0; allowance < 5; ++allowance) {
        xrt_billing_owner_fail_after(types->billing, allowance);
        XrtManagedStatus status = xrt_channel_select_park(&chooser.scheduler, s, NULL, &watch);
        xrt_billing_owner_fail_after(types->billing, SIZE_MAX);
        if (status == XRT_MANAGED_OK) { CHECK(allowance == 3); break; } /* group + two unique queues */
        XrtBillingStats after = xrt_billing_owner_stats(types->billing);
        CHECK(status == XRT_MANAGED_OOM && !watch && !woken(&chooser));
        CHECK(after.bytes == baseline.bytes && after.blocks == baseline.blocks);
    }
    CHECK(watch && !woken(&chooser));
    xrt_channel_select_watch_drop(watch);
    CHECK(!woken(&chooser));
    watch = NULL;
    OK(xrt_channel_select_park(&chooser.scheduler, s, NULL, &watch));
    const int64_t message = 17;
    int64_t received = 0;
    XrtChannelResult result;
    OK(xrt_channel_try_send(b.sender, element, &message, &result));
    CHECK(result == XRT_CHANNEL_SENT && woken(&chooser));
    const uint64_t epoch = chooser.scheduler.root_epoch;
    OK(xrt_channel_close(a.sender)); /* two queues changed before the continuation runs */
    CHECK(woken(&chooser) && chooser.scheduler.root_epoch == epoch);
    xrt_channel_select_watch_drop(watch);
    watch = NULL;
    OK(xrt_channel_select_park(&chooser.scheduler, s, NULL, &watch)); /* already ready before registration */
    CHECK(woken(&chooser));
    xrt_channel_select_watch_drop(watch);
    OK(xrt_channel_select_poll(s, 1, false, &winner));
    CHECK(winner.arm == 2 && winner.result == XRT_CHANNEL_VALUE);
    OK(xrt_channel_select_take(s, element, &received)); CHECK(received == message);
    xrt_channel_select_drop(s);
    parker_done(&chooser);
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
        Parker chooser;
        parker_init(&chooser, types);
        XrtChannelSelectWatch *watch = NULL;
        XrtBillingStats before = xrt_billing_owner_stats(types->billing);
        for (size_t n = 0; n < 8; ++n) {
            xrt_billing_owner_fail_after(types->billing, n);
            XrtManagedStatus status = xrt_channel_select_park(&chooser.scheduler, a, NULL, &watch);
            xrt_billing_owner_fail_after(types->billing, SIZE_MAX);
            if (status == XRT_MANAGED_OK) break;
            XrtBillingStats after = xrt_billing_owner_stats(types->billing);
            CHECK(status == XRT_MANAGED_OOM && !watch && !woken(&chooser));
            CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
        }
        CHECK(watch && !woken(&chooser));
        OK(xrt_channel_select_poll(a, seed, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_PENDING && !woken(&chooser)); /* cannot satisfy itself */
        XrtChannelArm sending = {XRT_CHANNEL_ARM_SEND, p.sender, element, &message};
        OK(xrt_channel_select_new(types->billing, &sending, 1, XRT_CHANNEL_WAIT, &b));
        OK(xrt_channel_select_poll(b, seed, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == 0 && winner.result == XRT_CHANNEL_SENT);
        CHECK(woken(&chooser));
        XrtChannelResult result;
        OK(xrt_channel_try_recv(p.receiver, element, &received, &result));
        CHECK(result == XRT_CHANNEL_EMPTY); /* the losing send offer was already withdrawn */
        xrt_channel_select_drop(b);
        xrt_channel_select_watch_drop(watch);
        OK(xrt_channel_select_poll(a, seed, false, &winner));
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && (winner.arm == 1 || winner.arm == 2));
        chosen |= 1u << winner.arm;
        OK(xrt_channel_select_take(a, element, &received)); CHECK(received == message);
        xrt_channel_select_drop(a);
        xrt_managed_drop(p.receiver); xrt_managed_drop(p.sender);
        parker_done(&chooser);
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
    Parker chooser;
    parker_init(&chooser, types);
    XrtChannelDeadline *deadline = NULL;
    OK(xrt_channel_deadline_new(&chooser.scheduler, 3600000, &deadline));
    XrtChannelSelectWatch *watch = NULL;
    OK(xrt_channel_select_park(&chooser.scheduler, s, deadline, &watch));
    XrtChannelResult result;
    if (expire) {
        OK(xrt_channel_select_poll(s, 0, true, &winner)); CHECK(winner.choice == XRT_CHANNEL_TIMEOUT);
        OK(xrt_channel_try_recv(p.receiver, element, &received, &result)); CHECK(result == XRT_CHANNEL_EMPTY);
        CHECK(!woken(&chooser));
    } else {
        OK(xrt_channel_try_recv(p.receiver, element, &received, &result)); CHECK(result == XRT_CHANNEL_VALUE && received == value);
        CHECK(woken(&chooser));
        OK(xrt_channel_select_poll(s, 0, true, &winner));
        CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.result == XRT_CHANNEL_SENT);
    }
    xrt_channel_select_watch_drop(watch);
    xrt_channel_deadline_drop(deadline);
    xrt_channel_select_drop(s);
    parker_done(&chooser);
    xrt_managed_drop(p.receiver); xrt_managed_drop(p.sender);
}

void channel_wait_cases(const XrtChannelTypes *types, XrtValuePlan *element) {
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
