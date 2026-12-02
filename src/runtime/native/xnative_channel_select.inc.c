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

struct XrtChannelSelection {
    XrtBillingOwner *billing;
    size_t bytes;
    uint32_t count, unique, received;
    XrtChannelFallback fallback;
    bool done;
};

_Static_assert(sizeof(XrtChannelSelection) % alignof(OwnedArm) == 0, "selection tail aligns owned arms");
_Static_assert(sizeof(OwnedArm) % alignof(ChannelEndpoint *) == 0, "arm tail aligns the queue order");
static OwnedArm *selection_arms(XrtChannelSelection *selection) {
    return (OwnedArm *)(selection + 1);
}
static ChannelEndpoint **selection_order(XrtChannelSelection *selection) {
    return (ChannelEndpoint **)(selection_arms(selection) + selection->count);
}
static int queue_order(const void *left, const void *right) {
    uintptr_t a = (uintptr_t)(*(ChannelEndpoint *const *)left)->queue;
    uintptr_t b = (uintptr_t)(*(ChannelEndpoint *const *)right)->queue;
    return (a > b) - (a < b);
}

XR_FUNC void xrt_channel_select_drop(XrtChannelSelection *selection) {
    if (!selection) return;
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
    s->billing = billing; s->bytes = bytes; s->count = count; s->received = UINT32_MAX; s->fallback = fallback;
    for (uint32_t i = 0; i < count; ++i) {
        status = selection_arm_prepare(s, inputs + i, i);
        if (status != XRT_MANAGED_OK) {
            xrt_channel_select_drop(s);
            return status;
        }
    }
    ChannelEndpoint **order = selection_order(s);
    qsort(order, count, sizeof(*order), queue_order);
    for (uint32_t i = 0; i < count; ++i)
        if (!s->unique || order[s->unique - 1]->queue != order[i]->queue) order[s->unique++] = order[i];
    *empty = s;
    return XRT_MANAGED_OK;
}

typedef enum ArmReadiness { ARM_WAITING, ARM_READY, ARM_IMPOSSIBLE } ArmReadiness;
static ArmReadiness arm_readiness(const OwnedArm *arm) {
    ChannelQueue *q = arm->endpoint->queue;
    bool closed = q->sender_closed || q->receiver_closed;
    if (arm->kind == XRT_CHANNEL_ARM_SEND)
        return closed || q->receivers.head || q->ring.count < q->ring.capacity ? ARM_READY : ARM_WAITING;
    if (arm->kind == XRT_CHANNEL_ARM_CLOSED)
        return closed && !q->ring.count ? ARM_READY : ARM_WAITING;
    return q->ring.count || q->senders.head ? ARM_READY : closed ? ARM_IMPOSSIBLE : ARM_WAITING;
}

XR_FUNC XrtManagedStatus xrt_channel_select_poll(XrtChannelSelection *s, uint64_t entropy,
    bool due, XrtChannelWinner *winner) {
    if (!s || s->done || !winner || (due && s->fallback != XRT_CHANNEL_AFTER)) return XRT_MANAGED_ARGUMENT;
    XrtChannelWait *notify = NULL;
    ChannelEndpoint **order = selection_order(s);
    for (uint32_t i = 0; i < s->unique; ++i) channel_lock(order[i]->queue);
    uint64_t ready = 0;
    bool possible = false;
    for (uint32_t i = 0; i < s->count; ++i) {
        ArmReadiness state = arm_readiness(selection_arms(s) + i);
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
            if (arm_readiness(arm) != ARM_READY || pick--) continue;
            current.choice = XRT_CHANNEL_SELECTED;
            current.arm = i;
            ChannelQueue *q = arm->endpoint->queue;
            switch (arm->kind) {
            case XRT_CHANNEL_ARM_RECEIVE:
                status = channel_recv_locked(q, arm->value, &current.result, &notify);
                if (status == XRT_MANAGED_OK) { arm->initialized = true; s->received = i; }
                break;
            case XRT_CHANNEL_ARM_SEND:
                status = channel_send_locked(q, arm->value, &current.result, &notify);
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
    for (uint32_t i = s->unique; i; --i) channel_unlock(order[i - 1]->queue);
    if (status == XRT_MANAGED_OK) {
        s->done = current.choice != XRT_CHANNEL_PENDING && current.choice != XRT_CHANNEL_REROLL;
        *winner = current;
    }
    wait_notify(notify);
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_select_take(XrtChannelSelection *s, const XrtValuePlan *plan, void *empty) {
    if (!s || !s->done || s->received == UINT32_MAX) return XRT_MANAGED_ARGUMENT;
    OwnedArm *arm = selection_arms(s) + s->received;
    ChannelQueue *q = arm->endpoint->queue;
    if (q->element != plan || !arm->initialized || (q->stride && !empty)) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = q->stride ? xrt_value_move_empty(plan, arm->value, empty) : XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK) { arm->initialized = false; s->received = UINT32_MAX; }
    return status;
}

struct XrtChannelSelectWatch {
    XrtBillingOwner *billing;
    XrtChannelWake wake;
    size_t bytes;
    uint32_t count;
    _Atomic(unsigned) refs;
    _Atomic(bool) fired;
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
    xrt_managed_metadata_free(billing, watch, watch->bytes);
    xrt_billing_owner_drop(billing);
}
static void watch_fire(void *context) {
    XrtChannelSelectWatch *watch = context;
    if (!atomic_exchange_explicit(&watch->fired, true, memory_order_acq_rel) && watch->wake.ready)
        watch->wake.ready(watch->wake.lease.context);
}

XR_FUNC void xrt_channel_select_watch_drop(XrtChannelSelectWatch *watch) {
    if (!watch) return;
    atomic_store_explicit(&watch->fired, true, memory_order_release);
    for (uint32_t i = 0; i < watch->count; ++i) xrt_channel_wait_drop(watch_nodes(watch)[i]);
    watch_release(watch);
}

XR_FUNC XrtManagedStatus xrt_channel_select_watch(XrtChannelSelection *s, XrtChannelWake wake,
    XrtChannelSelectWatch **empty) {
    if (!s || s->done || !empty || *empty || !wake.ready ||
        ((wake.lease.retain != NULL) != (wake.lease.drop != NULL))) return XRT_MANAGED_ARGUMENT;
    size_t bytes = sizeof(XrtChannelSelectWatch) + sizeof(XrtChannelWait *) * s->unique;
    if (!xrt_billing_owner_retain(s->billing)) return XRT_MANAGED_REFCOUNT;
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing, bytes, &block);
    if (status != XRT_MANAGED_OK) { xrt_billing_owner_drop(s->billing); return status; }
    XrtChannelSelectWatch *watch = block;
    *watch = (XrtChannelSelectWatch){.billing=s->billing, .bytes=bytes};
    atomic_init(&watch->refs, 1);
    atomic_init(&watch->fired, false);
    if (wake.lease.retain && !wake.lease.retain(wake.lease.context)) {
        watch_release(watch);
        return XRT_MANAGED_REFCOUNT;
    }
    watch->wake = wake;
    for (uint32_t i = 0; i < s->unique; ++i) {
        ChannelEndpoint *end = selection_order(s)[i];
        void *node = NULL;
        status = xrt_managed_metadata_allocate(end->queue->billing, sizeof(XrtChannelWait), &node);
        if (status != XRT_MANAGED_OK) break;
        if (!xrt_managed_retain(&end->header)) {
            xrt_managed_metadata_free(end->queue->billing, node, sizeof(XrtChannelWait));
            status = XRT_MANAGED_REFCOUNT; break;
        }
        XrtChannelWait *w = node;
        *w = (XrtChannelWait){.endpoint=end, .watching=true,
            .wake={.ready=watch_fire, .lease={.context=watch, .drop=watch_release}}};
        atomic_init(&w->refs, 1);
        atomic_fetch_add_explicit(&watch->refs, 1, memory_order_relaxed);
        watch_nodes(watch)[watch->count++] = w;
    }
    if (status != XRT_MANAGED_OK) { xrt_channel_select_watch_drop(watch); return status; }

    ChannelEndpoint **order = selection_order(s);
    for (uint32_t i = 0; i < s->unique; ++i) channel_lock(order[i]->queue);
    bool ready = s->fallback == XRT_CHANNEL_OTHERWISE, possible = false;
    for (uint32_t i = 0; i < s->count; ++i) {
        ArmReadiness state = arm_readiness(selection_arms(s) + i);
        if (state == ARM_READY) ready = true;
        if (state != ARM_IMPOSSIBLE) possible = true;
    }
    ready |= !possible && s->fallback == XRT_CHANNEL_WAIT;
    if (!ready) for (uint32_t i = 0; i < watch->count; ++i) {
        XrtChannelWait *w = watch_nodes(watch)[i];
        ChannelWaitList *list = &w->endpoint->queue->watchers;
        atomic_fetch_add_explicit(&w->refs, 1, memory_order_relaxed);
        w->state = WAIT_LINKED; w->prev = list->tail;
        if (list->tail) list->tail->next = w; else list->head = w;
        list->tail = w;
    }
    for (uint32_t i = s->unique; i; --i) channel_unlock(order[i-1]->queue);
    *empty = watch;
    if (ready) watch_fire(watch);
    return XRT_MANAGED_OK;
}
