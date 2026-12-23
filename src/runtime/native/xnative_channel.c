/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_channel.h"
#include "xnative_backing_types.h"
#include "xnative_task_record.h"
#include "xnative_managed_frame.h"
#include "xnative_managed_plan.h"
#include "xnative_execution.h"
#include "xnative_status.h"
#include "xnative_value.h"
#include "xray_native_runtime.h"
#include "xray_native_values.h"
#include "base/xchecks.h"
#include "shared/xerror_codes.h"
#include "shared/xr_channel_buffer.h"
#include "shared/xr_hash_core.h"
#include <limits.h>
#include <stdalign.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "os/os_lock.h"

typedef struct ChannelWaitList {
    XrtChannelWait *head, *tail;
} ChannelWaitList;

typedef struct ChannelQueue {
    XrtBillingOwner *billing;
    XrtValuePlan *element;
    _Atomic(unsigned) ends;
    xr_lock_t locked;
    bool sender_closed, receiver_closed;
    ChannelWaitList senders, receivers, watchers;
    XrChannelBufferState ring;
    void *rows;
    size_t stride, alignment, bytes;
    uint32_t capacity;
    /* Where the channel was made, for diagnostics; zero when unknown. */
    uint32_t origin;
    XrtValueKind element_kind;
    /* A row is one counted reference, which crosses as a word. */
    bool owned;
    /* A thaw is walking the buffered rows. */
    bool thawing;
    /* A stream fed by pump tasks keeps their handles under a lease. A pump
     * that fails leaves a copy of its failure, under the lock and before it
     * releases the sender, so every receive that reads the end sees it.
     * Written once; failed_pump numbers the pump from one. */
    void *pump_lease;
    XrtTaskHandle *pumps;
    uint32_t pump_count, failed_pump;
    XrtExecutionFailure failure;
} ChannelQueue;

typedef struct ChannelEndpoint {
    XrtManagedHeader header;
    ChannelQueue *queue;
    bool sender;
} ChannelEndpoint;

typedef enum ChannelWaitState { WAIT_NEW, WAIT_LINKED, WAIT_DONE, WAIT_TAKEN } ChannelWaitState;
/* What a wait calls once it is done. The lease was retained when the wait
 * was made, so only its context and drop remain. */
typedef struct ChannelWaitWake {
    void (*ready)(void *context);
    void *context;
    void (*drop)(void *context);
} ChannelWaitWake;
struct XrtChannelWait {
    ChannelEndpoint *endpoint;
    ChannelWaitWake wake;
    XrtChannelWait *prev, *next;
    void *value;
    XrtChannelSelectWatch *offer;
    /* A parked select's node: the scheduler whose processor caches it
     * returns to. */
    XrtScheduler *cache;
    _Atomic(unsigned) refs;
    uint32_t ordinal;
    uint8_t state;  /* ChannelWaitState */
    uint8_t result; /* XrtChannelResult */
    /* A held waiter belongs to a parked operation, not to the queue. */
    bool owns_value, watching, held;
    /* A held waiter's direction, and whether its operation armed a deadline. */
    bool sending, timed;
};
_Static_assert(WAIT_TAKEN <= UINT8_MAX && XRT_CHANNEL_BAD_CLOCK <= UINT8_MAX, "wait state and result fit a byte");

static XrtChannelWait *channel_peer(ChannelWaitList *, XrtChannelSelection *exclude, bool claim);
static void offer_delivery(XrtChannelWait *, XrtChannelResult);
static void offer_reject(XrtChannelWait *);
static void wait_complete_all_locked(ChannelWaitList *, XrtChannelResult, XrtChannelWait **);
static void wait_notify(XrtChannelWait *);

static void channel_lock(ChannelQueue *q) {
    xr_lock_acquire(&q->locked);
}
static void channel_unlock(ChannelQueue *q) {
    xr_lock_release(&q->locked);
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
    wait_complete_all_locked(&q->watchers, XRT_CHANNEL_EMPTY, &notify);
    channel_unlock(q);
    wait_notify(notify);
    if (rows) {
        uint32_t slot;
        while (xr_channel_buffer_pop(&retired, &slot))
            xrt_value_drop(q->element, channel_slot(rows, q->stride, slot));
        xrt_managed_metadata_free_aligned(q->billing, rows, q->bytes, q->alignment);
        xrt_runtime_shared_sync_remove(q->bytes);
    }
}

static void channel_end_drop(XrtManagedHeader *header, void *unused) {
    (void)unused;
    ChannelEndpoint *end = (ChannelEndpoint *)header;
    ChannelQueue *q = end->queue;
    if (!q) return;
    channel_end_close(end);
    xrt_runtime_shared_sync_remove(sizeof(*end));
    if (atomic_fetch_sub_explicit(&q->ends, 1, memory_order_acq_rel) == 1) {
        XrtBillingOwner *billing = q->billing;
        xrt_execution_failure_drop(&q->failure);
        xrt_sched_handles_release(q->pump_lease, q->pumps, q->pump_count);
        if (q->pumps) xrt_managed_metadata_free(billing, q->pumps, (size_t)q->pump_count * sizeof(*q->pumps));
        xrt_value_plan_drop(q->element);
        xrt_managed_metadata_free(billing, q, sizeof(*q));
        xrt_runtime_shared_sync_remove(sizeof(*q));
        xrt_billing_owner_drop(billing);
    }
}

/* Buffered values outlive the execution when an endpoint does. A message can
 * lead back to its own channel, whose rows the outer walk already covers. */
static XrtManagedStatus channel_end_thaw(XrtManagedHeader *header, void *unused) {
    (void)unused;
    ChannelQueue *q = ((ChannelEndpoint *)header)->queue;
    if (!q || !q->rows || q->thawing) return XRT_MANAGED_OK;
    q->thawing = true;
    XrChannelBufferState buffered = q->ring;
    uint32_t slot;
    XrtManagedStatus status = XRT_MANAGED_OK;
    while (status == XRT_MANAGED_OK && xr_channel_buffer_pop(&buffered, &slot))
        status = xrt_value_thaw(q->element, channel_slot(q->rows, q->stride, slot));
    q->thawing = false;
    return status;
}

/* Only the address matters. Type queries need no reference to the queue
 * destructor or to the scheduler it must wake on final release. */
static unsigned char channel_end_key;
static const XrtRuntimeTypeSpec channel_end_spec = {
    .fixed_size = sizeof(ChannelEndpoint), .alignment = alignof(ChannelEndpoint),
    .capacity_offset = SIZE_MAX, .drop_payload = channel_end_drop, .thaw_payload = channel_end_thaw
};

static ChannelEndpoint *channel_endpoint(XrtManagedHeader *header) {
    return xrt_managed_synchronized_matches(header, &channel_end_key) ? (ChannelEndpoint *)header : NULL;
}

/* The stream takes over the handles of the pumps that feed it, once. On
 * failure they are released instead. */
XR_FUNC XrtManagedStatus xrt_channel_stream_adopt(XrtManagedHeader *receiver, XrtScheduler *s,
    const XrtTaskHandle *pumps, uint32_t count) {
    ChannelEndpoint *end = channel_endpoint(receiver);
    void *lease = NULL, *memory = NULL;
    XRT_PROVEN(end && !end->sender && end->queue && s && (pumps || !count),
        "a stream adopts its pumps on its receiving end");
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK && count) status = xrt_sched_handles_lease(s, &lease);
    if (status == XRT_MANAGED_OK && count)
        status = xrt_managed_metadata_allocate(end->queue->billing, (size_t)count * sizeof(*pumps), &memory);
    if (status == XRT_MANAGED_OK && count) {
        memcpy(memory, pumps, (size_t)count * sizeof(*pumps));
        ChannelQueue *q = end->queue;
        channel_lock(q);
        XRT_PROVEN(!q->pumps, "a stream adopts its pumps once");
        q->pump_lease = lease;
        q->pumps = memory;
        q->pump_count = count;
        channel_unlock(q);
        return XRT_MANAGED_OK;
    }
    if (s) for (uint32_t i = 0; i < count; ++i) (void)xrt_sched_unwind_release(s, pumps[i]);
    xrt_sched_handles_release(lease, NULL, 0);
    return status;
}
/* A pump leaves its failure before it releases the sender; the first stays.
 * Without a copy the pump's own failure is still reported. */
XR_FUNC void xrt_channel_stream_fail(XrtManagedHeader *sender, uint32_t pump, const XrtExecutionFailure *failure) {
    ChannelEndpoint *end = channel_endpoint(sender);
    if (!end || !end->sender || !end->queue || !pump || !failure) return;
    XrtExecutionFailure copy = {0};
    if (!xrt_execution_failure_copy(failure, &copy)) return;
    ChannelQueue *q = end->queue;
    channel_lock(q);
    bool first = !q->failed_pump;
    if (first) {
        q->failure = copy;
        q->failed_pump = pump;
    }
    channel_unlock(q);
    if (!first) xrt_execution_failure_drop(&copy);
}
/* A receive that read the end of a stream whose pump failed raises that
 * failure, which then counts as observed. A receiver closed by its own side
 * did not read the end. Once the sender side is closed the record is stable.
 * Collecting fills empty with a copy, and reports a failed copy. */
static bool channel_stream_failure(ChannelQueue *q, XrtExecutionFailure *empty, bool *copied) {
    channel_lock(q);
    uint32_t failed = q->sender_closed ? q->failed_pump : 0;
    XrtTaskHandle pump = failed && failed <= q->pump_count ? q->pumps[failed - 1] : 0;
    void *lease = q->pump_lease;
    channel_unlock(q);
    if (XR_LIKELY(!failed)) return false;
    if (pump) xrt_sched_handles_observe(lease, pump);
    *copied = xrt_execution_failure_copy(&q->failure, empty);
    return true;
}
XR_FUNC XrtStatus xrt_channel_stream_deliver(XrtExec *exec, XrtExecutionFailure *owned, bool copied, uint32_t source) {
    if (!copied) xrt_fatal_managed(exec, XRT_MANAGED_REFCOUNT, source);
    return xrt_fail_rethrow_take(exec, owned);
}
static XrtStatus channel_stream_end(XrtExec *exec, ChannelQueue *q, uint32_t source) {
    XrtExecutionFailure copy = {0};
    bool copied = false;
    if (!channel_stream_failure(q, &copy, &copied)) return XRT_STATUS_OK;
    return xrt_channel_stream_deliver(exec, &copy, copied, source);
}
XR_FUNC XrtStatus xrt_channel_stream_end(XrtExec *exec, XrtManagedHeader *receiver, uint32_t source) {
    ChannelEndpoint *end = channel_endpoint(receiver);
    return end && !end->sender && end->queue ? channel_stream_end(exec, end->queue, source) : XRT_STATUS_OK;
}

XR_FUNC const XrtValuePlan *xrt_channel_endpoint_plan(const XrtManagedHeader *owner, XrtValueKind kind) {
    if (!xrt_managed_synchronized_matches(owner, &channel_end_key)) return NULL;
    const ChannelEndpoint *end = (const ChannelEndpoint *)owner;
    const ChannelQueue *q = end->queue;
    if (!q || !(end->sender ? xrt_value_kind_is_sender(kind) : xrt_value_kind_is_receiver(kind))) return NULL;
    XrtValueKind message = xrt_value_channel_message(kind);
    bool builtin = q->element_kind == XRT_VALUE_I64 || q->element_kind == XRT_VALUE_STRING;
    return (message == XRT_VALUE_KIND_COUNT ? !builtin : q->element_kind == message) ? q->element : NULL;
}

XR_FUNC const XrtValuePlan *xrt_channel_endpoint_i64_plan(const XrtManagedHeader *owner, XrtValueKind kind) {
    return kind == XRT_VALUE_SENDER_I64 || kind == XRT_VALUE_RECEIVER_I64 ?
        xrt_channel_endpoint_plan(owner, kind) : NULL;
}

/* The payload plan of an endpoint in the given direction whose messages are
 * counted references. */
XR_FUNC const XrtValuePlan *xrt_channel_endpoint_owner_plan(const XrtManagedHeader *owner, bool sending) {
    if (!xrt_managed_synchronized_matches(owner, &channel_end_key)) return NULL;
    const ChannelEndpoint *end = (const ChannelEndpoint *)owner;
    return end->queue && end->queue->owned && end->sender == sending ? end->queue->element : NULL;
}

XR_FUNC bool xrt_channel_endpoint_matches(const XrtManagedHeader *owner, XrtValueKind kind) {
    return xrt_channel_endpoint_plan(owner, kind) != NULL;
}

XR_FUNC XrtManagedStatus xrt_channel_types_init(XrtBillingOwner *owner, XrtChannelTypes *empty) {
    XRT_PROVEN(owner && empty && !empty->billing && !empty->ops, "channel types initialize an empty record");
    if (!xrt_billing_owner_retain(owner)) return XRT_MANAGED_REFCOUNT;
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_identified(owner, &channel_end_spec, &channel_end_key, &plan);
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
    int64_t capacity, uint32_t origin, XrtChannelPair *empty) {
    XRT_PROVEN(types && types->ops && types->billing && element && empty && !empty->sender && !empty->receiver,
        "a channel is made from initialized types into an empty pair");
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
        .stride = stride, .alignment = shape.alignment, .bytes = bytes, .capacity = (uint32_t)capacity, .ring = {.capacity = (uint32_t)capacity},
        .origin = origin, .element_kind = shape.kind,
        .owned = stride == sizeof(XrtManagedHeader *) && shape.owned_count == 1 && !shape.dynamic_owners};
    atomic_init(&q->ends, 2);
    xr_lock_init(&q->locked);
    ChannelEndpoint *tx = (ChannelEndpoint *)pair.sender;
    ChannelEndpoint *rx = (ChannelEndpoint *)pair.receiver;
    tx->queue = q; tx->sender = true;
    rx->queue = q;
    /* A complete channel owns two endpoints, one queue and its row buffer.
     * Messages and waiter or scheduler storage have independent owners. */
    xrt_runtime_shared_sync_add(sizeof(*tx) + sizeof(*rx) + sizeof(*q) + bytes);
    *empty = pair;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_channel_close(XrtManagedHeader *endpoint) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    XRT_PROVEN(end, "close names a channel endpoint");
    channel_end_close(end);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_channel_capacity(XrtManagedHeader *endpoint, int64_t *capacity) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    XRT_PROVEN(end && capacity, "capacity names a channel endpoint");
    channel_lock(end->queue);
    *capacity = end->queue->ring.capacity;
    channel_unlock(end->queue);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_channel_is_closed(XrtManagedHeader *endpoint, bool *closed) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    XRT_PROVEN(end && closed, "isClosed names a channel endpoint");
    channel_lock(end->queue);
    *closed = end->queue->sender_closed || end->queue->receiver_closed;
    channel_unlock(end->queue);
    return XRT_MANAGED_OK;
}

static void wait_finish_locked(ChannelWaitList *list, XrtChannelWait *w, XrtChannelResult result, XrtChannelWait **notify) {
    if (w->prev) w->prev->next = w->next; else list->head = w->next;
    if (w->next) w->next->prev = w->prev; else list->tail = w->prev;
    w->prev = NULL; w->next = *notify; *notify = w;
    w->state = WAIT_DONE; w->result = (uint8_t)result;
}
static void wait_complete_all_locked(ChannelWaitList *list, XrtChannelResult result, XrtChannelWait **notify) {
    while (list->head) wait_finish_locked(list, list->head, result, notify);
}
static XrtManagedStatus queue_copy(const ChannelQueue *q, const void *source, void *empty) {
    if (q->element_kind != XRT_VALUE_I64) return xrt_value_copy_empty(q->element, source, empty);
    memcpy(empty, source, sizeof(int64_t));
    return XRT_MANAGED_OK;
}
/* A move hands over an owner the queue already holds into an empty home:
 * it cannot fail. An i64 or a counted reference is one word. */
static void queue_move(const ChannelQueue *q, void *source, void *empty) {
    if (q->element_kind != XRT_VALUE_I64 && !q->owned) {
        XrtManagedStatus moved = xrt_value_move_empty(q->element, source, empty);
        XRT_PROVEN(moved == XRT_MANAGED_OK, "a queued value moves into an empty home");
        (void)moved;
        return;
    }
    if (q->owned) {
        XrtManagedHeader *home;
        memcpy(&home, empty, sizeof(home));
        XRT_PROVEN(!home, "a received reference moves into an empty home");
        (void)home;
    }
    memcpy(empty, source, sizeof(int64_t));
    memset(source, 0, sizeof(int64_t));
}
/* A moved send hands over the word it names; any other copies its value. */
static XrtManagedStatus send_value(const ChannelQueue *q, const void *value, void *empty,
    XrtManagedPublication *publication, bool moved) {
    if (moved) {
        XRT_PROVEN(q->owned, "only a counted reference moves into its slot");
        memcpy(empty, value, sizeof(int64_t));
        return XRT_MANAGED_OK;
    }
    XrtManagedStatus status = queue_copy(q, value, empty);
    if (status == XRT_MANAGED_OK && publication)
        XR_CHECK(xrt_managed_publication_apply(publication) == XRT_MANAGED_OK,
            "a copied send has an admitted publication");
    return status;
}

static XrtManagedStatus channel_send_locked(ChannelQueue *q, const void *value, XrtChannelResult *result,
    XrtChannelWait **notify, XrtChannelSelection *exclude, XrtManagedPublication *publication, bool moved) {
    XrtChannelWait *peer;
    if (q->sender_closed) *result = XRT_CHANNEL_CLOSED;
    else if (q->receiver_closed) *result = XRT_CHANNEL_NO_RECEIVERS;
    else if ((peer = channel_peer(&q->receivers, exclude, true))) {
        if (q->stride) {
            XrtManagedStatus status = send_value(q, value, peer->value, publication, moved);
            if (status != XRT_MANAGED_OK) {
                if (peer->offer) {
                    offer_reject(peer);
                    wait_finish_locked(&q->receivers, peer, XRT_CHANNEL_EMPTY, notify);
                }
                return status;
            }
        }
        peer->owns_value = true;
        if (peer->offer) offer_delivery(peer, XRT_CHANNEL_VALUE);
        wait_finish_locked(&q->receivers, peer, XRT_CHANNEL_VALUE, notify);
        *result = XRT_CHANNEL_SENT;
    } else if (q->ring.count == q->ring.capacity) *result = XRT_CHANNEL_FULL;
    else {
        XrChannelBufferState next = q->ring;
        uint32_t slot;
        XR_CHECK(xr_channel_buffer_push(&next, &slot), "a ready send reserves a FIFO slot");
        if (q->stride) {
            XrtManagedStatus status = send_value(q, value, channel_slot(q->rows, q->stride, slot),
                publication, moved);
            if (status != XRT_MANAGED_OK) return status;
        }
        q->ring = next;
        *result = XRT_CHANNEL_SENT;
    }
    if (*result == XRT_CHANNEL_SENT) wait_complete_all_locked(&q->watchers, XRT_CHANNEL_EMPTY, notify);
    return XRT_MANAGED_OK;
}

static XrtManagedStatus channel_recv_locked(ChannelQueue *q, void *empty, XrtChannelResult *result,
    XrtChannelWait **notify, XrtChannelSelection *exclude) {
    XrtChannelWait *peer;
    XrChannelBufferState next = q->ring;
    uint32_t slot;
    if (xr_channel_buffer_pop(&next, &slot)) {
        if (q->stride) queue_move(q, channel_slot(q->rows, q->stride, slot), empty);
        if (q->senders.head) {
            peer = q->senders.head;
            XR_CHECK(xr_channel_buffer_push(&next, &slot), "receiving releases a FIFO slot for the oldest sender");
            if (q->stride) queue_move(q, peer->value, channel_slot(q->rows, q->stride, slot));
            peer->owns_value = false;
            wait_finish_locked(&q->senders, peer, XRT_CHANNEL_SENT, notify);
        }
        q->ring = next;
        *result = XRT_CHANNEL_VALUE;
    } else if ((peer = channel_peer(&q->senders, exclude, true))) {
        if (q->stride) queue_move(q, peer->value, empty);
        peer->owns_value = false;
        if (peer->offer) offer_delivery(peer, XRT_CHANNEL_SENT);
        wait_finish_locked(&q->senders, peer, XRT_CHANNEL_SENT, notify);
        *result = XRT_CHANNEL_VALUE;
    } else {
        *result = q->sender_closed || q->receiver_closed ? XRT_CHANNEL_CLOSED : XRT_CHANNEL_EMPTY;
    }
    if (*result == XRT_CHANNEL_VALUE) wait_complete_all_locked(&q->watchers, XRT_CHANNEL_EMPTY, notify);
    return XRT_MANAGED_OK;
}

/* The common one-word cases, an i64 or a counted reference the caller owns,
 * decided exactly as the general operations decide them, on an open queue
 * without watchers: a plain peer (not a select offer) first in line gives or
 * takes the word, a free row takes it, a filled row gives it while no sender
 * waits, and no peer with no room or no row blocks. With held_only, only a
 * held peer completes. Any other case changes nothing and needs the general
 * operation. A sent word is consumed and a received one belongs to the
 * caller. A completed peer is returned for waking outside the lock; a row
 * completes none. */
typedef enum ChannelWordStep { CHANNEL_WORD_GENERAL, CHANNEL_WORD_DONE, CHANNEL_WORD_BLOCKED } ChannelWordStep;
static XR_AINLINE ChannelWordStep channel_word_fast_locked(ChannelQueue *q, bool sending, bool held_only,
    int64_t *value, XrtChannelWait **completed) {
    XR_DCHECK(q->stride == sizeof(int64_t), "a word queue holds one word per row");
    if (q->sender_closed || q->receiver_closed || q->watchers.head) return CHANNEL_WORD_GENERAL;
    ChannelWaitList *peers = sending ? &q->receivers : &q->senders;
    XrtChannelWait *peer = peers->head;
    if (peer && (peer->offer || (held_only && !peer->held))) return CHANNEL_WORD_GENERAL;
    XrChannelBufferState next = q->ring;
    uint32_t slot;
    if (sending) {
        if (!peer) {
            if (!xr_channel_buffer_push(&next, &slot)) return CHANNEL_WORD_BLOCKED;
            memcpy(channel_slot(q->rows, q->stride, slot), value, sizeof(int64_t));
            q->ring = next;
            *completed = NULL;
            return CHANNEL_WORD_DONE;
        }
        memcpy(peer->value, value, sizeof(int64_t));
        peer->owns_value = true;
    } else {
        if (q->ring.count) {
            if (peer) return CHANNEL_WORD_GENERAL;
            XR_CHECK(xr_channel_buffer_pop(&next, &slot), "a filled ring gives its oldest row");
            void *row = channel_slot(q->rows, q->stride, slot);
            memcpy(value, row, sizeof(int64_t));
            memset(row, 0, sizeof(int64_t));
            q->ring = next;
            *completed = NULL;
            return CHANNEL_WORD_DONE;
        }
        if (!peer) return CHANNEL_WORD_BLOCKED;
        memcpy(value, peer->value, sizeof(int64_t));
        memset(peer->value, 0, sizeof(int64_t));
        peer->owns_value = false;
    }
    peers->head = peer->next;
    if (peer->next) peer->next->prev = NULL; else peers->tail = NULL;
    peer->next = NULL;
    peer->state = WAIT_DONE;
    peer->result = (uint8_t)(sending ? XRT_CHANNEL_VALUE : XRT_CHANNEL_SENT);
    *completed = peer;
    return CHANNEL_WORD_DONE;
}
/* A one-word send or receive under the lock, by the general operations when
 * the common cases do not apply. A send that reports Sent has taken over the
 * caller's word; any other outcome leaves it. */
static XrtManagedStatus channel_word_locked(ChannelQueue *q, bool sending, int64_t *value,
    XrtChannelResult *result, XrtChannelWait **notify) {
    XrtChannelWait *peer = NULL;
    switch (channel_word_fast_locked(q, sending, false, value, &peer)) {
    case CHANNEL_WORD_DONE:
        if (peer) {
            peer->next = *notify;
            *notify = peer;
        }
        *result = sending ? XRT_CHANNEL_SENT : XRT_CHANNEL_VALUE;
        return XRT_MANAGED_OK;
    case CHANNEL_WORD_BLOCKED:
        *result = sending ? XRT_CHANNEL_FULL : XRT_CHANNEL_EMPTY;
        return XRT_MANAGED_OK;
    default:
        return sending ? channel_send_locked(q, value, result, notify, NULL, NULL, q->owned) :
            channel_recv_locked(q, value, result, notify, NULL);
    }
}

static XrtManagedStatus try_send_admitted(ChannelQueue *q, const void *value, XrtChannelResult *result,
    XrtManagedPublication *publication, bool moved) {
    XrtChannelWait *notify = NULL;
    channel_lock(q);
    XrtManagedStatus status = channel_send_locked(q, value, result, &notify, NULL, publication, moved);
    channel_unlock(q);
    if (publication) xrt_managed_publication_discard(publication);
    wait_notify(notify);
    return status;
}

static bool channel_string_leaf(const ChannelQueue *q, const void *value) {
    if (q->element_kind != XRT_VALUE_STRING) return false;
    XrtManagedHeader *string;
    memcpy(&string, value, sizeof(string));
    return !string || xrt_backing_string_matches(string);
}

static XrtManagedStatus try_send_graph(ChannelQueue *q, const void *value, XrtChannelResult *result) {
    if (!channel_string_leaf(q, value)) {
        /* A graph can need scratch from a reentrant allocator. Check
         * readiness without claiming an offer, then prepare outside the
         * lock. A genuine String has no owned children or opaque payload. */
        channel_lock(q);
        XrtChannelResult ready = XRT_CHANNEL_SENT;
        if (q->sender_closed) ready = XRT_CHANNEL_CLOSED;
        else if (q->receiver_closed) ready = XRT_CHANNEL_NO_RECEIVERS;
        else if (q->ring.count == q->ring.capacity && !channel_peer(&q->receivers, NULL, false))
            ready = XRT_CHANNEL_FULL;
        channel_unlock(q);
        if (ready != XRT_CHANNEL_SENT) { *result = ready; return XRT_MANAGED_OK; }
    }
    XrtManagedPublication publication = {.billing=q->billing};
    XrtManagedStatus status = xrt_value_prepare_publication(q->element, value, &publication);
    if (status == XRT_MANAGED_OK) return try_send_admitted(q, value, result, &publication, false);
    xrt_managed_publication_discard(&publication);
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_try_send(XrtManagedHeader *sender, const XrtValuePlan *element,
    const void *value, XrtChannelResult *result) {
    ChannelEndpoint *end = channel_endpoint(sender);
    XRT_PROVEN(end && end->sender && end->queue->element == element && (value || !end->queue->stride) && result,
        "a send names a sender, its element plan and its value");
    ChannelQueue *q = end->queue;
    return q->element_kind == XRT_VALUE_I64 || !q->stride ?
        try_send_admitted(q, value, result, NULL, false) : try_send_graph(q, value, result);
}

/* A reference about to cross to another task takes a shared count, and so
 * does everything it owns. */
static XrtManagedStatus channel_owner_publish(const ChannelQueue *q, XrtManagedHeader *owner) {
    /* A message that has been shared before is the common one. */
    if (XR_LIKELY(xr_signed_rc_read(&owner->references) < 0)) return XRT_MANAGED_OK;
    return xrt_managed_publish(q->billing, owner);
}
XR_FUNC XrtManagedStatus xrt_channel_try_send_owner(XrtManagedHeader *sender, XrtManagedHeader **owned,
    XrtChannelResult *result) {
    ChannelEndpoint *end = channel_endpoint(sender);
    XRT_PROVEN(end && end->sender && end->queue->owned && owned && *owned && result,
        "a reference is sent through an endpoint whose messages are references");
    int64_t word = 0;
    memcpy(&word, owned, sizeof(*owned));
    XrtManagedStatus status = channel_owner_publish(end->queue, *owned);
    if (status == XRT_MANAGED_OK) status = try_send_admitted(end->queue, &word, result, NULL, true);
    if (status == XRT_MANAGED_OK && *result == XRT_CHANNEL_SENT) *owned = NULL;
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_try_recv(XrtManagedHeader *receiver, const XrtValuePlan *element,
    void *empty, XrtChannelResult *result) {
    ChannelEndpoint *end = channel_endpoint(receiver);
    XRT_PROVEN(end && !end->sender && end->queue->element == element && (empty || !end->queue->stride) && result,
        "a receive names a receiver, its element plan and an empty home");
    XrtChannelWait *notify = NULL;
    channel_lock(end->queue);
    XrtManagedStatus status = channel_recv_locked(end->queue, empty, result, &notify, NULL);
    channel_unlock(end->queue);
    wait_notify(notify);
    return status;
}

#include "xnative_channel_wait.inc.c"
#include "xnative_channel_select.inc.c"
