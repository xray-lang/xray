/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_sched_records.inc.c - Task records, cached per processor
 */

/* Records move between a processor's cache and the shared free list in
 * batches, so the list's lock is rare; the cache never holds more than
 * RECORD_CACHE_LIMIT. */
#define RECORD_CACHE_LIMIT 64u
#define RECORD_BATCH 32u

/* The processor whose cache this thread may use: the one it holds, unless
 * it is inside a foreign call, during which the monitor may give that
 * processor away. */
static XrtProc *record_proc(XrtScheduler *s) {
    XrtRunner *self = sched_runner(s);
    if (!self || !self->proc || (atomic_load_explicit(&self->calls, memory_order_relaxed) & 1u)) return NULL;
    return self->proc;
}
static void record_count_add(XrtProc *p, int32_t delta) {
    atomic_store_explicit(&p->record_count,
        (uint32_t)((int32_t)atomic_load_explicit(&p->record_count, memory_order_relaxed) + delta),
        memory_order_relaxed);
}
/* Takes a free record off the shared list, refilling the caller's cache
 * with up to a batch more. */
static XrtTask *record_take_shared(XrtScheduler *s, XrtProc *p) {
    spin_lock(&s->records_locked);
    XrtTask *t = s->free_records;
    if (t) {
        XrtTask *rest = t->next, *last = NULL;
        uint32_t moved = 0;
        if (p) {
            for (last = rest; last && moved + 1u < RECORD_BATCH && last->next; last = last->next) ++moved;
            if (last) ++moved;
        }
        if (moved) {
            s->free_records = last->next;
            last->next = NULL;
            p->records = rest;
            record_count_add(p, (int32_t)moved);
        } else s->free_records = rest;
        s->free_count -= 1u + moved;
    }
    spin_unlock(&s->records_locked);
    return t;
}
/* Makes a slab of free records, keeps the first for the caller and caches
 * the rest where the caller would put a free record. */
static XrtManagedStatus record_slab(XrtScheduler *s, XrtProc *p, XrtTask **out) {
    void *block = NULL;
    XrtManagedStatus status = xrt_metadata_parked_allocate(s->billing, XRT_TASK_SLAB_BYTES, &block);
    if (status != XRT_MANAGED_OK) return status;
    XrtTaskSlab *slab = block;
    XrtTask *first = NULL, *last = xrt_task_slab_record(slab, XRT_TASK_SLAB_RECORDS - 1u);
    for (uint32_t at = XRT_TASK_SLAB_RECORDS; at-- > 0;) {
        XrtTask *t = xrt_task_slab_record(slab, at);
        atomic_init(&t->state, TASK_FREE);
        t->next = first;
        first = t;
    }
    *out = first;
    first = first->next;
    const uint32_t rest = XRT_TASK_SLAB_RECORDS - 1u;
    spin_lock(&s->records_locked);
    slab->next = atomic_load_explicit(&s->slabs, memory_order_relaxed);
    atomic_store_explicit(&s->slabs, slab, memory_order_release);
    s->record_count += XRT_TASK_SLAB_RECORDS;
    if (!p) {
        last->next = s->free_records;
        s->free_records = first;
        s->free_count += rest;
    }
    spin_unlock(&s->records_locked);
    if (p) {
        last->next = p->records;
        p->records = first;
        record_count_add(p, (int32_t)rest);
    }
    return XRT_MANAGED_OK;
}
static void record_rest(XrtScheduler *, XrtTask *);
/* A record for a new task, charged like a fresh allocation: a free one when
 * any rests in the caches, else one from a new slab. */
static XrtManagedStatus record_take(XrtScheduler *s, XrtTask **out) {
    XrtProc *p = record_proc(s);
    XrtTask *t = p ? p->records : NULL;
    if (t) {
        p->records = t->next;
        record_count_add(p, -1);
    } else t = record_take_shared(s, p);
    if (!t) {
        XrtManagedStatus status = record_slab(s, p, &t);
        if (status != XRT_MANAGED_OK) return status;
    }
    XrtManagedStatus status = xrt_metadata_unpark(s->billing, XRT_TASK_RECORD_BYTES);
    if (status != XRT_MANAGED_OK) {
        record_rest(s, t);
        return status;
    }
    *out = t;
    return XRT_MANAGED_OK;
}
/* Puts an uncharged free record in this thread's cache or the shared list.
 * A full cache hands its newest batch to the list. */
static void record_rest(XrtScheduler *s, XrtTask *t) {
    atomic_store_explicit(&t->state, TASK_FREE, memory_order_relaxed);
    XrtProc *p = record_proc(s);
    XrtTask *first = t, *last = t;
    size_t count = 1;
    if (p) {
        t->next = p->records;
        p->records = t;
        if (atomic_load_explicit(&p->record_count, memory_order_relaxed) < RECORD_CACHE_LIMIT) {
            record_count_add(p, 1);
            return;
        }
        for (count = 1; count < RECORD_BATCH; ++count) last = last->next;
        p->records = last->next;
        record_count_add(p, 1 - (int32_t)RECORD_BATCH);
    }
    spin_lock(&s->records_locked);
    last->next = s->free_records;
    s->free_records = first;
    s->free_count += count;
    spin_unlock(&s->records_locked);
}
/* A retired task's record, already emptied, stops counting against the
 * execution's budget and waits for the next task. */
static void record_put(XrtScheduler *s, XrtTask *t) {
    xrt_metadata_park(s->billing, XRT_TASK_RECORD_BYTES);
    record_rest(s, t);
}
/* A core about to be made again returns its caches to the shared list. */
static void record_caches_drain(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    for (unsigned at = 0; at < m->proc_count; ++at) {
        XrtProc *p = &m->procs[at];
        XrtTask *first = p->records;
        if (!first) continue;
        XrtTask *last = first;
        size_t count = 1;
        while (last->next) {
            last = last->next;
            ++count;
        }
        spin_lock(&s->records_locked);
        last->next = s->free_records;
        s->free_records = first;
        s->free_count += count;
        spin_unlock(&s->records_locked);
        p->records = NULL;
        atomic_store_explicit(&p->record_count, 0u, memory_order_relaxed);
    }
}
XR_FUNC size_t xrt_sched_live(XrtScheduler *s) {
    spin_lock(&s->records_locked);
    size_t live = s->record_count - s->free_count;
    spin_unlock(&s->records_locked);
    XrtSchedCore *m = s->core;
    for (unsigned at = 0; at < m->proc_count; ++at)
        live -= atomic_load_explicit(&m->procs[at].record_count, memory_order_relaxed);
    return live;
}
