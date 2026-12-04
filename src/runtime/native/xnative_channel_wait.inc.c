/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
/* A plain waiter owns the aligned message tail after its queue node. Select
 * offers borrow their arm's payload and allocate only the node. */
static size_t wait_alignment(const ChannelQueue *q) {
    return q->alignment > alignof(XrtChannelWait) ? q->alignment : alignof(XrtChannelWait);
}
/* A held waiter is the blocking i64 operation of one parked task or root.
 * Its scheduler pools it, so it is charged once when grown and never per
 * operation. It owns its endpoint until recycled: the blocking operation may
 * be the program's last use of that end, which must stay open until the
 * operation completes. Completion unparks the owner outside the lock. */
typedef struct ChannelHeld {
    XrtChannelWait wait;
    XrtSingleScheduler *scheduler;
    XrtSinglePark park;
    int64_t scalar;
    bool sending;
} ChannelHeld;
/* A pooled held waiter keeps the fields no operation changes: its scheduler,
 * its payload address and its held mark. The pool links blocks through the
 * first word, which is the endpoint every operation sets again. */
static void held_prepare(XrtSingleScheduler *s, ChannelHeld *h) {
    void *link = *(void **)h;
    *h = (ChannelHeld){.wait={.value=&h->scalar, .held=true}, .scheduler=s};
    *(void **)h = link;
}

/* The waiter pool belongs to the execution, so recycling takes the
 * scheduler lock under MULTI. */
static XR_AINLINE void held_recycle(XrtChannelWait *w) {
    ChannelHeld *h = (ChannelHeld *)w;
    XrtSingleScheduler *s = h->scheduler;
    ChannelEndpoint *end = w->endpoint;
    xrt_single_lock(s);
    xrt_single_park_drop(s, h->park);
    xrt_metadata_pool_push(s->billing, &s->channel_waits, h);
    xrt_single_unlock(s);
    xrt_managed_release(&end->header);
}
static void wait_release(XrtChannelWait *w) {
    if (atomic_fetch_sub_explicit(&w->refs, 1, memory_order_acq_rel) != 1) return;
    ChannelEndpoint *end = w->endpoint;
    ChannelQueue *q = end->queue;
    size_t bytes = sizeof(*w), alignment = alignof(XrtChannelWait);
    if (w->value && !w->offer) {
        if (w->owns_value) xrt_value_drop(q->element, w->value);
        bytes = (size_t)((uint8_t *)w->value - (uint8_t *)w) + q->stride;
        alignment = wait_alignment(q);
    }
    if (w->wake.lease.drop) w->wake.lease.drop(w->wake.lease.context);
    xrt_managed_metadata_free_aligned(q->billing, w, bytes, alignment);
    xrt_managed_drop(&end->header);
}

/* The queue has committed the payload; waking the parked owner only
 * enqueues it. */
static XR_AINLINE void channel_i64_deliver_held(ChannelHeld *h) {
    xrt_single_unpark(h->scheduler,h->park);
}
static void wait_notify(XrtChannelWait *w) {
    while (w) {
        XrtChannelWait *next = w->next;
        w->next = NULL;
        if (w->held) {
            /* Unparking only enqueues, so the owner cannot recycle it here. */
            ChannelHeld *h = (ChannelHeld *)w;
            if (w->result == XRT_CHANNEL_VALUE || w->result == XRT_CHANNEL_SENT) channel_i64_deliver_held(h);
            else xrt_single_unpark(h->scheduler, h->park);
        } else {
            if (w->wake.ready) w->wake.ready(w->wake.lease.context);
            wait_release(w); /* the list's reference survives a reentrant callback */
        }
        w = next;
    }
}

static XrtManagedStatus wait_new(ChannelEndpoint *end, const XrtValuePlan *plan, const void *message,
    XrtChannelWake wake, XrtChannelDeadlineState timer, XrtChannelWait **empty) {
    if (!end || !empty || *empty || plan != end->queue->element ||
        (!message && end->sender && end->queue->stride) ||
        ((wake.lease.retain != NULL) != (wake.lease.drop != NULL))) return XRT_MANAGED_ARGUMENT;
    ChannelQueue *q = end->queue;
    bool failed = timer == XRT_CHANNEL_DEADLINE_BAD_CLOCK || timer == XRT_CHANNEL_DEADLINE_CANCELLED;
    size_t offset = 0, bytes = sizeof(XrtChannelWait), alignment = alignof(XrtChannelWait);
    if (!failed && q->stride) {
        alignment = wait_alignment(q);
        /* Channel element alignment is a validated power of two. */
        size_t padding = (0u - bytes) & (alignment - 1u);
        if (padding > SIZE_MAX - bytes || q->stride > SIZE_MAX - bytes - padding) return XRT_MANAGED_OVERFLOW;
        offset = bytes + padding;
        bytes = offset + q->stride;
    }
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate_aligned(q->billing, bytes, alignment, &block);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_managed_retain(&end->header)) {
        xrt_managed_metadata_free_aligned(q->billing, block, bytes, alignment);
        return XRT_MANAGED_REFCOUNT;
    }
    XrtChannelWait *w = block;
    *w = (XrtChannelWait){.endpoint=end, .value=offset ? (uint8_t *)block + offset : NULL};
    atomic_init(&w->refs, 1);
    if (wake.lease.retain && !wake.lease.retain(wake.lease.context)) {
        wait_release(w);
        return XRT_MANAGED_REFCOUNT;
    }
    w->wake = wake;
    if (w->value) {
        memset(w->value, 0, q->stride);
        if (end->sender) {
            status = queue_copy(q, message, w->value);
            w->owns_value = status == XRT_MANAGED_OK;
            if (w->owns_value && q->element_kind != XRT_VALUE_I64)
                status = xrt_value_publish(q->element, w->value, q->billing);
        }
    }
    if (status != XRT_MANAGED_OK) { wait_release(w); return status; }

    XrtChannelWait *notify = NULL;
    channel_lock(q);
    if (failed) w->result = timer == XRT_CHANNEL_DEADLINE_BAD_CLOCK ? XRT_CHANNEL_BAD_CLOCK : XRT_CHANNEL_CANCELLED;
    else status = end->sender ? channel_send_locked(q, w->value, &w->result, &notify, NULL, NULL, false) :
        channel_recv_locked(q, w->value, &w->result, &notify, NULL);
    if (status == XRT_MANAGED_OK) {
        atomic_fetch_add_explicit(&w->refs, 1, memory_order_relaxed);
        bool blocked = w->result == XRT_CHANNEL_FULL || w->result == XRT_CHANNEL_EMPTY;
        if (blocked && timer == XRT_CHANNEL_DEADLINE_WAITING) {
            ChannelWaitList *list = end->sender ? &q->senders : &q->receivers;
            w->state = WAIT_LINKED; w->prev = list->tail;
            if (list->tail) list->tail->next = w; else list->head = w;
            list->tail = w;
            wait_complete_all_locked(&q->watchers, XRT_CHANNEL_EMPTY, &notify);
        } else {
            if (blocked) w->result = XRT_CHANNEL_TIMED_OUT;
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

static void held_revoke(void *context) {
    (void)xrt_channel_wait_cancel(context);
}
static bool channel_i64_blocked(XrtManagedStatus status, XrtChannelResult result) {
    return status == XRT_MANAGED_OK && (result == XRT_CHANNEL_FULL || result == XRT_CHANNEL_EMPTY);
}
/* Entered with the queue locked after an attempt that blocked and changed
 * nothing; keeps the lock. Links a pooled held waiter for the caller, whose
 * queue has no watcher left to complete. Otherwise changes nothing and
 * returns NULL: with an empty pool why stays OK, and a caller that cannot
 * park gets the reason. With local_only, an endpoint shared across threads
 * also returns NULL with why OK, so that the retain calls nothing. */
static XR_AINLINE XrtChannelWait *channel_i64_park_link(XrtSingleScheduler *s, ChannelEndpoint *end,
    bool sending, int64_t value, bool local_only, XrtManagedStatus *why) {
    XR_DCHECK(!s->multi || xrt_multi_lock_held(s->multi), "a queue lock never waits for the scheduler lock");
    ChannelHeld *h = s->channel_waits.head;
    if (XR_UNLIKELY(!h)) return NULL;
    int32_t references = xr_signed_rc_read(&end->header.references);
    if (local_only) {
        if (XR_UNLIKELY(references <= 0 || references == INT32_MAX)) return NULL;
        atomic_store_explicit(&end->header.references, references + 1, memory_order_relaxed);
    } else if (XR_UNLIKELY(!xr_signed_rc_retain(&end->header.references))) {
        *why = XRT_MANAGED_REFCOUNT;
        return NULL;
    }
    XrtSinglePark park = {0};
    XrtManagedStatus status = xrt_single_park(s, held_revoke, &h->wait, &park);
    if (XR_UNLIKELY(status != XRT_MANAGED_OK)) {
        /* The caller's reference remains, so this cannot release the last. */
        if (local_only) atomic_store_explicit(&end->header.references, references, memory_order_relaxed);
        else (void)xr_signed_rc_release(&end->header.references);
        *why = status;
        return NULL;
    }
    (void)xrt_metadata_pool_pop(&s->channel_waits);
    ChannelQueue *q = end->queue;
    ChannelWaitList *list = sending ? &q->senders : &q->receivers;
    h->wait.endpoint = end;
    h->wait.prev = list->tail;
    h->wait.next = NULL;
    h->wait.state = WAIT_LINKED;
    h->wait.owns_value = false;
    h->park = park;
    h->scalar = sending ? value : 0;
    h->sending = sending;
    if (list->tail) list->tail->next = &h->wait; else list->head = &h->wait;
    list->tail = &h->wait;
    return &h->wait;
}
/* Waking a completed held waiter only enqueues its parked owner. */
static XR_AINLINE void channel_i64_wake(XrtChannelWait *peer) {
    if (XR_LIKELY(peer->held)) {
        channel_i64_deliver_held((ChannelHeld *)peer);
        return;
    }
    wait_notify(peer);
}

XR_FUNC XrtManagedStatus xrt_channel_wait_send(XrtManagedHeader *sender, const XrtValuePlan *plan,
    const void *message, XrtChannelWake wake, XrtChannelWait **empty) {
    ChannelEndpoint *end = channel_endpoint(sender);
    return end && end->sender ? wait_new(end, plan, message, wake, XRT_CHANNEL_DEADLINE_WAITING, empty) : XRT_MANAGED_ARGUMENT;
}
XR_FUNC XrtManagedStatus xrt_channel_wait_recv(XrtManagedHeader *receiver, const XrtValuePlan *plan,
    XrtChannelWake wake, XrtChannelWait **empty) {
    ChannelEndpoint *end = channel_endpoint(receiver);
    return end && !end->sender ? wait_new(end, plan, NULL, wake, XRT_CHANNEL_DEADLINE_WAITING, empty) : XRT_MANAGED_ARGUMENT;
}
XR_FUNC XrtManagedStatus xrt_channel_wait_deadline(XrtManagedHeader *endpoint, bool send,
    const XrtValuePlan *plan, const void *message, XrtChannelWake wake, XrtChannelDeadlineState timer,
    XrtChannelWait **empty) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    if (!end || end->sender != send || (unsigned)timer > XRT_CHANNEL_DEADLINE_CANCELLED) return XRT_MANAGED_ARGUMENT;
    return wait_new(end, plan, message, wake, timer, empty);
}
XR_FUNC XrtManagedStatus xrt_channel_wait_take(XrtChannelWait *w, const XrtValuePlan *plan,
    void *empty, bool *ready, XrtChannelResult *result) {
    if (!w || w->held || !ready || !result || plan != w->endpoint->queue->element) return XRT_MANAGED_ARGUMENT;
    ChannelQueue *q = w->endpoint->queue;
    channel_lock(q);
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (w->state == WAIT_TAKEN) status = XRT_MANAGED_ARGUMENT;
    else if (w->state == WAIT_LINKED) *ready = false;
    else {
        if (w->result == XRT_CHANNEL_VALUE && q->stride)
            status = queue_move(q, w->value, empty);
        if (status == XRT_MANAGED_OK) {
            if (w->result == XRT_CHANNEL_VALUE) w->owns_value = false;
            w->state = WAIT_TAKEN; *ready = true; *result = w->result;
        }
    }
    channel_unlock(q);
    return status;
}

XR_FUNC bool xrt_channel_i64_held_take(XrtChannelWait *w, int64_t *value, bool *sending, XrtChannelResult *result) {
    if (!w || !w->held || w->state != WAIT_DONE) return false;
    ChannelHeld *h = (ChannelHeld *)w;
    *sending = h->sending;
    *result = w->result;
    if (w->result == XRT_CHANNEL_VALUE) *value = h->scalar;
    held_recycle(w);
    return true;
}
/* A held waiter is taken only by xrt_channel_i64_held_take. */
XR_FUNC XrtManagedStatus xrt_channel_wait_take_i64(XrtChannelWait *w, int64_t *value, bool *ready,
    bool *sending, XrtChannelResult *result) {
    if (!w || w->held || !value || !ready || !sending || !result) return XRT_MANAGED_ARGUMENT;
    /* The endpoint was admitted when this waiter was created and the waiter
     * owns it, so only the element still needs its i64 check. */
    ChannelEndpoint *end = w->endpoint;
    if (!end->queue || end->queue->element_kind != XRT_VALUE_I64) return XRT_MANAGED_ARGUMENT;
    *sending = end->sender;
    return xrt_channel_wait_take(w, end->queue->element, value, ready, result);
}
XR_FUNC XrtManagedStatus xrt_channel_wait_take_string(XrtChannelWait *w, XrtManagedHeader **empty,
    bool *ready, bool *sending, XrtChannelResult *result) {
    if (!w || w->held || !empty || *empty || !sending) return XRT_MANAGED_ARGUMENT;
    ChannelEndpoint *end = w->endpoint;
    *sending = end->sender;
    const XrtValuePlan *element = xrt_channel_endpoint_string_plan(&end->header,
        end->sender ? XRT_VALUE_SENDER_STRING : XRT_VALUE_RECEIVER_STRING);
    return xrt_channel_wait_take(w, element, empty, ready, result);
}

XR_FUNC bool xrt_channel_wait_finish(XrtChannelWait *w, XrtChannelResult result) {
    if (!w || (result != XRT_CHANNEL_CANCELLED && result != XRT_CHANNEL_TIMED_OUT &&
        result != XRT_CHANNEL_BAD_CLOCK)) return false;
    /* A completed held waiter is in no list; skip the queue lock. */
    if (w->held && w->state != WAIT_LINKED) return false;
    ChannelEndpoint *end = w->endpoint;
    ChannelQueue *q = end->queue;
    XrtChannelWait *notify = NULL;
    channel_lock(q);
    if (w->state == WAIT_LINKED) {
        ChannelWaitList *list = w->watching ? &q->watchers : end->sender ? &q->senders : &q->receivers;
        wait_finish_locked(list, w, result, &notify);
    }
    channel_unlock(q);
    bool cancelled = notify != NULL;
    wait_notify(notify);
    return cancelled;
}

XR_FUNC bool xrt_channel_wait_cancel(XrtChannelWait *w) {
    return xrt_channel_wait_finish(w, XRT_CHANNEL_CANCELLED);
}

XR_FUNC void xrt_channel_wait_drop(XrtChannelWait *w) {
    if (!w) return;
    xrt_channel_wait_cancel(w);
    if (w->held) held_recycle(w);
    else wait_release(w);
}

/* Generated C and the register VM use exactly the same terminal semantics.
 * A send on a closed transmitter panics. Loss of the receiving side cancels
 * the task, including when the sender was already parked. */
XR_FUNC XrtChannelI64Result xrt_channel_i64_outcome(bool sending, XrtChannelResult outcome,
    int64_t value, uint32_t source) {
    switch (outcome) {
    case XRT_CHANNEL_SENT:
        if (sending) return (XrtChannelI64Result){0};
        break;
    case XRT_CHANNEL_VALUE:
        if (!sending) return (XrtChannelI64Result){.value=value};
        break;
    case XRT_CHANNEL_CLOSED:
        if (sending) xrt_typed_panic(XR_ERR_CORO_CHANNEL_CLOSED, source);
        return (XrtChannelI64Result){.tag=3};
    case XRT_CHANNEL_NO_RECEIVERS:
    case XRT_CHANNEL_CANCELLED:
        xrt_single_raise_wait_cancelled(xrt_execution_tasks(), source);
    default: break;
    }
    xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
}

/* Every operation the common cases do not complete or park: entered locked
 * with nothing changed, it decides by the general operations, reports a
 * terminal outcome or why the caller cannot park, or grows an empty pool
 * outside the lock and attempts the operation again until it completes or
 * parks. */
static XR_NOINLINE XrtChannelI64Result channel_i64_begin_rest(XrtSingleScheduler *s, ChannelEndpoint *end,
    bool sending, int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    ChannelQueue *q = end->queue;
    if (s->multi) {
        /* Parking needs the scheduler lock, which precedes the queue lock.
         * The declined attempt changed nothing, so it simply runs again. A
         * failure below unwinds through this hold; its landing releases it. */
        channel_unlock(q);
        xrt_single_lock(s);
        channel_lock(q);
    }
    for (;;) {
        XrtChannelWait *notify = NULL, *parked = NULL;
        XrtChannelResult outcome;
        XrtManagedStatus status = channel_i64_locked(q, sending, &value, &outcome, &notify);
        if (channel_i64_blocked(status, outcome)) {
            parked = channel_i64_park_link(s, end, sending, value, false, &status);
            if (parked) wait_complete_all_locked(&q->watchers, XRT_CHANNEL_EMPTY, &notify);
        }
        channel_unlock(q);
        wait_notify(notify);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
        if (parked) {
            *empty = (XrtChannelI64Wait){.operation=parked, .ready=XRT_TASK_PARKED, .masked=xrt_single_cancel_masked(s)};
            xrt_single_unlock(s);
            return (XrtChannelI64Result){0};
        }
        if (!channel_i64_blocked(status, outcome)) {
            xrt_single_unlock(s);
            return xrt_channel_i64_outcome(sending, outcome, value, source);
        }
        status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
        if (status == XRT_MANAGED_OK) status = xrt_metadata_pool_grow(s->billing, &s->channel_waits, sizeof(ChannelHeld));
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
        held_prepare(s, s->channel_waits.head);
        channel_lock(q);
    }
}
/* The admission the inline part declined: fails on an invalid operation.
 * The caller then delivers a pending cancellation where it checkpoints, and
 * decides the operation under the lock by the general operations. */
static inline bool channel_i64_wait_empty(const XrtChannelI64Wait *wait) {
    return wait && !wait->operation && !wait->ready;
}
static ChannelEndpoint *channel_i64_admitted(XrtSingleScheduler *s, XrtManagedHeader *endpoint, bool sending,
    const XrtChannelI64Wait *wait, uint32_t source) {
    if (!channel_i64_wait_empty(wait)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    ChannelEndpoint *end = channel_endpoint(endpoint);
    if (!s || !end || end->sender != sending || !end->queue || end->queue->element_kind != XRT_VALUE_I64)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    return end;
}
/* How the inline part of a begin left the operation: done, with the value
 * a completed receive took; not admitted; or admitted and locked for the
 * general operations. */
typedef enum ChannelI64Begin { CHANNEL_I64_BEGUN, CHANNEL_I64_ADMIT, CHANNEL_I64_REST } ChannelI64Begin;
typedef struct ChannelI64Begun {
    ChannelI64Begin step;
    int64_t value;
} ChannelI64Begun;
/* One blocking i64 send or receive of the running task, or of the root when
 * no task runs. A single locked step either completes it with a held peer or
 * parks the caller on a held waiter from the scheduler's pool; once the pool
 * has grown, parking neither allocates nor bills. A parked operation fills
 * empty, which the caller passes zeroed, and returns zero; the held waiter
 * carries the send payload for the entire suspension. With checkpoint set, a
 * pending cancellation leaves the operation to the admission, which delivers
 * it first. This part calls nothing: each entry continues every other case in
 * a function of its own exact type, so that the common cases run without a
 * frame. */
static XR_AINLINE ChannelI64Begun channel_i64_begin_inline(XrtSingleScheduler *s, XrtManagedHeader *endpoint,
    bool sending, int64_t value, XrtChannelI64Wait *empty, bool checkpoint) {
    ChannelEndpoint *end = (ChannelEndpoint *)endpoint;
    if (XR_UNLIKELY(!s || !channel_i64_wait_empty(empty) || !xrt_managed_layout_known(endpoint, &channel_end_spec) || end->sender != sending ||
        !end->queue || end->queue->element_kind != XRT_VALUE_I64 || (checkpoint && xrt_single_cancel_due(s))))
        return (ChannelI64Begun){.step=CHANNEL_I64_ADMIT};
    ChannelQueue *q = end->queue;
    XrtChannelWait *peer = NULL;
    channel_lock(q);
    ChannelI64Step step = channel_i64_fast_locked(q, sending, true, &value, &peer);
    if (XR_LIKELY(step == CHANNEL_I64_DONE)) {
        channel_unlock(q);
        channel_i64_deliver_held((ChannelHeld *)peer);
        return (ChannelI64Begun){.step=CHANNEL_I64_BEGUN, .value=sending ? 0 : value};
    }
    if (XR_LIKELY(step == CHANNEL_I64_BLOCKED) && !s->multi) {
        XrtManagedStatus why = XRT_MANAGED_OK;
        XrtChannelWait *parked = channel_i64_park_link(s, end, sending, value, true, &why);
        if (XR_LIKELY(parked != NULL)) {
            channel_unlock(q);
            *empty = (XrtChannelI64Wait){.operation=parked, .ready=XRT_TASK_PARKED, .masked=xrt_single_cancel_masked(s)};
            return (ChannelI64Begun){.step=CHANNEL_I64_BEGUN};
        }
    }
    return (ChannelI64Begun){.step=CHANNEL_I64_REST};
}
XR_FUNC XrtChannelI64Result xrt_channel_i64_begin(XrtManagedHeader *endpoint, bool sending, int64_t value,
    XrtChannelI64Wait *empty, uint32_t source) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    ChannelI64Begun begun = channel_i64_begin_inline(s, endpoint, sending, value, empty, false);
    if (XR_LIKELY(begun.step == CHANNEL_I64_BEGUN)) return (XrtChannelI64Result){.value=begun.value};
    ChannelEndpoint *end = (ChannelEndpoint *)endpoint;
    if (begun.step == CHANNEL_I64_ADMIT) {
        end = channel_i64_admitted(s, endpoint, sending, empty, source);
        channel_lock(end->queue);
    }
    return channel_i64_begin_rest(s, end, sending, value, empty, source);
}
static XR_NOINLINE XrtChannelI64Result channel_i64_send_admit(XrtSingleScheduler *s, XrtManagedHeader *sender,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    ChannelEndpoint *end = channel_i64_admitted(s, sender, true, empty, source);
    xrt_single_checkpoint(s, source);
    channel_lock(end->queue);
    return channel_i64_begin_rest(s, end, true, value, empty, source);
}
static XR_NOINLINE XrtChannelI64Result channel_i64_send_rest(XrtSingleScheduler *s, XrtManagedHeader *sender,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_begin_rest(s, (ChannelEndpoint *)sender, true, value, empty, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_begin(XrtSingleScheduler *s, XrtManagedHeader *sender,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    XR_DCHECK(s == xrt_execution_tasks(), "a step passes the scheduler it runs on");
    ChannelI64Begun begun = channel_i64_begin_inline(s, sender, true, value, empty, true);
    if (XR_LIKELY(begun.step == CHANNEL_I64_BEGUN)) return (XrtChannelI64Result){0};
    if (begun.step == CHANNEL_I64_ADMIT) XR_MUSTTAIL return channel_i64_send_admit(s, sender, value, empty, source);
    XR_MUSTTAIL return channel_i64_send_rest(s, sender, value, empty, source);
}
static XR_NOINLINE XrtChannelI64Result channel_i64_recv_admit(XrtSingleScheduler *s, XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, uint32_t source) {
    ChannelEndpoint *end = channel_i64_admitted(s, receiver, false, empty, source);
    xrt_single_checkpoint(s, source);
    channel_lock(end->queue);
    return channel_i64_begin_rest(s, end, false, 0, empty, source);
}
static XR_NOINLINE XrtChannelI64Result channel_i64_recv_rest(XrtSingleScheduler *s, XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_begin_rest(s, (ChannelEndpoint *)receiver, false, 0, empty, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_begin(XrtSingleScheduler *s, XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, uint32_t source) {
    XR_DCHECK(s == xrt_execution_tasks(), "a step passes the scheduler it runs on");
    ChannelI64Begun begun = channel_i64_begin_inline(s, receiver, false, 0, empty, true);
    if (XR_LIKELY(begun.step == CHANNEL_I64_BEGUN)) return (XrtChannelI64Result){.value=begun.value};
    if (begun.step == CHANNEL_I64_ADMIT) XR_MUSTTAIL return channel_i64_recv_admit(s, receiver, empty, source);
    XR_MUSTTAIL return channel_i64_recv_rest(s, receiver, empty, source);
}
XR_FUNC XrtChannelI64Result xrt_channel_i64_finish_wait(XrtChannelI64Wait *wait, bool timed, uint32_t source) {
    if (!wait || !wait->operation || !wait->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    int64_t value = 0;
    bool sending = false, ready = false;
    XrtChannelResult outcome;
    if (xrt_channel_i64_held_take(wait->operation, &value, &sending, &outcome)) {
        *wait = (XrtChannelI64Wait){0};
    } else {
        XrtManagedStatus status = xrt_channel_wait_take_i64(wait->operation, &value, &ready, &sending, &outcome);
        xrt_native_channel_i64_wait_drop(wait);
        if (status != XRT_MANAGED_OK || !ready)
            xrt_native_managed_failure(status != XRT_MANAGED_OK ? status : XRT_MANAGED_ARGUMENT, source);
    }
    if (timed) {
        if (outcome == XRT_CHANNEL_TIMED_OUT) return (XrtChannelI64Result){.tag=2};
        if (outcome == XRT_CHANNEL_CLOSED || outcome == XRT_CHANNEL_NO_RECEIVERS) return (XrtChannelI64Result){.tag=3};
        if (outcome == XRT_CHANNEL_BAD_CLOCK) xrt_execution_timer_clock_failure(source);
    }
    return xrt_channel_i64_outcome(sending, outcome, value, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_finish(XrtChannelI64Wait *wait, uint32_t source) {
    return xrt_channel_i64_finish_wait(wait, false, source);
}
/* A failed dependency of a resumed channel step leaves through its result. */
static XR_NORET XR_NOINLINE void channel_i64_resume_failed(XrtTaskResult dependency, uint32_t source) {
    xrt_native_task_check_result(dependency, source);
    xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
}
/* Every resume the inline path declined, with the dependency already checked. */
static XR_NOINLINE XrtChannelI64Result channel_i64_resume_rest(XrtChannelI64Wait *wait, XrtManagedRoot *root,
    XrtManagedFrame **parked, XrtManagedFrameLocations *homes, uint32_t source) {
    if (*parked) {
        XrtManagedStatus status = xrt_managed_frame_attach(root, parked, homes);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    }
    XrtChannelWait *w = wait->operation;
    if (!w || !w->held || w->state != WAIT_DONE || !wait->ready) return xrt_channel_i64_finish_wait(wait, false, source);
    ChannelHeld *h = (ChannelHeld *)w;
    bool sending = h->sending;
    XrtChannelResult outcome = w->result;
    int64_t value = h->scalar;
    held_recycle(w);
    *wait = (XrtChannelI64Wait){0};
    return xrt_channel_i64_outcome(sending, outcome, value, source);
}
/* The common resume, a completed held waiter whose recycling releases
 * nothing, calls nothing; every other case continues in a tail-called
 * function. */
XRAY_API XrtChannelI64Result xrt_native_channel_i64_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtManagedRoot *root, XrtManagedFrame **parked, XrtManagedFrameLocations *homes, uint32_t source) {
    if (XR_UNLIKELY(dependency.kind != XRT_TASK_VALUE || dependency.failure)) channel_i64_resume_failed(dependency, source);
    XR_DCHECK(homes && xrt_managed_frame_locations_empty(homes), "a resumed frame fills empty homes");
    XrtChannelWait *w = wait->operation;
    XrtManagedFrame *frame = *parked;
    if (XR_UNLIKELY(!w || !w->held || w->state != WAIT_DONE || !wait->ready ||
        (frame && (frame->root || !root || root->busy))))
        return channel_i64_resume_rest(wait, root, parked, homes, source);
    ChannelHeld *h = (ChannelHeld *)w;
    XrtSingleScheduler *s = h->scheduler;
    XrtSingleTask *t = h->park.task;
    ChannelEndpoint *end = w->endpoint;
    /* Recycling stays inline unless it retires the task, overflows the pool,
     * releases the endpoint's last reference or needs the scheduler lock. */
    if (XR_UNLIKELY(s->multi || s->disposing || (t && !t->owners &&
            t->pins == ((atomic_load_explicit(&t->life, memory_order_relaxed) & TASK_LIFE_DONE) ? 1u : 0u)) ||
        s->channel_waits.count >= XRT_METADATA_POOL_LIMIT || xr_signed_rc_read(&end->header.references) <= 1))
        return channel_i64_resume_rest(wait, root, parked, homes, source);
    if (frame) {
        frame->root = root;
        frame->previous = root->top;
        root->top = frame;
        *parked = NULL;
        *homes = xrt_managed_frame_locations(frame);
    }
    bool sending = h->sending;
    XrtChannelResult outcome = w->result;
    int64_t value = h->scalar;
    if (t) --t->pins;
    xrt_metadata_pool_push(s->billing, &s->channel_waits, h);
    atomic_store_explicit(&end->header.references, xr_signed_rc_read(&end->header.references) - 1,
        memory_order_relaxed);
    *wait = (XrtChannelI64Wait){0};
    if (XR_LIKELY(outcome == (sending ? XRT_CHANNEL_SENT : XRT_CHANNEL_VALUE)))
        return (XrtChannelI64Result){.value=sending ? 0 : value};
    return xrt_channel_i64_outcome(sending, outcome, value, source);
}
