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
    xr_lock_acquire(&s->records_locked);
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
    xr_lock_release(&s->records_locked);
    return t;
}
/* Makes a slab of free records, keeps the first for the caller and caches
 * the rest where the caller would put a free record. */
static XrtManagedStatus record_slab(XrtScheduler *s, XrtProc *p, XrtTask **out) {
    void *block = NULL;
    XrtManagedStatus status = s->task_domain ? XRT_MANAGED_OK : task_domain_create(s);
    if (status == XRT_MANAGED_OK) status = xrt_metadata_parked_allocate(s->billing, XRT_TASK_SLAB_BYTES, &block);
    if (status != XRT_MANAGED_OK) return status;
    XrtTaskSlab *slab = block;
    XrtTask *first = NULL, *last = xrt_task_slab_record(slab, XRT_TASK_SLAB_RECORDS - 1u);
    for (uint32_t at = XRT_TASK_SLAB_RECORDS; at-- > 0;) {
        XrtTask *t = xrt_task_slab_record(slab, at);
        atomic_init(&t->header.references, 0);
        atomic_init(&t->header.flags, 0u);
        t->header.ops = s->task_domain->ops;
        atomic_init(&t->state, TASK_FREE);
        atomic_init(&t->park, 0u);
        t->next = first;
        first = t;
    }
    *out = first;
    first = first->next;
    const uint32_t rest = XRT_TASK_SLAB_RECORDS - 1u;
    xr_lock_acquire(&s->records_locked);
    slab->next = atomic_load_explicit(&s->slabs, memory_order_relaxed);
    atomic_store_explicit(&s->slabs, slab, memory_order_release);
    s->record_count += XRT_TASK_SLAB_RECORDS;
    if (!p) {
        last->next = s->free_records;
        s->free_records = first;
        s->free_count += rest;
    }
    xr_lock_release(&s->records_locked);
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
    xr_lock_acquire(&s->records_locked);
    last->next = s->free_records;
    s->free_records = first;
    s->free_count += count;
    xr_lock_release(&s->records_locked);
}
/* A retired task's record, already emptied, stops counting against the
 * execution's budget and waits for the next task. */
static void record_put(XrtScheduler *s, XrtTask *t) {
    xrt_metadata_park(s->billing, XRT_TASK_RECORD_BYTES);
    record_rest(s, t);
}
/* A core about to be made again returns its caches to the shared list. */
static void record_caches_drain(XrtScheduler *s) {
    for (XrtProc *p = NULL; (p = sched_proc_next(s->core, p));) {
        XrtTask *first = p->records;
        if (!first) continue;
        XrtTask *last = first;
        size_t count = 1;
        while (last->next) {
            last = last->next;
            ++count;
        }
        xr_lock_acquire(&s->records_locked);
        last->next = s->free_records;
        s->free_records = first;
        s->free_count += count;
        xr_lock_release(&s->records_locked);
        p->records = NULL;
        atomic_store_explicit(&p->record_count, 0u, memory_order_relaxed);
    }
}
XR_FUNC size_t xrt_sched_live(XrtScheduler *s) {
    xr_lock_acquire(&s->records_locked);
    size_t live = s->record_count - s->free_count;
    xr_lock_release(&s->records_locked);
    for (XrtProc *p = NULL; (p = sched_proc_next(s->core, p));)
        live -= atomic_load_explicit(&p->record_count, memory_order_relaxed);
    return live;
}

/* Single-threaded, before the processors go: the scheduler's own list
 * takes their frames. */
static void frames_adopt(XrtScheduler *s) {
    for (XrtProc *p = NULL; (p = sched_proc_next(s->core, p));) {
        XrtFrameList *list = &p->frames;
        while (list->first) {
            XrtTaskFrame *frame = list->first;
            list->first = frame->info.next;
            frame->info.list = &s->frames;
            frame->info.previous = NULL;
            frame->info.next = s->frames.first;
            if (s->frames.first) s->frames.first->info.previous = frame;
            s->frames.first = frame;
        }
    }
}

/* With no runner left: the frames whose owners outlive the scheduler let go of
 * what they hold and leave the list. One may release another. */
static void frames_retire_all(XrtScheduler *s) {
    frames_adopt(s);
    for (XrtTaskFrame *frame = s->frames.first; frame;) {
        if (!(frame->info.size & TASK_FRAME_RETIRES)) {
            frame = frame->info.next;
            continue;
        }
        XrtTaskFrameDrop retire;
        memcpy(&retire, frame + 1, sizeof(retire));
        retire(frame + 1);
        frame = s->frames.first;
    }
}

/* With no runner left: frees every frame that no task or scope released. */
static void frames_free_all(XrtScheduler *s) {
    while (s->frames.first) xrt_native_task_frame_free(s->frames.first + 1);
}

static bool frames_listed(XrtFrameList *list) {
    xr_lock_acquire(&list->locked);
    bool listed = list->first != NULL;
    xr_lock_release(&list->locked);
    return listed;
}

XR_FUNC bool xrt_sched_frames_held(XrtScheduler *s) {
    if (!s || !s->core) return false;
    if (frames_listed(&s->frames)) return true;
    for (XrtProc *p = NULL; (p = sched_proc_next(s->core, p));)
        if (frames_listed(&p->frames)) return true;
    return false;
}

/* The class of a cached block, or SCHED_META_CLASSES when the size is not
 * cached. */
static unsigned meta_class(size_t size) {
#if SCHED_META_CACHED
    if (!size || size > (size_t)SCHED_META_CLASSES * SCHED_META_CLASS_BYTES)
        return SCHED_META_CLASSES;
    return (unsigned)((size - 1u) / SCHED_META_CLASS_BYTES);
#else
    (void)size;
    return SCHED_META_CLASSES;
#endif
}

/* The processor whose ledger keeps this thread's metadata credit, bound to
 * the execution's owner on first use; none while a failure is armed. */
static XrtProc *meta_proc(XrtScheduler *s) {
    XrtProc *p = s->core && xrt_billing_credit_batched(s->billing) ? record_proc(s) : NULL;
    if (p && !p->ledger.owner) p->ledger.owner = s->billing;
    return p;
}
/* A block of a cached class: from the processor's cache, else from the
 * provider against the processor's billing credit. A thread holding no
 * processor, or any thread while an injected failure is armed, charges
 * each block exactly. */
XR_FUNC XrtManagedStatus xrt_sched_meta_allocate(XrtScheduler *s, size_t size, void **empty) {
    unsigned c = meta_class(size);
    if (c == SCHED_META_CLASSES) return xrt_managed_metadata_allocate(s->billing, size, empty);
    XRT_PROVEN(empty && !*empty, "scheduler metadata is allocated into an empty output");
    size_t bytes = ((size_t)c + 1u) * SCHED_META_CLASS_BYTES;
    XrtProc *p = meta_proc(s);
    if (p && p->meta[c]) {
        void *block = p->meta[c];
        p->meta[c] = *(void **)block;
        --p->meta_count[c];
        *empty = block;
        return XRT_MANAGED_OK;
    }
    if (p && p->ledger.credit >= bytes) p->ledger.credit -= bytes;
    else {
        size_t taken = 0;
        XrtManagedStatus status = xrt_billing_credit_take(s->billing, bytes, p ? SCHED_META_CREDIT : bytes, &taken);
        if (status != XRT_MANAGED_OK) return status;
        if (p) p->ledger.credit += taken - bytes;
    }
    void *block = xrt_billing_block_allocate(s->billing, bytes);
    if (!block) {
        if (p) p->ledger.credit += bytes;
        else xrt_billing_credit_return(s->billing, bytes);
        return XRT_MANAGED_OOM;
    }
    *empty = block;
    return XRT_MANAGED_OK;
}

/* Back to the processor's cache, or to the provider with its bytes kept
 * as credit up to a bound. While an injected failure is armed nothing is
 * kept, so each allocation is charged again. */
XR_FUNC void xrt_sched_meta_free(XrtScheduler *s, void *block, size_t size) {
    unsigned c = meta_class(size);
    if (c == SCHED_META_CLASSES) {
        xrt_managed_metadata_free(s->billing, block, size);
        return;
    }
    size_t bytes = ((size_t)c + 1u) * SCHED_META_CLASS_BYTES;
    XrtProc *p = meta_proc(s);
    if (p && p->meta_count[c] < SCHED_META_CACHE_LIMIT) {
        *(void **)block = p->meta[c];
        p->meta[c] = block;
        ++p->meta_count[c];
        return;
    }
    xrt_billing_block_free(s->billing, block, bytes);
    if (p && p->ledger.credit < SCHED_META_CREDIT) p->ledger.credit += bytes;
    else xrt_billing_credit_return(s->billing, bytes);
}

/* Single-threaded, before the processors go and with no ledger bound to
 * this thread: cached blocks go back to the billing owner and each
 * processor's ledger settles. */
static void meta_drain(XrtScheduler *s) {
    for (XrtProc *p = NULL; (p = sched_proc_next(s->core, p));) {
        for (unsigned c = 0; c < SCHED_META_CLASSES; ++c) {
            size_t bytes = ((size_t)c + 1u) * SCHED_META_CLASS_BYTES;
            while (p->meta[c]) {
                void *block = p->meta[c];
                p->meta[c] = *(void **)block;
                xrt_billing_block_free(s->billing, block, bytes);
                xrt_billing_credit_return(s->billing, bytes);
            }
            p->meta_count[c] = 0;
        }
        xrt_billing_ledger_settle(&p->ledger);
    }
}

XR_FUNC size_t xrt_sched_meta_held(XrtScheduler *s) {
    XrtSchedCore *m = s ? s->core : NULL;
    if (!m) return 0;
    size_t held = 0;
    for (XrtProc *p = NULL; (p = sched_proc_next(m, p));) {
        held += p->ledger.credit;
        for (unsigned c = 0; c < SCHED_META_CLASSES; ++c)
            held += (size_t)p->meta_count[c] * ((size_t)c + 1u) * SCHED_META_CLASS_BYTES;
    }
    return held;
}
