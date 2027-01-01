/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_sched_runner.inc.c - Processors, runners and the drive loop
 */

/* A pending timer bounds every idle wait. A fake clock has no system wake. */
static uint64_t sched_timer_wait_ns(XrtScheduler *s) {
    if (!xrt_sched_timer_pending(s)) return 0;
    uint64_t now = xr_time_monotonic_ns();
    uint64_t wake = xrt_sched_timer_next_system_wake(s, now);
    if (!wake) return SCHED_TIMER_POLL_NS;
    return wake > now ? wake - now : 1;
}

/* Tells the entry thread to look at its wait again: its target finished,
 * the root was woken, main-domain work arrived, the execution failed or a
 * runner went idle while the entry tests for stillness. */
static void sched_kick_entry(XrtSchedCore *m) {
    /* A solo runtime runs on the entry, which is awake. */
    if (m->hold.solo) {
        atomic_store_explicit(&m->entry_kick, true, memory_order_relaxed);
        return;
    }
    atomic_store_explicit(&m->entry_kick, true, memory_order_seq_cst);
    if (!atomic_load_explicit(&m->entry_sleeping, memory_order_seq_cst)) return;
    xr_mutex_lock(&m->idle_lock);
    xr_cond_signal(&m->entry.wake);
    xr_mutex_unlock(&m->idle_lock);
}

static void sched_finished(XrtScheduler *s, const XrtTask *t) {
    XrtSchedCore *m = s->core;
    if (m->entry_until == t) sched_kick_entry(m);
}

/* The last non-background task finished while the end of the program
 * waits for them. */
static void sched_foreground_finished(XrtScheduler *s) {
    sched_kick_entry(s->core);
}

/* The runner on this thread. Solo, only the entry thread reaches the
 * runtime, so the runner is the entry without a thread-local lookup. The
 * entry thread may have lost its record to a nested execution on the same
 * thread; it is found by thread then. */
/* The runner this thread acts as, and the ledger source that goes with it. */
static void runner_self_set(XrtRunner *self) {
    runner_self = self;
    (void)xrt_billing_ledger_source(self ? &self->ledger : NULL);
}

static XrtRunner *sched_runner(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    if (XR_LIKELY(m->hold.solo)) return &m->entry;
    XrtRunner *self = runner_self;
    if (XR_LIKELY(self && self->scheduler == s)) return self;
    if (m->entry_thread != xr_thread_current_id()) return NULL;
    if (!self) runner_self_set(&m->entry);
    return &m->entry;
}

/* SplitMix64. Every random decision of the scheduler draws from the stream of
 * its runner, and the streams all follow from the execution's seed. */
#define SCHED_RANDOM_STEP UINT64_C(0x9e3779b97f4a7c15)
static uint64_t sched_random(XrtRunner *self) {
    self->random += SCHED_RANDOM_STEP;
    return xr_hash_core_mix_u64(self->random);
}
static uint64_t sched_random_stream(const XrtScheduler *s, unsigned index) {
    return xr_hash_core_mix_u64(s->scheduler_seed + index * SCHED_RANDOM_STEP);
}
XR_FUNC uint64_t xrt_sched_random(XrtScheduler *s) {
    XrtRunner *self = sched_runner(s);
    XR_CHECK(self, "only a runner makes random decisions");
    return sched_random(self);
}

/* Only the runner's own thread calls these. Inside a foreign call the
 * thread bills exactly: the monitor may give its processor to another. */
static XR_AINLINE void runner_ledger_sync(XrtRunner *self) {
    self->ledger = self->proc && !(atomic_load_explicit(&self->calls, memory_order_relaxed) & 1u) ?
        &self->proc->ledger : NULL;
}
static XR_AINLINE void runner_proc_set(XrtRunner *self, XrtProc *p) {
    self->proc = p;
    runner_ledger_sync(self);
}

/* The queue of the processor this thread holds, if it holds one of s that
 * carries ordinary tasks. */
static XR_AINLINE XrtRunQueue *runner_queue(const XrtRunner *self) {
    return self->proc && !self->proc->dedicated ? &self->proc->queue : NULL;
}
static XrtRunQueue *sched_own_queue(XrtScheduler *s) {
    XrtRunner *self = sched_runner(s);
    return self ? runner_queue(self) : NULL;
}

/* Work that another runner should come for: rings and the shared queue. A
 * slot belongs to its holder, who runs it next. */
static bool sched_work_visible(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    if (atomic_load_explicit(&m->batch_ready, memory_order_acquire)) return true;
    if (atomic_load_explicit(&m->shared, memory_order_acquire)) return true;
    for (unsigned at = 0; at < m->proc_total; ++at)
        if (!queue_ring_empty(&m->procs[at].queue)) return true;
    return false;
}

static bool sched_queues_empty(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    if (atomic_load_explicit(&m->batch_ready, memory_order_acquire)) return false;
    if (atomic_load_explicit(&m->shared, memory_order_acquire)) return false;
    for (unsigned at = 0; at < m->proc_total; ++at)
        if (!queue_empty(&m->procs[at].queue)) return false;
    return true;
}

static void sched_share(XrtScheduler *s, XrtTask *t) {
    XrtSchedCore *m = s->core;
    XR_DCHECK(xrt_core_lock_held(m), "the shared queue changes under the scheduler lock");
    t->next = NULL;
    if (s->last) s->last->next = t;
    else s->first = t;
    s->last = t;
    atomic_store_explicit(&m->shared, atomic_load_explicit(&m->shared, memory_order_relaxed) + 1u,
        memory_order_release);
}

static XrtTask *sched_unshare(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    XrtTask *t = s->first;
    s->first = t->next;
    if (!s->first) s->last = NULL;
    t->next = NULL;
    atomic_store_explicit(&m->shared, atomic_load_explicit(&m->shared, memory_order_relaxed) - 1u,
        memory_order_relaxed);
    return t;
}

/* Under the lock: one shared task to run now and, with more than one
 * processor, a fair share more for the caller's own ring. */
static XrtTask *sched_take_shared(XrtScheduler *s, XrtRunQueue *q) {
    XrtSchedCore *m = s->core;
    unsigned n = atomic_load_explicit(&m->shared, memory_order_relaxed);
    if (!n) return NULL;
    /* A batch in the ring is there for thieves. With one processor there
     * are none, and taking one at a time spreads the walk of the cold
     * list over the runs instead of stalling on it all at once. */
    unsigned take = m->proc_count == 1 ? 1u : n / m->proc_quota + 1u;
    if (take > n) take = n;
    if (take > SCHED_QUEUE_SLOTS / 2) take = SCHED_QUEUE_SLOTS / 2;
    /* Only the holder fills its ring, so the room seen now only grows. */
    uint32_t used = atomic_load_explicit(&q->tail, memory_order_relaxed) -
        atomic_load_explicit(&q->head, memory_order_acquire);
    if (take > SCHED_QUEUE_SLOTS - used + 1u) take = SCHED_QUEUE_SLOTS - used + 1u;
    XrtTask *t = sched_unshare(s);
    /* A task leaves the shared list before a thief can see it in the ring:
     * its link shares storage with its completion order. */
    for (unsigned i = 1; i < take; ++i)
        XR_CHECK(queue_push(q, sched_unshare(s)), "the ring had room for the shared batch");
    return t;
}

static void *sched_worker(void *context);

/* True on the thread of a pinned runner of s. */
static bool runner_on_pinned(const XrtScheduler *s) {
    const XrtRunner *self = runner_self;
    return self && self->pinned && self->scheduler == s;
}

/* Under the lock: the monitor wakes, parked or not, to do what a pinned
 * thread left to it. Its loop looks before it waits again. */
static void sched_monitor_request(XrtSchedCore *m) {
    atomic_fetch_and_explicit(&m->monitor_sleep, (uint8_t)~(SCHED_MONITOR_PARKED | SCHED_MONITOR_DEEP),
        memory_order_seq_cst);
    sched_signal(m, &m->monitor, false);
}

static void sched_release_proc(XrtSchedCore *m, XrtProc *p) {
    XR_DCHECK(xrt_core_lock_held(m), "processors change hands under the scheduler lock");
    p->next_free = m->free_procs;
    m->free_procs = p;
    atomic_fetch_add_explicit(&m->free_count, 1u, memory_order_seq_cst);
    if (atomic_load_explicit(&m->wanted, memory_order_relaxed)) sched_signal(m, &m->returning, true);
}

static XrtProc *sched_acquire_proc(XrtSchedCore *m) {
    XrtProc *p = m->free_procs;
    if (!p) return NULL;
    m->free_procs = p->next_free;
    p->next_free = NULL;
    atomic_fetch_sub_explicit(&m->free_count, 1u, memory_order_seq_cst);
    sched_unpark_monitor(m);
    return p;
}

static void sched_wakep(XrtScheduler *s);
static void sched_stand_in(XrtScheduler *s);
static uint64_t sched_dedicated_wait_ns(XrtScheduler *s, const XrtProc *p);

/* Under the lock: a dedicated processor for one more thread, a spare one or
 * a new one. Like the core, it is the execution's own machinery and charges
 * nothing to the guest's budget. */
static XrtProc *sched_dedicated_make(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    XR_DCHECK(xrt_core_lock_held(m), "dedicated processors are made under the scheduler lock");
    XrtProc *p = m->dedicated_spare;
    if (p) {
        m->dedicated_spare = p->next_free;
        p->next_free = NULL;
        return p;
    }
    p = xr_calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->dedicated = true;
    p->frames.owner = s;
    p->ledger.home = &s->billing;
    p->next_dedicated = atomic_load_explicit(&m->dedicated, memory_order_relaxed);
    atomic_store_explicit(&m->dedicated, p, memory_order_release);
    return p;
}

/* Under the lock: its thread has ended. A timer still on its wheel was
 * armed for another task; a runner looks at the wheels again for it. */
static void sched_dedicated_retire(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    XrtProc *p = self->own;
    if (!p) return;
    XR_DCHECK(!self->proc, "a thread puts its dedicated processor back before it ends");
    self->own = NULL;
    p->next_free = m->dedicated_spare;
    m->dedicated_spare = p;
    if (atomic_load_explicit(&p->wheel, memory_order_acquire) && xrt_sched_timer_pending(s)) sched_wakep(s);
}

/* Under the lock: this thread starts or stops running on its dedicated
 * processor, which counts as live meanwhile. */
static void sched_dedicated_take(XrtSchedCore *m, XrtRunner *self) {
    ++m->dedicated_live;
    atomic_fetch_add_explicit(&m->proc_live, 1u, memory_order_seq_cst);
    runner_proc_set(self, self->own);
    sched_unpark_monitor(m);
}
static void sched_dedicated_put(XrtSchedCore *m, XrtRunner *self) {
    runner_proc_set(self, NULL);
    --m->dedicated_live;
    atomic_fetch_sub_explicit(&m->proc_live, 1u, memory_order_seq_cst);
}

/* Under the lock: a thread that ends lets go of whatever it holds. */
static void sched_drop_proc(XrtSchedCore *m, XrtRunner *self) {
    if (runner_dedicated(self)) {
        sched_dedicated_put(m, self);
        return;
    }
    if (self->proc && !(atomic_load_explicit(&self->calls, memory_order_acquire) & SCHED_CALL_RETAKEN))
        sched_release_proc(m, self->proc);
    runner_proc_set(self, NULL);
}

/* Lock-free: threads waiting for a processor outnumber the free ones. */
static XR_AINLINE bool sched_proc_wanted(XrtSchedCore *m) {
    unsigned wanted = atomic_load_explicit(&m->wanted, memory_order_relaxed);
    return XR_UNLIKELY(wanted) && wanted > atomic_load_explicit(&m->free_count, memory_order_relaxed);
}

static XrtBlockingLimits sched_limits(XrtBlockingLimits limits) {
    if (!limits.maximum || limits.maximum > SCHED_THREAD_MAX_LIMIT) limits.maximum = SCHED_THREAD_MAX_LIMIT;
    if (!limits.initial) limits.initial = SCHED_THREAD_LIMIT;
    if (limits.initial > limits.maximum) limits.initial = limits.maximum;
    if (!limits.increment) limits.increment = SCHED_THREAD_LIMIT;
    if (!limits.stalled_ns) limits.stalled_ns = SCHED_STALL_NS;
    if (!limits.exhausted_ns) limits.exhausted_ns = SCHED_EXHAUSTED_NS;
    return limits;
}

/* An embedder may set its limits after the core exists and before the
 * first thread start, which fixes the initial limit. */
static unsigned sched_limit(const XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    if (!m->limit) m->limit = sched_limits(s->blocking_limits).initial;
    return m->limit;
}

/* Under the lock: dedicated processors do not take ordinary work. The
 * monitor must see the same limit as the thread it is trying to start. */
static bool sched_can_start_worker(const XrtScheduler *s) {
    const XrtSchedCore *m = s->core;
    unsigned live = atomic_load_explicit(&m->proc_live, memory_order_relaxed);
    return m->started < live - m->dedicated_live + sched_limit(s);
}

/* Under the lock: no thread can be started for a free processor and the work
 * that waits for it. The entry, which needs no start, comes for it. A monitor
 * that slept because nothing ran looks after the next attempt. */
static bool sched_start_failed(XrtSchedCore *m) {
    sched_unpark_monitor(m);
    if (runner_self != &m->entry) sched_kick_entry(m);
    return false;
}

/* Under the lock: a thread for a free processor, a parked spare's or a new
 * one, unless returning threads claim every free processor. The new thread
 * cannot claim anything before the caller releases the lock. Woken spares
 * and parking workers each take a free processor when they reach the pool,
 * whichever one they find, so while they cover every unclaimed processor no
 * other thread is needed. While the system refuses threads, the next one goes
 * to a service: the entry can do without a worker, but not without that. */
static bool sched_start_proc(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    XR_DCHECK(xrt_core_lock_held(m), "threads start under the scheduler lock");
    unsigned free = atomic_load_explicit(&m->free_count, memory_order_relaxed);
    unsigned wanted = atomic_load_explicit(&m->wanted, memory_order_relaxed);
    if (!m->free_procs || !m->loaned || !s->billing || m->failed || free <= wanted ||
        atomic_load_explicit(&m->closing, memory_order_relaxed)) return false;
    if (m->spare_wakes + m->parking >= free - wanted) return true;
    if (m->spares > m->spare_wakes) {
        ++m->spare_wakes;
        sched_signal(m, &m->spare, false);
        return true;
    }
    if (!sched_can_start_worker(s)) return sched_start_failed(m);
    if (XR_UNLIKELY(runner_on_pinned(s))) {
        ++m->starts_owed;
        sched_owed(m);
        return true;
    }
    if (XR_UNLIKELY(m->refused_ns) && (sched_service_needed(m) || sched_refused_lately(m)))
        return sched_start_failed(m);
    void *memory = NULL;
    if (xrt_managed_metadata_allocate(s->billing, sizeof(XrtRunner), &memory) != XRT_MANAGED_OK) {
        sched_refused(m, 0);
        return sched_start_failed(m);
    }
    XrtRunner *worker = memory;
    *worker = (XrtRunner){.scheduler=s, .proc=sched_acquire_proc(m),
        .random=sched_random_stream(s, ++m->streams)};
    worker->ledger = &worker->proc->ledger;
    atomic_init(&worker->calls, 0);
    atomic_init(&worker->call_operation, NULL);
    atomic_init(&worker->call_source, 0);
    atomic_init(&worker->steps, 0u);
    atomic_init(&worker->long_held, false);
    xr_cond_init(&worker->wake);
    if (!sched_thread_start(m, &worker->thread, sched_worker, worker, xrt_stack_thread_bytes())) {
        sched_release_proc(m, worker->proc);
        xr_cond_destroy(&worker->wake);
        xrt_managed_metadata_free(s->billing, worker, sizeof(*worker));
        return sched_start_failed(m);
    }
    worker->next = m->workers;
    m->workers = worker;
    ++m->started;
    sched_ensure_monitor(s);
    return true;
}

/* Pops a sleeping runner and wakes it as a spinner; the caller counted it. */
static bool sched_wake_idle(XrtSchedCore *m) {
    xr_mutex_lock(&m->idle_lock);
    XrtRunner *w = m->idle_workers;
    if (w) {
        m->idle_workers = w->idle_next;
        w->idle_next = NULL;
        w->idle = false;
        w->woken = true;
        atomic_fetch_sub_explicit(&m->idle, 1u, memory_order_seq_cst);
        xr_cond_signal(&w->wake);
    }
    xr_mutex_unlock(&m->idle_lock);
    if (w) sched_unpark_monitor(m);
    return w != NULL;
}

/* After new work becomes visible: wake one runner unless one is already
 * looking. A runner woken here comes up spinning. */
static void sched_wakep(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    /* With no other thread, only a free processor could take the work. */
    if (m->hold.solo && !atomic_load_explicit(&m->free_count, memory_order_relaxed)) return;
    atomic_thread_fence(memory_order_seq_cst);
    if (atomic_load_explicit(&m->spinning, memory_order_relaxed)) return;
    bool idle = atomic_load_explicit(&m->idle, memory_order_relaxed) != 0;
    if (!idle && !atomic_load_explicit(&m->free_count, memory_order_relaxed)) return;
    unsigned none = 0;
    if (!atomic_compare_exchange_strong_explicit(&m->spinning, &none, 1u, memory_order_seq_cst,
            memory_order_relaxed)) return;
    if (idle && sched_wake_idle(m)) return;
    /* A started thread looks for work on its own; it is not a spinner yet. */
    atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_relaxed);
    xrt_core_lock(m);
    (void)sched_start_proc(s);
    xrt_core_unlock(m);
}

/* Under the lock: a worker without a processor goes on to sched_take_proc
 * at once, so a thread start counts on it until it gets there. */
static void sched_park_begin(XrtSchedCore *m, XrtRunner *self) {
    if (self->proc || self->parking) return;
    self->parking = true;
    ++m->parking;
}

/* Under the lock: this runner's processor goes back to the pool with
 * whatever its queue holds; a dedicated one is put aside instead, with
 * nothing in its queue. A thread waiting to return takes it first;
 * otherwise a thread starts for the work it carries. False when that work
 * found no thread. */
static bool sched_give_proc(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    XrtProc *p = self->proc;
    if (runner_dedicated(self)) {
        sched_dedicated_put(m, self);
        return true;
    }
    runner_proc_set(self, NULL);
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    sched_release_proc(m, p);
    if (atomic_load_explicit(&m->wanted, memory_order_relaxed)) return true;
    if (queue_empty(&p->queue) && !sched_work_visible(s) && !xrt_sched_timer_pending(s)) return true;
    return sched_start_proc(s);
}

/* ---- overflow processors for long computations --------------------- */

/* Under the lock: the monitor found a runner in one step for
 * SCHED_LONG_NS while work waits and nothing else can take it. One more
 * processor circulates until that step ends; a spare or new thread takes
 * it, and the waiting work with it. */
static void sched_overflow_add(XrtScheduler *s, XrtRunner *held) {
    XrtSchedCore *m = s->core;
    XrtProc *p = m->overflow_spare;
    m->overflow_spare = p->next_free;
    p->next_free = NULL;
    if (++m->overflow_live > m->overflow_peak) m->overflow_peak = m->overflow_live;
    atomic_fetch_add_explicit(&m->proc_live, 1u, memory_order_seq_cst);
    atomic_store_explicit(&held->long_held, true, memory_order_seq_cst);
    sched_release_proc(m, p);
    (void)sched_start_proc(s);
}

/* Under the lock: a processor goes out of circulation into a pool, its
 * queue shared. */
static void sched_proc_withdraw(XrtScheduler *s, XrtProc *p, XrtProc **pool) {
    XrtSchedCore *m = s->core;
    bool shared = false;
    for (XrtTask *t; (t = queue_get(&p->queue, false));) {
        sched_share(s, t);
        shared = true;
    }
    p->next_free = *pool;
    *pool = p;
    atomic_fetch_sub_explicit(&m->proc_live, 1u, memory_order_seq_cst);
    if (shared) sched_wakep(s);
}

static void sched_overflow_put(XrtScheduler *s, XrtProc *p) {
    --s->core->overflow_live;
    sched_proc_withdraw(s, p, &s->core->overflow_spare);
}

/* Under the lock: a marked step ended, so one circulating processor is
 * owed back. A free one goes at once; otherwise a worker gives back the
 * one it holds at its next turn, and a sleeping one is woken for that. */
static void sched_long_settle(XrtScheduler *s, bool wake) {
    XrtSchedCore *m = s->core;
    if (!m->overflow_live) return;
    if (m->free_procs && atomic_load_explicit(&m->free_count, memory_order_relaxed) >
            atomic_load_explicit(&m->wanted, memory_order_relaxed)) {
        sched_overflow_put(s, sched_acquire_proc(m));
        return;
    }
    atomic_fetch_add_explicit(&m->overflow_excess, 1u, memory_order_seq_cst);
    if (!wake) return;
    atomic_fetch_add_explicit(&m->spinning, 1u, memory_order_seq_cst);
    if (!sched_wake_idle(m)) atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
}

static void sched_long_ended(XrtScheduler *s, XrtRunner *self) {
    if (!atomic_exchange_explicit(&self->long_held, false, memory_order_acq_rel)) return;
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    /* A worker retires a processor itself at its next turn. */
    sched_long_settle(s, self->entry);
    xrt_core_unlock(m);
}

/* At a turn of a worker while processors are owed back, to the CPU limit
 * or to the overflow: this worker's goes out of circulation with its queue
 * shared, and the worker waits as a spare. Any processor will do; their
 * timers and records stay valid. */
static void sched_proc_retire(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    unsigned quota = atomic_load_explicit(&m->quota_excess, memory_order_relaxed);
    unsigned excess = quota ? 0u : atomic_load_explicit(&m->overflow_excess, memory_order_relaxed);
    if (quota) atomic_store_explicit(&m->quota_excess, quota - 1u, memory_order_relaxed);
    else if (excess) atomic_store_explicit(&m->overflow_excess, excess - 1u, memory_order_relaxed);
    if (self->proc && (quota || (excess && m->overflow_live))) {
        XrtProc *p = self->proc;
        runner_proc_set(self, NULL);
        if (self->spinning) {
            self->spinning = false;
            atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
        }
        sched_park_begin(m, self);
        if (quota) sched_proc_withdraw(s, p, &m->quota_spare);
        else sched_overflow_put(s, p);
    }
    xrt_core_unlock(m);
}

/* ---- the CPU limit ------------------------------------------------- */

/* Under the lock: base processors circulate up to the count this limit
 * gives, within the capacity. One the limit no longer allows leaves at
 * once if it is free; otherwise a worker withholds the one it holds at its
 * next turn, and a sleeping one is woken for that. A raise first cancels
 * what is still owed, then returns withheld processors to the pool, with
 * a thread for each while work waits. */
static void sched_quota_follow(XrtScheduler *s, XrOsCpuLimit cpus) {
    XrtSchedCore *m = s->core;
    if (m->proc_count < 2 || atomic_load_explicit(&m->closing, memory_order_relaxed)) return;
    unsigned target = xrt_sched_default_workers(cpus.available, cpus.limit);
    if (target > m->proc_count) target = m->proc_count;
    unsigned raised = 0;
    for (; m->proc_quota < target; ++m->proc_quota) {
        unsigned owed = atomic_load_explicit(&m->quota_excess, memory_order_relaxed);
        if (owed) {
            atomic_store_explicit(&m->quota_excess, owed - 1u, memory_order_relaxed);
            continue;
        }
        XrtProc *p = m->quota_spare;
        m->quota_spare = p->next_free;
        p->next_free = NULL;
        atomic_fetch_add_explicit(&m->proc_live, 1u, memory_order_seq_cst);
        sched_release_proc(m, p);
        ++raised;
    }
    while (raised-- && sched_work_visible(s) && sched_start_proc(s)) {}
    for (; m->proc_quota > target; --m->proc_quota) {
        if (m->free_procs && atomic_load_explicit(&m->free_count, memory_order_relaxed) >
                atomic_load_explicit(&m->wanted, memory_order_relaxed)) {
            sched_proc_withdraw(s, sched_acquire_proc(m), &m->quota_spare);
            continue;
        }
        atomic_fetch_add_explicit(&m->quota_excess, 1u, memory_order_seq_cst);
        atomic_fetch_add_explicit(&m->spinning, 1u, memory_order_seq_cst);
        if (!sched_wake_idle(m)) atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
}

XR_FUNC void xrt_sched_follow_cpu_limit(XrtScheduler *s, XrOsCpuLimit cpus) {
    XrtSchedCore *m = s ? s->core : NULL;
    if (!m) return;
    xrt_core_lock(m);
    sched_quota_follow(s, cpus);
    xrt_core_unlock(m);
}

/* Under the outermost hold, without sleeping: waits up to SCHED_SPIN_NS
 * for a processor to come free. */
static void sched_reclaim_spin(XrtSchedCore *m) {
    XR_CHECK(m->hold.depth == 1, "a runner waits only at its outermost scheduler hold");
    xrt_core_unlock(m);
    uint64_t start = xr_time_monotonic_ns(), pause = 100;
    while (!atomic_load_explicit(&m->free_count, memory_order_relaxed) &&
            !atomic_load_explicit(&m->closing, memory_order_relaxed) &&
            xr_time_monotonic_ns() - start < SCHED_SPIN_NS) {
        sched_pause_ns(pause);
        if (pause < SCHED_SPIN_BACKOFF_NS) pause *= 2;
    }
    xrt_core_lock(m);
}

/* Under the outermost hold: takes a processor for this thread, waiting for
 * one to come free. A running runner hands its processor over at its next
 * scheduling point and a sleeping one once woken. The thread looks for a
 * while before it sleeps: a processor handed to a sleeper stays idle until
 * the sleeper is up. A dedicated processor is always there. Fails only once
 * the execution closes. */
static bool sched_reclaim_proc(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    XR_CHECK(!self->proc, "a runner takes one processor at a time");
    if (self->own) {
        sched_dedicated_take(m, self);
        return true;
    }
    if (!m->free_procs) {
        atomic_fetch_add_explicit(&m->wanted, 1u, memory_order_seq_cst);
        bool looked = false;
        while (!m->free_procs && !atomic_load_explicit(&m->closing, memory_order_relaxed)) {
            atomic_fetch_add_explicit(&m->spinning, 1u, memory_order_seq_cst);
            if (!sched_wake_idle(m)) atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
            if (!m->monitor_started) sched_ensure_monitor(s);
            else sched_wake_monitor(m, SCHED_MONITOR_DEEP);
            if (!looked && !m->hold.solo) {
                looked = true;
                sched_reclaim_spin(m);
                continue;
            }
            sched_stand_in(s);
            if (!m->free_procs) sched_wait(m, &m->returning, sched_idle_ns(m, 0));
        }
        atomic_fetch_sub_explicit(&m->wanted, 1u, memory_order_seq_cst);
    }
    runner_proc_set(self, sched_acquire_proc(m));
    return self->proc != NULL;
}

static void sched_halt_update(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    bool halt = m->failed || s->alive_halt;
    atomic_store_explicit(&m->halt, halt, memory_order_release);
    if (!halt && sched_work_visible(s)) sched_wakep(s);
    /* A pinned runner waits out a halt with its task still ready or its
     * timers still pending. */
    if (!halt && m->pinned_live)
        for (XrtRunner *w = m->pinned_live; w; w = w->pinned_next) sched_signal(m, &w->wake, false);
}

static bool sched_halted(const XrtScheduler *s) {
    return atomic_load_explicit(&s->core->halt, memory_order_acquire);
}

static void main_host_offer(XrtScheduler *);

XR_FUNC void xrt_sched_wake_root(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    XR_DCHECK(xrt_core_lock_held(m), "the root is woken under the scheduler lock");
    sched_kick_entry(m);
    main_host_offer(s);
}

/* After a task became visible in a queue: a runner to come for it. */
static void sched_published(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    sched_wakep(s);
    if (m->hold.solo) return;
    /* With every processor busy, a long foreign call may be what holds the
     * work up: let a deeply sleeping monitor that saw one look now. */
    if (!atomic_load_explicit(&m->idle, memory_order_relaxed) &&
        !atomic_load_explicit(&m->spinning, memory_order_relaxed) &&
        !atomic_load_explicit(&m->free_count, memory_order_relaxed))
        sched_wake_monitor(m, SCHED_MONITOR_DEEP | SCHED_MONITOR_CALLS);
}

/* Under the lock: the runner of a pinned task while it has the task. Pinned
 * tasks are few, each one costing a thread. */
static XrtRunner *sched_pinned_runner(const XrtSchedCore *m, const XrtTask *t) {
    for (XrtRunner *w = m->pinned_live; w; w = w->pinned_next)
        if (w->pinned_task == t) return w;
    return NULL;
}

/* Under the lock: the runner lets go of its task. */
static void sched_pinned_unlink(XrtSchedCore *m, XrtRunner *w) {
    for (XrtRunner **link = &m->pinned_live; *link; link = &(*link)->pinned_next) {
        if (*link != w) continue;
        *link = w->pinned_next;
        break;
    }
    w->pinned_task = NULL;
    w->pinned_next = NULL;
}

XR_FUNC void xrt_sched_put(XrtScheduler *s, XrtTask *t, bool next) {
    XrtSchedCore *m = s->core;
    XR_DCHECK(xrt_core_lock_held(m), "a ready task is published under the scheduler lock");
    t->state = TASK_QUEUED;
    /* A pinned task goes to its own runner. One whose thread has ended is
     * never run again: the execution is closing or has failed. */
    if (XR_UNLIKELY(t->pinned)) {
        XrtRunner *w = sched_pinned_runner(m, t);
        if (!w) return;
        if (!w->pinned_ready) {
            w->pinned_ready = true;
            ++m->pinned_ready;
        }
        sched_signal(m, &w->wake, false);
        return;
    }
    /* Solo, the caller is the entry thread, the only runner. */
    if (XR_LIKELY(m->hold.solo) && !t->affinity_main && runner_queue(&m->entry) &&
        !atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        queue_put(s, runner_queue(&m->entry), t, next);
        if (XR_UNLIKELY(atomic_load_explicit(&m->free_count, memory_order_relaxed))) sched_wakep(s);
        return;
    }
    if (t->affinity_main) {
        t->next = NULL;
        if (s->main_last) s->main_last->next = t;
        else s->main_first = t;
        s->main_last = t;
        ++s->main_published;
        sched_kick_entry(m);
        main_host_offer(s);
        return;
    }
    XrtRunQueue *q = sched_own_queue(s);
    if (q && !atomic_load_explicit(&m->closing, memory_order_relaxed)) queue_put(s, q, t, next);
    else sched_share(s, t);
    sched_published(s);
}

/* A runner holding a processor puts an ordinary task in its own queue
 * without the scheduler lock, in the slot when it runs next; anything else
 * goes through the locked enqueue. */
static XR_AINLINE void sched_put(XrtScheduler *s, XrtTask *t, bool next) {
    XrtSchedCore *m = s->core;
    XrtRunQueue *q = t->affinity_main || t->pinned ? NULL : sched_own_queue(s);
    if (XR_LIKELY(q != NULL) && !atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        atomic_store_explicit(&t->state, TASK_QUEUED, memory_order_relaxed);
        queue_put(s, q, t, next);
        if (XR_LIKELY(m->hold.solo)) {
            if (XR_UNLIKELY(atomic_load_explicit(&m->free_count, memory_order_relaxed))) sched_wakep(s);
            return;
        }
        sched_published(s);
        return;
    }
    xrt_core_lock(m);
    xrt_sched_put(s, t, next);
    xrt_core_unlock(m);
}
/* A woken task runs next on the runner that woke it. */
static void sched_ready(XrtScheduler *s, XrtTask *t) {
    sched_put(s, t, true);
}
/* A new task waits its turn behind the runner's queue. */
static void sched_submit(XrtScheduler *s, XrtTask *t) {
    sched_put(s, t, false);
}

/* Counts on the processor this thread holds; elsewhere the caller holds
 * the scheduler lock. */
static void sched_count_suspension(XrtScheduler *s) {
    XrtRunner *self = sched_runner(s);
    XrtProc *p = self ? self->proc : NULL;
    if (p) {
        atomic_store_explicit(&p->suspensions, atomic_load_explicit(&p->suspensions, memory_order_relaxed) + 1u,
            memory_order_relaxed);
        return;
    }
    ++s->suspensions;
}

XR_FUNC uint64_t xrt_sched_suspensions(const XrtScheduler *s) {
    uint64_t total = s->suspensions;
    XrtSchedCore *m = s->core;
    for (XrtProc *p = NULL; (p = sched_proc_next(m, p));)
        total += atomic_load_explicit(&p->suspensions, memory_order_relaxed);
    return total;
}

/* The base processors a core makes, and how many of them circulate first.
 * A count that follows the CPU limit makes room for the limit to rise. */
static unsigned sched_core_size(const XrtScheduler *s, unsigned *quota) {
    unsigned count = s->requested_workers ? s->requested_workers : 1u;
    *quota = count;
    return count >= 2 && s->cpu_limit && s->worker_capacity > count ? s->worker_capacity : count;
}

/* The core is the execution's own machinery, like its thread stacks:
 * creating it charges nothing to the guest's managed budget. The thread
 * that creates it is runner 0 and holds processor 0. */
static XrtManagedStatus core_create(XrtScheduler *s) {
    XRT_PROVEN(s->values && !s->disposing, "a scheduler core is created for a live execution");
    if (s->fault != XRT_MANAGED_OK) return s->fault;
    unsigned quota = 0, count = sched_core_size(s, &quota);
    /* A deadlock ends the execution with a report; finding one must not
     * need memory, so the report is allocated with the core. A core made
     * again keeps the report. */
    if (!s->deadlock) s->deadlock = xr_malloc(sizeof(*s->deadlock));
    if (!s->deadlock) return XRT_MANAGED_OOM;
    XrtSchedCore *m = xr_calloc(1, sizeof(*m));
    if (!m) return XRT_MANAGED_OOM;
    unsigned total = count >= 2 ? 2u * count : count;
    XrtProc *procs = xr_calloc(total, sizeof(*procs));
    XrtTimerWheel *_Atomic *wheels = xr_calloc(total, sizeof(*wheels));
    if (!procs || !wheels) {
        xr_free((void *)wheels);
        xr_free(procs);
        xr_free(m);
        return XRT_MANAGED_OOM;
    }
    *m = (XrtSchedCore){.hold={.solo=true}, .procs=procs, .proc_count=count, .proc_total=total,
        .proc_quota=quota, .wheels=wheels, .entry_thread=xr_thread_current_id(), .started=1,
        .quota_read_ns=xr_time_monotonic_ns()};
    for (unsigned i = 0; i < total; ++i) {
        atomic_init(&wheels[i], NULL);
        procs[i].frames.owner = s;
        procs[i].ledger.home = &s->billing;
    }
    s->frames.owner = s;
    atomic_init(&m->proc_live, quota);
    atomic_init(&m->dedicated, NULL);
    atomic_init(&m->overflow_excess, 0u);
    atomic_init(&m->quota_excess, 0u);
    for (unsigned i = count; i < total; ++i) procs[i].next_free = i + 1 < total ? &procs[i + 1] : NULL;
    m->overflow_spare = total > count ? &procs[count] : NULL;
    for (unsigned i = quota; i < count; ++i) procs[i].next_free = i + 1 < count ? &procs[i + 1] : NULL;
    m->quota_spare = count > quota ? &procs[quota] : NULL;
    if (xrt_execution_tasks() == s) {
        m->loan = xrt_execution_loan_capture();
        m->loaned = true;
    }
    xr_lock_init(&m->lock);
    atomic_init(&m->owner, 0);
    atomic_init(&m->free_count, 0);
    atomic_init(&m->wanted, 0);
    atomic_init(&m->shared, 0);
    atomic_init(&m->batch_ready, false);
    atomic_init(&m->idle, 0);
    atomic_init(&m->spinning, 0);
    atomic_init(&m->halt, false);
    atomic_init(&m->closing, false);
    atomic_init(&m->terminating, false);
    atomic_init(&m->entry_kick, false);
    atomic_init(&m->entry_sleeping, false);
    atomic_init(&m->entry_quiet, false);
    atomic_init(&m->monitor_sleep, 0u);
    m->entry = (XrtRunner){.scheduler=s, .proc=&procs[0], .ledger=&procs[0].ledger, .entry=true,
        .random=sched_random_stream(s, 0)};
    atomic_init(&m->entry.calls, 0);
    atomic_init(&m->entry.call_operation, NULL);
    atomic_init(&m->entry.call_source, 0);
    /* The entry runs the root's code until it first drives. */
    atomic_init(&m->entry.steps, 1u);
    atomic_init(&m->entry.long_held, false);
    xr_cond_init(&m->entry.wake);
    for (unsigned i = 1; i < quota; ++i) procs[i].next_free = i + 1 < quota ? &procs[i + 1] : NULL;
    m->free_procs = quota > 1 ? &procs[1] : NULL;
    atomic_store_explicit(&m->free_count, quota - 1u, memory_order_relaxed);
    xr_mutex_init(&m->events);
    xr_mutex_init(&m->idle_lock);
    xr_cond_init(&m->spare);
    xr_cond_init(&m->returning);
    xr_cond_init(&m->monitor);
    xr_cond_init(&m->report);
    xr_cond_init(&m->joined);
    runner_self_set(&m->entry);
    s->core = m;
    return XRT_MANAGED_OK;
}

static void sched_retire(XrtScheduler *s, bool exiting);
static void core_free(XrtScheduler *s);
static void record_caches_drain(XrtScheduler *s);
static void frames_adopt(XrtScheduler *s);
static void meta_drain(XrtScheduler *s);

/* Nothing has used the core beyond its creation. */
static bool sched_pristine(XrtScheduler *s) {
    const XrtSchedCore *m = s->core;
    return m->started == 1 && !m->workers && !m->monitor_started && !m->host && m->entry.proc &&
        !xrt_sched_live(s) && !s->first && !s->main_first && !xrt_sched_timer_pending(s);
}

XR_FUNC uint8_t xrt_sched_default_workers(unsigned available, unsigned limit) {
    XR_DCHECK(limit >= 1 && limit <= available, "the CPU limit lies within the available CPUs");
    unsigned workers = available <= 1 ? 1u : limit < 2 ? 2u : limit;
    return (uint8_t)(workers > XRT_MAX_WORKERS ? XRT_MAX_WORKERS : workers);
}

XR_FUNC XrtManagedStatus xrt_sched_init(XrtScheduler *s) {
    XRT_PROVEN(s, "a scheduler is initialized in place");
    XrtSchedCore *m = s->core;
    if (!m) {
        if (!s->execution_id) s->execution_id = xrt_host_token_reserve(1);
        if (!s->execution_id) return XRT_MANAGED_OVERFLOW;
        return core_create(s);
    }
    unsigned quota = 0, count = sched_core_size(s, &quota);
    if (m->proc_count == count && m->proc_quota == quota) return XRT_MANAGED_OK;
    XR_CHECK(sched_pristine(s), "the processor count is fixed before the first task");
    sched_retire(s, false);
    record_caches_drain(s);
    xrt_sched_timer_dispose(s);
    core_free(s);
    return core_create(s);
}

/* Settle a failed step. The failure left guest code, so the scheduler lock
 * is not held unless a runtime operation unwound through it, a defect. */
static bool sched_task_caught(XrtScheduler *s, XrtExecutionFailure *failure) {
    XrtSchedCore *m = s->core;
    XR_CHECK(!xrt_core_lock_held(m), "a failure never unwinds through the scheduler lock");
    xrt_core_lock(m);
    bool caught = task_caught(s, failure);
    xrt_core_unlock(m);
    return caught;
}

static bool sched_claimable(const XrtScheduler *s) {
    return s->fault == XRT_MANAGED_OK && !atomic_load_explicit(&s->core->halt, memory_order_acquire);
}

/* The runner enters or leaves guest code; only its thread writes the count. */
static XR_AINLINE void sched_step_mark(XrtRunner *self) {
    atomic_store_explicit(&self->steps, atomic_load_explicit(&self->steps, memory_order_relaxed) + 1u,
        memory_order_relaxed);
}

/* A turn starts at the first checkpoint of a step, so that a step without one
 * pays nothing for it, and starts again after each yield. The runner looks at
 * the timers and the shared queue right after a spent turn: a task that keeps
 * its queue busy with long turns would hold them back for many of those. */
XR_FUNC bool xrt_sched_turn_spent(XrtScheduler *s) {
    XrtRunner *self = s->core ? sched_runner(s) : NULL;
    if (!self) return false;
    uint64_t now = xr_time_monotonic_ns();
    uint32_t step = atomic_load_explicit(&self->steps, memory_order_relaxed);
    if (self->turn_since && self->turn_step == step && now - self->turn_since < SCHED_TURN_NS) return false;
    bool spent = self->turn_since && self->turn_step == step;
    self->turn_step = step;
    self->turn_since = now;
    if (spent) self->turn = SCHED_SHARED_TURNS - 1;
    return spent;
}
/* A step that goes on after a wait may start a batch before its first
 * checkpoint. The batch then starts the turn. */
static void sched_turn_start(XrtScheduler *s) {
    XrtRunner *self = sched_runner(s);
    if (!self) return;
    const uint32_t step = atomic_load_explicit(&self->steps, memory_order_relaxed);
    if (self->turn_since && self->turn_step == step) return;
    self->turn_step = step;
    self->turn_since = xr_time_monotonic_ns();
}
/* What the next checkpoint of this step will find, without a new turn. */
static bool sched_turn_over(XrtScheduler *s) {
    const XrtRunner *self = sched_runner(s);
    return self && self->turn_since && self->turn_step == atomic_load_explicit(&self->steps, memory_order_relaxed) &&
        xr_time_monotonic_ns() - self->turn_since >= SCHED_TURN_NS;
}

static void sched_long_ended(XrtScheduler *s, XrtRunner *self);

/* A step the monitor marked long returns its processor to the overflow. */
static XR_AINLINE void sched_step_end(XrtScheduler *s, XrtRunner *self) {
    sched_step_mark(self);
    if (XR_UNLIKELY(atomic_load_explicit(&self->long_held, memory_order_relaxed))) sched_long_ended(s, self);
}

#define RUNNER_TASK_FOREGROUND (UINT64_C(1) << 63)
/* The runner names the task whose step it is about to run. */
static XR_AINLINE void runner_task_set(XrtRunner *self, const XrtTask *t) {
    atomic_store_explicit(&self->task_name, t->name, memory_order_relaxed);
    atomic_store_explicit(&self->task_label, t->source_id | (uint64_t)t->name_length << 32 |
        (t->foreground ? RUNNER_TASK_FOREGROUND : 0u), memory_order_relaxed);
    atomic_store_explicit(&self->task_id, t->id, memory_order_relaxed);
}

/* True when the step failed: its failure is pending and the caller returns
 * at once to the driving loop's landing. */
static bool sched_run(XrtScheduler *s, XrtRunner *self, XrtTask *t) {
    t->state = TASK_RUNNING;
    atomic_store_explicit(&t->started, true, memory_order_relaxed);
    runner_task_set(self, t);
    sched_step_mark(self);
    if (run_one(s, t)) return true;
    atomic_store_explicit(&self->task_id, 0u, memory_order_relaxed);
    sched_step_end(s, self);
    return false;
}

/* Under the lock, as a cancellation is requested: the step a running task
 * is in is watched for the report. A runner that has named the task but not
 * yet entered its step enters it next, with the following odd count. The
 * task leaves that step at its next suspension point, where the cancellation
 * reaches it, so a later step of the same task is never reported. */
static void sched_cancel_watch(XrtScheduler *s, const XrtTask *t) {
    XrtSchedCore *m = s->core;
    if (!m || m->hold.solo || m->cancel_watched == SCHED_CANCEL_WATCH ||
        atomic_load_explicit(&t->state, memory_order_relaxed) != TASK_RUNNING) return;
    const XrtRunner *runner = NULL;
    for (XrtRunner *w = &m->entry; w && !runner; w = w == &m->entry ? m->workers : w->next)
        if (atomic_load_explicit(&w->task_id, memory_order_relaxed) == t->id) runner = w;
    if (!runner) return;
    uint64_t now = xr_time_monotonic_ns();
    if (!now) return;
    uint32_t step = atomic_load_explicit(&runner->steps, memory_order_relaxed) | 1u;
    m->cancel_watch[m->cancel_watched++] = (struct XrtCancelWatch){.id=t->id, .source=t->source_id,
        .name_length=t->name_length, .step=step, .name=t->name, .runner=runner, .since=now};
}

/* Steals into the runner's empty ring from the other processors in random
 * order. Slots are fair game only in the last round. */
static XrtTask *sched_steal(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    XrtRunQueue *own = &self->proc->queue;
    unsigned count = m->proc_total;
    for (unsigned round = 0; round < SCHED_STEAL_ROUNDS; ++round) {
        bool slots = round == SCHED_STEAL_ROUNDS - 1;
        unsigned start = (unsigned)(sched_random(self) % count);
        for (unsigned i = 0; i < count; ++i) {
            XrtRunQueue *victim = &m->procs[(start + i) % count].queue;
            if (victim == own) continue;
            XrtTask *batch[SCHED_QUEUE_SLOTS / 2];
            uint32_t n = queue_grab(victim, batch, slots);
            if (!n) continue;
            for (uint32_t k = 1; k < n; ++k)
                XR_CHECK(queue_push(own, batch[k]), "a thief steals only into its empty ring");
            self->stole = n;
            return batch[0];
        }
    }
    return NULL;
}

/* A spinner that finds work stops spinning; the last one hands the search
 * on, in case more work waits. */
static XrtTask *sched_found(XrtScheduler *s, XrtRunner *self, XrtTask *t) {
    if (self->spinning) {
        self->spinning = false;
        if (atomic_fetch_sub_explicit(&s->core->spinning, 1u, memory_order_seq_cst) == 1u) sched_wakep(s);
    }
    return t;
}

/* Due timers, then shared work under the lock. A timer that fires here
 * wakes its task into this runner's own queue, so look there too. */
static XrtTask *sched_shared_turn(XrtScheduler *s, XrtRunQueue *own) {
    XrtSchedCore *m = s->core;
    bool fired = sched_claimable(s) && xrt_sched_timer_run(s);
    if (!atomic_load_explicit(&m->shared, memory_order_acquire))
        return fired ? queue_get(own, m->hold.solo) : NULL;
    xrt_core_lock(m);
    XrtTask *t = sched_claimable(s) ? sched_take_shared(s, own) : NULL;
    xrt_core_unlock(m);
    return t ? t : queue_get(own, m->hold.solo);
}

/* A runner stops looking when a thread wants its processor back, and the
 * entry also when it was kicked. */
static bool sched_stop_looking(XrtSchedCore *m, const XrtRunner *self) {
    return sched_proc_wanted(m) || (self->entry && atomic_load_explicit(&m->entry_kick, memory_order_relaxed)) ||
        atomic_load_explicit(&m->closing, memory_order_acquire);
}

static XrtTask *sched_find(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    XrtRunQueue *own = &self->proc->queue;
    if (!(++self->turn % SCHED_SHARED_TURNS)) {
        XrtTask *t = sched_shared_turn(s, own);
        if (t) return sched_found(s, self, t);
    }
    XrtTask *t = queue_get(own, m->hold.solo);
    if (t) return sched_found(s, self, t);
    if ((t = sched_shared_turn(s, own))) return sched_found(s, self, t);
    /* With one processor there is nobody to steal from. */
    if (m->proc_count == 1) return NULL;
    /* At most half the busy runners look for work at once. */
    if (!self->spinning) {
        unsigned idle = atomic_load_explicit(&m->idle, memory_order_relaxed);
        unsigned live = atomic_load_explicit(&m->proc_live, memory_order_relaxed);
        unsigned busy = live > idle ? live - idle : 0;
        if (2u * atomic_load_explicit(&m->spinning, memory_order_relaxed) >= busy) return NULL;
        self->spinning = true;
        atomic_fetch_add_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    if (self->stole && self->stole < SCHED_STEAL_BATCH) sched_pause_ns(SCHED_STEAL_PACE_NS);
    uint64_t start = 0, pause = 100;
    for (;;) {
        if ((t = sched_steal(s, self))) return sched_found(s, self, t);
        if (atomic_load_explicit(&m->shared, memory_order_acquire) && (t = sched_shared_turn(s, own)))
            return sched_found(s, self, t);
        self->stole = 0;
        if (sched_stop_looking(m, self) || !sched_claimable(s)) return NULL;
        uint64_t now = xr_time_monotonic_ns();
        if (!start) start = now;
        else if (now - start >= SCHED_SPIN_NS) return NULL;
        sched_pause_ns(pause);
        if (pause < SCHED_SPIN_BACKOFF_NS) pause *= 2;
    }
}

static void sched_list_idle(XrtSchedCore *m, XrtRunner *self) {
    self->idle = true;
    self->woken = false;
    self->idle_next = m->idle_workers;
    m->idle_workers = self;
    atomic_fetch_add_explicit(&m->idle, 1u, memory_order_seq_cst);
}

/* Under the idle lock: a runner that was not popped takes itself off the
 * list. Returns whether a producer woke it as a spinner. */
static bool sched_unlist_idle(XrtSchedCore *m, XrtRunner *self) {
    if (self->idle) {
        XrtRunner **link = &m->idle_workers;
        while (*link != self) link = &(*link)->idle_next;
        *link = self->idle_next;
        self->idle_next = NULL;
        self->idle = false;
        atomic_fetch_sub_explicit(&m->idle, 1u, memory_order_seq_cst);
    }
    bool woken = self->woken;
    self->woken = false;
    return woken;
}

/* Sleeps holding the processor until a producer wakes this worker, a timer
 * falls due, a thread wants a processor back or the execution closes. */
static void sched_sleep(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    uint64_t timeout = 0;
    if (xrt_sched_timer_pending(s)) {
        if (sched_claimable(s) && xrt_sched_timer_run(s)) return;
        timeout = sched_timer_wait_ns(s);
    }
    timeout = sched_idle_ns(m, timeout);
    const bool watched = !atomic_load_explicit(&m->unwatched, memory_order_relaxed);
    xr_mutex_lock(&m->idle_lock);
    sched_list_idle(m, self);
    xr_mutex_unlock(&m->idle_lock);
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    atomic_thread_fence(memory_order_seq_cst);
    /* A producer that saw no idle runner left its task for a looking one:
     * look again, as a spinner. */
    bool recheck = (sched_claimable(s) && (sched_work_visible(s) || !queue_empty(&self->proc->queue))) ||
        sched_proc_wanted(m);
    if (atomic_load_explicit(&m->entry_quiet, memory_order_seq_cst)) sched_kick_entry(m);
    xr_mutex_lock(&m->idle_lock);
    uint64_t start = timeout ? xr_time_monotonic_ns() : 0;
    while (self->idle && !recheck && !atomic_load_explicit(&m->closing, memory_order_acquire) &&
        !(watched && atomic_load_explicit(&m->unwatched, memory_order_seq_cst))) {
        if (!timeout) {
            xr_cond_wait(&self->wake, &m->idle_lock);
            continue;
        }
        uint64_t spent = xr_time_monotonic_ns() - start;
        if (spent >= timeout) break;
        (void)xr_cond_wait_for_ns(&self->wake, &m->idle_lock, timeout - spent);
    }
    bool woken = sched_unlist_idle(m, self);
    xr_mutex_unlock(&m->idle_lock);
    sched_unpark_monitor(m);
    /* The waker counted this worker as a spinner. */
    self->spinning = woken;
    if (!woken && recheck) {
        self->spinning = true;
        atomic_fetch_add_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    if (XR_UNLIKELY(atomic_load_explicit(&m->unwatched, memory_order_relaxed))) {
        xrt_core_lock(m);
        sched_stand_in(s);
        xrt_core_unlock(m);
    }
}

/* A worker without a processor parks as a spare until one is free and no
 * returning thread claims it. */
static bool sched_take_proc(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    if (self->parking) {
        self->parking = false;
        --m->parking;
    }
    while ((!m->free_procs || atomic_load_explicit(&m->free_count, memory_order_relaxed) <=
            atomic_load_explicit(&m->wanted, memory_order_relaxed)) &&
        !atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        ++m->spares;
        if (atomic_load_explicit(&m->entry_quiet, memory_order_seq_cst)) sched_kick_entry(m);
        sched_wait(m, &m->spare, sched_idle_ns(m, 0));
        --m->spares;
        if (m->spare_wakes) --m->spare_wakes;
        sched_stand_in(s);
    }
    if (!atomic_load_explicit(&m->closing, memory_order_relaxed)) runner_proc_set(self, sched_acquire_proc(m));
    xrt_core_unlock(m);
    return self->proc != NULL;
}

#include "xnative_sched_batch.inc.c"

static void sched_worker_steps(void *context) {
    XrtScheduler *s = context;
    XrtSchedCore *m = s->core;
    XrtRunner *self = runner_self;
    while (!atomic_load_explicit(&m->closing, memory_order_acquire)) {
        if (XR_UNLIKELY(atomic_load_explicit(&m->overflow_excess, memory_order_relaxed) |
                atomic_load_explicit(&m->quota_excess, memory_order_relaxed)) && self->proc)
            sched_proc_retire(s, self);
        if (!self->proc && !sched_take_proc(s, self)) continue;
        /* A processor runs at least one task for each thread it reaches,
         * then goes to a thread that wants it back. */
        bool batch = sched_claimable(s) && sched_batch_work(s, self);
        XrtTask *t = !batch && sched_claimable(s) ? sched_find(s, self) : NULL;
        if (t && sched_run(s, self, t)) return;
        if (sched_proc_wanted(m)) {
            xrt_core_lock(m);
            if (sched_proc_wanted(m)) {
                (void)sched_give_proc(s, self);
                sched_park_begin(m, self);
            }
            xrt_core_unlock(m);
            continue;
        }
        if (!batch && !t) sched_sleep(s, self);
    }
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_relaxed);
    }
}

/* A failure that left a step ended it. */
static bool sched_worker_caught(void *context, XrtExecutionFailure *failure) {
    XrtRunner *self = runner_self;
    atomic_store_explicit(&self->task_id, 0u, memory_order_relaxed);
    if (atomic_load_explicit(&self->steps, memory_order_relaxed) & 1u) sched_step_end(context, self);
    return sched_task_caught(context, failure);
}

static void sched_worker_loop(void *context) {
    XrtExecutionFailure failure = {0};
    xrt_execution_loop(sched_worker_steps, sched_worker_caught, context, &failure);
}

static bool sched_worker_escaped(void *context, XrtExecutionFailure *failure) {
    (void)context;
    (void)failure;
    return false;
}

/* A failure that no task receives ends this worker and fails the execution
 * through its entry thread, the only thread that may leave the execution. */
static void *sched_worker(void *context) {
    XrtRunner *self = context;
    XrtScheduler *s = self->scheduler;
    XrtSchedCore *m = s->core;
    xrt_stack_thread_begin();
    XrtTaskDispatch dispatch = {.scheduler=s,.driving=true,.worker=true,.idle_frames=&self->frames};
    XR_CHECK(!xrt_task_dispatch, "a worker begins with no active dispatch");
    xrt_task_dispatch = &dispatch;
    runner_self_set(self);
    /* The thread that started this one holds the lock until its operation
     * is complete; nothing it queued meanwhile is claimed before that. */
    xrt_core_lock(m);
    xrt_core_unlock(m);
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_loan_run(&m->loan, &self->frames, &self->metadata, sched_worker_loop,
        sched_worker_escaped, s, &failure);
    xrt_task_dispatch = NULL;
    runner_self_set(NULL);
    if (self->frames) {
        XR_CHECK(xrt_managed_frame_unwind(self->frames, NULL) == XRT_MANAGED_OK &&
            xrt_managed_root_destroy(&self->frames) == XRT_MANAGED_OK, "a worker retires its own frame chain");
    }
    xrt_native_values_adopt_metadata(m->loan.values, &self->metadata);
    if (!completed) {
        xrt_core_lock(m);
        if (!m->failed) {
            m->failure = failure;
            m->failed = true;
        } else xrt_execution_failure_drop(&failure);
        sched_drop_proc(m, self);
        if (self->spinning) {
            self->spinning = false;
            atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
        }
        sched_halt_update(s);
        sched_kick_entry(m);
        main_host_offer(s);
        xrt_core_unlock(m);
    }
    xrt_stack_thread_end();
    return NULL;
}

/* ---- pinned tasks --------------------------------------------------- */

/* Under the lock, with its task done: drops the runner's reference on this
 * thread. It can be the last, and dropping the result is guest work. */
static void sched_pinned_let_go(XrtScheduler *s, XrtRunner *self) {
    XrtTask *t = self->pinned_task;
    sched_pinned_unlink(s->core, self);
    xrt_core_unlock(s->core);
    xrt_sched_unpin(s, t);
    xrt_core_lock(s->core);
}

/* Runs the steps of its one task on its dedicated processor as soon as the
 * task is ready. Between them it waits for the task to be woken and runs
 * the timers it armed. */
static void sched_pinned_steps(void *context) {
    XrtScheduler *s = context;
    XrtSchedCore *m = s->core;
    XrtRunner *self = runner_self;
    xrt_core_lock(m);
    for (;;) {
        XrtTask *t = self->pinned_task;
        if (!t || atomic_load_explicit(&t->state, memory_order_acquire) == TASK_DONE ||
            atomic_load_explicit(&m->closing, memory_order_relaxed)) break;
        if (!self->pinned_ready || !sched_claimable(s)) {
            if (self->proc) sched_dedicated_put(m, self);
            uint64_t wait = sched_dedicated_wait_ns(s, self->own);
            if (self->pinned_ready && sched_claimable(s)) continue;
            if (atomic_load_explicit(&m->entry_quiet, memory_order_seq_cst)) sched_kick_entry(m);
            sched_wait(m, &self->wake, wait);
            continue;
        }
        if (!self->proc) sched_dedicated_take(m, self);
        self->pinned_ready = false;
        --m->pinned_ready;
        xrt_core_unlock(m);
        if (sched_run(s, self, t)) return;
        xrt_core_lock(m);
        if (atomic_load_explicit(&t->state, memory_order_acquire) == TASK_DONE) {
            sched_pinned_let_go(s, self);
            break;
        }
    }
    if (self->proc) sched_dedicated_put(m, self);
    xrt_core_unlock(m);
}

static void sched_pinned_loop(void *context) {
    XrtExecutionFailure failure = {0};
    xrt_execution_loop(sched_pinned_steps, sched_worker_caught, context, &failure);
}

/* A failure that no task receives fails the execution, as on a worker.
 * The thread then ends; the monitor joins it. */
static void *sched_pinned(void *context) {
    XrtRunner *self = context;
    XrtScheduler *s = self->scheduler;
    XrtSchedCore *m = s->core;
    xrt_stack_thread_begin();
    XrtTaskDispatch dispatch = {.scheduler=s,.driving=true,.worker=true,.idle_frames=&self->frames};
    XR_CHECK(!xrt_task_dispatch, "a pinned thread begins with no active dispatch");
    xrt_task_dispatch = &dispatch;
    runner_self_set(self);
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_loan_run(&m->loan, &self->frames, &self->metadata, sched_pinned_loop,
        sched_worker_escaped, s, &failure);
    xrt_task_dispatch = NULL;
    runner_self_set(NULL);
    if (self->frames) {
        XR_CHECK(xrt_managed_frame_unwind(self->frames, NULL) == XRT_MANAGED_OK &&
            xrt_managed_root_destroy(&self->frames) == XRT_MANAGED_OK, "a pinned thread retires its own frame chain");
    }
    xrt_native_values_adopt_metadata(m->loan.values, &self->metadata);
    xrt_core_lock(m);
    if (!completed) {
        if (!m->failed) {
            m->failure = failure;
            m->failed = true;
        } else xrt_execution_failure_drop(&failure);
        sched_drop_proc(m, self);
        sched_halt_update(s);
        sched_kick_entry(m);
        main_host_offer(s);
    }
    sched_dedicated_retire(s, self);
    XrtTask *t = self->pinned_task;
    if (t) sched_pinned_unlink(m, self);
    if (self->pinned_ready) {
        self->pinned_ready = false;
        --m->pinned_ready;
    }
    /* A closing or failed execution runs no more guest work here: the runner
     * keeps the reference until sched_retire has joined it. */
    self->pinned_task = t;
    if (!t) {
        self->pinned_ended = true;
        ++m->pinned_ended;
        sched_monitor_request(m);
    }
    if (atomic_load_explicit(&m->entry_quiet, memory_order_seq_cst)) sched_kick_entry(m);
    xrt_core_unlock(m);
    xrt_stack_thread_end();
    return NULL;
}

/* Under the lock: starts the thread of a pinned runner and lists it with the
 * workers, which the monitor watches and the end of the execution joins. */
static bool sched_pinned_launch(XrtScheduler *s, XrtRunner *w) {
    XrtSchedCore *m = s->core;
    if (!sched_thread_start(m, &w->thread, sched_pinned, w, xrt_stack_thread_bytes())) return false;
    w->next = m->workers;
    m->workers = w;
    return true;
}

/* Under the lock: a runner whose thread never started. Its task, if it has
 * one, never runs. */
static void sched_pinned_discard(XrtScheduler *s, XrtRunner *w) {
    XrtSchedCore *m = s->core;
    XrtTask *t = w->pinned_task;
    if (t) sched_pinned_unlink(m, w);
    if (w->pinned_ready) --m->pinned_ready;
    sched_dedicated_retire(s, w);
    --m->pinned_threads;
    xr_cond_destroy(&w->wake);
    xrt_managed_metadata_free(s->billing, w, sizeof(*w));
    if (t) xrt_sched_unpin(s, t);
}

/* Under the lock, before the record of a pinned task: its runner and the
 * runner's thread, which waits for the lock before it reads its task. The
 * monitor, started first, starts the thread for a caller that is itself on a
 * pinned thread, and one that the system refuses now. Only a bound execution
 * lends its state to other threads. */
static XrtManagedStatus sched_pinned_open(XrtScheduler *s, XrtRunner **out) {
    XrtSchedCore *m = s->core;
    XRT_PROVEN(m->loaned && s->billing, "a pinned runner borrows a bound execution and its billing");
    /* A failed or closing core starts no more threads. */
    if (m->failed || atomic_load_explicit(&m->closing, memory_order_relaxed)) return XRT_MANAGED_CLOSED;
    sched_ensure_monitor(s);
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing, sizeof(XrtRunner), &memory);
    if (status != XRT_MANAGED_OK) return status;
    XrtRunner *w = memory;
    *w = (XrtRunner){.scheduler=s, .own=sched_dedicated_make(s), .pinned=true,
        .random=sched_random_stream(s, ++s->core->streams)};
    if (!w->own) {
        xrt_managed_metadata_free(s->billing, w, sizeof(*w));
        return XRT_MANAGED_OOM;
    }
    atomic_init(&w->calls, 0);
    atomic_init(&w->call_operation, NULL);
    atomic_init(&w->call_source, 0);
    atomic_init(&w->steps, 0u);
    atomic_init(&w->task_id, 0u);
    atomic_init(&w->long_held, false);
    xr_cond_init(&w->wake);
    if (runner_on_pinned(s) || sched_service_needed(m) || m->pinned_starting || sched_refused_lately(m) ||
            !sched_pinned_launch(s, w)) {
        w->next = m->pinned_starting;
        m->pinned_starting = w;
        sched_owed(m);
    }
    ++m->pinned_threads;
    *out = w;
    return XRT_MANAGED_OK;
}

/* Under the lock: the record is made and about to be queued. The runner
 * keeps it until the thread ends. */
static void sched_pinned_bind(XrtScheduler *s, XrtRunner *w, XrtTask *t) {
    XrtSchedCore *m = s->core;
    XR_CHECK(xrt_sched_pin(t) == XRT_MANAGED_OK, "a new pinned task takes its runner's reference");
    w->pinned_task = t;
    w->pinned_next = m->pinned_live;
    m->pinned_live = w;
}

/* Under the lock: no record was made. A started thread finds no task and
 * ends; one the monitor has yet to start is dropped. */
static void sched_pinned_abandon(XrtScheduler *s, XrtRunner *w) {
    XrtSchedCore *m = s->core;
    for (XrtRunner **link = &m->pinned_starting; *link; link = &(*link)->next) {
        if (*link != w) continue;
        *link = w->next;
        sched_pinned_discard(s, w);
        return;
    }
    sched_signal(m, &w->wake, false);
}

/* Under the lock. The spare ones only with SPARE. */
static void sched_launch_owed(XrtSchedCore *m, bool spare) {
    while (m->services_owed && (spare || !m->services_owed->spare) && !sched_refused_lately(m))
        if (sched_service_launch(m, m->services_owed)) m->services_owed = m->services_owed->next;
}

/* Under the lock, for the monitor: starts the threads that are owed, unless
 * the system refuses them, and joins pinned threads that ended. A pinned
 * thread starts no other, so the monitor comes before it, and what has other
 * threads to do its work comes last. */
static void sched_monitor_owing(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    sched_launch_owed(m, false);
    if (m->monitor_refused) sched_ensure_monitor(s);
    while (m->pinned_starting && m->monitor_started && !sched_refused_lately(m)) {
        XrtRunner *w = m->pinned_starting, *rest = w->next;
        if (sched_pinned_launch(s, w)) m->pinned_starting = rest;
    }
    unsigned owed = m->starts_owed;
    m->starts_owed = 0;
    while (owed-- && sched_start_proc(s)) {}
    sched_launch_owed(m, true);
    while (m->pinned_ended && !atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        XrtRunner **link = &m->workers;
        while (*link && !(*link)->pinned_ended) link = &(*link)->next;
        XR_CHECK(*link, "an ended pinned runner stays listed until it is joined");
        XrtRunner *w = *link;
        *link = w->next;
        --m->pinned_ended;
        --m->pinned_threads;
        /* A cancellation watch names its runner. */
        for (unsigned at = 0; at < m->cancel_watched;)
            if (m->cancel_watch[at].runner == w) m->cancel_watch[at] = m->cancel_watch[--m->cancel_watched];
            else ++at;
        xrt_core_unlock(m);
        XR_CHECK(xr_thread_join(w->thread, NULL) == 0, "join an ended pinned thread");
        xrt_core_lock(m);
        xr_cond_destroy(&w->wake);
        xrt_managed_metadata_free(s->billing, w, sizeof(*w));
    }
}

static bool sched_monitor_owed(const XrtSchedCore *m) {
    return m->starts_owed || m->pinned_ended || m->monitor_refused ||
        ((m->services_owed || m->pinned_starting) && !sched_refused_lately(m));
}

/* ---- the main domain ------------------------------------------------ */

/* Under the lock, on the entry thread, before the program's first
 * main-domain work: from here on the entry runs on a processor of its own,
 * and the one it held goes to the others with its queue. Without a bound
 * execution there are no others, and the entry runs every task. */
static XrtManagedStatus sched_main_dedicate(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    XrtRunner *self = &m->entry;
    if (self->own || !m->loaned) return XRT_MANAGED_OK;
    XrtProc *p = sched_dedicated_make(s);
    if (!p) return XRT_MANAGED_OOM;
    bool held = self->proc != NULL;
    if (held) (void)sched_give_proc(s, self);
    self->own = p;
    if (held) sched_dedicated_take(m, self);
    return XRT_MANAGED_OK;
}

/* Under the lock: the entry runs root or main-domain code next. An ordinary
 * processor it borrowed goes back first. */
static bool sched_entry_settle(XrtScheduler *s, XrtRunner *self) {
    if (self->own && self->proc && self->proc != self->own) (void)sched_give_proc(s, self);
    return self->proc || sched_reclaim_proc(s, self);
}

static XrtStatus sched_fail_worker(XrtExec *exec, XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    XrtExecutionFailure failure = m->failure;
    m->failure = (XrtExecutionFailure){0};
    xrt_core_unlock(m);
    XR_CHECK(failure.kind, "a failed worker leaves its failure for the entry thread");
    return xrt_fail_rethrow_take(exec, &failure);
}

/* Under the lock, when a host controls the execution: whether it withdrew it.
 * The host is asked outside the lock, since it runs code of its own. */
static bool sched_withdrawn(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    const XrtHostExecutionControl *host = m->loan.host_control;
    if (atomic_load_explicit(&s->withdrawn, memory_order_relaxed)) return true;
    xrt_core_unlock(m);
    const bool current = host->current(host->context);
    xrt_core_lock(m);
    if (!current) atomic_store_explicit(&s->withdrawn, true, memory_order_relaxed);
    return !current;
}
/* Under the lock: brings the withdrawal to the parked tasks. False when none
 * of them heeds it. */
static bool sched_withdraw_waits(XrtScheduler *s) {
    bool any = false;
    live_each(s, withdraw_parked, &any);
    return any;
}

static bool drive_done(const XrtScheduler *s, const XrtTask *until, bool root);
static bool root_reclaim(XrtScheduler *s, XrtTask *t);

typedef enum SchedQuiescence {
    SCHED_ACTIVE, SCHED_TIMED, SCHED_STILL
} SchedQuiescence;

/* With the core held, keep runners on the idle list until the queue and
 * timer snapshots are complete. A waking runner can otherwise remove the
 * last timer before publishing the task it makes ready. */
static SchedQuiescence sched_quiescence(XrtScheduler *s, const XrtRunner *self) {
    XrtSchedCore *m = s->core;
    XR_DCHECK(xrt_core_lock_held(m), "quiescence snapshots take the core before the idle lock");
    xr_mutex_lock(&m->idle_lock);
    unsigned idle = atomic_load_explicit(&m->idle, memory_order_seq_cst);
    unsigned mine = self && self->proc && !self->idle ? 1u : 0u;
    unsigned held = atomic_load_explicit(&m->proc_live, memory_order_seq_cst) -
        atomic_load_explicit(&m->free_count, memory_order_seq_cst) - idle;
    SchedQuiescence state = SCHED_ACTIVE;
    if (held == mine && !atomic_load_explicit(&m->wanted, memory_order_seq_cst) && !m->calls_out &&
        !m->external_waits && !s->main_first && !m->pinned_ready &&
        !atomic_load_explicit(&s->foreign_releases, memory_order_relaxed) && sched_queues_empty(s))
        state = xrt_sched_timer_pending(s) ? SCHED_TIMED : SCHED_STILL;
    xr_mutex_unlock(&m->idle_lock);
    return state;
}

/* Under the lock, on the entry thread: sleeps until a kick, a wake as a
 * spinner, a timer or a change toward stillness. Returns true once the
 * execution is still: nothing runs, waits or is queued or timed, so no
 * wait can complete. A fake clock is advanced instead of slept on. */
static bool sched_entry_sleep(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    XR_DCHECK(!runner_dedicated(self), "the entry puts its dedicated processor back before it sleeps");
    bool listed = self->proc != NULL;
    xr_mutex_lock(&m->idle_lock);
    if (listed) sched_list_idle(m, self);
    atomic_store_explicit(&m->entry_sleeping, true, memory_order_seq_cst);
    xr_mutex_unlock(&m->idle_lock);
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    atomic_store_explicit(&m->entry_quiet, true, memory_order_seq_cst);
    atomic_thread_fence(memory_order_seq_cst);
    /* A thread that wants a processor back woke no runner if it came
     * before this listing; it holds the lock to want one. */
    bool ready = listed && (sched_proc_wanted(m) || (sched_claimable(s) &&
        (sched_work_visible(s) || !queue_empty(&self->proc->queue))));
    SchedQuiescence state = ready ? SCHED_ACTIVE : sched_quiescence(s, self);
    bool still = state == SCHED_STILL;
    uint64_t timeout = 0;
    if (state == SCHED_TIMED && s->timer_clock.read_ns) {
        xrt_sched_timer_step(s, true);
        ready = true;
    }
    /* A thread outside a solo core passes a released task on without a kick. */
    if (!still && atomic_load_explicit(&s->foreign_releases, memory_order_relaxed)) ready = true;
    if (!still && !ready) timeout = sched_idle_ns(m, sched_timer_wait_ns(s));
    xrt_core_unlock(m);
    xr_mutex_lock(&m->idle_lock);
    uint64_t start = timeout ? xr_time_monotonic_ns() : 0;
    while (!still && !ready && (!listed || self->idle) &&
        !atomic_load_explicit(&m->entry_kick, memory_order_seq_cst) &&
        !atomic_load_explicit(&m->closing, memory_order_acquire)) {
        if (!timeout) {
            xr_cond_wait(&self->wake, &m->idle_lock);
            continue;
        }
        uint64_t spent = xr_time_monotonic_ns() - start;
        if (spent >= timeout) break;
        (void)xr_cond_wait_for_ns(&self->wake, &m->idle_lock, timeout - spent);
    }
    bool woken = sched_unlist_idle(m, self);
    atomic_store_explicit(&m->entry_sleeping, false, memory_order_relaxed);
    xr_mutex_unlock(&m->idle_lock);
    if (listed) sched_unpark_monitor(m);
    atomic_store_explicit(&m->entry_quiet, false, memory_order_relaxed);
    self->spinning = woken;
    xrt_core_lock(m);
    return still;
}

/* An ordinary task waits, in a queue or on a processor that no thread
 * holds. */
static bool sched_ordinary_queued(XrtScheduler *s) {
    if (sched_work_visible(s)) return true;
    for (XrtProc *p = s->core->free_procs; p; p = p->next_free)
        if (!queue_empty(&p->queue)) return true;
    return false;
}

/* Under the lock: the entry, about to look for work, leaves ordinary work
 * to the other threads and holds no processor. When no thread can take that
 * work it holds one that carries ordinary tasks and returns false. An entry
 * that gave its processor away earlier left the work to those who start
 * threads, and comes back once they cannot. */
static bool sched_lend_proc(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    XrtProc *p = self->proc;
    if (p && !self->own) {
        if (sched_give_proc(s, self) || m->free_procs != p) return true;
    } else if (!p && !self->own && !m->refused_ns && sched_can_start_worker(s)) {
        return true;
    } else {
        if (p) (void)sched_give_proc(s, self);
        if (!m->free_procs || !sched_claimable(s) || !sched_ordinary_queued(s) || sched_start_proc(s) ||
            atomic_load_explicit(&m->free_count, memory_order_relaxed) <=
                atomic_load_explicit(&m->wanted, memory_order_relaxed)) return true;
    }
    runner_proc_set(self, sched_acquire_proc(m));
    return false;
}

/* Ordinary work waits while every processor is held by a runner that is
 * not looking for it. */
static bool sched_ordinary_waiting(XrtScheduler *s, const XrtRunner *self) {
    XrtSchedCore *m = s->core;
    return !atomic_load_explicit(&m->free_count, memory_order_relaxed) &&
        !atomic_load_explicit(&m->idle, memory_order_relaxed) &&
        !atomic_load_explicit(&m->spinning, memory_order_relaxed) &&
        (!queue_empty(&self->proc->queue) || sched_work_visible(s));
}

/* Runs one ordinary task on the entry's processor. Returns with the lock
 * held, as it was entered; false when nothing was found. A failed step
 * sets FAILED and returns without the lock. */
static bool sched_entry_run(XrtScheduler *s, XrtRunner *self, bool *failed) {
    XrtSchedCore *m = s->core;
    xrt_core_unlock(m);
    XrtTask *t = sched_claimable(s) ? sched_find(s, self) : NULL;
    if (t && sched_run(s, self, t)) {
        *failed = true;
        return true;
    }
    xrt_core_lock(m);
    return t != NULL;
}

/* The entry thread drives until its wait completes. Main-domain tasks run
 * only here. The root's continuation lives on this thread's stack, so a
 * task run here holds the root back until it yields, and for good if it
 * blocks on the root. With one processor, while no foreign loop owns the
 * main domain, the entry is a runner like any other, which keeps a root and
 * its partners on one thread. Otherwise it runs ordinary tasks only when no
 * other thread can, and lends its processor while it has nothing of its own
 * to run; with a main domain it holds a dedicated one and lends nothing. A thread returning from a foreign call takes the processor over
 * between steps.
 * Without a target it drains: it returns once nothing is queued, running or
 * timed. A wait that nothing can complete any more returns the same way, and
 * the caller reports it. An entry-root yield runs the main turns already
 * queued or attempts one ordinary turn if its main queue is empty.
 * It never waits for new work. */
static XrtManagedStatus sched_drive(XrtScheduler *s, XrtTask *until, bool root, bool yielding) {
    XrtSchedCore *m = s->core;
    XrtRunner *self = &m->entry;
    /* Only the entry thread ever records the entry as its runner. */
    if (runner_self != self) {
        XR_CHECK(m->entry_thread == xr_thread_current_id(), "only the entry thread drives its execution");
        runner_self_set(self);
    }
    /* The root's code stops here until the wait completes. */
    sched_step_end(s, self);
    xrt_core_lock(m);
    XR_CHECK(m->hold.depth == 1, "the entry drives outside every scheduler operation");
    if (until) task_watch(until);
    /* A task that waits hears of a withdrawal from the monitor alone. */
    if (XR_UNLIKELY(m->loan.host_control)) sched_ensure_monitor(s);
    m->entry_until = until;
    /* Capture the entry root's queue position without moving its activation.
     * A task that yields again is published behind this position. */
    uint64_t main_at_yield = s->main_claimed;
    uint64_t main_before_root = yielding ? s->main_published - main_at_yield : 0;
    /* A failed step returns at once, without the lock, to the driving
     * loop's landing; the caller tests the context's status first. */
    bool lend = false, stuck = false, step_failed = false;
    for (;;) {
        atomic_store_explicit(&m->entry_kick, false, m->hold.solo ? memory_order_relaxed : memory_order_seq_cst);
        if (atomic_load_explicit(&s->foreign_releases, memory_order_relaxed)) {
            if (!sched_entry_settle(s, self)) break;
            xrt_core_unlock(m);
            drain_foreign_releases(s);
            xrt_core_lock(m);
        }
        if (s->fault != XRT_MANAGED_OK || m->failed || (!yielding && drive_done(s, until, root))) break;
        if (main_before_root && s->main_claimed - main_at_yield >= main_before_root) break;
        bool runner = m->proc_count == 1 && !s->main_thread && !self->own;
        /* Solo with one processor, the entry runs its own queue directly
         * while no timer or shared work asks for the full search. */
        if (runner && m->hold.solo && self->proc && !s->main_first &&
            !xrt_sched_timer_pending(s) &&
            !atomic_load_explicit(&m->shared, memory_order_relaxed) &&
            sched_claimable(s)) {
            XrtTask *t = queue_get(&self->proc->queue, true);
            if (t) {
                xrt_core_unlock(m);
                if (sched_run(s, self, t)) return XRT_MANAGED_OK;
                xrt_core_lock(m);
                if (yielding) break;
                continue;
            }
        }
        if (self->proc && !runner_dedicated(self) && sched_proc_wanted(m)) {
            (void)sched_give_proc(s, self);
            continue;
        }
        if (s->main_first) {
            /* After a main-domain task, ordinary work that no runner can
             * reach gets the processor once before the next one. */
            if (lend && !self->own && self->proc && sched_ordinary_waiting(s, self) && sched_lend_proc(s, self)) {
                lend = false;
                continue;
            }
            lend = false;
            if (!sched_entry_settle(s, self)) break;
            /* Due timers go first: a task one wakes queues behind the ready
             * main-domain tasks instead of waiting for the queue to drain. */
            if (sched_claimable(s)) (void)xrt_sched_timer_run(s);
            XrtTask *t = claim_main_ready(s);
            xrt_core_unlock(m);
            runner_task_set(self, t);
            sched_step_mark(self);
            if (run_one(s, t)) return XRT_MANAGED_OK;
            atomic_store_explicit(&self->task_id, 0u, memory_order_relaxed);
            sched_step_end(s, self);
            xrt_core_lock(m);
            if (yielding && !main_before_root) break;
            lend = true;
            continue;
        }
        lend = false;
        if (!runner) {
            if (!sched_lend_proc(s, self) && sched_entry_run(s, self, &step_failed)) {
                if (step_failed) return XRT_MANAGED_OK;
                if (yielding) break;
                continue;
            }
        } else {
            if (!self->proc && sched_claimable(s) && sched_ordinary_queued(s) &&
                atomic_load_explicit(&m->free_count, memory_order_relaxed) >
                    atomic_load_explicit(&m->wanted, memory_order_relaxed))
                runner_proc_set(self, sched_acquire_proc(m));
            if (self->proc && sched_entry_run(s, self, &step_failed)) {
                if (step_failed) return XRT_MANAGED_OK;
                if (yielding) break;
                continue;
            }
        }
        /* A yielding root returns to its code only after the due timers
         * have woken their tasks, which run at its next yield. */
        if (yielding) {
            if (sched_claimable(s)) (void)xrt_sched_timer_run(s);
            break;
        }
        if (sched_claimable(s) && xrt_sched_timer_run(s)) continue;
        if (sched_entry_sleep(s, self)) {
            if (atomic_load_explicit(&s->foreign_releases, memory_order_relaxed)) continue;
            /* The host may have withdrawn since the monitor looked, and then
             * a wait that nothing else can end still ends. */
            if (XR_UNLIKELY(m->loan.host_control) &&
                    (sched_withdrawn(s) ? sched_withdraw_waits(s) : sched_quiescence(s, self) != SCHED_STILL)) continue;
            if ((!until && !root) || drive_done(s, until, root)) break;
            bool adopted = until && until->root_continuation;
            /* Sleep releases the lock. Before reporting a deadlock for a
             * roaming root, recheck and take its frame back under the lock.
             * Dropping its wait on the entry thread can itself wake it. */
            if (adopted && sched_quiescence(s, self) != SCHED_STILL) continue;
            deadlock_take(s, until, root, false);
            if (adopted && !root_reclaim(s, until)) {
                xr_free(s->deadlock);
                s->deadlock = NULL;
                continue;
            }
            stuck = true;
            break;
        }
        sched_stand_in(s);
    }
    m->entry_until = NULL;
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    /* Root code runs guest code, so it holds a processor. */
    (void)sched_entry_settle(s, self);
    XrtManagedStatus status = s->fault == XRT_MANAGED_OK && stuck ? XRT_MANAGED_DEADLOCK : s->fault;
    bool failed = m->failed && m->failure.kind;
    xrt_core_unlock(m);
    sched_step_mark(self);
    if (failed) (void)sched_fail_worker(xrt_exec_current(), s);
    return status;
}

/* A failure leaves the drive for the root's landing: the root keeps its
 * processor and stops watching. */
static void sched_entry_leave(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    XrtRunner *self = &m->entry;
    xrt_core_lock(m);
    m->entry_until = NULL;
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    if (self->own || m->hold.depth == 1) (void)sched_entry_settle(s, self);
    xrt_core_unlock(m);
    atomic_store_explicit(&self->task_id, 0u, memory_order_relaxed);
    /* The root's code runs again, whether the failure left a task's step or
     * the drive itself. */
    if (!(atomic_load_explicit(&self->steps, memory_order_relaxed) & 1u)) sched_step_mark(self);
}

XR_FUNC unsigned xrt_sched_threads(const XrtScheduler *s) {
    XrtSchedCore *m = s ? s->core : NULL;
    if (!m) return 0;
    xrt_core_lock(m);
    unsigned threads = m->started - 1u + (m->monitor_started ? 1u : 0u) + m->pinned_threads;
    xrt_core_unlock(m);
    return threads;
}

XR_FUNC XrtSchedLongStats xrt_sched_long_stats(const XrtScheduler *s) {
    XrtSchedCore *m = s ? s->core : NULL;
    if (!m) return (XrtSchedLongStats){0};
    xrt_core_lock(m);
    XrtSchedLongStats stats = {.steps=m->long_steps, .overflow_live=m->overflow_live,
        .overflow_peak=m->overflow_peak};
    xrt_core_unlock(m);
    return stats;
}

XR_FUNC XrtSchedProcStats xrt_sched_proc_stats(const XrtScheduler *s) {
    XrtSchedCore *m = s ? s->core : NULL;
    if (!m) return (XrtSchedProcStats){0};
    xrt_core_lock(m);
    XrtSchedProcStats stats = {.capacity=m->proc_count, .quota=m->proc_quota,
        .circulating=atomic_load_explicit(&m->proc_live, memory_order_relaxed) - m->overflow_live -
            m->dedicated_live};
    xrt_core_unlock(m);
    return stats;
}

XR_FUNC uint64_t xrt_sched_monitor_rounds(const XrtScheduler *s) {
    return s && s->core ? atomic_load_explicit(&s->core->monitor_rounds, memory_order_relaxed) : 0;
}

XR_FUNC bool xrt_sched_monitor_parked_rounds(const XrtScheduler *s, uint64_t *rounds) {
    XrtSchedCore *m = s ? s->core : NULL;
    const unsigned parked = SCHED_MONITOR_PARKED | SCHED_MONITOR_DEEP;
    /* The monitor publishes these bits only after the core leaves solo mode. */
    if (!m || !rounds || (atomic_load_explicit(&m->monitor_sleep, memory_order_seq_cst) & parked) != parked)
        return false;
    xrt_core_lock(m);
    /* The park path holds events across the core unlock and releases it in
     * the untimed wait. Taking both locks excludes a speculative park. */
    xr_mutex_lock(&m->events);
    bool waiting = (atomic_load_explicit(&m->monitor_sleep, memory_order_seq_cst) & parked) == parked &&
        !atomic_load_explicit(&m->closing, memory_order_seq_cst);
    if (waiting) *rounds = atomic_load_explicit(&m->monitor_rounds, memory_order_relaxed);
    xr_mutex_unlock(&m->events);
    xrt_core_unlock(m);
    return waiting;
}

/* A task that waits only for its timer keeps a finished root's execution
 * alive: every started task runs to its terminal state. */
static bool sched_has_runnable(XrtScheduler *s) {
    return sched_quiescence(s, sched_runner(s)) != SCHED_STILL;
}

/* Retire the runners and external producers before the records they reference.
 * A runner finishes its step, and sleeping and spare runners wake to leave. */
static void sched_retire(XrtScheduler *s, bool exiting) {
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    atomic_store_explicit(&m->closing, true, memory_order_seq_cst);
    resolve_service_close(m);
    connect_service_close(m);
    accept_service_close(m);
    sched_signal(m, &m->spare, true);
    sched_signal(m, &m->returning, true);
    sched_signal(m, &m->monitor, false);
    for (XrtRunner *w = m->workers; w; w = w->next)
        if (w->pinned) sched_signal(m, &w->wake, false);
    xrt_core_unlock(m);
    xr_mutex_lock(&m->idle_lock);
    for (XrtRunner *w = m->idle_workers; w; w = w->idle_next) xr_cond_signal(&w->wake);
    xr_mutex_unlock(&m->idle_lock);
    if (m->monitor_started)
        XR_CHECK(xr_thread_join(m->monitor_thread, NULL) == 0, "retire the monitor before its execution");
    /* Without the monitor, pinned runners it never started are dropped. */
    xrt_core_lock(m);
    while (m->pinned_starting) {
        XrtRunner *w = m->pinned_starting;
        m->pinned_starting = w->next;
        sched_pinned_discard(s, w);
    }
    xrt_core_unlock(m);
    while (m->workers) {
        XrtRunner *worker = m->workers;
        XR_CHECK(xr_thread_join(worker->thread, NULL) == 0, "retire every worker before its execution");
        m->workers = worker->next;
        XrtTask *kept = worker->pinned_task;
        xr_cond_destroy(&worker->wake);
        xrt_managed_metadata_free(s->billing, worker, sizeof(*worker));
        if (kept) xrt_sched_unpin(s, kept);
    }
    resolve_service_join(s);
    connect_service_join(s);
    accept_service_join(s);
    external_retire(s);
    XR_CHECK(!m->external_waits, "host registrations retire before their core");
    XR_CHECK(!m->host, "the foreign host loop uninstalls before execution retirement");
    if (exiting) {
        task_domain_close(s);
        if (atomic_load_explicit(&s->foreign_releases, memory_order_acquire)) drain_foreign_releases(s);
    }
    xrt_execution_failure_drop(&m->failure);
    if (!m->hold.solo) {
        XR_CHECK(!m->hold.depth && xr_lock_try_acquire(&m->lock),
            "a scheduler retires its threads outside the scheduler lock");
        xr_lock_release(&m->lock);
        atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
        m->hold.solo = true;
    }
}

static void core_free(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    XR_CHECK(m->hold.solo && !m->hold.depth, "a scheduler frees its core outside the scheduler lock");
    xr_cond_destroy(&m->entry.wake);
    xr_cond_destroy(&m->joined);
    xr_cond_destroy(&m->report);
    xr_cond_destroy(&m->monitor);
    xr_cond_destroy(&m->returning);
    xr_cond_destroy(&m->spare);
    xr_mutex_destroy(&m->idle_lock);
    xr_mutex_destroy(&m->events);
    if (runner_self == &m->entry) runner_self_set(NULL);
    frames_adopt(s);
    meta_drain(s);
    for (unsigned at = 0; at < m->proc_total; ++at)
        XR_CHECK(!atomic_load_explicit(&m->wheels[at], memory_order_relaxed), "timer wheels go before their core");
    s->core = NULL;
    for (XrtProc *p = atomic_load_explicit(&m->dedicated, memory_order_relaxed); p;) {
        XrtProc *next = p->next_dedicated;
        XR_CHECK(!atomic_load_explicit(&p->wheel, memory_order_relaxed), "timer wheels go before their core");
        xr_free(p);
        p = next;
    }
    xr_free((void *)m->wheels);
    xr_free(m->procs);
    xr_free(m);
}
