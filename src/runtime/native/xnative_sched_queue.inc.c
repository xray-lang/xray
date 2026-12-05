/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_sched_queue.inc.c - Each processor's run queue and the shared queue
 */

static bool queue_ring_empty(XrtRunQueue *q) {
    return atomic_load_explicit(&q->head, memory_order_acquire) ==
        atomic_load_explicit(&q->tail, memory_order_acquire);
}

static bool queue_empty(XrtRunQueue *q) {
    return queue_ring_empty(q) && !atomic_load_explicit(&q->slot, memory_order_acquire);
}

/* Holder only. Fails when the ring is full. */
static bool queue_push(XrtRunQueue *q, XrtTask *t) {
    uint32_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    if (tail - q->head_seen >= SCHED_QUEUE_SLOTS) {
        q->head_seen = atomic_load_explicit(&q->head, memory_order_acquire);
        if (tail - q->head_seen >= SCHED_QUEUE_SLOTS) return false;
    }
    atomic_store_explicit(&q->ring[tail % SCHED_QUEUE_SLOTS], t, memory_order_relaxed);
    atomic_store_explicit(&q->tail, tail + 1u, memory_order_release);
    return true;
}

static void sched_share(XrtScheduler *, XrtTask *);

/* Holder only: moves the older half of a full ring and t to the shared
 * queue. Fails when thieves made room meanwhile. */
static bool queue_overflow(XrtScheduler *s, XrtRunQueue *q, XrtTask *t) {
    uint32_t head = atomic_load_explicit(&q->head, memory_order_acquire);
    uint32_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    uint32_t n = (tail - head) / 2u;
    if (n != SCHED_QUEUE_SLOTS / 2) return false;
    XrtTask *batch[SCHED_QUEUE_SLOTS / 2];
    for (uint32_t i = 0; i < n; ++i)
        batch[i] = atomic_load_explicit(&q->ring[(head + i) % SCHED_QUEUE_SLOTS], memory_order_relaxed);
    if (!atomic_compare_exchange_strong_explicit(&q->head, &head, head + n, memory_order_acq_rel,
            memory_order_relaxed)) return false;
    xrt_core_lock(s->core);
    for (uint32_t i = 0; i < n; ++i) sched_share(s, batch[i]);
    sched_share(s, t);
    xrt_core_unlock(s->core);
    return true;
}

/* Holder only. A task put in the slot runs next; the one it displaces goes
 * to the back of the ring. */
static XR_AINLINE void queue_put(XrtScheduler *s, XrtRunQueue *q, XrtTask *t, bool slot) {
    if (slot) {
        if (s->core->hold.solo) {
            /* No thief exists yet. */
            XrtTask *displaced = atomic_load_explicit(&q->slot, memory_order_relaxed);
            atomic_store_explicit(&q->slot, t, memory_order_relaxed);
            t = displaced;
        } else t = atomic_exchange_explicit(&q->slot, t, memory_order_acq_rel);
        if (!t) return;
    }
    while (!queue_push(q, t) && !queue_overflow(s, q, t)) {}
}

static XrtTask *queue_take_slot(XrtRunQueue *q, bool solo) {
    XrtTask *t = atomic_load_explicit(&q->slot, memory_order_relaxed);
    if (t && solo) {
        atomic_store_explicit(&q->slot, NULL, memory_order_relaxed);
        return t;
    }
    if (t && atomic_compare_exchange_strong_explicit(&q->slot, &t, NULL, memory_order_acquire,
            memory_order_relaxed)) return t;
    return NULL;
}

/* Holder only. The slot comes first unless it has run often enough in a
 * row while the ring waits. A solo runtime has no thief to race. */
static XR_AINLINE XrtTask *queue_get(XrtRunQueue *q, bool solo) {
    XrtTask *t = NULL;
    if (q->slot_runs < SCHED_SLOT_RUNS && (t = queue_take_slot(q, solo))) {
        ++q->slot_runs;
        return t;
    }
    for (;;) {
        uint32_t head = atomic_load_explicit(&q->head, memory_order_acquire);
        uint32_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
        if (head == tail) break;
        t = atomic_load_explicit(&q->ring[head % SCHED_QUEUE_SLOTS], memory_order_relaxed);
        if (solo) atomic_store_explicit(&q->head, head + 1u, memory_order_relaxed);
        if (solo || atomic_compare_exchange_weak_explicit(&q->head, &head, head + 1u, memory_order_acq_rel,
                memory_order_relaxed)) {
            q->slot_runs = 0;
            return t;
        }
    }
    q->slot_runs = 0;
    return queue_take_slot(q, solo);
}

/* Takes half of another runner's ring, or its slot when the ring is empty
 * and slot is set. */
static uint32_t queue_grab(XrtRunQueue *q, XrtTask **batch, bool slot) {
    for (;;) {
        uint32_t head = atomic_load_explicit(&q->head, memory_order_acquire);
        uint32_t tail = atomic_load_explicit(&q->tail, memory_order_acquire);
        uint32_t n = tail - head;
        n -= n / 2u;
        if (!n) {
            if (!slot) return 0;
            XrtTask *t = atomic_load_explicit(&q->slot, memory_order_acquire);
            if (!t) return 0;
            /* The holder gets a grace period to run its slot; the wait ends
             * early once the task moves or the ring fills. */
            uint64_t start = xr_time_monotonic_ns();
            bool moved = false;
            do {
                for (unsigned i = 0; i < 16; ++i) XR_CPU_PAUSE();
                moved = atomic_load_explicit(&q->slot, memory_order_relaxed) != t || !queue_ring_empty(q);
            } while (!moved && xr_time_monotonic_ns() - start < SCHED_SLOT_GRACE_NS);
            if (moved || !atomic_compare_exchange_strong_explicit(&q->slot, &t, NULL, memory_order_acquire,
                    memory_order_relaxed)) continue;
            batch[0] = t;
            return 1;
        }
        if (n > SCHED_QUEUE_SLOTS / 2) continue;
        for (uint32_t i = 0; i < n; ++i)
            batch[i] = atomic_load_explicit(&q->ring[(head + i) % SCHED_QUEUE_SLOTS], memory_order_relaxed);
        if (atomic_compare_exchange_strong_explicit(&q->head, &head, head + n, memory_order_acq_rel,
                memory_order_relaxed)) return n;
    }
}
