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

static void held_recycle(XrtChannelWait *w) {
    ChannelHeld *h = (ChannelHeld *)w;
    XrtSingleScheduler *s = h->scheduler;
    ChannelEndpoint *end = w->endpoint;
    xrt_single_park_drop(s, h->park);
    xrt_metadata_pool_push(s->billing, &s->channel_waits, h);
    xrt_managed_drop(&end->header);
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

static void wait_notify(XrtChannelWait *w) {
    while (w) {
        XrtChannelWait *next = w->next;
        w->next = NULL;
        if (w->held) {
            /* Unparking only enqueues, so the owner cannot recycle it here. */
            ChannelHeld *h = (ChannelHeld *)w;
            xrt_single_unpark(h->scheduler, h->park);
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
        }
    }
    if (status != XRT_MANAGED_OK) { wait_release(w); return status; }

    XrtChannelWait *notify = NULL;
    channel_lock(q);
    if (failed) w->result = timer == XRT_CHANNEL_DEADLINE_BAD_CLOCK ? XRT_CHANNEL_BAD_CLOCK : XRT_CHANNEL_CANCELLED;
    else status = end->sender ? channel_send_locked(q, w->value, &w->result, &notify, NULL) :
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
XR_FUNC XrtManagedStatus xrt_channel_i64_block(XrtSingleScheduler *s, XrtManagedHeader *endpoint, bool sending,
    int64_t *value, XrtChannelWait **empty, XrtChannelResult *result) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    if (!s || !end || end->sender != sending || !end->queue || !end->queue->i64 || !value || !empty || *empty || !result)
        return XRT_MANAGED_ARGUMENT;
    ChannelQueue *q = end->queue;
    for (;;) {
        XrtChannelWait *notify = NULL;
        ChannelHeld *h = NULL;
        bool owned = false;
        channel_lock(q);
        XrtManagedStatus status = sending ? channel_send_locked(q, value, result, &notify, NULL) :
            channel_recv_locked(q, value, result, &notify, NULL);
        bool blocked = status == XRT_MANAGED_OK && (*result == XRT_CHANNEL_FULL || *result == XRT_CHANNEL_EMPTY);
        /* A blocked attempt changed nothing, so parking can still fail cleanly. */
        if (blocked && (h = xrt_metadata_pool_pop(&s->channel_waits))) {
            XrtSinglePark park = {0};
            owned = xrt_managed_retain(&end->header);
            status = owned ? xrt_single_park(s, held_revoke, &h->wait, &park) : XRT_MANAGED_REFCOUNT;
            if (status == XRT_MANAGED_OK) {
                *h = (ChannelHeld){.wait={.endpoint=end, .value=&h->scalar, .state=WAIT_LINKED, .held=true},
                    .scheduler=s, .park=park, .scalar=sending ? *value : 0, .sending=sending};
                ChannelWaitList *list = sending ? &q->senders : &q->receivers;
                h->wait.prev = list->tail;
                if (list->tail) list->tail->next = &h->wait; else list->head = &h->wait;
                list->tail = &h->wait;
                wait_complete_all_locked(&q->watchers, XRT_CHANNEL_EMPTY, &notify);
            } else {
                xrt_metadata_pool_push(s->billing, &s->channel_waits, h);
                h = NULL;
            }
        }
        channel_unlock(q);
        /* The caller's reference keeps this end alive; drop only after unlocking. */
        if (owned && status != XRT_MANAGED_OK) xrt_managed_drop(&end->header);
        wait_notify(notify);
        if (status != XRT_MANAGED_OK || !blocked) return status;
        if (h) {
            *empty = &h->wait;
            return XRT_MANAGED_OK;
        }
        /* Grow the pool outside the lock, then attempt again from the start. */
        status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
        if (status == XRT_MANAGED_OK) status = xrt_metadata_pool_grow(s->billing, &s->channel_waits, sizeof(ChannelHeld));
        if (status != XRT_MANAGED_OK) return status;
    }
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

XR_FUNC XrtManagedStatus xrt_channel_wait_take_i64(XrtChannelWait *w, int64_t *value, bool *ready,
    bool *sending, XrtChannelResult *result) {
    if (!w || !value || !ready || !sending || !result) return XRT_MANAGED_ARGUMENT;
    if (w->held) {
        ChannelHeld *h = (ChannelHeld *)w;
        if (w->state == WAIT_TAKEN) return XRT_MANAGED_ARGUMENT;
        *ready = w->state == WAIT_DONE;
        if (!*ready) return XRT_MANAGED_OK;
        w->state = WAIT_TAKEN;
        *sending = h->sending;
        *result = w->result;
        if (w->result == XRT_CHANNEL_VALUE) *value = h->scalar;
        return XRT_MANAGED_OK;
    }
    /* The endpoint was admitted when this waiter was created and the waiter
     * owns it, so only the element still needs its i64 check. */
    ChannelEndpoint *end = w->endpoint;
    if (!end->queue || !end->queue->i64) return XRT_MANAGED_ARGUMENT;
    *sending = end->sender;
    return xrt_channel_wait_take(w, end->queue->element, value, ready, result);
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
