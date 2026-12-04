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
    if (!end || input->kind < XRT_CHANNEL_ARM_RECEIVE || input->kind > XRT_CHANNEL_ARM_CLOSED ||
        end->sender != (input->kind == XRT_CHANNEL_ARM_SEND) || input->element != end->queue->element ||
        (!end->sender && input->message) || (end->sender && end->queue->stride && !input->message))
        return XRT_MANAGED_ARGUMENT;
    if (!xrt_managed_retain(&end->header)) return XRT_MANAGED_REFCOUNT;
    OwnedArm *arm = selection_arms(s) + i;
    arm->endpoint = end;
    arm->kind = input->kind;
    ChannelQueue *q = end->queue;
    selection_order(s)[i] = end;
    if (input->kind == XRT_CHANNEL_ARM_CLOSED || !q->stride) return XRT_MANAGED_OK;
    XrtManagedStatus status = xrt_managed_metadata_allocate_aligned(s->billing, q->stride, q->alignment, &arm->value);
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
    if (!billing || !inputs || !empty || *empty || !count || count >= 65536 ||
        fallback < XRT_CHANNEL_WAIT || fallback > XRT_CHANNEL_AFTER) return XRT_MANAGED_ARGUMENT;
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

typedef enum ArmReadiness { ARM_WAITING, ARM_READY, ARM_IMPOSSIBLE } ArmReadiness;
static ArmReadiness arm_readiness(const OwnedArm *arm, XrtChannelSelection *exclude) {
    ChannelQueue *q = arm->endpoint->queue;
    bool closed = q->sender_closed || q->receiver_closed;
    if (arm->kind == XRT_CHANNEL_ARM_SEND)
        return closed || channel_peer(&q->receivers, exclude, false) || q->ring.count < q->ring.capacity ? ARM_READY : ARM_WAITING;
    if (arm->kind == XRT_CHANNEL_ARM_CLOSED)
        return closed && !q->ring.count ? ARM_READY : ARM_WAITING;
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
    if (!s || !winner || (due && s->fallback != XRT_CHANNEL_AFTER)) return XRT_MANAGED_ARGUMENT;
    selection_lock(s);
    SelectionPhase phase = selection_consume_foreign_locked(s, winner);
    if (phase != SELECT_OPEN) {
        selection_unlock(s);
        return phase == SELECT_FOREIGN ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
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
    if (!s || !winner || s->fallback != XRT_CHANNEL_AFTER) return XRT_MANAGED_ARGUMENT;
    if (state == XRT_CHANNEL_DEADLINE_WAITING || state == XRT_CHANNEL_DEADLINE_DUE)
        return xrt_channel_select_poll(s, entropy, state == XRT_CHANNEL_DEADLINE_DUE, winner);
    if (state != XRT_CHANNEL_DEADLINE_CANCELLED && state != XRT_CHANNEL_DEADLINE_BAD_CLOCK)
        return XRT_MANAGED_ARGUMENT;
    selection_lock(s);
    SelectionPhase phase = selection_consume_foreign_locked(s, winner);
    if (phase == SELECT_OPEN) {
        *winner = (XrtChannelWinner){.choice = state == XRT_CHANNEL_DEADLINE_BAD_CLOCK ?
            XRT_CHANNEL_CLOCK_FAILED : XRT_CHANNEL_STOPPED, .arm = UINT32_MAX,
            .result = state == XRT_CHANNEL_DEADLINE_BAD_CLOCK ? XRT_CHANNEL_BAD_CLOCK : XRT_CHANNEL_CANCELLED};
        atomic_store_explicit(&s->phase, SELECT_DONE, memory_order_release);
    }
    selection_unlock(s);
    return phase == SELECT_DONE ? XRT_MANAGED_ARGUMENT : XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_channel_select_take(XrtChannelSelection *s, const XrtValuePlan *plan, void *empty) {
    if (!s || selection_phase(s) != SELECT_DONE || s->received == UINT32_MAX) return XRT_MANAGED_ARGUMENT;
    OwnedArm *arm = selection_arms(s) + s->received;
    ChannelQueue *q = arm->endpoint->queue;
    if (q->element != plan || !arm->initialized || (q->stride && !empty)) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = q->stride ? xrt_value_move_empty(plan, arm->value, empty) : XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK) { arm->initialized = false; s->received = UINT32_MAX; }
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_select_outcome(XrtChannelSelection *s,
    XrtChannelWinner winner, XrtChannelArmKind *kind, XrtChannelI64SelectResult *received) {
    if (!s || selection_phase(s) != SELECT_DONE || !kind || !received ||
        winner.choice != XRT_CHANNEL_SELECTED || winner.arm >= s->count)
        return XRT_MANAGED_ARGUMENT;
    OwnedArm *arm = selection_arms(s) + winner.arm;
    *kind = arm->kind;
    if (arm->kind != XRT_CHANNEL_ARM_RECEIVE) return XRT_MANAGED_OK;
    if (s->received != winner.arm || winner.result != XRT_CHANNEL_VALUE) return XRT_MANAGED_ARGUMENT;
    if (arm->endpoint->queue->element_kind == XRT_VALUE_I64)
        return xrt_channel_select_take(s, arm->endpoint->queue->element, &received->value);
    const XrtValuePlan *plan = xrt_channel_endpoint_string_plan(&arm->endpoint->header, XRT_VALUE_RECEIVER_STRING);
    return xrt_channel_select_take(s, plan, &received->text);
}

struct XrtChannelSelectWatch {
    XrtBillingOwner *billing;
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
    XrtBillingOwner *billing = watch->billing;
    if (watch->wake.lease.drop) watch->wake.lease.drop(watch->wake.lease.context);
    xrt_channel_select_drop(watch->selection);
    xrt_managed_metadata_free(billing, watch, watch->bytes);
    xrt_billing_owner_drop(billing);
}
static void watch_fire(void *context) {
    XrtChannelSelectWatch *watch = context;
    if (!atomic_exchange_explicit(&watch->fired, true, memory_order_acq_rel) && watch->wake.ready)
        watch->wake.ready(watch->wake.lease.context);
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
XR_FUNC void xrt_channel_select_watch_wake(XrtChannelSelectWatch *watch) {
    if (watch) watch_fire(watch);
}
XR_FUNC void xrt_channel_select_watch_drop(XrtChannelSelectWatch *watch) {
    if (!watch) return;
    atomic_store_explicit(&watch->fired, true, memory_order_release);
    for (uint32_t i = 0; i < watch->count; ++i) xrt_channel_wait_drop(watch_nodes(watch)[i]);
    watch_release(watch);
}

XR_FUNC XrtManagedStatus xrt_channel_select_watch_after(XrtChannelSelection *s, XrtChannelWake wake,
    bool expired, XrtChannelSelectWatch **empty) {
    if (!s || selection_phase(s) == SELECT_DONE || !s->polled || !empty || *empty || !wake.ready ||
        ((wake.lease.retain != NULL) != (wake.lease.drop != NULL))) return XRT_MANAGED_ARGUMENT;
    uint32_t offers = 0;
    for (uint32_t i = 0; i < s->count; ++i) {
        OwnedArm *arm = selection_arms(s) + i;
        if (!arm->endpoint->queue->capacity && arm->kind != XRT_CHANNEL_ARM_CLOSED) ++offers;
    }
    size_t bytes = sizeof(XrtChannelSelectWatch) + sizeof(XrtChannelWait *) * (s->unique + offers);
    if (!xrt_billing_owner_retain(s->billing)) return XRT_MANAGED_REFCOUNT;
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing, bytes, &block);
    if (status != XRT_MANAGED_OK) { xrt_billing_owner_drop(s->billing); return status; }
    if (!selection_retain(s)) {
        xrt_managed_metadata_free(s->billing, block, bytes);
        xrt_billing_owner_drop(s->billing);
        return XRT_MANAGED_REFCOUNT;
    }
    XrtChannelSelectWatch *watch = block;
    *watch = (XrtChannelSelectWatch){.billing=s->billing, .bytes=bytes, .selection=s};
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
        status = xrt_managed_metadata_allocate(end->queue->billing, sizeof(XrtChannelWait), &node);
        if (status != XRT_MANAGED_OK) break;
        if (!xrt_managed_retain(&end->header)) {
            xrt_managed_metadata_free(end->queue->billing, node, sizeof(XrtChannelWait));
            status = XRT_MANAGED_REFCOUNT; break;
        }
        XrtChannelWait *w = node;
        *w = (XrtChannelWait){.endpoint=end, .watching=!arm,
            .wake={.ready=watch_fire, .lease={.context=watch, .drop=watch_release}}};
        if (arm) {
            w->offer = watch; w->ordinal = i - s->unique; w->value = arm->value;
        }
        atomic_init(&w->refs, 1);
        atomic_fetch_add_explicit(&watch->refs, 1, memory_order_relaxed);
        watch_nodes(watch)[watch->count++] = w;
    }
    if (status != XRT_MANAGED_OK) { xrt_channel_select_watch_drop(watch); return status; }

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
    *empty = watch;
    if (ready) watch_fire(watch);
    return XRT_MANAGED_OK;
}


XR_FUNC XrtManagedStatus xrt_channel_select_watch(XrtChannelSelection *s, XrtChannelWake wake,
    XrtChannelSelectWatch **empty) {
    return xrt_channel_select_watch_after(s, wake, false, empty);
}
