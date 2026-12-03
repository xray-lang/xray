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
static bool channel_i64_blocked(XrtManagedStatus status, XrtChannelResult result) {
    return status == XRT_MANAGED_OK && (result == XRT_CHANNEL_FULL || result == XRT_CHANNEL_EMPTY);
}
/* Entered with the queue locked after an attempt that blocked and changed
 * nothing, so parking can still fail cleanly; returns with it unlocked. Grows
 * the pool outside the lock when it is empty, then attempts again. */
static XR_NOINLINE XrtManagedStatus channel_i64_park(XrtSingleScheduler *s, ChannelEndpoint *end, bool sending,
    int64_t *value, XrtChannelWait **parked, XrtChannelResult *result, XrtChannelWait *notify) {
    ChannelQueue *q = end->queue;
    for (;;) {
        XrtManagedStatus status = XRT_MANAGED_OK;
        bool owned = false;
        ChannelHeld *h = xrt_metadata_pool_pop(&s->channel_waits);
        if (h) {
            XrtSinglePark park = {0};
            owned = xr_signed_rc_retain(&end->header.references);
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
        if (status != XRT_MANAGED_OK) return status;
        if (h) {
            *parked = &h->wait;
            return XRT_MANAGED_OK;
        }
        status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
        if (status == XRT_MANAGED_OK) status = xrt_metadata_pool_grow(s->billing, &s->channel_waits, sizeof(ChannelHeld));
        if (status != XRT_MANAGED_OK) return status;
        notify = NULL;
        channel_lock(q);
        status = channel_i64_locked(q, sending, value, result, &notify);
        if (!channel_i64_blocked(status, *result)) {
            channel_unlock(q);
            wait_notify(notify);
            return status;
        }
    }
}
/* Blocking i64 operation of the running task, or of the root when no task
 * runs. One locked attempt either completes it or parks the caller on a held
 * waiter from the scheduler's pool; once the pool has grown, parking neither
 * allocates nor bills. A parked operation reports FULL or EMPTY. */
static XrtManagedStatus channel_i64_attempt(XrtSingleScheduler *s, ChannelEndpoint *end, bool sending,
    int64_t *value, XrtChannelWait **parked, XrtChannelResult *result) {
    ChannelQueue *q = end->queue;
    XrtChannelWait *notify = NULL;
    channel_lock(q);
    XrtManagedStatus status = channel_i64_locked(q, sending, value, result, &notify);
    if (XR_UNLIKELY(channel_i64_blocked(status, *result)))
        return channel_i64_park(s, end, sending, value, parked, result, notify);
    channel_unlock(q);
    wait_notify(notify);
    return status;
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
XR_FUNC XrtSingleScheduler *xrt_channel_held_scheduler(const XrtChannelWait *w) {
    return w && w->held ? ((const ChannelHeld *)w)->scheduler : NULL;
}
/* A held waiter is taken only by xrt_channel_i64_held_take. */
XR_FUNC XrtManagedStatus xrt_channel_wait_take_i64(XrtChannelWait *w, int64_t *value, bool *ready,
    bool *sending, XrtChannelResult *result) {
    if (!w || w->held || !value || !ready || !sending || !result) return XRT_MANAGED_ARGUMENT;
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
        xrt_value_failure(XR_XIR_VALUE_CANCELLED, source);
    default: break;
    }
    xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
}

static XrtChannelI64Result channel_i64_begin(XrtSingleScheduler *s, XrtManagedHeader *endpoint, bool sending,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    if (XR_UNLIKELY(!s || !end || end->sender != sending || !end->queue || !end->queue->i64 ||
        !empty || empty->operation || empty->ready)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtChannelResult outcome;
    XrtChannelWait *operation = NULL;
    XrtManagedStatus status = channel_i64_attempt(s, end, sending, &value, &operation, &outcome);
    if (XR_UNLIKELY(status != XRT_MANAGED_OK)) xrt_native_managed_failure(status, source);
    if (operation) {
        /* The held waiter carries the send payload for the entire suspension. */
        *empty = (XrtChannelI64Wait){.operation=operation, .ready=XRT_TASK_PARKED, .masked=s->native_cancel_mask};
        return (XrtChannelI64Result){0};
    }
    if (outcome == (sending ? XRT_CHANNEL_SENT : XRT_CHANNEL_VALUE))
        return (XrtChannelI64Result){.value=sending ? 0 : value};
    return xrt_channel_i64_outcome(sending, outcome, value, source);
}
XR_FUNC XrtChannelI64Result xrt_channel_i64_begin(XrtManagedHeader *endpoint, bool sending, int64_t value,
    XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_begin(xrt_execution_tasks(), endpoint, sending, value, empty, source);
}
static XrtChannelI64Result channel_i64_checked_begin(XrtManagedHeader *endpoint, bool sending,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    xrt_single_checkpoint(s, source);
    return channel_i64_begin(s, endpoint, sending, value, empty, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_begin(XrtManagedHeader *sender,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_checked_begin(sender, true, value, empty, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_begin(XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_checked_begin(receiver, false, 0, empty, source);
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
XRAY_API XrtChannelI64Result xrt_native_channel_i64_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtManagedFrame **parked, XrtManagedRoot **root, XrtManagedFrameLocations *homes, uint32_t source) {
    if (dependency.kind != XRT_TASK_VALUE || dependency.failure) xrt_native_task_check_result(dependency, source);
    if (*parked) {
        /* The scheduler a held waiter parks on runs this step; its values own
         * the managed Root, so no execution lookup is needed. */
        XrtSingleScheduler *s = xrt_channel_held_scheduler(wait->operation);
        *root = xrt_value_root_managed(s ? s->values : NULL, source);
        XrtManagedStatus status = xrt_managed_frame_resume(*root, parked, homes);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    }
    return xrt_channel_i64_finish_wait(wait, false, source);
}
