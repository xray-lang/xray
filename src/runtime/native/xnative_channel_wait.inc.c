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
/* A timed operation's deadline, armed without the scheduler lock once the
 * waiter is linked. The waiter's first timed operation makes it and the
 * waiter keeps it, so a parker that never times an operation does not carry
 * it. Its notification times the waiter out and then stores done, its last
 * touch of the waiter. */
typedef struct ChannelHeldTimer {
    XrtTimerEntry entry;
    uint64_t generation;
    _Atomic(bool) done;
} ChannelHeldTimer;
/* A held waiter is the blocking one-word operation, an i64 or a String
 * reference, of one parked task or root. Each parker makes its own with its
 * first blocking operation and keeps it, so it is charged once and never per
 * operation: a parker has at most one such operation in flight. While in use
 * it owns its endpoint, since the blocking operation may be the program's
 * last use of that end, which must stay open until the operation completes.
 * A word it owns, a String not yet sent or one received and not yet taken,
 * goes with the operation. Completion unparks the owner outside the lock, and
 * the owner does not resume before that wakeup. */
typedef struct ChannelHeld {
    XrtChannelWait wait;
    XrtScheduler *scheduler;
    XrtTaskPark park;
    int64_t scalar;
    ChannelHeldTimer *timer;
} ChannelHeld;
/* Every parked task keeps one: on 64-bit hosts it fills a 128-byte block. */
_Static_assert(sizeof(void *) != 8 || sizeof(ChannelHeld) <= 128, "a held waiter fits 128 bytes");
/* The parker's own held waiter: the running task's, or the root's. */
static XR_AINLINE ChannelHeld *held_of(XrtScheduler *s, XrtTask *t) {
    return t ? t->held : s->root_held;
}
/* Outside every channel lock; the root holds the scheduler lock. */
static XrtManagedStatus held_make(XrtScheduler *s, XrtTask *t) {
    XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
    void *block = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(s->billing, sizeof(ChannelHeld), &block);
    if (status != XRT_MANAGED_OK) return status;
    ChannelHeld *h = block;
    *h = (ChannelHeld){.wait={.value=&h->scalar, .held=true}, .scheduler=s};
    if (t) t->held = h;
    else s->root_held = h;
    return XRT_MANAGED_OK;
}
/* Outside every channel lock; the root holds the scheduler lock. */
static XrtManagedStatus held_timer_make(XrtScheduler *s, ChannelHeld *h) {
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing, sizeof(ChannelHeldTimer), &block);
    if (status != XRT_MANAGED_OK) return status;
    ChannelHeldTimer *timer = block;
    *timer = (ChannelHeldTimer){0};
    atomic_init(&timer->done, false);
    h->timer = timer;
    return XRT_MANAGED_OK;
}
XR_FUNC void xrt_channel_held_free(XrtScheduler *s, void *held) {
    ChannelHeld *h = held;
    XR_CHECK(!h->wait.endpoint, "a held waiter is freed only between operations");
    if (h->timer) xrt_managed_metadata_free(s->billing, h->timer, sizeof(*h->timer));
    xrt_managed_metadata_free(s->billing, h, sizeof(*h));
}
static void held_drop_word(ChannelHeld *h) {
    XrtManagedHeader *string = NULL;
    memcpy(&string, &h->scalar, sizeof(string));
    h->scalar = 0;
    xrt_managed_drop(string);
}
/* Before a timed waiter is used again: its deadline is unlinked, or the
 * notification that took it is done with the waiter. */
static XR_NOINLINE void held_timer_stop(ChannelHeld *h) {
    h->wait.timed = false;
    if (xrt_sched_timer_cancel(&h->timer->entry, h->timer->generation)) return;
    while (!atomic_load_explicit(&h->timer->done, memory_order_acquire)) XR_CPU_PAUSE();
}
/* The operation is over: the parker may use its waiter again. */
static XR_AINLINE void held_recycle(XrtChannelWait *w) {
    if (XR_UNLIKELY(w->timed)) held_timer_stop((ChannelHeld *)w);
    ChannelEndpoint *end = w->endpoint;
    if (XR_UNLIKELY(w->owns_value) && end->queue->element_kind == XRT_VALUE_STRING) held_drop_word((ChannelHeld *)w);
    w->owns_value = false;
    w->endpoint = NULL;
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
    if (w->wake.drop) w->wake.drop(w->wake.context);
    if (w->cache) xrt_sched_meta_free(w->cache, w, bytes);
    else xrt_managed_metadata_free_aligned(q->billing, w, bytes, alignment);
    xrt_managed_drop(&end->header);
}

/* The queue has completed the operation; waking the parked owner only
 * enqueues it, and nothing touches the waiter after that wakeup. */
static XR_AINLINE void channel_i64_deliver_held(ChannelHeld *h) {
    xrt_sched_unpark(h->scheduler,h->park);
}
static void wait_notify(XrtChannelWait *w) {
    while (w) {
        XrtChannelWait *next = w->next;
        w->next = NULL;
        if (w->held) {
            channel_i64_deliver_held((ChannelHeld *)w);
        } else {
            if (w->wake.ready) w->wake.ready(w->wake.context);
            wait_release(w); /* the list's reference survives a reentrant callback */
        }
        w = next;
    }
}

/* A waiter the peer completes is released on the peer's runner, and so is
 * a selection it keeps alive. With several processors the endpoint such a
 * waiter holds therefore takes a shared count first. A held waiter is
 * recycled by its own parker and needs none. */
static XrtManagedStatus endpoint_share(ChannelEndpoint *end) {
    const XrtScheduler *s = xrt_execution_tasks();
    if (!s || s->requested_workers < 2) return XRT_MANAGED_OK;
    return xrt_managed_publish(end->queue->billing, &end->header);
}

/* The generic waiter owns its result and wake context. Its notification
 * reference survives a wake that immediately resumes the receiving task. */
typedef struct ChannelParkedReceive {
    XrtChannelWait wait;
    XrtScheduler *scheduler;
    XrtTaskPark park;
} ChannelParkedReceive;
_Static_assert(alignof(ChannelParkedReceive) == alignof(XrtChannelWait), "parked receive uses waiter alignment");

static void parked_receive_ready(void *context) {
    const ChannelParkedReceive *receive = context;
    xrt_sched_unpark(receive->scheduler, receive->park);
}

static void parked_once_unpin(void *context) {
    ChannelParkedReceive *receive = context;
    xrt_sched_unpin(receive->scheduler, receive->park.task);
}

static bool parked_receive_revoke(void *context) {
    return xrt_channel_wait_cancel(context);
}

static XrtManagedStatus wait_new(ChannelEndpoint *end, const XrtValuePlan *plan, const void *message,
    XrtChannelWake wake, XrtScheduler *scheduler, XrtChannelWait **empty) {
    XRT_PROVEN(end && empty && !*empty && plan == end->queue->element &&
        (message || !end->sender || !end->queue->stride) &&
        (wake.lease.retain != NULL) == (wake.lease.drop != NULL),
        "a channel wait names its endpoint's element plan, its message and a complete lease");
    ChannelQueue *q = end->queue;
    XR_DCHECK(!scheduler || (!end->sender && q->stride &&
        (q->element_kind == XRT_VALUE_ARRAY_U8 || q->element_kind == XRT_VALUE_I64)),
        "the owned scheduled wait receives a byte array or Once token");
    size_t offset = 0, bytes = scheduler ? sizeof(ChannelParkedReceive) : sizeof(XrtChannelWait);
    size_t alignment = alignof(XrtChannelWait);
    if (q->stride) {
        alignment = wait_alignment(q);
        /* Channel element alignment is a validated power of two. */
        size_t padding = (0u - bytes) & (alignment - 1u);
        if (padding > SIZE_MAX - bytes || q->stride > SIZE_MAX - bytes - padding) return XRT_MANAGED_OVERFLOW;
        offset = bytes + padding;
        bytes = offset + q->stride;
    }
    void *block = NULL;
    XrtManagedStatus status = endpoint_share(end);
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate_aligned(q->billing, bytes, alignment, &block);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_managed_retain(&end->header)) {
        xrt_managed_metadata_free_aligned(q->billing, block, bytes, alignment);
        return XRT_MANAGED_REFCOUNT;
    }
    ChannelParkedReceive *receive = scheduler ? block : NULL;
    if (receive) *receive = (ChannelParkedReceive){.scheduler=scheduler};
    XrtChannelWait *w = receive ? &receive->wait : block;
    *w = (XrtChannelWait){.endpoint=end, .value=offset ? (uint8_t *)block + offset : NULL};
    atomic_init(&w->refs, 1);
    if (wake.lease.retain && !wake.lease.retain(wake.lease.context)) {
        wait_release(w);
        return XRT_MANAGED_REFCOUNT;
    }
    w->wake = (ChannelWaitWake){.ready=wake.ready, .context=wake.lease.context, .drop=wake.lease.drop};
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
    bool root = scheduler && !xrt_task_current(scheduler);
    if (root) xrt_sched_lock(scheduler);
    channel_lock(q);
    XrtChannelResult first = XRT_CHANNEL_EMPTY;
    status = end->sender ? channel_send_locked(q, w->value, &first, &notify, NULL, NULL, false) :
        channel_recv_locked(q, w->value, &first, &notify, NULL);
    w->result = (uint8_t)first;
    bool blocked = status == XRT_MANAGED_OK && (first == XRT_CHANNEL_FULL || first == XRT_CHANNEL_EMPTY);
    /* Arm while the queue still proves the receive is empty, before another
     * task can see the waiter. A failed arm leaves the queue untouched. */
    XrtTask *pinned = NULL;
    if (receive && blocked) {
        XrtTask *actor = q->element_kind == XRT_VALUE_I64 ? xrt_task_current(scheduler) : NULL;
        if (actor) {
            status = xrt_sched_pin(actor);
            if (status == XRT_MANAGED_OK) pinned = actor;
        }
        if (status == XRT_MANAGED_OK)
            status = xrt_sched_park_arm(scheduler, parked_receive_revoke, w, &receive->park);
        if (status == XRT_MANAGED_OK)
            w->wake = (ChannelWaitWake){.ready=parked_receive_ready, .context=receive,
                .drop=pinned ? parked_once_unpin : NULL};
    }
    if (status == XRT_MANAGED_OK) {
        atomic_fetch_add_explicit(&w->refs, 1, memory_order_relaxed);
        if (blocked) {
            ChannelWaitList *list = end->sender ? &q->senders : &q->receivers;
            w->state = WAIT_LINKED; w->prev = list->tail;
            if (list->tail) list->tail->next = w; else list->head = w;
            list->tail = w;
            wait_complete_all_locked(&q->watchers, XRT_CHANNEL_EMPTY, &notify);
        } else {
            w->state = WAIT_DONE;
            if (w->result == XRT_CHANNEL_VALUE) w->owns_value = true;
            w->next = notify; notify = w;
        }
        *empty = w;
    }
    channel_unlock(q);
    if (root) xrt_sched_unlock(scheduler);
    wait_notify(notify);
    if (status != XRT_MANAGED_OK) {
        if (pinned) xrt_sched_unpin(scheduler, pinned);
        wait_release(w);
    }
    return status;
}

static bool held_revoke(void *context) {
    return xrt_channel_wait_cancel(context);
}
/* A timed operation's deadline fell due, the clock failed, or the timers
 * shut down: a waiter still linked completes with that outcome, cancelled
 * for a shutdown, and its owner wakes. A waiter a peer or a cancellation
 * completed first is left alone, and so is everything while the scheduler
 * is disposed. */
static void held_timeout(void *context, XrtTimerEvent event) {
    ChannelHeld *h = context;
    if (!h->scheduler->disposing)
        (void)xrt_channel_wait_finish(&h->wait, event == XRT_TIMER_DUE ? XRT_CHANNEL_TIMED_OUT :
            event == XRT_TIMER_CLOCK_FAILED ? XRT_CHANNEL_BAD_CLOCK : XRT_CHANNEL_CANCELLED);
    atomic_store_explicit(&h->timer->done, true, memory_order_release);
}
static bool channel_i64_blocked(XrtManagedStatus status, XrtChannelResult result) {
    return status == XRT_MANAGED_OK && (result == XRT_CHANNEL_FULL || result == XRT_CHANNEL_EMPTY);
}
/* Entered holding the queue lock after an attempt that blocked and changed
 * nothing, and the scheduler lock when the parker is the root; keeps both.
 * Links the parker's free held waiter, whose queue has no watcher left to
 * complete. Otherwise changes nothing and returns NULL with the reason the
 * caller cannot park. */
static XR_AINLINE XrtChannelWait *channel_i64_park_link(XrtScheduler *s, ChannelHeld *h, ChannelEndpoint *end,
    bool sending, int64_t value, XrtManagedStatus *why) {
    XR_DCHECK(h && !h->wait.endpoint, "a parker has one blocking one-word operation in flight");
    /* The positive count of a thread-local endpoint, inline. */
    int32_t references = xr_signed_rc_read(&end->header.references);
    if (XR_LIKELY(references > 0 && references < INT32_MAX))
        atomic_store_explicit(&end->header.references, references + 1, memory_order_relaxed);
    else if (XR_UNLIKELY(!xr_signed_rc_retain(&end->header.references))) {
        *why = XRT_MANAGED_REFCOUNT;
        return NULL;
    }
    XrtTaskPark park = {0};
    XRT_PROVEN(!s->disposing, "a held channel wait parks on a live scheduler");
    XrtManagedStatus status = xrt_sched_park_arm(s, held_revoke, &h->wait, &park);
    if (XR_UNLIKELY(status != XRT_MANAGED_OK)) {
        /* The caller's reference remains, so this cannot release the last. */
        (void)xr_signed_rc_release(&end->header.references);
        *why = status;
        return NULL;
    }
    ChannelQueue *q = end->queue;
    ChannelWaitList *list = sending ? &q->senders : &q->receivers;
    h->wait.endpoint = end;
    h->wait.prev = list->tail;
    h->wait.next = NULL;
    h->wait.state = WAIT_LINKED;
    h->wait.owns_value = sending;
    h->park = park;
    h->scalar = sending ? value : 0;
    h->wait.sending = sending;
    if (list->tail) list->tail->next = &h->wait; else list->head = &h->wait;
    list->tail = &h->wait;
    return &h->wait;
}
/* The running task spent its budget on operations that completed at once.
 * This one completed too: its outcome waits in the task's held waiter, which
 * wakes at once, and the step parks only to go to the back of its runner's
 * queue, so a tight channel loop cannot starve the runner's other tasks. A
 * received word is the waiter's until the task takes it. Returns false,
 * with the outcome left to the caller, when the task cannot park now. */
static XR_NOINLINE bool channel_budget_yield(XrtScheduler *s, XrtTask *t, ChannelEndpoint *end, bool sending,
    int64_t word, XrtChannelI64Wait *empty) {
    t->budget = XRT_TASK_BUDGET;
    if (s->disposing || (!t->held && held_make(s, t) != XRT_MANAGED_OK)) return false;
    ChannelHeld *h = t->held;
    if (h->wait.endpoint || !xr_signed_rc_retain(&end->header.references)) return false;
    XrtTaskPark park = {0};
    if (xrt_sched_park_arm(s, held_revoke, &h->wait, &park) != XRT_MANAGED_OK) {
        (void)xr_signed_rc_release(&end->header.references);
        return false;
    }
    h->wait.endpoint = end;
    h->wait.state = WAIT_DONE;
    h->wait.result = (uint8_t)(sending ? XRT_CHANNEL_SENT : XRT_CHANNEL_VALUE);
    h->wait.owns_value = !sending;
    h->park = park;
    h->scalar = sending ? 0 : word;
    h->wait.sending = sending;
    t->yielded = true;
    xrt_sched_unpark(s, park);
    *empty = (XrtChannelI64Wait){.operation=&h->wait, .ready=XRT_TASK_PARKED, .masked=t->native_cancel_mask};
    return true;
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
    XRT_PROVEN(end && end->sender, "a send wait names a sender");
    return wait_new(end, plan, message, wake, NULL, empty);
}
XR_FUNC XrtManagedStatus xrt_channel_wait_recv(XrtManagedHeader *receiver, const XrtValuePlan *plan,
    XrtChannelWake wake, XrtChannelWait **empty) {
    ChannelEndpoint *end = channel_endpoint(receiver);
    XRT_PROVEN(end && !end->sender, "a receive wait names a receiver");
    return wait_new(end, plan, NULL, wake, NULL, empty);
}
XR_FUNC XrtManagedStatus xrt_channel_wait_take(XrtChannelWait *w, const XrtValuePlan *plan,
    void *empty, bool *ready, XrtChannelResult *result) {
    XRT_PROVEN(w && !w->held && ready && result && plan == w->endpoint->queue->element,
        "a wait result is taken with its element plan");
    ChannelQueue *q = w->endpoint->queue;
    channel_lock(q);
    XRT_PROVEN(w->state != WAIT_TAKEN, "a wait result is taken once");
    if (w->state == WAIT_LINKED) *ready = false;
    else {
        if (w->result == XRT_CHANNEL_VALUE && q->stride) queue_move(q, w->value, empty);
        if (w->result == XRT_CHANNEL_VALUE) w->owns_value = false;
        w->state = WAIT_TAKEN; *ready = true; *result = w->result;
    }
    channel_unlock(q);
    return XRT_MANAGED_OK;
}

static XrtManagedStatus byte_receive_take(XrtChannelWait *wait, XrtManagedHeader **empty,
    XrtChannelResult *result) {
    bool ready = false;
    XrtManagedStatus status = xrt_channel_wait_take(wait, wait->endpoint->queue->element, empty, &ready, result);
    XRT_PROVEN(status != XRT_MANAGED_OK || ready, "a settled byte receive has its result");
    return status;
}

static XrtManagedStatus byte_receive_check_owner(const ChannelQueue *queue) {
    /* A register worker has its own bound value root. The scheduler's
     * billing keeps tasks, while only the active root owns this endpoint. */
    XrtValueRoot *active = xrt_value_root_active();
    XRT_PROVEN(active && active->managed, "a byte receive runs in a root that holds native values");
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(active, &billing);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(queue->billing == billing, "a byte receive drains an endpoint of its active root");
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_channel_array_u8_recv_begin(XrtScheduler *scheduler, XrtManagedHeader *receiver,
    XrtChannelI64Wait *wait, XrtManagedHeader **empty, XrtChannelResult *result) {
    const XrtValuePlan *plan = xrt_channel_endpoint_plan(receiver, XRT_VALUE_RECEIVER_ARRAY_U8);
    XRT_PROVEN(scheduler && scheduler == xrt_execution_tasks() && scheduler->core && !scheduler->disposing &&
        plan && wait && !wait->operation && !wait->ready && empty && !*empty && result,
        "a byte receive starts from an empty wait on a byte receiver of a live scheduler");
    ChannelEndpoint *end = (ChannelEndpoint *)receiver;
    XrtManagedStatus status = atomic_load_explicit(&scheduler->fault, memory_order_relaxed);
    if (status != XRT_MANAGED_OK) return status;
    status = byte_receive_check_owner(end->queue);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_channel_try_recv(receiver, plan, empty, result);
    if (status != XRT_MANAGED_OK || *result != XRT_CHANNEL_EMPTY) return status;

    XrtChannelWait *operation = NULL;
    status = wait_new(end, plan, NULL, (XrtChannelWake){0}, scheduler, &operation);
    if (status != XRT_MANAGED_OK) return status;
    if (((ChannelParkedReceive *)operation)->park.epoch) {
        *wait = (XrtChannelI64Wait){.operation=operation, .ready=XRT_TASK_PARKED,
            .masked=xrt_sched_cancel_masked(scheduler)};
        return XRT_MANAGED_OK;
    }
    status = byte_receive_take(operation, empty, result);
    xrt_channel_wait_drop(operation);
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_array_u8_recv_finish(XrtChannelI64Wait *wait,
    XrtManagedHeader **empty, XrtChannelResult *result) {
    XRT_PROVEN(wait && wait->ready == XRT_TASK_PARKED && wait->operation &&
        wait->operation->wake.ready == parked_receive_ready && empty && !*empty && result,
        "a byte receive finishes a parked receive into an empty output");
    const ChannelParkedReceive *receive = (const ChannelParkedReceive *)wait->operation;
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(scheduler && receive->scheduler == scheduler, "a byte receive finishes in its own execution");
    XRT_PROVEN(receive->park.task ? receive->park.task == xrt_task_current(scheduler) :
        !xrt_task_current(scheduler) || xrt_task_current(scheduler)->root_continuation,
        "a byte receive finishes in the task that parked it");
    XrtManagedStatus status = byte_receive_check_owner(wait->operation->endpoint->queue);
    if (status == XRT_MANAGED_OK) status = byte_receive_take(wait->operation, empty, result);
    if (status == XRT_MANAGED_OK) xrt_native_channel_i64_wait_drop(wait);
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_once_recv_take(XrtChannelI64Wait *wait, int64_t *token, XrtChannelResult *result) {
    XRT_PROVEN(wait && wait->operation && !wait->operation->held && token && result,
        "a Once receive takes from its own parked receive");
    XrtChannelWait *operation = wait->operation;
    const XrtValuePlan *element = xrt_channel_endpoint_i64_plan(&operation->endpoint->header, XRT_VALUE_RECEIVER_I64);
    bool ready = false;
    XrtManagedStatus status = xrt_channel_wait_take(operation, element, token, &ready, result);
    XRT_PROVEN(status != XRT_MANAGED_OK || ready, "a settled Once receive has its token");
    if (status == XRT_MANAGED_OK) xrt_native_channel_i64_wait_drop(wait);
    return status;
}

XR_FUNC XrtManagedStatus xrt_channel_once_recv_begin(XrtScheduler *scheduler, XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, int64_t *token, XrtChannelResult *result) {
    const XrtValuePlan *element = xrt_channel_endpoint_i64_plan(receiver, XRT_VALUE_RECEIVER_I64);
    XRT_PROVEN(scheduler && scheduler == xrt_execution_tasks() && scheduler->core && !scheduler->disposing &&
        element && empty && !empty->operation && !empty->ready && token && result,
        "a Once receive starts from an empty wait on an integer receiver of a live scheduler");
    XrtChannelWait *operation = NULL;
    XrtManagedStatus status = wait_new((ChannelEndpoint *)receiver, element, NULL, (XrtChannelWake){0}, scheduler, &operation);
    if (status != XRT_MANAGED_OK) return status;
    *empty = (XrtChannelI64Wait){.operation=operation};
    if (((ChannelParkedReceive *)operation)->park.epoch) {
        empty->ready = XRT_TASK_PARKED;
        empty->masked = xrt_sched_cancel_masked(scheduler);
        return XRT_MANAGED_OK;
    }
    return xrt_channel_once_recv_take(empty, token, result);
}

XR_FUNC bool xrt_channel_held_take(XrtChannelWait *w, int64_t *value, bool *sending, XrtChannelResult *result) {
    if (!w || !w->held || w->state != WAIT_DONE) return false;
    ChannelHeld *h = (ChannelHeld *)w;
    *sending = h->wait.sending;
    *result = w->result;
    if (w->result == XRT_CHANNEL_VALUE) {
        *value = h->scalar;
        h->scalar = 0;
        w->owns_value = false;
    }
    held_recycle(w);
    return true;
}
XR_FUNC bool xrt_channel_wait_finish(XrtChannelWait *w, XrtChannelResult result) {
    if (!w || (result != XRT_CHANNEL_CANCELLED && result != XRT_CHANNEL_TIMED_OUT &&
        result != XRT_CHANNEL_BAD_CLOCK)) return false;
    /* A held waiter's state changes under the queue lock: a revocation can
     * race its completion. */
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
XR_FUNC XrtChannelI64Result xrt_channel_i64_outcome(XrtExec *exec, bool sending, XrtChannelResult outcome,
    int64_t value, uint32_t source) {
    switch (outcome) {
    case XRT_CHANNEL_SENT:
        if (sending) return (XrtChannelI64Result){0};
        break;
    case XRT_CHANNEL_VALUE:
        if (!sending) return (XrtChannelI64Result){.value=value};
        break;
    case XRT_CHANNEL_CLOSED:
        if (sending) (void)xrt_fail_typed(exec, XR_ERR_CORO_CHANNEL_CLOSED, source);
        return (XrtChannelI64Result){.tag=sending ? 0u : 3u};
    case XRT_CHANNEL_NO_RECEIVERS:
    case XRT_CHANNEL_CANCELLED:
        (void)xrt_sched_fail_wait_cancelled(exec, xrt_execution_tasks(), source);
        return (XrtChannelI64Result){0};
    default: break;
    }
    XRT_PROVEN(false, "a blocking operation ends sent, received, closed or cancelled");
    XR_UNREACHABLE();
}

/* Every operation the common cases do not complete or park: entered locked
 * with nothing changed, it decides by the general operations, reports a
 * terminal outcome or why the caller cannot park, or makes the parker's held
 * waiter outside the lock and attempts the operation again until it
 * completes or parks. The root parks under the scheduler lock, which
 * precedes the queue lock; a task needs no scheduler lock. */
static XR_NOINLINE XrtChannelI64Result channel_i64_begin_rest(XrtExec *exec, XrtScheduler *s, ChannelEndpoint *end,
    bool sending, int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    ChannelQueue *q = end->queue;
    XrtTask *t = xrt_task_current(s);
    if (!t) {
        /* The declined attempt changed nothing, so it simply runs again. A
         * failure below releases this hold before it returns. */
        bool solo = xrt_sched_solo(s);
        if (!solo) channel_unlock(q);
        xrt_sched_lock(s);
        if (!solo) channel_lock(q);
    }
    for (;;) {
        XrtChannelWait *notify = NULL, *parked = NULL;
        XrtChannelResult outcome;
        bool consumed;
        ChannelHeld *h = held_of(s, t);
        XrtManagedStatus status = channel_word_locked(q, sending, &value, &outcome, &notify, &consumed);
        if (channel_i64_blocked(status, outcome) && h) {
            parked = channel_i64_park_link(s, h, end, sending, value, &status);
            if (parked) wait_complete_all_locked(&q->watchers, XRT_CHANNEL_EMPTY, &notify);
        }
        channel_unlock(q);
        wait_notify(notify);
        if (status == XRT_MANAGED_OK && !parked && channel_i64_blocked(status, outcome)) status = held_make(s, t);
        if (status != XRT_MANAGED_OK) {
            if (!t) xrt_sched_unlock(s);
            (void)xrt_fail_managed(exec, status, source);
            return (XrtChannelI64Result){0};
        }
        if (parked) {
            *empty = (XrtChannelI64Wait){.operation=parked, .ready=XRT_TASK_PARKED, .masked=xrt_sched_cancel_masked(s)};
            if (!t) xrt_sched_unlock(s);
            return (XrtChannelI64Result){0};
        }
        if (!channel_i64_blocked(status, outcome)) {
            if (!t) xrt_sched_unlock(s);
            if (!sending && outcome == XRT_CHANNEL_CLOSED && channel_stream_end(exec, q, source) != XRT_STATUS_OK)
                return (XrtChannelI64Result){0};
            return xrt_channel_i64_outcome(exec, sending, outcome, value, source);
        }
        channel_lock(q);
    }
}
/* The admission the inline part declined: fails on an invalid operation.
 * The caller then delivers a pending cancellation where it checkpoints, and
 * decides the operation under the lock by the general operations. */
static inline bool channel_i64_wait_empty(const XrtChannelI64Wait *wait) {
    return wait && !wait->operation && !wait->ready;
}
static ChannelEndpoint *channel_i64_admitted(XrtScheduler *s, XrtManagedHeader *endpoint, bool sending,
    const XrtChannelI64Wait *wait) {
    XRT_PROVEN(channel_i64_wait_empty(wait), "a channel operation begins on an empty token");
    ChannelEndpoint *end = channel_endpoint(endpoint);
    XRT_PROVEN(s && end && end->sender == sending && end->queue && end->queue->element_kind == XRT_VALUE_I64,
        "an Int channel operation names an endpoint of its direction");
    (void)s;
    (void)sending;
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
 * no task runs. A single locked step completes it with a held peer when one
 * waits; otherwise the general operations park the caller on its own held
 * waiter, and once it has one, parking neither allocates nor bills. A
 * parked operation fills
 * empty, which the caller passes zeroed, and returns zero; the held waiter
 * carries the send payload for the entire suspension. With checkpoint set, a
 * pending cancellation leaves the operation to the admission, which delivers
 * it first. This part calls nothing: each entry continues every other case in
 * a function of its own exact type, so that the common cases run without a
 * frame. */
static XR_AINLINE ChannelI64Begun channel_i64_begin_inline(XrtScheduler *s, XrtManagedHeader *endpoint,
    bool sending, int64_t value, XrtChannelI64Wait *empty, bool checkpoint) {
    ChannelEndpoint *end = (ChannelEndpoint *)endpoint;
    XrtTask *t = s ? xrt_task_current(s) : NULL;
    if (XR_UNLIKELY(!s || !channel_i64_wait_empty(empty) || !xrt_managed_layout_known(endpoint, &channel_end_spec) || end->sender != sending ||
        !end->queue || end->queue->element_kind != XRT_VALUE_I64 ||
        (checkpoint && t && !t->native_cancel_mask && atomic_load_explicit(&t->cancel_requested, memory_order_relaxed) &&
            !t->cancel_delivered)))
        return (ChannelI64Begun){.step=CHANNEL_I64_ADMIT};
    ChannelQueue *q = end->queue;
    XrtChannelWait *peer = NULL;
    channel_lock(q);
    ChannelWordStep step = channel_word_fast_locked(q, sending, true, &value, &peer);
    if (XR_LIKELY(step == CHANNEL_WORD_DONE)) {
        channel_unlock(q);
        if (peer) channel_i64_deliver_held((ChannelHeld *)peer);
        if (XR_UNLIKELY(t && !--t->budget) && channel_budget_yield(s, t, end, sending, value, empty))
            return (ChannelI64Begun){.step=CHANNEL_I64_BEGUN};
        return (ChannelI64Begun){.step=CHANNEL_I64_BEGUN, .value=sending ? 0 : value};
    }
    /* A task parks on its own held waiter without the scheduler lock. */
    ChannelHeld *h = t ? t->held : NULL;
    if (XR_LIKELY(step == CHANNEL_WORD_BLOCKED) && XR_LIKELY(h != NULL)) {
        XrtManagedStatus why = XRT_MANAGED_OK;
        XrtChannelWait *parked = channel_i64_park_link(s, h, end, sending, value, &why);
        if (XR_LIKELY(parked != NULL)) {
            channel_unlock(q);
            *empty = (XrtChannelI64Wait){.operation=parked, .ready=XRT_TASK_PARKED, .masked=t->native_cancel_mask};
            return (ChannelI64Begun){.step=CHANNEL_I64_BEGUN};
        }
    }
    return (ChannelI64Begun){.step=CHANNEL_I64_REST};
}
XR_FUNC XrtChannelI64Result xrt_channel_i64_begin(XrtExec *exec, XrtManagedHeader *endpoint, bool sending,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    XrtScheduler *s = xrt_execution_tasks();
    ChannelI64Begun begun = channel_i64_begin_inline(s, endpoint, sending, value, empty, false);
    if (XR_LIKELY(begun.step == CHANNEL_I64_BEGUN)) return (XrtChannelI64Result){.value=begun.value};
    ChannelEndpoint *end = (ChannelEndpoint *)endpoint;
    if (begun.step == CHANNEL_I64_ADMIT) {
        end = channel_i64_admitted(s, endpoint, sending, empty);
        channel_lock(end->queue);
    }
    return channel_i64_begin_rest(exec, s, end, sending, value, empty, source);
}
/* The out-of-line parts of the frameless entries below leave as the entries do. */
static XrtChannelI64Result channel_i64_admit(XrtExec *exec, XrtScheduler *s, XrtManagedHeader *endpoint,
    bool sending, int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    XrtChannelI64Result result = {0};
    ChannelEndpoint *end = channel_i64_admitted(s, endpoint, sending, empty);
    if (xrt_sched_checkpoint(exec, s, source) == XRT_STATUS_OK) {
        channel_lock(end->queue);
        result = channel_i64_begin_rest(exec, s, end, sending, value, empty, source);
    }
    return result;
}
static XR_NOINLINE XrtChannelI64Result channel_i64_admit_entry(XrtScheduler *s, XrtManagedHeader *endpoint,
    bool sending, int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtChannelI64Result result = channel_i64_admit(exec, s, endpoint, sending, value, empty, source);
    xrt_exec_bridge(exec);
    return result;
}
static XR_NOINLINE XrtChannelI64Result channel_i64_rest_entry(XrtScheduler *s, XrtManagedHeader *endpoint,
    bool sending, int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtChannelI64Result result = channel_i64_begin_rest(exec, s, (ChannelEndpoint *)endpoint, sending, value,
        empty, source);
    xrt_exec_bridge(exec);
    return result;
}
static XR_NOINLINE XrtChannelI64Result channel_i64_send_admit(XrtScheduler *s, XrtManagedHeader *sender,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_admit_entry(s, sender, true, value, empty, source);
}
static XR_NOINLINE XrtChannelI64Result channel_i64_send_rest(XrtScheduler *s, XrtManagedHeader *sender,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_rest_entry(s, sender, true, value, empty, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_begin(XrtScheduler *s, XrtManagedHeader *sender,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    XR_DCHECK(s == xrt_execution_tasks(), "a step passes the scheduler it runs on");
    ChannelI64Begun begun = channel_i64_begin_inline(s, sender, true, value, empty, true);
    if (XR_LIKELY(begun.step == CHANNEL_I64_BEGUN)) return (XrtChannelI64Result){0};
    if (begun.step == CHANNEL_I64_ADMIT) XR_MUSTTAIL return channel_i64_send_admit(s, sender, value, empty, source);
    XR_MUSTTAIL return channel_i64_send_rest(s, sender, value, empty, source);
}
static XR_NOINLINE XrtChannelI64Result channel_i64_recv_admit(XrtScheduler *s, XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_admit_entry(s, receiver, false, 0, empty, source);
}
static XR_NOINLINE XrtChannelI64Result channel_i64_recv_rest(XrtScheduler *s, XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_rest_entry(s, receiver, false, 0, empty, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_begin(XrtScheduler *s, XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, uint32_t source) {
    XR_DCHECK(s == xrt_execution_tasks(), "a step passes the scheduler it runs on");
    ChannelI64Begun begun = channel_i64_begin_inline(s, receiver, false, 0, empty, true);
    if (XR_LIKELY(begun.step == CHANNEL_I64_BEGUN)) return (XrtChannelI64Result){.value=begun.value};
    if (begun.step == CHANNEL_I64_ADMIT) XR_MUSTTAIL return channel_i64_recv_admit(s, receiver, empty, source);
    XR_MUSTTAIL return channel_i64_recv_rest(s, receiver, empty, source);
}
/* A String reference that a send took and did not hand on goes back. The
 * caller still holds its own, so this is never the last. */
static void channel_string_word_drop(int64_t *word) {
    XrtManagedHeader *string = NULL;
    memcpy(&string, word, sizeof(string));
    *word = 0;
    if (string) xrt_managed_drop(string);
}
static XrtChannelStringResult channel_string_word_result(XrtExec *exec, bool sending, XrtChannelResult outcome,
    int64_t word, uint32_t source) {
    XrtChannelStringResult answer = {0};
    if (!sending && outcome == XRT_CHANNEL_VALUE) memcpy(&answer.value, &word, sizeof(answer.value));
    else answer.tag = (uint32_t)xrt_channel_i64_outcome(exec, sending, outcome, 0, source).tag;
    return answer;
}
/* Every String operation the common cases do not complete or park: entered
 * locked with nothing changed and, for a send, owning the word. Each attempt
 * either moves the word, or copies it and drops it after, or parks with it;
 * every report and failure below drops a word still owned first. */
static XR_NOINLINE XrtChannelStringResult channel_string_rest(XrtExec *exec, XrtScheduler *s, ChannelEndpoint *end,
    bool sending, int64_t word, XrtChannelI64Wait *empty, uint32_t source) {
    ChannelQueue *q = end->queue;
    XrtTask *t = xrt_task_current(s);
    if (!t) {
        /* As the i64 operation: the root parks under the scheduler lock. */
        bool solo = xrt_sched_solo(s);
        if (!solo) channel_unlock(q);
        xrt_sched_lock(s);
        if (!solo) channel_lock(q);
    }
    for (;;) {
        XrtChannelWait *notify = NULL, *parked = NULL;
        XrtChannelResult outcome;
        bool consumed;
        ChannelHeld *h = held_of(s, t);
        XrtManagedStatus status = channel_word_locked(q, sending, &word, &outcome, &notify, &consumed);
        if (channel_i64_blocked(status, outcome) && h) {
            parked = channel_i64_park_link(s, h, end, sending, word, &status);
            if (parked) {
                consumed = sending;
                wait_complete_all_locked(&q->watchers, XRT_CHANNEL_EMPTY, &notify);
            }
        }
        channel_unlock(q);
        wait_notify(notify);
        if (consumed) word = 0;
        bool blocked = channel_i64_blocked(status, outcome);
        if (sending && (status != XRT_MANAGED_OK || !blocked)) channel_string_word_drop(&word);
        if (status == XRT_MANAGED_OK && !parked && blocked) {
            status = held_make(s, t);
            if (status != XRT_MANAGED_OK && sending) channel_string_word_drop(&word);
        }
        if (status != XRT_MANAGED_OK) {
            if (!t) xrt_sched_unlock(s);
            (void)xrt_fail_managed(exec, status, source);
            return (XrtChannelStringResult){0};
        }
        if (parked) {
            *empty = (XrtChannelI64Wait){.operation=parked, .ready=XRT_TASK_PARKED, .masked=xrt_sched_cancel_masked(s)};
            if (!t) xrt_sched_unlock(s);
            return (XrtChannelStringResult){0};
        }
        if (!blocked) {
            if (!t) xrt_sched_unlock(s);
            return channel_string_word_result(exec, sending, outcome, word, source);
        }
        channel_lock(q);
    }
}
/* One blocking String send or receive of the running task, or of the root
 * when no task runs: the one-word operation on a String reference. A send
 * first takes a published reference of its own, which the queue or the peer
 * keeps; a receive hands its reference to the caller. */
XR_FUNC XrtChannelStringResult xrt_channel_string_begin(XrtExec *exec, XrtScheduler *s, XrtManagedHeader *endpoint,
    bool sending, XrtManagedHeader *value, XrtChannelI64Wait *empty, uint32_t source) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    XRT_PROVEN(s && channel_i64_wait_empty(empty) && end && end->sender == sending && end->queue &&
        end->queue->element_kind == XRT_VALUE_STRING && (!sending || xrt_backing_string_matches(value)) &&
        s->values && !s->disposing, "a String channel operation names an endpoint of its direction");
    XrtManagedStatus fault = atomic_load_explicit(&s->fault, memory_order_relaxed);
    if (fault != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(exec, fault, source);
        return (XrtChannelStringResult){0};
    }
    int64_t word = 0;
    if (sending) {
        if (!xr_signed_rc_retain_published_leaf(&value->references)) {
            (void)xrt_fail_managed(exec, XRT_MANAGED_REFCOUNT, source);
            return (XrtChannelStringResult){0};
        }
        memcpy(&word, &value, sizeof(value));
    }
    ChannelQueue *q = end->queue;
    XrtChannelWait *peer = NULL;
    channel_lock(q);
    ChannelWordStep step = channel_word_fast_locked(q, sending, true, &word, &peer);
    XrtTask *t = xrt_task_current(s);
    if (XR_LIKELY(step == CHANNEL_WORD_DONE)) {
        channel_unlock(q);
        if (peer) channel_i64_deliver_held((ChannelHeld *)peer);
        if (XR_UNLIKELY(t && !--t->budget) && channel_budget_yield(s, t, end, sending, word, empty))
            return (XrtChannelStringResult){0};
        return channel_string_word_result(exec, sending, sending ? XRT_CHANNEL_SENT : XRT_CHANNEL_VALUE, word, source);
    }
    /* A task parks on its own held waiter without the scheduler lock. */
    ChannelHeld *h = t ? t->held : NULL;
    if (step == CHANNEL_WORD_BLOCKED && h) {
        XrtManagedStatus why = XRT_MANAGED_OK;
        XrtChannelWait *parked = channel_i64_park_link(s, h, end, sending, word, &why);
        if (parked) {
            channel_unlock(q);
            *empty = (XrtChannelI64Wait){.operation=parked, .ready=XRT_TASK_PARKED, .masked=t->native_cancel_mask};
            return (XrtChannelStringResult){0};
        }
    }
    return channel_string_rest(exec, s, end, sending, word, empty, source);
}
/* A timed operation reports Timeout and Closed as regular outcomes. */
static XrtChannelI64Result channel_i64_timed_outcome(XrtExec *exec, bool sending, XrtChannelResult outcome,
    int64_t value, uint32_t source) {
    if (outcome == XRT_CHANNEL_TIMED_OUT) return (XrtChannelI64Result){.tag=2};
    if (outcome == XRT_CHANNEL_CLOSED || outcome == XRT_CHANNEL_NO_RECEIVERS) return (XrtChannelI64Result){.tag=3};
    if (outcome == XRT_CHANNEL_BAD_CLOCK) {
        (void)xrt_fail_timer_clock(exec, source);
        return (XrtChannelI64Result){0};
    }
    return xrt_channel_i64_outcome(exec, sending, outcome, value, source);
}
XR_FUNC XrtChannelI64Result xrt_channel_i64_finish_wait(XrtExec *exec, XrtChannelI64Wait *wait, bool timed,
    uint32_t source) {
    XRT_PROVEN(wait && wait->operation && wait->ready, "a channel operation finishes the token it parked");
    int64_t value = 0;
    bool sending = false;
    XrtChannelResult outcome = XRT_CHANNEL_CANCELLED;
    /* The take releases the waiter's endpoint; a receive that ends a stream
     * reads its record through a reference of its own. */
    ChannelEndpoint *end = wait->operation->endpoint;
    bool receiving = end && !end->sender && xrt_managed_retain(&end->header);
    /* Every parked one-word operation is a held waiter. */
    bool taken = xrt_channel_held_take(wait->operation, &value, &sending, &outcome);
    XRT_PROVEN(taken, "only a completed held waiter is finished");
    (void)taken;
    *wait = (XrtChannelI64Wait){0};
    if (receiving) {
        XrtExecutionFailure failure = {0};
        bool copied = false;
        bool failed = outcome == XRT_CHANNEL_CLOSED && channel_stream_failure(end->queue, &failure, &copied);
        xrt_managed_release(&end->header);
        if (failed) {
            (void)xrt_channel_stream_deliver(exec, &failure, copied, source);
            return (XrtChannelI64Result){0};
        }
    }
    return timed ? channel_i64_timed_outcome(exec, sending, outcome, value, source) :
        xrt_channel_i64_outcome(exec, sending, outcome, value, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_finish(XrtChannelI64Wait *wait, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtChannelI64Result result = xrt_channel_i64_finish_wait(exec, wait, false, source);
    xrt_exec_bridge(exec);
    return result;
}
/* The status forms take the same inline step; every other case leaves its
 * failure in the status instead of raising. */
static XR_NOINLINE XrtChannelI64Result channel_i64_begin_status(XrtScheduler *s, XrtManagedHeader *endpoint,
    bool sending, int64_t value, XrtChannelI64Wait *empty, ChannelI64Begin step, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    if (step == CHANNEL_I64_ADMIT) return channel_i64_admit(exec, s, endpoint, sending, value, empty, source);
    return channel_i64_begin_rest(exec, s, (ChannelEndpoint *)endpoint, sending, value, empty, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_begin_status(XrtScheduler *s, XrtManagedHeader *sender,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    XR_DCHECK(s == xrt_execution_tasks(), "a step passes the scheduler it runs on");
    ChannelI64Begun begun = channel_i64_begin_inline(s, sender, true, value, empty, true);
    if (XR_LIKELY(begun.step == CHANNEL_I64_BEGUN)) return (XrtChannelI64Result){0};
    return channel_i64_begin_status(s, sender, true, value, empty, begun.step, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_begin_status(XrtScheduler *s, XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, uint32_t source) {
    XR_DCHECK(s == xrt_execution_tasks(), "a step passes the scheduler it runs on");
    ChannelI64Begun begun = channel_i64_begin_inline(s, receiver, false, 0, empty, true);
    if (XR_LIKELY(begun.step == CHANNEL_I64_BEGUN)) return (XrtChannelI64Result){.value=begun.value};
    return channel_i64_begin_status(s, receiver, false, 0, empty, begun.step, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_finish_status(XrtChannelI64Wait *wait, uint32_t source) {
    return xrt_channel_i64_finish_wait(xrt_exec_current(), wait, false, source);
}
/* A timed operation that blocked on its try: the task or root parks on its
 * held waiter as the untimed operation does, and the deadline is armed
 * without the scheduler lock once the waiter is linked. Returns the status;
 * when parked, empty is filled, and otherwise the attempt completed with
 * *outcome. A String send's word is consumed when *word is zero; parking
 * consumes it. */
static XrtManagedStatus channel_word_timed(XrtScheduler *s, ChannelEndpoint *end, bool sending, int64_t *word,
    int64_t ms, XrtChannelI64Wait *empty, XrtChannelResult *outcome) {
    ChannelQueue *q = end->queue;
    XrtTask *t = xrt_task_current(s);
    if (!t) xrt_sched_lock(s);
    XrtManagedStatus status;
    for (;;) {
        XrtChannelWait *notify = NULL, *parked = NULL;
        bool consumed = false;
        ChannelHeld *h = held_of(s, t);
        channel_lock(q);
        status = channel_word_locked(q, sending, word, outcome, &notify, &consumed);
        if (channel_i64_blocked(status, *outcome) && h && h->timer) {
            parked = channel_i64_park_link(s, h, end, sending, *word, &status);
            if (parked) {
                consumed = sending;
                wait_complete_all_locked(&q->watchers, XRT_CHANNEL_EMPTY, &notify);
            }
        }
        channel_unlock(q);
        wait_notify(notify);
        if (consumed) *word = 0;
        if (parked) {
            *empty = (XrtChannelI64Wait){.operation=parked, .ready=XRT_TASK_PARKED, .masked=xrt_sched_cancel_masked(s)};
            atomic_store_explicit(&h->timer->done, false, memory_order_relaxed);
            h->wait.timed = true;
            status = xrt_sched_timer_arm_wake(s, &h->timer->entry, ms, held_timeout, h, &h->timer->generation);
            if (status != XRT_MANAGED_OK) {
                /* Never armed: withdrawn, its owner woken, its word dropped. */
                h->wait.timed = false;
                xrt_channel_wait_drop(parked);
                *empty = (XrtChannelI64Wait){0};
            }
            break;
        }
        if (!channel_i64_blocked(status, *outcome)) break;
        status = h ? held_timer_make(s, h) : held_make(s, t);
        if (status != XRT_MANAGED_OK) break;
    }
    if (!t) xrt_sched_unlock(s);
    return status;
}
XR_FUNC XrtChannelI64Result xrt_channel_i64_timed_begin(XrtExec *exec, XrtScheduler *s, XrtManagedHeader *endpoint,
    bool sending, int64_t value, int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    ChannelEndpoint *end = channel_i64_admitted(s, endpoint, sending, empty);
    XrtChannelResult outcome = XRT_CHANNEL_TIMED_OUT;
    XrtManagedStatus status = channel_word_timed(s, end, sending, &value, ms, empty, &outcome);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(exec, status, source);
        return (XrtChannelI64Result){0};
    }
    if (empty->operation) return (XrtChannelI64Result){0};
    if (!sending && outcome == XRT_CHANNEL_CLOSED && channel_stream_end(exec, end->queue, source) != XRT_STATUS_OK)
        return (XrtChannelI64Result){0};
    return channel_i64_timed_outcome(exec, sending, outcome, value, source);
}
XR_FUNC XrtChannelStringResult xrt_channel_string_timed_begin(XrtExec *exec, XrtScheduler *s,
    XrtManagedHeader *endpoint, bool sending, XrtManagedHeader *value, int64_t ms, XrtChannelI64Wait *empty,
    uint32_t source) {
    ChannelEndpoint *end = channel_endpoint(endpoint);
    XRT_PROVEN(s && channel_i64_wait_empty(empty) && end && end->sender == sending && end->queue &&
        end->queue->element_kind == XRT_VALUE_STRING && (!sending || xrt_backing_string_matches(value)),
        "a String channel operation names an endpoint of its direction");
    int64_t word = 0;
    if (sending) {
        if (!xr_signed_rc_retain_published_leaf(&value->references)) {
            (void)xrt_fail_managed(exec, XRT_MANAGED_REFCOUNT, source);
            return (XrtChannelStringResult){0};
        }
        memcpy(&word, &value, sizeof(value));
    }
    XrtChannelResult outcome = XRT_CHANNEL_TIMED_OUT;
    XrtManagedStatus status = channel_word_timed(s, end, sending, &word, ms, empty, &outcome);
    if (sending) channel_string_word_drop(&word);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(exec, status, source);
        return (XrtChannelStringResult){0};
    }
    if (empty->operation) return (XrtChannelStringResult){0};
    XrtChannelStringResult answer = {0};
    if (!sending && outcome == XRT_CHANNEL_VALUE) memcpy(&answer.value, &word, sizeof(answer.value));
    /* The timed outcomes are the small tags both result shapes share. */
    else answer.tag = (uint32_t)channel_i64_timed_outcome(exec, sending, outcome, 0, source).tag;
    return answer;
}
/* A failed dependency of a resumed channel step leaves through its result. */
static XR_NOINLINE XrtChannelI64Result channel_i64_resume_failed(XrtTaskResult dependency, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtStatus status = xrt_task_result_fail(exec, dependency, source);
    XRT_PROVEN(status != XRT_STATUS_OK, "a resumed channel step's dependency failed");
    (void)status;
    xrt_exec_bridge(exec);
    return (XrtChannelI64Result){0};
}
/* Resumes a parked operation once its dependency is known to be a value. */
static XR_NOINLINE XrtChannelI64Result channel_i64_resume_parked(XrtChannelI64Wait *wait, XrtManagedRoot *root,
    XrtManagedFrame **parked, XrtManagedFrameLocations *homes, uint32_t source, bool bridge) {
    XrtExec *exec = xrt_exec_current();
    XrtChannelI64Result result = {0};
    XrtManagedStatus status = *parked ? xrt_managed_frame_attach(root, parked, homes) : XRT_MANAGED_OK;
    XrtChannelWait *w = wait->operation;
    /* A receive that read the end of a stream fails with its pump's failure;
     * the finish reads that record through a reference of its own. */
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    else if (!w || !w->held || w->state != WAIT_DONE || !wait->ready || w->result == XRT_CHANNEL_CLOSED)
        result = xrt_channel_i64_finish_wait(exec, wait, false, source);
    else {
        ChannelHeld *h = (ChannelHeld *)w;
        bool sending = h->wait.sending;
        XrtChannelResult outcome = w->result;
        int64_t value = h->scalar;
        held_recycle(w);
        *wait = (XrtChannelI64Wait){0};
        result = xrt_channel_i64_outcome(exec, sending, outcome, value, source);
    }
    if (bridge) xrt_exec_bridge(exec);
    return result;
}
static XR_NOINLINE XrtChannelI64Result channel_i64_resume_outcome(bool sending, XrtChannelResult outcome,
    int64_t value, uint32_t source, bool bridge) {
    XrtExec *exec = xrt_exec_current();
    XrtChannelI64Result result = xrt_channel_i64_outcome(exec, sending, outcome, value, source);
    if (bridge) xrt_exec_bridge(exec);
    return result;
}
/* A failed dependency leaves its failure in the status: the step continues
 * to its landing with the wait dropped and its frame linked. */
static XR_NOINLINE XrtChannelI64Result channel_i64_resume_failed_status(XrtChannelI64Wait *wait,
    XrtTaskResult dependency, XrtManagedRoot *root, XrtManagedFrame **parked, XrtManagedFrameLocations *homes,
    uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    xrt_native_channel_i64_wait_drop(wait);
    XrtManagedStatus attached = *parked ? xrt_managed_frame_attach(root, parked, homes) : XRT_MANAGED_OK;
    if (attached != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, attached, source);
    else (void)xrt_task_result_fail(exec, dependency, source);
    return (XrtChannelI64Result){0};
}
static XR_AINLINE XrtChannelI64Result channel_i64_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtManagedRoot *root, XrtManagedFrame **parked, XrtManagedFrameLocations *homes, uint32_t source, bool bridge) {
    if (XR_UNLIKELY(dependency.kind != XRT_TASK_VALUE || dependency.failure))
        return bridge ? channel_i64_resume_failed(dependency, source) :
            channel_i64_resume_failed_status(wait, dependency, root, parked, homes, source);
    XR_DCHECK(homes && xrt_managed_frame_locations_empty(homes), "a resumed frame fills empty homes");
    XrtChannelWait *w = wait->operation;
    XrtManagedFrame *frame = *parked;
    if (XR_UNLIKELY(!w || !w->held || w->timed || w->state != WAIT_DONE || !wait->ready ||
        w->result == XRT_CHANNEL_CLOSED || (frame && (frame->root || !root))))
        return channel_i64_resume_parked(wait, root, parked, homes, source, bridge);
    ChannelHeld *h = (ChannelHeld *)w;
    ChannelEndpoint *end = w->endpoint;
    /* Recycling stays inline unless the endpoint's count is shared or this
     * is its last reference. */
    if (XR_UNLIKELY(xr_signed_rc_read(&end->header.references) <= 1))
        return channel_i64_resume_parked(wait, root, parked, homes, source, bridge);
    if (frame) {
        /* The checks above are the attach's own. */
        frame->root = root;
        frame->previous = root->top;
        root->top = frame;
        *parked = NULL;
        *homes = xrt_managed_frame_locations(frame);
    }
    bool sending = h->wait.sending;
    XrtChannelResult outcome = w->result;
    int64_t value = h->scalar;
    w->endpoint = NULL;
    atomic_store_explicit(&end->header.references, xr_signed_rc_read(&end->header.references) - 1,
        memory_order_relaxed);
    *wait = (XrtChannelI64Wait){0};
    if (XR_LIKELY(outcome == (sending ? XRT_CHANNEL_SENT : XRT_CHANNEL_VALUE)))
        return (XrtChannelI64Result){.value=sending ? 0 : value};
    return channel_i64_resume_outcome(sending, outcome, value, source, bridge);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtManagedRoot *root, XrtManagedFrame **parked, XrtManagedFrameLocations *homes, uint32_t source) {
    return channel_i64_resume(wait, dependency, root, parked, homes, source, true);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_resume_status(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtManagedRoot *root, XrtManagedFrame **parked, XrtManagedFrameLocations *homes, uint32_t source) {
    return channel_i64_resume(wait, dependency, root, parked, homes, source, false);
}
