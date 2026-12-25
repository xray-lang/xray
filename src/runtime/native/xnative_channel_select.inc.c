/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
typedef struct OwnedArm {
    ChannelEndpoint *endpoint;
    XrtChannelArmKind kind;
    void *value;
    bool initialized;
    /* A one-word payload, an i64 or a String reference, lives here. */
    int64_t word;
} OwnedArm;

typedef enum SelectionPhase {
    SELECT_OPEN, SELECT_CLAIMED, SELECT_FOREIGN, SELECT_DONE
} SelectionPhase;

struct XrtChannelSelection {
    XrtBillingOwner *billing;
    size_t bytes;
    uint32_t count, unique, received;
    XrtChannelFallback fallback;
    _Atomic(unsigned) references;
    _Atomic(SelectionPhase) phase;
    uint64_t entropy;
    XrtChannelWinner foreign_winner;
    /* The owner's own winner while its budget yield is parked. */
    XrtChannelWinner decided;
    bool polled;
};

_Static_assert(sizeof(XrtChannelSelection) % alignof(OwnedArm) == 0, "selection tail aligns owned arms");
_Static_assert(sizeof(OwnedArm) % alignof(ChannelEndpoint *) == 0, "arm tail aligns the queue order");
static OwnedArm *selection_arms(XrtChannelSelection *selection) {
    return (OwnedArm *)(selection + 1);
}
static ChannelEndpoint **selection_order(XrtChannelSelection *selection) {
    return (ChannelEndpoint **)(selection_arms(selection) + selection->count);
}
static void selection_lock(XrtChannelSelection *s) {
    ChannelEndpoint **order = selection_order(s);
    for (uint32_t i = 0; i < s->unique; ++i) channel_lock(order[i]->queue);
}
static void selection_unlock(XrtChannelSelection *s) {
    ChannelEndpoint **order = selection_order(s);
    for (uint32_t i = s->unique; i; --i) channel_unlock(order[i - 1]->queue);
}
static SelectionPhase selection_phase(const XrtChannelSelection *s) {
    return atomic_load_explicit(&s->phase, memory_order_acquire);
}
static int queue_order(const void *left, const void *right) {
    uintptr_t a = (uintptr_t)(*(ChannelEndpoint *const *)left)->queue;
    uintptr_t b = (uintptr_t)(*(ChannelEndpoint *const *)right)->queue;
    return (a > b) - (a < b);
}

static bool selection_retain(XrtChannelSelection *s) {
    unsigned refs = atomic_load_explicit(&s->references, memory_order_relaxed);
    do {
        if (refs == UINT_MAX) return false;
    } while (!atomic_compare_exchange_weak_explicit(&s->references, &refs, refs + 1,
        memory_order_relaxed, memory_order_relaxed));
    return true;
}

XR_FUNC void xrt_channel_select_drop(XrtChannelSelection *selection) {
    if (!selection || atomic_fetch_sub_explicit(&selection->references, 1, memory_order_acq_rel) != 1) return;
    for (uint32_t i = 0; i < selection->count; ++i) {
        OwnedArm *arm = selection_arms(selection) + i;
        if (!arm->endpoint) continue;
        ChannelQueue *q = arm->endpoint->queue;
        if (arm->value) {
            if (arm->initialized) xrt_value_drop(q->element, arm->value);
            if (arm->value != &arm->word)
                xrt_managed_metadata_free_aligned(selection->billing, arm->value, q->stride, q->alignment);
        }
        xrt_managed_drop(&arm->endpoint->header);
    }
    XrtBillingOwner *billing = selection->billing;
    xrt_managed_metadata_free(billing, selection, selection->bytes);
    xrt_billing_owner_drop(billing);
}

static XrtManagedStatus selection_arm_prepare(XrtChannelSelection *s, const XrtChannelArm *input, uint32_t i) {
    ChannelEndpoint *end = channel_endpoint(input->endpoint);
    XRT_PROVEN(end && input->kind >= XRT_CHANNEL_ARM_RECEIVE && input->kind <= XRT_CHANNEL_ARM_CLOSED &&
        (input->kind == XRT_CHANNEL_ARM_CLOSED || end->sender == (input->kind == XRT_CHANNEL_ARM_SEND)) &&
        input->element == end->queue->element && (input->kind != XRT_CHANNEL_ARM_SEND ? !input->message :
            !end->queue->stride || input->message),
        "a select arm matches its endpoint's direction, element plan and message");
    XrtManagedStatus shared = endpoint_share(end);
    if (shared != XRT_MANAGED_OK) return shared;
    if (!xrt_managed_retain(&end->header)) return XRT_MANAGED_REFCOUNT;
    OwnedArm *arm = selection_arms(s) + i;
    arm->endpoint = end;
    arm->kind = input->kind;
    ChannelQueue *q = end->queue;
    selection_order(s)[i] = end;
    if (input->kind == XRT_CHANNEL_ARM_CLOSED || !q->stride) return XRT_MANAGED_OK;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (q->stride <= sizeof(arm->word) && q->alignment <= alignof(int64_t)) arm->value = &arm->word;
    else status = xrt_managed_metadata_allocate_aligned(s->billing, q->stride, q->alignment, &arm->value);
    if (status != XRT_MANAGED_OK) return status;
    memset(arm->value, 0, q->stride);
    if (end->sender) {
        status = xrt_value_copy_empty(q->element, input->message, arm->value);
        arm->initialized = status == XRT_MANAGED_OK;
    }
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_select_new(XrtBillingOwner *billing, const XrtChannelArm *inputs,
    uint32_t count, XrtChannelFallback fallback, XrtChannelSelection **empty) {
    XRT_PROVEN(billing && inputs && empty && !*empty && count && count < 65536 &&
        fallback >= XRT_CHANNEL_WAIT && fallback <= XRT_CHANNEL_AFTER,
        "a select has its arms, within the compiled arm limit, and a declared fallback");
    size_t bytes = sizeof(XrtChannelSelection) + (sizeof(OwnedArm) + sizeof(ChannelEndpoint *)) * count;
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, bytes, &block);
    if (status != XRT_MANAGED_OK) {
        xrt_billing_owner_drop(billing);
        return status;
    }
    memset(block, 0, bytes);
    XrtChannelSelection *s = block;
    atomic_init(&s->references, 1);
    atomic_init(&s->phase, SELECT_OPEN);
    s->billing = billing; s->bytes = bytes; s->count = count; s->received = UINT32_MAX; s->fallback = fallback;
    for (uint32_t i = 0; i < count; ++i) {
        status = selection_arm_prepare(s, inputs + i, i);
        if (status != XRT_MANAGED_OK) {
            xrt_channel_select_drop(s);
            return status;
        }
    }
    XrtManagedPublication publication = {.billing=billing};
    for (uint32_t i = 0; i < count; ++i) {
        OwnedArm *arm = selection_arms(s) + i;
        ChannelQueue *q = arm->endpoint->queue;
        if (!arm->initialized || q->element_kind == XRT_VALUE_I64) continue;
        status = xrt_value_prepare_publication(q->element, arm->value, &publication);
        if (status != XRT_MANAGED_OK) {
            xrt_managed_publication_discard(&publication);
            xrt_channel_select_drop(s);
            return status;
        }
    }
    status = xrt_managed_publication_commit(&publication);
    if (status != XRT_MANAGED_OK) {
        xrt_channel_select_drop(s);
        return status;
    }
    ChannelEndpoint **order = selection_order(s);
    qsort(order, count, sizeof(*order), queue_order);
    for (uint32_t i = 0; i < count; ++i)
        if (!s->unique || order[s->unique - 1]->queue != order[i]->queue) order[s->unique++] = order[i];
    *empty = s;
    return XRT_MANAGED_OK;
}

/* A closed channel takes no message, so only its closed arm is ready. For a
 * receiver that is once the messages it still holds are read. */
typedef enum ArmReadiness { ARM_WAITING, ARM_READY, ARM_IMPOSSIBLE } ArmReadiness;
static ArmReadiness arm_readiness(const OwnedArm *arm, XrtChannelSelection *exclude) {
    ChannelQueue *q = arm->endpoint->queue;
    bool closed = q->sender_closed || q->receiver_closed;
    if (arm->kind == XRT_CHANNEL_ARM_SEND)
        return closed ? ARM_IMPOSSIBLE : channel_peer(&q->receivers, exclude, false) ||
            q->ring.count < q->ring.capacity ? ARM_READY : ARM_WAITING;
    if (arm->kind == XRT_CHANNEL_ARM_CLOSED)
        return closed && (arm->endpoint->sender || !q->ring.count) ? ARM_READY : ARM_WAITING;
    return q->ring.count || channel_peer(&q->senders, exclude, false) ? ARM_READY : closed ? ARM_IMPOSSIBLE : ARM_WAITING;
}

/* A peer holds one of these same queue locks until it has resolved its claim. */
static SelectionPhase selection_consume_foreign_locked(XrtChannelSelection *s, XrtChannelWinner *winner) {
    SelectionPhase phase = selection_phase(s);
    XR_CHECK(phase != SELECT_CLAIMED, "all select queues are locked");
    if (phase == SELECT_FOREIGN) {
        *winner = s->foreign_winner;
        atomic_store_explicit(&s->phase, SELECT_DONE, memory_order_release);
    }
    return phase;
}

XR_FUNC XrtManagedStatus xrt_channel_select_poll(XrtChannelSelection *s, uint64_t entropy,
    bool due, XrtChannelWinner *winner) {
    XRT_PROVEN(s && winner && (!due || s->fallback == XRT_CHANNEL_AFTER), "only a timed select comes due");
    selection_lock(s);
    SelectionPhase phase = selection_consume_foreign_locked(s, winner);
    if (phase != SELECT_OPEN) {
        selection_unlock(s);
        XRT_PROVEN(phase == SELECT_FOREIGN, "a finished select is not polled again");
        return XRT_MANAGED_OK;
    }
    s->entropy = entropy;
    s->polled = true;
    XrtChannelWait *notify = NULL;
    uint64_t ready = 0;
    bool possible = false;
    for (uint32_t i = 0; i < s->count; ++i) {
        ArmReadiness state = arm_readiness(selection_arms(s) + i, s);
        if (state == ARM_READY) ++ready;
        if (state != ARM_IMPOSSIBLE) possible = true;
    }
    uint64_t total = ready + due;
    XrtChannelWinner current = {.choice = XRT_CHANNEL_PENDING, .arm = UINT32_MAX};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (total && entropy < (UINT64_C(0) - total) % total) {
        current.choice = XRT_CHANNEL_REROLL;
    } else if (total) {
        uint64_t pick = entropy % total;
        if (pick == ready) {
            current.choice = XRT_CHANNEL_TIMEOUT;
        } else for (uint32_t i = 0; i < s->count; ++i) {
            OwnedArm *arm = selection_arms(s) + i;
            if (arm_readiness(arm, s) != ARM_READY || pick--) continue;
            current.choice = XRT_CHANNEL_SELECTED;
            current.arm = i;
            ChannelQueue *q = arm->endpoint->queue;
            switch (arm->kind) {
            case XRT_CHANNEL_ARM_RECEIVE:
                status = channel_recv_locked(q, arm->value, &current.result, &notify, s);
                if (status == XRT_MANAGED_OK && current.result == XRT_CHANNEL_VALUE) {
                    arm->initialized = true; s->received = i;
                } else if (status == XRT_MANAGED_OK) current.choice = XRT_CHANNEL_REROLL;
                break;
            case XRT_CHANNEL_ARM_SEND:
                status = channel_send_locked(q, arm->value, &current.result, &notify, s, NULL, false);
                if (status == XRT_MANAGED_OK && current.result == XRT_CHANNEL_FULL) current.choice = XRT_CHANNEL_REROLL;
                break;
            case XRT_CHANNEL_ARM_CLOSED:
                current.result = XRT_CHANNEL_CLOSED;
                break;
            }
            break;
        }
    } else if (s->fallback == XRT_CHANNEL_OTHERWISE) {
        current.choice = XRT_CHANNEL_DEFAULT;
    } else if (!possible && s->fallback == XRT_CHANNEL_WAIT) {
        current.choice = XRT_CHANNEL_IMPOSSIBLE;
    }
    if (status == XRT_MANAGED_OK) {
        if (current.choice != XRT_CHANNEL_PENDING && current.choice != XRT_CHANNEL_REROLL)
            atomic_store_explicit(&s->phase, SELECT_DONE, memory_order_release);
        *winner = current;
    }
    selection_unlock(s);
    wait_notify(notify);
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_select_deadline(XrtChannelSelection *s, uint64_t entropy,
    XrtChannelDeadlineState state, XrtChannelWinner *winner) {
    XRT_PROVEN(s && winner && s->fallback == XRT_CHANNEL_AFTER, "only a timed select has a deadline");
    if (state == XRT_CHANNEL_DEADLINE_WAITING || state == XRT_CHANNEL_DEADLINE_DUE)
        return xrt_channel_select_poll(s, entropy, state == XRT_CHANNEL_DEADLINE_DUE, winner);
    XRT_PROVEN(state == XRT_CHANNEL_DEADLINE_CANCELLED || state == XRT_CHANNEL_DEADLINE_BAD_CLOCK,
        "a deadline reports a declared state");
    selection_lock(s);
    SelectionPhase phase = selection_consume_foreign_locked(s, winner);
    if (phase == SELECT_OPEN) {
        *winner = (XrtChannelWinner){.choice = state == XRT_CHANNEL_DEADLINE_BAD_CLOCK ?
            XRT_CHANNEL_CLOCK_FAILED : XRT_CHANNEL_STOPPED, .arm = UINT32_MAX,
            .result = state == XRT_CHANNEL_DEADLINE_BAD_CLOCK ? XRT_CHANNEL_BAD_CLOCK : XRT_CHANNEL_CANCELLED};
        atomic_store_explicit(&s->phase, SELECT_DONE, memory_order_release);
    }
    selection_unlock(s);
    XRT_PROVEN(phase != SELECT_DONE, "a finished select is not stopped again");
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_channel_select_take(XrtChannelSelection *s, const XrtValuePlan *plan, void *empty) {
    XRT_PROVEN(s && selection_phase(s) == SELECT_DONE && s->received != UINT32_MAX,
        "a finished select's received value is taken");
    OwnedArm *arm = selection_arms(s) + s->received;
    ChannelQueue *q = arm->endpoint->queue;
    XRT_PROVEN(q->element == plan && arm->initialized && (!q->stride || empty),
        "the received value is taken once with its element plan");
    XrtManagedStatus status = q->stride ? xrt_value_move_empty(plan, arm->value, empty) : XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK) { arm->initialized = false; s->received = UINT32_MAX; }
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_select_outcome(XrtChannelSelection *s,
    XrtChannelWinner winner, XrtChannelArmKind *kind, XrtChannelI64SelectResult *received) {
    XRT_PROVEN(s && selection_phase(s) == SELECT_DONE && kind && received &&
        winner.choice == XRT_CHANNEL_SELECTED && winner.arm < s->count,
        "an outcome reads the selected arm of a finished select");
    OwnedArm *arm = selection_arms(s) + winner.arm;
    *kind = arm->kind;
    if (arm->kind != XRT_CHANNEL_ARM_RECEIVE) return XRT_MANAGED_OK;
    XRT_PROVEN(s->received == winner.arm && winner.result == XRT_CHANNEL_VALUE,
        "a selected receive arm delivered its value");
    if (arm->endpoint->queue->element_kind == XRT_VALUE_I64)
        return xrt_channel_select_take(s, arm->endpoint->queue->element, &received->value);
    const XrtValuePlan *plan = xrt_channel_endpoint_owner_plan(&arm->endpoint->header, false);
    return xrt_channel_select_take(s, plan, &received->owner);
}

XR_FUNC bool xrt_channel_select_stream_failure(XrtChannelSelection *s, XrtChannelWinner winner,
    XrtExecutionFailure *empty, bool *copied) {
    if (!s || selection_phase(s) != SELECT_DONE || winner.choice != XRT_CHANNEL_SELECTED || winner.arm >= s->count)
        return false;
    OwnedArm *arm = selection_arms(s) + winner.arm;
    return arm->kind == XRT_CHANNEL_ARM_CLOSED && !arm->endpoint->sender &&
        channel_stream_failure(arm->endpoint->queue, empty, copied);
}

/* A watch is one wait of a selection. A callback watch wakes through its
 * wake; a parked watch belongs to the running task or the root, takes its
 * blocks from the scheduler's processor caches and unparks its parker, which
 * it names in park, armed before any node is linked. */
struct XrtChannelSelectWatch {
    XrtBillingOwner *billing;
    XrtScheduler *scheduler;
    XrtTaskPark park;
    XrtChannelDeadline *deadline;
    XrtChannelWake wake;
    XrtChannelSelection *selection;
    size_t bytes;
    uint32_t count;
    _Atomic(unsigned) refs;
    _Atomic(bool) fired, claimed;
};
_Static_assert(sizeof(XrtChannelSelectWatch) % alignof(XrtChannelWait *) == 0, "watch tail aligns registration pointers");
static XrtChannelWait **watch_nodes(XrtChannelSelectWatch *watch) {
    return (XrtChannelWait **)(watch + 1);
}
static void watch_release(void *context) {
    XrtChannelSelectWatch *watch = context;
    if (atomic_fetch_sub_explicit(&watch->refs, 1, memory_order_acq_rel) != 1) return;
    XrtChannelSelection *selection = watch->selection;
    if (watch->scheduler) {
        xrt_sched_meta_free(watch->scheduler, watch, watch->bytes);
    } else {
        XrtBillingOwner *billing = watch->billing;
        if (watch->wake.lease.drop) watch->wake.lease.drop(watch->wake.lease.context);
        xrt_managed_metadata_free(billing, watch, watch->bytes);
        xrt_billing_owner_drop(billing);
    }
    xrt_channel_select_drop(selection);
}
/* The first fire wakes the owner; every later one changes nothing. */
static void watch_fire(void *context) {
    XrtChannelSelectWatch *watch = context;
    if (atomic_exchange_explicit(&watch->fired, true, memory_order_acq_rel)) return;
    if (watch->scheduler) xrt_sched_unpark(watch->scheduler, watch->park);
    else if (watch->wake.ready) watch->wake.ready(watch->wake.lease.context);
}

static bool watch_eligible(const XrtChannelSelectWatch *watch) {
    return !atomic_load_explicit(&watch->fired, memory_order_acquire) &&
        !atomic_load_explicit(&watch->claimed, memory_order_acquire);
}

/* Different queues can offer the same selection at the same time. Claim at
 * the selection before writing any arm, even if each offer has its own watch. */
static XrtChannelWait *channel_peer(ChannelWaitList *list, XrtChannelSelection *exclude, bool claim) {
    for (XrtChannelWait *peer = list->head; peer; peer = peer->next) {
        XrtChannelSelectWatch *watch = peer->offer;
        if (!watch) return peer;
        XrtChannelSelection *s = watch->selection;
        if (s == exclude || selection_phase(s) != SELECT_OPEN || !watch_eligible(watch)) continue;
        if (!claim) return peer;
        SelectionPhase expected = SELECT_OPEN;
        if (!atomic_compare_exchange_strong_explicit(&s->phase, &expected, SELECT_CLAIMED,
                memory_order_acq_rel, memory_order_acquire)) continue;
        if (watch_eligible(watch)) {
            atomic_store_explicit(&watch->claimed, true, memory_order_release);
            return peer;
        }
        atomic_store_explicit(&s->phase, SELECT_OPEN, memory_order_release);
    }
    return NULL;
}
static void offer_delivery(XrtChannelWait *peer, XrtChannelResult result) {
    XrtChannelSelection *s = peer->offer->selection;
    OwnedArm *arm = selection_arms(s) + peer->ordinal;
    arm->initialized = result == XRT_CHANNEL_VALUE;
    if (arm->initialized) s->received = peer->ordinal;
    s->foreign_winner = (XrtChannelWinner){XRT_CHANNEL_SELECTED, peer->ordinal, result};
    atomic_store_explicit(&s->phase, SELECT_FOREIGN, memory_order_release);
}
static void offer_reject(XrtChannelWait *peer) {
    atomic_store_explicit(&peer->offer->selection->phase, SELECT_OPEN, memory_order_release);
}
/* ---- a select's deadline ------------------------------------------ */

/* Owned by one select. The notification runs on whichever thread advances
 * the wheel: it records the outcome, wakes the watch subscribed at that
 * moment, and stores done as its last touch. The guard orders a
 * subscription against the notification. */
struct XrtChannelDeadline {
    XrtScheduler *scheduler;
    XrtTimerEntry timer;
    uint64_t generation;
    _Atomic(unsigned) state;
    xr_lock_t guard;
    _Atomic(bool) done;
    XrtChannelSelectWatch *subscriber;
    /* The owner's: no notification is still to come. */
    bool stopped;
};
static void deadline_lock(XrtChannelDeadline *d) {
    xr_lock_acquire(&d->guard);
}
static void deadline_unlock(XrtChannelDeadline *d) {
    xr_lock_release(&d->guard);
}
static void deadline_notify(void *context, XrtTimerEvent event) {
    XrtChannelDeadline *d = context;
    atomic_store_explicit(&d->state, event == XRT_TIMER_DUE ? XRT_CHANNEL_DEADLINE_DUE :
        event == XRT_TIMER_CLOCK_FAILED ? XRT_CHANNEL_DEADLINE_BAD_CLOCK : XRT_CHANNEL_DEADLINE_CANCELLED,
        memory_order_release);
    deadline_lock(d);
    /* The owner unsubscribes before it lets its watch go. */
    XrtChannelSelectWatch *watch = d->subscriber;
    if (watch) atomic_fetch_add_explicit(&watch->refs, 1, memory_order_relaxed);
    deadline_unlock(d);
    if (watch) {
        watch_fire(watch);
        watch_release(watch);
    }
    atomic_store_explicit(&d->done, true, memory_order_release);
}
/* True when the deadline has already decided: the watch fires itself. */
static bool deadline_subscribe(XrtChannelDeadline *d, XrtChannelSelectWatch *watch) {
    deadline_lock(d);
    d->subscriber = watch;
    deadline_unlock(d);
    return atomic_load_explicit(&d->state, memory_order_acquire) != XRT_CHANNEL_DEADLINE_WAITING;
}
static void deadline_unsubscribe(XrtChannelDeadline *d, XrtChannelSelectWatch *watch) {
    deadline_lock(d);
    if (d->subscriber == watch) d->subscriber = NULL;
    deadline_unlock(d);
}
/* Unlinks the timer, or, when a run took it, lets its notification finish. */
static void deadline_stop(XrtChannelDeadline *d) {
    if (d->stopped) return;
    d->stopped = true;
    if (xrt_sched_timer_cancel(&d->timer, d->generation)) return;
    while (!atomic_load_explicit(&d->done, memory_order_acquire)) XR_CPU_PAUSE();
}
XR_FUNC XrtManagedStatus xrt_channel_deadline_new(XrtScheduler *s, int64_t ms, XrtChannelDeadline **empty) {
    XRT_PROVEN(s && !s->disposing && s->values && empty && !*empty,
        "a select deadline is made on a live scheduler into an empty output");
    ms = xrt_timer_delay(ms);
    XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
    void *block = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_sched_meta_allocate(s, sizeof(XrtChannelDeadline), &block);
    if (status != XRT_MANAGED_OK) return status;
    XrtChannelDeadline *d = block;
    *d = (XrtChannelDeadline){.scheduler=s};
    atomic_init(&d->state, XRT_CHANNEL_DEADLINE_WAITING);
    xr_lock_init(&d->guard);
    atomic_init(&d->done, false);
    status = xrt_sched_timer_arm_wake(s, &d->timer, ms, deadline_notify, d, &d->generation);
    if (status != XRT_MANAGED_OK) {
        xrt_sched_meta_free(s, d, sizeof(*d));
        return status;
    }
    *empty = d;
    return XRT_MANAGED_OK;
}
XR_FUNC void xrt_channel_deadline_drop(XrtChannelDeadline *d) {
    if (!d) return;
    XR_CHECK(!d->subscriber, "a deadline outlives the watches subscribed to it");
    deadline_stop(d);
    xrt_sched_meta_free(d->scheduler, d, sizeof(*d));
}
XR_FUNC XrtManagedStatus xrt_channel_select_poll_until(XrtChannelSelection *selection,
    XrtChannelDeadline *d, uint64_t entropy, XrtChannelWinner *winner) {
    XRT_PROVEN(d && !d->subscriber, "a deadline has one subscriber");
    if (!d->stopped) xrt_sched_timer_refresh(d->scheduler, &d->timer);
    XrtManagedStatus status = xrt_channel_select_deadline(selection, entropy,
        (XrtChannelDeadlineState)atomic_load_explicit(&d->state, memory_order_acquire), winner);
    if (status == XRT_MANAGED_OK && winner->choice != XRT_CHANNEL_PENDING && winner->choice != XRT_CHANNEL_REROLL)
        deadline_stop(d);
    return status;
}

/* ---- waiting ------------------------------------------------------- */

/* The watch and one node per queue to watch and per rendezvous offer, all
 * unlinked. A parked watch's blocks come from the scheduler's caches. */
static XrtManagedStatus watch_make(XrtChannelSelection *s, XrtScheduler *cache, XrtChannelWake wake,
    XrtChannelSelectWatch **empty) {
    uint32_t offers = 0;
    for (uint32_t i = 0; i < s->count; ++i) {
        OwnedArm *arm = selection_arms(s) + i;
        if (!arm->endpoint->queue->capacity && arm->kind != XRT_CHANNEL_ARM_CLOSED) ++offers;
    }
    size_t bytes = sizeof(XrtChannelSelectWatch) + sizeof(XrtChannelWait *) * (s->unique + offers);
    if (!cache && !xrt_billing_owner_retain(s->billing)) return XRT_MANAGED_REFCOUNT;
    void *block = NULL;
    XrtManagedStatus status = cache ? xrt_sched_meta_allocate(cache, bytes, &block) :
        xrt_managed_metadata_allocate(s->billing, bytes, &block);
    if (status == XRT_MANAGED_OK && !selection_retain(s)) {
        if (cache) xrt_sched_meta_free(cache, block, bytes);
        else xrt_managed_metadata_free(s->billing, block, bytes);
        status = XRT_MANAGED_REFCOUNT;
    }
    if (status != XRT_MANAGED_OK) {
        if (!cache) xrt_billing_owner_drop(s->billing);
        return status;
    }
    XrtChannelSelectWatch *watch = block;
    *watch = (XrtChannelSelectWatch){.billing=s->billing, .scheduler=cache, .bytes=bytes, .selection=s};
    atomic_init(&watch->refs, 1);
    atomic_init(&watch->fired, false);
    atomic_init(&watch->claimed, false);
    if (wake.lease.retain && !wake.lease.retain(wake.lease.context)) {
        watch_release(watch);
        return XRT_MANAGED_REFCOUNT;
    }
    watch->wake = wake;
    for (uint32_t i = 0; i < s->unique + s->count; ++i) {
        OwnedArm *arm = i >= s->unique ? selection_arms(s) + (i - s->unique) : NULL;
        if (arm && (arm->endpoint->queue->capacity || arm->kind == XRT_CHANNEL_ARM_CLOSED)) continue;
        ChannelEndpoint *end = arm ? arm->endpoint : selection_order(s)[i];
        void *node = NULL;
        status = cache ? xrt_sched_meta_allocate(cache, sizeof(XrtChannelWait), &node) :
            xrt_managed_metadata_allocate(end->queue->billing, sizeof(XrtChannelWait), &node);
        if (status != XRT_MANAGED_OK) break;
        if (!xrt_managed_retain(&end->header)) {
            if (cache) xrt_sched_meta_free(cache, node, sizeof(XrtChannelWait));
            else xrt_managed_metadata_free(end->queue->billing, node, sizeof(XrtChannelWait));
            status = XRT_MANAGED_REFCOUNT; break;
        }
        XrtChannelWait *w = node;
        *w = (XrtChannelWait){.endpoint=end, .watching=!arm, .cache=cache,
            .wake={.ready=watch_fire, .context=watch, .drop=watch_release}};
        if (arm) {
            w->offer = watch; w->ordinal = i - s->unique; w->value = arm->value;
        }
        atomic_init(&w->refs, 1);
        atomic_fetch_add_explicit(&watch->refs, 1, memory_order_relaxed);
        watch_nodes(watch)[watch->count++] = w;
    }
    if (status != XRT_MANAGED_OK) {
        xrt_channel_select_watch_drop(watch);
        return status;
    }

    /* A pending selection's duplicate arms still compete independently.
     * Shuffle its offers before registration so aliases gain no source-order preference. */
    uint64_t seed = s->entropy;
    for (uint32_t n = offers; n > 1; --n) {
        uint64_t draw;
        do {
            seed += UINT64_C(0x9e3779b97f4a7c15);
            draw = xr_hash_core_mix_u64(seed);
        } while (draw < (UINT64_C(0) - n) % n);
        XrtChannelWait **offered = watch_nodes(watch) + s->unique;
        uint32_t pick = (uint32_t)(draw % n);
        XrtChannelWait *swap = offered[n-1]; offered[n-1] = offered[pick]; offered[pick] = swap;
    }
    *empty = watch;
    return XRT_MANAGED_OK;
}

/* Links every node unless the selection may already be decided, which
 * returns true and links nothing: the owner fires the watch. */
static bool watch_link(XrtChannelSelectWatch *watch, bool expired) {
    XrtChannelSelection *s = watch->selection;
    selection_lock(s);
    bool ready = selection_phase(s) != SELECT_OPEN || expired || s->fallback == XRT_CHANNEL_OTHERWISE;
    if (!ready) {
        bool possible = false;
        for (uint32_t i = 0; i < s->count; ++i) {
            ArmReadiness state = arm_readiness(selection_arms(s) + i, s);
            if (state == ARM_READY) ready = true;
            if (state != ARM_IMPOSSIBLE) possible = true;
        }
        ready |= !possible && s->fallback == XRT_CHANNEL_WAIT;
    }
    if (!ready) for (uint32_t i = 0; i < watch->count; ++i) {
        XrtChannelWait *w = watch_nodes(watch)[i];
        ChannelQueue *q = w->endpoint->queue;
        ChannelWaitList *list = w->watching ? &q->watchers : w->endpoint->sender ? &q->senders : &q->receivers;
        atomic_fetch_add_explicit(&w->refs, 1, memory_order_relaxed);
        w->state = WAIT_LINKED; w->prev = list->tail;
        if (list->tail) list->tail->next = w; else list->head = w;
        list->tail = w;
    }
    selection_unlock(s);
    return ready;
}

XR_FUNC void xrt_channel_select_watch_drop(XrtChannelSelectWatch *watch) {
    if (!watch) return;
    if (watch->deadline) deadline_unsubscribe(watch->deadline, watch);
    atomic_store_explicit(&watch->fired, true, memory_order_release);
    for (uint32_t i = 0; i < watch->count; ++i) xrt_channel_wait_drop(watch_nodes(watch)[i]);
    watch_release(watch);
}

/* The queue locks wait out a claim in flight; with no offer linked, the
 * phase cannot change again until the owner polls. */
XR_FUNC bool xrt_channel_select_committed(XrtChannelSelection *s) {
    XR_CHECK(s, "a selection is required");
    selection_lock(s);
    bool committed = selection_phase(s) != SELECT_OPEN;
    selection_unlock(s);
    return committed;
}

XR_FUNC XrtManagedStatus xrt_channel_select_watch(XrtChannelSelection *s, XrtChannelWake wake,
    XrtChannelSelectWatch **empty) {
    XRT_PROVEN(s && selection_phase(s) != SELECT_DONE && s->polled && empty && !*empty && wake.ready &&
        (wake.lease.retain != NULL) == (wake.lease.drop != NULL),
        "a polled open select is watched once with a complete wakeup");
    XrtChannelSelectWatch *watch = NULL;
    XrtManagedStatus status = watch_make(s, NULL, wake, &watch);
    if (status != XRT_MANAGED_OK) return status;
    bool ready = watch_link(watch, false);
    *empty = watch;
    if (ready) watch_fire(watch);
    return XRT_MANAGED_OK;
}

/* Under the scheduler lock, for a cancellation of the parked owner. With
 * every queue of the selection locked no claim is in flight. When a peer
 * committed an arm, its notification wakes the owner, which resumes with
 * that arm and sees the cancellation at its next checkpoint. Otherwise the
 * watch fires here, so no peer can claim it any more, and the owner
 * resumes to its cancellation. */
static bool select_revoke(void *context) {
    XrtChannelSelectWatch *watch = context;
    XrtChannelSelection *s = watch->selection;
    selection_lock(s);
    bool revoked = selection_phase(s) == SELECT_OPEN &&
        !atomic_exchange_explicit(&watch->fired, true, memory_order_acq_rel);
    selection_unlock(s);
    if (revoked) xrt_sched_unpark(watch->scheduler, watch->park);
    return revoked;
}

/* The select is decided and its wakeup due, so nothing is left to revoke. */
static bool select_decided_revoke(void *context) {
    (void)context;
    return false;
}
XR_FUNC bool xrt_channel_select_yield(XrtScheduler *sched, XrtChannelSelection *s, XrtChannelWinner winner) {
    XrtTask *t = xrt_task_current(sched);
    if (!t || s->fallback == XRT_CHANNEL_OTHERWISE || --t->budget) return false;
    t->budget = XRT_TASK_BUDGET;
    XrtTaskPark park = {0};
    if (sched->disposing || xrt_sched_park_arm(sched, select_decided_revoke, s, &park) != XRT_MANAGED_OK) return false;
    s->decided = winner;
    t->yielded = true;
    xrt_sched_unpark(sched, park);
    return true;
}
XR_FUNC XrtChannelWinner xrt_channel_select_decided(const XrtChannelSelection *s) { return s->decided; }

XR_FUNC XrtTaskWait xrt_channel_park_wait(XrtParkRevoke revoke, const void *context, uint32_t *origin) {
    *origin = 0;
    if (revoke == held_revoke) {
        const ChannelHeld *h = context;
        if (h->wait.endpoint) *origin = h->wait.endpoint->queue->origin;
        return h->wait.sending ? XRT_WAIT_SEND : XRT_WAIT_RECEIVE;
    }
    return revoke == select_revoke || revoke == select_decided_revoke ? XRT_WAIT_SELECT : XRT_WAIT_PARKED;
}

XR_FUNC XrtManagedStatus xrt_channel_select_park(XrtScheduler *sched, XrtChannelSelection *s,
    XrtChannelDeadline *deadline, XrtChannelSelectWatch **empty) {
    XRT_PROVEN(sched && !sched->disposing && s && selection_phase(s) != SELECT_DONE && s->polled && empty && !*empty &&
        (deadline != NULL) == (s->fallback == XRT_CHANNEL_AFTER) &&
        (!deadline || (deadline->scheduler == sched && !deadline->subscriber)),
        "a polled open select parks once on a live scheduler with its own deadline");
    /* A deadline that passed since the poll decides now, before any offer
     * could commit an arm after it. */
    bool expired = false;
    if (deadline) {
        if (!deadline->stopped) xrt_sched_timer_refresh(sched, &deadline->timer);
        expired = atomic_load_explicit(&deadline->state, memory_order_acquire) != XRT_CHANNEL_DEADLINE_WAITING;
    }
    XrtChannelSelectWatch *watch = NULL;
    XrtManagedStatus status = watch_make(s, sched, (XrtChannelWake){0}, &watch);
    if (status != XRT_MANAGED_OK) return status;
    bool root = !xrt_task_current(sched);
    if (root) xrt_sched_lock(sched);
    status = xrt_sched_park_arm(sched, select_revoke, watch, &watch->park);
    bool ready = status == XRT_MANAGED_OK && watch_link(watch, expired);
    if (root) xrt_sched_unlock(sched);
    if (status != XRT_MANAGED_OK) {
        xrt_channel_select_watch_drop(watch);
        return status;
    }
    if (deadline && !ready) {
        watch->deadline = deadline;
        ready = deadline_subscribe(deadline, watch);
    }
    *empty = watch;
    if (ready) watch_fire(watch);
    return XRT_MANAGED_OK;
}
