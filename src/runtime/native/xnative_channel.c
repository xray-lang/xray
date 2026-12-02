/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_channel.h"
#include "base/xchecks.h"
#include "shared/xr_channel_buffer.h"
#include <stdalign.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef struct ChannelWaitList {
    XrtChannelWait *head, *tail;
} ChannelWaitList;

typedef struct ChannelQueue {
    XrtBillingOwner *billing;
    XrtValuePlan *element;
    _Atomic(unsigned) ends;
    _Atomic(bool) locked;
    bool sender_closed, receiver_closed;
    ChannelWaitList senders, receivers;
    XrChannelBufferState ring;
    void *rows;
    size_t stride, alignment, bytes;
} ChannelQueue;

typedef struct ChannelEndpoint {
    XrtManagedHeader header;
    ChannelQueue *queue;
    bool sender;
} ChannelEndpoint;

typedef enum ChannelWaitState { WAIT_NEW, WAIT_LINKED, WAIT_DONE, WAIT_TAKEN } ChannelWaitState;
struct XrtChannelWait {
    ChannelEndpoint *endpoint;
    XrtChannelWake wake;
    XrtChannelWait *prev, *next;
    void *value;
    _Atomic(unsigned) refs;
    ChannelWaitState state;
    XrtChannelResult result;
    bool owns_value;
};

static void wait_complete_all_locked(ChannelWaitList *, XrtChannelResult, XrtChannelWait **);
static void wait_notify(XrtChannelWait *);

static void channel_lock(ChannelQueue *q) {
    while (atomic_exchange_explicit(&q->locked, true, memory_order_acquire)) {
        while (atomic_load_explicit(&q->locked, memory_order_relaxed)) {}
    }
}
static void channel_unlock(ChannelQueue *q) {
    atomic_store_explicit(&q->locked, false, memory_order_release);
}
static void *channel_slot(void *rows, size_t stride, uint32_t index) {
    return (unsigned char *)rows + stride * index;
}

/* Detach buffered owners under the lock. A payload destructor may re-enter
 * this or another channel, so release the detached rows only after unlocking. */
static void channel_end_close(ChannelEndpoint *end) {
    ChannelQueue *q = end->queue;
    XrChannelBufferState retired = {0};
    void *rows = NULL;
    XrtChannelWait *notify = NULL;
    channel_lock(q);
    if (end->sender) {
        q->sender_closed = true;
    } else if (!q->receiver_closed) {
        q->receiver_closed = true;
        retired = q->ring;
        q->ring = (XrChannelBufferState){.capacity = retired.capacity};
        rows = q->rows;
        q->rows = NULL;
    }
    wait_complete_all_locked(&q->senders, q->sender_closed ? XRT_CHANNEL_CLOSED : XRT_CHANNEL_NO_RECEIVERS, &notify);
    wait_complete_all_locked(&q->receivers, XRT_CHANNEL_CLOSED, &notify);
    channel_unlock(q);
    wait_notify(notify);
    if (rows) {
        uint32_t slot;
        while (xr_channel_buffer_pop(&retired, &slot))
            xrt_value_drop(q->element, channel_slot(rows, q->stride, slot));
        xrt_managed_metadata_free_aligned(q->billing, rows, q->bytes, q->alignment);
    }
}

static void channel_end_drop(XrtManagedHeader *header, void *unused) {
    (void)unused;
    ChannelEndpoint *end = (ChannelEndpoint *)header;
    ChannelQueue *q = end->queue;
    if (!q) return;
    channel_end_close(end);
    if (atomic_fetch_sub_explicit(&q->ends, 1, memory_order_acq_rel) == 1) {
        XrtBillingOwner *billing = q->billing;
        xrt_value_plan_drop(q->element);
        xrt_managed_metadata_free(billing, q, sizeof(*q));
        xrt_billing_owner_drop(billing);
    }
}

static const XrtRuntimeTypeSpec channel_end_spec = {
    .fixed_size = sizeof(ChannelEndpoint), .alignment = alignof(ChannelEndpoint),
    .capacity_offset = SIZE_MAX, .drop_payload = channel_end_drop
};

static ChannelEndpoint *channel_endpoint(XrtManagedHeader *header) {
    return xrt_managed_layout_matches(header, &channel_end_spec) ? (ChannelEndpoint *)header : NULL;
}

XR_FUNC XrtManagedStatus xrt_channel_types_init(XrtBillingOwner *owner, XrtChannelTypes *empty) {
    if (!owner || !empty || empty->billing || empty->ops) return XRT_MANAGED_ARGUMENT;
    if (!xrt_billing_owner_retain(owner)) return XRT_MANAGED_REFCOUNT;
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new(owner, &channel_end_spec, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(owner, plan, &ops);
    if (plan) xrt_runtime_type_plan_drop(plan);
    if (status != XRT_MANAGED_OK) {
        xrt_billing_owner_drop(owner);
        return status;
    }
    *empty = (XrtChannelTypes){owner, ops};
    return XRT_MANAGED_OK;
}

XR_FUNC void xrt_channel_types_drop(XrtChannelTypes *types) {
    if (!types || !types->billing) return;
    xrt_managed_ops_drop(types->ops);
    xrt_billing_owner_drop(types->billing);
    *types = (XrtChannelTypes){0};
}

static XrtManagedStatus channel_end_new(const XrtChannelTypes *types, XrtManagedHeader **empty) {
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(types->ops, sizeof(ChannelEndpoint), &pending);
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
    if (pending.value) xrt_managed_abort(&pending);
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_new(const XrtChannelTypes *types, XrtValuePlan *element,
    int64_t capacity, XrtChannelPair *empty) {
    if (!types || !types->ops || !types->billing || !element || !empty || empty->sender || empty->receiver)
        return XRT_MANAGED_ARGUMENT;
    if (capacity < 0 || (uint64_t)capacity > UINT32_MAX) return XRT_MANAGED_BOUNDS;
    XrtValuePlanSpec shape;
    XrtManagedStatus status = xrt_value_plan_view(element, &shape);
    if (status != XRT_MANAGED_OK) return status;
    size_t stride = shape.size;
    if (stride && (uint64_t)capacity > SIZE_MAX / stride) return XRT_MANAGED_LIMIT;
    size_t bytes = (size_t)capacity * stride;
    XrtChannelPair pair = {0};
    status = channel_end_new(types, &pair.sender);
    if (status == XRT_MANAGED_OK) status = channel_end_new(types, &pair.receiver);
    void *memory = NULL, *rows = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_metadata_allocate(types->billing, sizeof(ChannelQueue), &memory);
    if (status == XRT_MANAGED_OK && bytes)
        status = xrt_managed_metadata_allocate_aligned(types->billing, bytes, shape.alignment, &rows);
    if (status == XRT_MANAGED_OK && !xrt_billing_owner_retain(types->billing)) status = XRT_MANAGED_REFCOUNT;
    if (status == XRT_MANAGED_OK && !xrt_value_plan_retain(element)) {
        xrt_billing_owner_drop(types->billing);
        status = XRT_MANAGED_REFCOUNT;
    }
    if (status != XRT_MANAGED_OK) {
        if (rows) xrt_managed_metadata_free_aligned(types->billing, rows, bytes, shape.alignment);
        if (memory) xrt_managed_metadata_free(types->billing, memory, sizeof(ChannelQueue));
        if (pair.receiver) xrt_managed_drop(pair.receiver);
        if (pair.sender) xrt_managed_drop(pair.sender);
        return status;
    }
    if (rows) memset(rows, 0, bytes);
    ChannelQueue *q = memory;
    *q = (ChannelQueue){.billing = types->billing, .element = element, .rows = rows,
        .stride = stride, .alignment = shape.alignment, .bytes = bytes, .ring = {.capacity = (uint32_t)capacity}};
    atomic_init(&q->ends, 2);
    atomic_init(&q->locked, false);
    ChannelEndpoint *tx = (ChannelEndpoint *)pair.sender;
    ChannelEndpoint *rx = (ChannelEndpoint *)pair.receiver;
    tx->queue = q; tx->sender = true;
    rx->queue = q;
    *empty = pair;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_channel_close(XrtManagedHeader *endpoint) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    if (!end) return XRT_MANAGED_ARGUMENT;
    channel_end_close(end);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_channel_capacity(XrtManagedHeader *endpoint, int64_t *capacity) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    if (!end || !capacity) return XRT_MANAGED_ARGUMENT;
    channel_lock(end->queue);
    *capacity = end->queue->ring.capacity;
    channel_unlock(end->queue);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_channel_is_closed(XrtManagedHeader *endpoint, bool *closed) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    if (!end || !closed) return XRT_MANAGED_ARGUMENT;
    channel_lock(end->queue);
    *closed = end->queue->sender_closed || end->queue->receiver_closed;
    channel_unlock(end->queue);
    return XRT_MANAGED_OK;
}

static void wait_finish_locked(ChannelWaitList *list, XrtChannelWait *w, XrtChannelResult result, XrtChannelWait **notify) {
    if (w->prev) w->prev->next = w->next; else list->head = w->next;
    if (w->next) w->next->prev = w->prev; else list->tail = w->prev;
    w->prev = NULL; w->next = *notify; *notify = w;
    w->state = WAIT_DONE; w->result = result;
}
static void wait_complete_all_locked(ChannelWaitList *list, XrtChannelResult result, XrtChannelWait **notify) {
    while (list->head) wait_finish_locked(list, list->head, result, notify);
}
static XrtManagedStatus channel_send_locked(ChannelQueue *q, const void *value, XrtChannelResult *result,
    XrtChannelWait **notify) {
    if (q->sender_closed) *result = XRT_CHANNEL_CLOSED;
    else if (q->receiver_closed) *result = XRT_CHANNEL_NO_RECEIVERS;
    else if (q->receivers.head) {
        XrtChannelWait *peer = q->receivers.head;
        if (q->stride) {
            XrtManagedStatus status = xrt_value_copy_empty(q->element, value, peer->value);
            if (status != XRT_MANAGED_OK) return status;
        }
        peer->owns_value = true;
        wait_finish_locked(&q->receivers, peer, XRT_CHANNEL_VALUE, notify);
        *result = XRT_CHANNEL_SENT;
    } else if (q->ring.count == q->ring.capacity) *result = XRT_CHANNEL_FULL;
    else {
        XrChannelBufferState next = q->ring;
        uint32_t slot;
        XR_CHECK(xr_channel_buffer_push(&next, &slot), "a ready send reserves a FIFO slot");
        if (q->stride) {
            XrtManagedStatus status = xrt_value_copy_empty(q->element, value, channel_slot(q->rows, q->stride, slot));
            if (status != XRT_MANAGED_OK) return status;
        }
        q->ring = next;
        *result = XRT_CHANNEL_SENT;
    }
    return XRT_MANAGED_OK;
}

static XrtManagedStatus channel_recv_locked(ChannelQueue *q, void *empty, XrtChannelResult *result,
    XrtChannelWait **notify) {
    XrChannelBufferState next = q->ring;
    uint32_t slot;
    if (xr_channel_buffer_pop(&next, &slot)) {
        if (q->stride) {
            XrtManagedStatus status = xrt_value_move_empty(q->element, channel_slot(q->rows, q->stride, slot), empty);
            if (status != XRT_MANAGED_OK) return status;
        }
        if (q->senders.head) {
            XrtChannelWait *peer = q->senders.head;
            XR_CHECK(xr_channel_buffer_push(&next, &slot), "receiving releases a FIFO slot for the oldest sender");
            if (q->stride) {
                XrtManagedStatus moved = xrt_value_move_empty(q->element, peer->value, channel_slot(q->rows, q->stride, slot));
                XR_CHECK(moved == XRT_MANAGED_OK, "prepared send owns a valid payload and an empty slot");
            }
            peer->owns_value = false;
            wait_finish_locked(&q->senders, peer, XRT_CHANNEL_SENT, notify);
        }
        q->ring = next;
        *result = XRT_CHANNEL_VALUE;
    } else if (q->senders.head) {
        XrtChannelWait *peer = q->senders.head;
        if (q->stride) {
            XrtManagedStatus status = xrt_value_move_empty(q->element, peer->value, empty);
            if (status != XRT_MANAGED_OK) return status;
        }
        peer->owns_value = false;
        wait_finish_locked(&q->senders, peer, XRT_CHANNEL_SENT, notify);
        *result = XRT_CHANNEL_VALUE;
    } else {
        *result = q->sender_closed || q->receiver_closed ? XRT_CHANNEL_CLOSED : XRT_CHANNEL_EMPTY;
    }
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_channel_try_send(XrtManagedHeader *sender, const XrtValuePlan *element,
    const void *value, XrtChannelResult *result) {
    ChannelEndpoint *end = channel_endpoint(sender);
    if (!end || !end->sender || end->queue->element != element || (!value && end->queue->stride) || !result)
        return XRT_MANAGED_ARGUMENT;
    XrtChannelWait *notify = NULL;
    channel_lock(end->queue);
    XrtManagedStatus status = channel_send_locked(end->queue, value, result, &notify);
    channel_unlock(end->queue);
    wait_notify(notify);
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_try_recv(XrtManagedHeader *receiver, const XrtValuePlan *element,
    void *empty, XrtChannelResult *result) {
    ChannelEndpoint *end = channel_endpoint(receiver);
    if (!end || end->sender || end->queue->element != element || (!empty && end->queue->stride) || !result)
        return XRT_MANAGED_ARGUMENT;
    XrtChannelWait *notify = NULL;
    channel_lock(end->queue);
    XrtManagedStatus status = channel_recv_locked(end->queue, empty, result, &notify);
    channel_unlock(end->queue);
    wait_notify(notify);
    return status;
}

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
_Static_assert(sizeof(OwnedArm) % alignof(ChannelQueue *) == 0, "arm tail aligns the queue order");
static OwnedArm *selection_arms(XrtChannelSelection *selection) {
    return (OwnedArm *)(selection + 1);
}
static ChannelQueue **selection_order(XrtChannelSelection *selection) {
    return (ChannelQueue **)(selection_arms(selection) + selection->count);
}
static int queue_order(const void *left, const void *right) {
    uintptr_t a = (uintptr_t)*(ChannelQueue *const *)left;
    uintptr_t b = (uintptr_t)*(ChannelQueue *const *)right;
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
    selection_order(s)[i] = q;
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
    size_t bytes = sizeof(XrtChannelSelection) + (sizeof(OwnedArm) + sizeof(ChannelQueue *)) * count;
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
    ChannelQueue **order = selection_order(s);
    qsort(order, count, sizeof(*order), queue_order);
    for (uint32_t i = 0; i < count; ++i)
        if (!s->unique || order[s->unique - 1] != order[i]) order[s->unique++] = order[i];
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
    ChannelQueue **order = selection_order(s);
    for (uint32_t i = 0; i < s->unique; ++i) channel_lock(order[i]);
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
    for (uint32_t i = s->unique; i; --i) channel_unlock(order[i - 1]);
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

static void wait_release(XrtChannelWait *w) {
    if (atomic_fetch_sub_explicit(&w->refs, 1, memory_order_acq_rel) != 1) return;
    ChannelEndpoint *end = w->endpoint;
    ChannelQueue *q = end->queue;
    if (w->value) {
        if (w->owns_value) xrt_value_drop(q->element, w->value);
        xrt_managed_metadata_free_aligned(q->billing, w->value, q->stride, q->alignment);
    }
    if (w->wake.lease.drop) w->wake.lease.drop(w->wake.lease.context);
    xrt_managed_metadata_free(q->billing, w, sizeof(*w));
    xrt_managed_drop(&end->header);
}

static void wait_notify(XrtChannelWait *w) {
    while (w) {
        XrtChannelWait *next = w->next;
        w->next = NULL;
        if (w->wake.ready) w->wake.ready(w->wake.lease.context);
        wait_release(w); /* the list's reference survives a reentrant callback */
        w = next;
    }
}

static XrtManagedStatus wait_new(ChannelEndpoint *end, const XrtValuePlan *plan, const void *message,
    XrtChannelWake wake, XrtChannelWait **empty) {
    if (!end || !empty || *empty || plan != end->queue->element ||
        (!message && end->sender && end->queue->stride) ||
        ((wake.lease.retain != NULL) != (wake.lease.drop != NULL))) return XRT_MANAGED_ARGUMENT;
    ChannelQueue *q = end->queue;
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(q->billing, sizeof(XrtChannelWait), &block);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_managed_retain(&end->header)) {
        xrt_managed_metadata_free(q->billing, block, sizeof(XrtChannelWait));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtChannelWait *w = block;
    *w = (XrtChannelWait){.endpoint = end};
    atomic_init(&w->refs, 1);
    if (wake.lease.retain && !wake.lease.retain(wake.lease.context)) {
        wait_release(w);
        return XRT_MANAGED_REFCOUNT;
    }
    w->wake = wake;
    if (q->stride) {
        status = xrt_managed_metadata_allocate_aligned(q->billing, q->stride, q->alignment, &w->value);
        if (status == XRT_MANAGED_OK) {
            memset(w->value, 0, q->stride);
            if (end->sender) {
                status = xrt_value_copy_empty(plan, message, w->value);
                w->owns_value = status == XRT_MANAGED_OK;
            }
        }
    }
    if (status != XRT_MANAGED_OK) { wait_release(w); return status; }

    XrtChannelWait *notify = NULL;
    channel_lock(q);
    status = end->sender ? channel_send_locked(q, w->value, &w->result, &notify) :
        channel_recv_locked(q, w->value, &w->result, &notify);
    if (status == XRT_MANAGED_OK) {
        atomic_fetch_add_explicit(&w->refs, 1, memory_order_relaxed);
        if (w->result == XRT_CHANNEL_FULL || w->result == XRT_CHANNEL_EMPTY) {
            ChannelWaitList *list = end->sender ? &q->senders : &q->receivers;
            w->state = WAIT_LINKED; w->prev = list->tail;
            if (list->tail) list->tail->next = w; else list->head = w;
            list->tail = w;
        } else {
            w->state = WAIT_DONE;
            if (w->result == XRT_CHANNEL_VALUE) w->owns_value = true;
            w->next = notify; notify = w;
        }
        *empty = w;
    }
    channel_unlock(q);
    wait_notify(notify);
    if (status != XRT_MANAGED_OK) wait_release(w);
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_wait_send(XrtManagedHeader *sender, const XrtValuePlan *plan,
    const void *message, XrtChannelWake wake, XrtChannelWait **empty) {
    ChannelEndpoint *end = channel_endpoint(sender);
    return end && end->sender ? wait_new(end, plan, message, wake, empty) : XRT_MANAGED_ARGUMENT;
}
XR_FUNC XrtManagedStatus xrt_channel_wait_recv(XrtManagedHeader *receiver, const XrtValuePlan *plan,
    XrtChannelWake wake, XrtChannelWait **empty) {
    ChannelEndpoint *end = channel_endpoint(receiver);
    return end && !end->sender ? wait_new(end, plan, NULL, wake, empty) : XRT_MANAGED_ARGUMENT;
}
XR_FUNC XrtManagedStatus xrt_channel_wait_take(XrtChannelWait *w, const XrtValuePlan *plan,
    void *empty, bool *ready, XrtChannelResult *result) {
    if (!w || !ready || !result || plan != w->endpoint->queue->element) return XRT_MANAGED_ARGUMENT;
    ChannelQueue *q = w->endpoint->queue;
    channel_lock(q);
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (w->state == WAIT_TAKEN) status = XRT_MANAGED_ARGUMENT;
    else if (w->state == WAIT_LINKED) *ready = false;
    else {
        if (w->result == XRT_CHANNEL_VALUE && q->stride)
            status = xrt_value_move_empty(q->element, w->value, empty);
        if (status == XRT_MANAGED_OK) {
            if (w->result == XRT_CHANNEL_VALUE) w->owns_value = false;
            w->state = WAIT_TAKEN; *ready = true; *result = w->result;
        }
    }
    channel_unlock(q);
    return status;
}

XR_FUNC bool xrt_channel_wait_cancel(XrtChannelWait *w) {
    if (!w) return false;
    ChannelEndpoint *end = w->endpoint;
    ChannelQueue *q = end->queue;
    XrtChannelWait *notify = NULL;
    channel_lock(q);
    if (w->state == WAIT_LINKED)
        wait_finish_locked(end->sender ? &q->senders : &q->receivers, w, XRT_CHANNEL_CANCELLED, &notify);
    channel_unlock(q);
    bool cancelled = notify != NULL;
    wait_notify(notify);
    return cancelled;
}

XR_FUNC void xrt_channel_wait_drop(XrtChannelWait *w) {
    if (!w) return;
    xrt_channel_wait_cancel(w);
    wait_release(w);
}
