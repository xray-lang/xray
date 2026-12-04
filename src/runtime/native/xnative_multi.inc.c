/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_multi.inc.c - MULTI runners with their own run queues
 *
 * KEY CONCEPT:
 *   One processor per requested worker owns a run queue: a ring that only
 *   its holder pushes to and pops from, plus a slot for the task its holder
 *   woke last. Idle runners steal half of another ring at a time. A worker
 *   thread holds one processor while it runs tasks, and keeps it while it
 *   sleeps. Ready tasks move through the queues without the scheduler lock,
 *   and a task that finishes with nobody watching completes with one
 *   compare-and-swap. The lock guards the task table, the shared queue and
 *   every cold path. The root stays on the entry thread with a ring of its
 *   own that workers steal from. While it waits it runs main-domain tasks
 *   and leaves ordinary ones to the workers unless none can run: an
 *   ordinary step could block in a foreign call and hold the root with it.
 *   A worker in a long foreign call loses its processor to a spare thread
 *   and finishes its step without one.
 */

enum { MULTI_TIMER_POLL_NS = 1000000 };
/* The monitor samples twice this far apart before it calls a foreign call
 * long, and backs off to the maximum while nothing can be retaken. */
enum { MULTI_MONITOR_MIN_NS = 20000, MULTI_MONITOR_MAX_NS = 10000000 };
enum { MULTI_QUEUE_SLOTS = 256 };
/* A runner looks at the shared queue and the timers once in this many turns
 * even while its own queue has work. */
enum { MULTI_SHARED_TURNS = 61 };
/* A runner takes its slot this many times in a row while its ring waits. */
enum { MULTI_SLOT_RUNS = 64 };
/* A runner that finds no work keeps looking this long before it sleeps,
 * pausing between looks up to the backoff: every look reads other
 * runners' queue lines, and a producer pays for each reader. */
enum { MULTI_SPIN_NS = 50000, MULTI_SPIN_BACKOFF_NS = 2000 };
/* A thief leaves another runner's slot alone this long, so that a runner
 * about to block can still run the task it just woke. Go waits 3 us; a
 * channel element costs about three times as much here, and a root that
 * drains a 64-element buffer must finish before its peer is taken. */
enum { MULTI_SLOT_GRACE_NS = 10000 };
enum { MULTI_STEAL_ROUNDS = 4 };
/* A worker's call counter is odd inside a foreign call. The monitor marks a
 * long call retaken and gives the worker's processor away. */
#define MULTI_CALL_RETAKEN UINT32_C(0x80000000)

/* Head and tail sit on separate cache lines whatever the base alignment. */
typedef struct XrtMultiQueue {
    _Atomic(uint32_t) head;
    uint8_t head_line[124];
    _Atomic(uint32_t) tail;
    /* Holder only: slot tasks taken in a row, and the head as last read.
     * Thieves only advance the head, so a stale copy understates room. */
    uint32_t slot_runs, head_seen;
    XrtSingleTask *_Atomic slot;
    uint8_t tail_line[108];
    XrtSingleTask *_Atomic ring[MULTI_QUEUE_SLOTS];
} XrtMultiQueue;

typedef struct XrtMultiProc {
    XrtMultiQueue queue;
    struct XrtMultiProc *next_free;
} XrtMultiProc;

typedef struct XrtMultiWorker {
    xr_thread_t thread;
    struct XrtMultiWorker *next;
    XrtSingleScheduler *scheduler;
    /* Changed only by this worker's thread, except that the monitor gives
     * away the processor of a call it retakes; the worker then drops it. */
    XrtMultiProc *proc;
    _Atomic(uint32_t) calls;
    /* The monitor's previous sample, read and written under the lock. */
    uint32_t seen;
    /* Idle bookkeeping under the idle lock. */
    struct XrtMultiWorker *idle_next;
    xr_cond_t wake;
    bool idle, woken;
    /* Only this worker's thread uses these. */
    bool spinning;
    uint32_t turn, seed;
} XrtMultiWorker;

struct XrtMultiRuntime {
    /* The scheduler lock: 0 free, 1 held, 2 held while a thread may sleep
     * for it. Contenders sleep on parked under park. */
    _Atomic(uint32_t) lock;
    _Atomic(uint64_t) owner;
    uint32_t depth;
    xr_mutex_t park;
    xr_cond_t parked;
    /* Spare threads wait on spare, the root on main, the monitor on monitor,
     * each under events, a leaf mutex its signallers also take. */
    xr_mutex_t events;
    xr_cond_t spare, main, monitor;
    xr_thread_t monitor_thread;
    uint64_t monitor_sleep_ns;
    XrtMultiProc *procs;
    unsigned proc_count;
    /* Processors no thread holds, under the lock; the count is a hint. */
    XrtMultiProc *free_procs;
    _Atomic(unsigned) free_count;
    XrtMultiQueue root_queue;
    /* Tasks in the shared queue: written under the lock, read anywhere. */
    _Atomic(unsigned) shared;
    /* Sleeping workers keep their processor. A producer wakes one only when
     * nobody spins; a spinner that finds work wakes the next. */
    xr_mutex_t idle_lock;
    XrtMultiWorker *idle_workers;
    _Atomic(unsigned) idle, spinning;
    /* Workers stop claiming while halt is set; it follows failed and an
     * unobserved panic. While main_quiet is set, the waiting root wants to
     * hear when a worker goes idle, to test whether the execution is still. */
    _Atomic(bool) halt, closing, main_quiet;
    /* The spinning root polls this instead of sleeping. */
    _Atomic(uint32_t) main_signal;
    /* Set while the monitor sleeps long; the next foreign call wakes it. */
    _Atomic(bool) monitor_deep;
    bool main_spinning, main_waiting;
    /* Serializes the ordinary steps of an execution whose tasks share one
     * interpreter owner. Taken before the scheduler lock, never under it. */
    xr_mutex_t serial;
    XrtExecutionLoan loan;
    XrtMultiWorker *workers;
    const XrtSingleTask *main_until;
    XrtExecutionFailure failure;
    unsigned started, spares, spare_wakes, thread_cap;
    bool failed, monitor_started;
};

static XR_THREAD_LOCAL bool multi_serial_held;
static XR_THREAD_LOCAL XrtMultiWorker *multi_self;
static XR_THREAD_LOCAL XrtMultiRuntime *multi_root;

/* Holds are short: spin briefly before sleeping. A thread that sleeps
 * marks the word 2, so the release that follows wakes one sleeper. */
static void multi_lock_word(XrtMultiRuntime *m) {
    uint32_t free = 0;
    if (atomic_compare_exchange_strong_explicit(&m->lock, &free, 1u, memory_order_acquire, memory_order_relaxed))
        return;
    for (unsigned turn = 0; turn < 256; ++turn) {
        XR_CPU_PAUSE();
        free = 0;
        if (!atomic_load_explicit(&m->lock, memory_order_relaxed) &&
            atomic_compare_exchange_weak_explicit(&m->lock, &free, 1u, memory_order_acquire, memory_order_relaxed))
            return;
    }
    xr_mutex_lock(&m->park);
    while (atomic_exchange_explicit(&m->lock, 2u, memory_order_acquire)) xr_cond_wait(&m->parked, &m->park);
    xr_mutex_unlock(&m->park);
}

static void multi_unlock_word(XrtMultiRuntime *m) {
    if (atomic_exchange_explicit(&m->lock, 0u, memory_order_release) != 2u) return;
    xr_mutex_lock(&m->park);
    xr_cond_signal(&m->parked);
    xr_mutex_unlock(&m->park);
}

XR_FUNC void xrt_multi_lock(XrtMultiRuntime *m) {
    uint64_t self = xr_thread_current_id();
    if (atomic_load_explicit(&m->owner, memory_order_relaxed) == self) {
        XR_CHECK(m->depth < UINT32_MAX, "scheduler lock nesting stays bounded");
        ++m->depth;
        return;
    }
    multi_lock_word(m);
    atomic_store_explicit(&m->owner, self, memory_order_relaxed);
    m->depth = 1;
}

XR_FUNC void xrt_multi_unlock(XrtMultiRuntime *m) {
    XR_DCHECK(atomic_load_explicit(&m->owner, memory_order_relaxed) == xr_thread_current_id() && m->depth,
        "only the holder releases the scheduler lock");
    if (--m->depth) return;
    atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
    multi_unlock_word(m);
}

XR_FUNC bool xrt_multi_lock_held(const XrtMultiRuntime *m) {
    return m && atomic_load_explicit(&m->owner, memory_order_relaxed) == xr_thread_current_id();
}

XR_FUNC uint32_t xrt_single_lock_depth(const XrtSingleScheduler *s) {
    const XrtMultiRuntime *m = s ? s->multi : NULL;
    return xrt_multi_lock_held(m) ? m->depth : 0;
}

/* Called only at a failure landing on the thread that unwound. */
XR_FUNC void xrt_single_lock_unwind(XrtSingleScheduler *s, uint32_t depth) {
    XrtMultiRuntime *m = s ? s->multi : NULL;
    if (!xrt_multi_lock_held(m)) {
        XR_CHECK(!depth, "a landing never loses the scheduler hold it entered with");
        return;
    }
    XR_CHECK(m->depth >= depth, "a landing never regains a released scheduler hold");
    if (m->depth == depth) return;
    m->depth = depth ? depth : 1;
    if (!depth) xrt_multi_unlock(m);
}

/* The caller holds the lock exactly once; the wait releases it completely.
 * The waiter takes events before it lets the lock go, and a waker changes
 * the awaited state under the lock and signals under events, so no wakeup
 * falls between the waiter's check and its sleep. */
static void multi_wait(XrtMultiRuntime *m, xr_cond_t *cond, uint64_t timeout_ns) {
    XR_CHECK(m->depth == 1, "a runner waits only at its outermost scheduler hold");
    xr_mutex_lock(&m->events);
    atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
    m->depth = 0;
    multi_unlock_word(m);
    if (timeout_ns) (void)xr_cond_wait_for_ns(cond, &m->events, timeout_ns);
    else xr_cond_wait(cond, &m->events);
    xr_mutex_unlock(&m->events);
    multi_lock_word(m);
    atomic_store_explicit(&m->owner, xr_thread_current_id(), memory_order_relaxed);
    m->depth = 1;
}

static void multi_signal(XrtMultiRuntime *m, xr_cond_t *cond, bool all) {
    xr_mutex_lock(&m->events);
    if (all) xr_cond_broadcast(cond);
    else xr_cond_signal(cond);
    xr_mutex_unlock(&m->events);
}

/* Like multi_wait, but polls the signal without the lock for a bounded
 * time. Returns whether a waker moved it; wakers move it under the lock, so
 * the answer read after relocking is exact. */
static bool multi_spin(XrtMultiRuntime *m, _Atomic(uint32_t) *signal) {
    XR_CHECK(m->depth == 1, "a runner spins only at its outermost scheduler hold");
    uint32_t seen = atomic_load_explicit(signal, memory_order_relaxed);
    atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
    m->depth = 0;
    multi_unlock_word(m);
    uint64_t start = xr_time_monotonic_ns();
    for (unsigned turn = 1; atomic_load_explicit(signal, memory_order_relaxed) == seen; ++turn) {
        XR_CPU_PAUSE();
        if (!(turn & 63u) && xr_time_monotonic_ns() - start >= MULTI_SPIN_NS) break;
    }
    multi_lock_word(m);
    atomic_store_explicit(&m->owner, xr_thread_current_id(), memory_order_relaxed);
    m->depth = 1;
    return atomic_load_explicit(signal, memory_order_relaxed) != seen;
}

static void multi_pause_ns(uint64_t ns) {
    uint64_t start = xr_time_monotonic_ns();
    do {
        for (unsigned i = 0; i < 16; ++i) XR_CPU_PAUSE();
    } while (xr_time_monotonic_ns() - start < ns);
}

/* ---- run queues ---------------------------------------------------- */

static bool queue_ring_empty(XrtMultiQueue *q) {
    return atomic_load_explicit(&q->head, memory_order_acquire) ==
        atomic_load_explicit(&q->tail, memory_order_acquire);
}

static bool queue_empty(XrtMultiQueue *q) {
    return queue_ring_empty(q) && !atomic_load_explicit(&q->slot, memory_order_acquire);
}

/* Holder only. Fails when the ring is full. */
static bool queue_push(XrtMultiQueue *q, XrtSingleTask *t) {
    uint32_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    if (tail - q->head_seen >= MULTI_QUEUE_SLOTS) {
        q->head_seen = atomic_load_explicit(&q->head, memory_order_acquire);
        if (tail - q->head_seen >= MULTI_QUEUE_SLOTS) return false;
    }
    atomic_store_explicit(&q->ring[tail % MULTI_QUEUE_SLOTS], t, memory_order_relaxed);
    atomic_store_explicit(&q->tail, tail + 1u, memory_order_release);
    return true;
}

static void multi_share(XrtSingleScheduler *, XrtSingleTask *);

/* Holder only: moves the older half of a full ring and t to the shared
 * queue. Fails when thieves made room meanwhile. */
static bool queue_overflow(XrtSingleScheduler *s, XrtMultiQueue *q, XrtSingleTask *t) {
    uint32_t head = atomic_load_explicit(&q->head, memory_order_acquire);
    uint32_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    uint32_t n = (tail - head) / 2u;
    if (n != MULTI_QUEUE_SLOTS / 2) return false;
    XrtSingleTask *batch[MULTI_QUEUE_SLOTS / 2];
    for (uint32_t i = 0; i < n; ++i)
        batch[i] = atomic_load_explicit(&q->ring[(head + i) % MULTI_QUEUE_SLOTS], memory_order_relaxed);
    if (!atomic_compare_exchange_strong_explicit(&q->head, &head, head + n, memory_order_acq_rel,
            memory_order_relaxed)) return false;
    xrt_multi_lock(s->multi);
    for (uint32_t i = 0; i < n; ++i) multi_share(s, batch[i]);
    multi_share(s, t);
    xrt_multi_unlock(s->multi);
    return true;
}

/* Holder only. A task put in the slot runs next; the one it displaces goes
 * to the back of the ring. */
static void queue_put(XrtSingleScheduler *s, XrtMultiQueue *q, XrtSingleTask *t, bool slot) {
    if (slot) {
        t = atomic_exchange_explicit(&q->slot, t, memory_order_acq_rel);
        if (!t) return;
    }
    while (!queue_push(q, t) && !queue_overflow(s, q, t)) {}
}

static XrtSingleTask *queue_take_slot(XrtMultiQueue *q) {
    XrtSingleTask *t = atomic_load_explicit(&q->slot, memory_order_relaxed);
    if (t && atomic_compare_exchange_strong_explicit(&q->slot, &t, NULL, memory_order_acquire,
            memory_order_relaxed)) return t;
    return NULL;
}

/* Holder only. The slot comes first unless it has run often enough in a
 * row while the ring waits. */
static XrtSingleTask *queue_get(XrtMultiQueue *q) {
    XrtSingleTask *t = NULL;
    if (q->slot_runs < MULTI_SLOT_RUNS && (t = queue_take_slot(q))) {
        ++q->slot_runs;
        return t;
    }
    for (;;) {
        uint32_t head = atomic_load_explicit(&q->head, memory_order_acquire);
        uint32_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
        if (head == tail) break;
        t = atomic_load_explicit(&q->ring[head % MULTI_QUEUE_SLOTS], memory_order_relaxed);
        if (atomic_compare_exchange_weak_explicit(&q->head, &head, head + 1u, memory_order_acq_rel,
                memory_order_relaxed)) {
            q->slot_runs = 0;
            return t;
        }
    }
    q->slot_runs = 0;
    return queue_take_slot(q);
}

/* Takes half of another runner's ring, or its slot when the ring is empty
 * and slot is set. */
static uint32_t queue_grab(XrtMultiQueue *q, XrtSingleTask **batch, bool slot) {
    for (;;) {
        uint32_t head = atomic_load_explicit(&q->head, memory_order_acquire);
        uint32_t tail = atomic_load_explicit(&q->tail, memory_order_acquire);
        uint32_t n = tail - head;
        n -= n / 2u;
        if (!n) {
            if (!slot) return 0;
            XrtSingleTask *t = atomic_load_explicit(&q->slot, memory_order_acquire);
            if (!t) return 0;
            /* The holder gets a grace period to run its slot; the wait ends
             * early once the task moves or the ring fills. */
            uint64_t start = xr_time_monotonic_ns();
            bool moved = false;
            do {
                for (unsigned i = 0; i < 16; ++i) XR_CPU_PAUSE();
                moved = atomic_load_explicit(&q->slot, memory_order_relaxed) != t || !queue_ring_empty(q);
            } while (!moved && xr_time_monotonic_ns() - start < MULTI_SLOT_GRACE_NS);
            if (moved || !atomic_compare_exchange_strong_explicit(&q->slot, &t, NULL, memory_order_acquire,
                    memory_order_relaxed)) continue;
            batch[0] = t;
            return 1;
        }
        if (n > MULTI_QUEUE_SLOTS / 2) continue;
        for (uint32_t i = 0; i < n; ++i)
            batch[i] = atomic_load_explicit(&q->ring[(head + i) % MULTI_QUEUE_SLOTS], memory_order_relaxed);
        if (atomic_compare_exchange_strong_explicit(&q->head, &head, head + n, memory_order_acq_rel,
                memory_order_relaxed)) return n;
    }
}

/* ---- the runtime --------------------------------------------------- */

/* A pending timer bounds every idle wait. A fake clock has no system wake. */
static uint64_t multi_timer_wait_ns(XrtSingleScheduler *s) {
    if (!xrt_single_timer_pending(s)) return 0;
    uint64_t now = xr_time_monotonic_ns();
    uint64_t wake = xrt_single_timer_next_system_wake(s, now);
    if (!wake) return MULTI_TIMER_POLL_NS;
    return wake > now ? wake - now : 1;
}

static void multi_wake_main(XrtMultiRuntime *m) {
    if (m->main_spinning) atomic_fetch_add_explicit(&m->main_signal, 1u, memory_order_relaxed);
    else if (m->main_waiting) multi_signal(m, &m->main, false);
}

static void multi_finished(XrtSingleScheduler *s, const XrtSingleTask *t) {
    XrtMultiRuntime *m = s->multi;
    if (m->main_until == t) multi_wake_main(m);
}

static XrtMultiQueue *multi_queue_at(XrtMultiRuntime *m, unsigned at) {
    return at < m->proc_count ? &m->procs[at].queue : &m->root_queue;
}

/* The queue of the runner on this thread: its processor's, or the root's
 * on the entry thread. Elsewhere, and on a worker without a processor,
 * there is none. */
static XrtMultiQueue *multi_own_queue(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiWorker *self = multi_self;
    if (self) return self->scheduler == s && self->proc ? &self->proc->queue : NULL;
    return multi_root == m ? &m->root_queue : NULL;
}

/* Work that another runner should come for: rings and the shared queue. A
 * slot belongs to its holder, who runs it next. */
static bool multi_work_visible(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (atomic_load_explicit(&m->shared, memory_order_acquire)) return true;
    for (unsigned at = 0; at <= m->proc_count; ++at)
        if (!queue_ring_empty(multi_queue_at(m, at))) return true;
    return false;
}

static bool multi_queues_empty(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (atomic_load_explicit(&m->shared, memory_order_acquire)) return false;
    for (unsigned at = 0; at <= m->proc_count; ++at)
        if (!queue_empty(multi_queue_at(m, at))) return false;
    return true;
}

static void multi_share(XrtSingleScheduler *s, XrtSingleTask *t) {
    XrtMultiRuntime *m = s->multi;
    XR_DCHECK(xrt_multi_lock_held(m), "the shared queue changes under the scheduler lock");
    t->next = NULL;
    if (s->last) s->last->next = t;
    else s->first = t;
    s->last = t;
    atomic_store_explicit(&m->shared, atomic_load_explicit(&m->shared, memory_order_relaxed) + 1u,
        memory_order_release);
}

static XrtSingleTask *multi_unshare(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    XrtSingleTask *t = s->first;
    s->first = t->next;
    if (!s->first) s->last = NULL;
    t->next = NULL;
    atomic_store_explicit(&m->shared, atomic_load_explicit(&m->shared, memory_order_relaxed) - 1u,
        memory_order_relaxed);
    return t;
}

/* Under the lock: one shared task to run now and a fair share more for the
 * caller's own ring. */
static XrtSingleTask *multi_take_shared(XrtSingleScheduler *s, XrtMultiQueue *q) {
    XrtMultiRuntime *m = s->multi;
    unsigned n = atomic_load_explicit(&m->shared, memory_order_relaxed);
    if (!n) return NULL;
    unsigned take = n / m->proc_count + 1u;
    if (take > n) take = n;
    if (take > MULTI_QUEUE_SLOTS / 2) take = MULTI_QUEUE_SLOTS / 2;
    /* Only the holder fills its ring, so the room seen now only grows. */
    uint32_t used = atomic_load_explicit(&q->tail, memory_order_relaxed) -
        atomic_load_explicit(&q->head, memory_order_acquire);
    if (take > MULTI_QUEUE_SLOTS - used + 1u) take = MULTI_QUEUE_SLOTS - used + 1u;
    XrtSingleTask *t = multi_unshare(s);
    /* A task leaves the shared list before a thief can see it in the ring:
     * its link shares storage with its completion order. */
    for (unsigned i = 1; i < take; ++i)
        XR_CHECK(queue_push(q, multi_unshare(s)), "the ring had room for the shared batch");
    return t;
}

static void *multi_worker(void *context);
static void *multi_monitor(void *context);

static void multi_release_proc(XrtMultiRuntime *m, XrtMultiProc *p) {
    XR_DCHECK(xrt_multi_lock_held(m), "processors change hands under the scheduler lock");
    p->next_free = m->free_procs;
    m->free_procs = p;
    atomic_fetch_add_explicit(&m->free_count, 1u, memory_order_relaxed);
}

static XrtMultiProc *multi_acquire_proc(XrtMultiRuntime *m) {
    XrtMultiProc *p = m->free_procs;
    if (!p) return NULL;
    m->free_procs = p->next_free;
    p->next_free = NULL;
    atomic_fetch_sub_explicit(&m->free_count, 1u, memory_order_relaxed);
    return p;
}

/* Under the lock: a thread for a processor nobody holds, a parked spare's
 * or a new one. The new thread cannot claim anything before the caller
 * releases the lock. */
static bool multi_start_proc(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (!m->free_procs || atomic_load_explicit(&m->closing, memory_order_relaxed) || m->failed) return false;
    if (m->spares > m->spare_wakes) {
        ++m->spare_wakes;
        multi_signal(m, &m->spare, false);
        return true;
    }
    if (m->started >= m->thread_cap) return false;
    void *memory = NULL;
    if (xrt_managed_metadata_allocate(s->billing, sizeof(XrtMultiWorker), &memory) != XRT_MANAGED_OK) return false;
    XrtMultiWorker *worker = memory;
    *worker = (XrtMultiWorker){.scheduler=s, .proc=multi_acquire_proc(m), .seed=((m->started + 1u) * 2654435761u ^ s->scheduler_seed * 40503u) | 1u};
    atomic_init(&worker->calls, 0);
    xr_cond_init(&worker->wake);
    if (!xr_thread_create(&worker->thread, multi_worker, worker)) {
        multi_release_proc(m, worker->proc);
        xr_cond_destroy(&worker->wake);
        xrt_managed_metadata_free(s->billing, worker, sizeof(*worker));
        return false;
    }
    worker->next = m->workers;
    m->workers = worker;
    ++m->started;
    /* Without a monitor long calls go uncompensated; the workers still run. */
    if (!m->monitor_started) {
        m->monitor_sleep_ns = MULTI_MONITOR_MAX_NS;
        m->monitor_started = xr_thread_create(&m->monitor_thread, multi_monitor, s);
    }
    return true;
}

/* Pops a sleeping worker and wakes it as a spinner. */
static bool multi_wake_idle(XrtMultiRuntime *m) {
    xr_mutex_lock(&m->idle_lock);
    XrtMultiWorker *w = m->idle_workers;
    if (w) {
        m->idle_workers = w->idle_next;
        w->idle_next = NULL;
        w->idle = false;
        w->woken = true;
        atomic_fetch_sub_explicit(&m->idle, 1u, memory_order_relaxed);
        xr_cond_signal(&w->wake);
    }
    xr_mutex_unlock(&m->idle_lock);
    return w != NULL;
}

/* After new work becomes visible: wake one runner unless one is already
 * looking. A worker woken here comes up spinning. */
static void multi_wakep(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    atomic_thread_fence(memory_order_seq_cst);
    if (atomic_load_explicit(&m->spinning, memory_order_relaxed)) return;
    bool idle = atomic_load_explicit(&m->idle, memory_order_relaxed) != 0;
    if (!idle && !atomic_load_explicit(&m->free_count, memory_order_relaxed)) return;
    unsigned none = 0;
    if (!atomic_compare_exchange_strong_explicit(&m->spinning, &none, 1u, memory_order_seq_cst,
            memory_order_relaxed)) return;
    if (idle && multi_wake_idle(m)) return;
    /* A started thread looks for work on its own; it is not a spinner yet. */
    atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_relaxed);
    xrt_multi_lock(m);
    (void)multi_start_proc(s);
    xrt_multi_unlock(m);
}

static void multi_halt_update(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    bool halt = m->failed || s->unobserved;
    atomic_store_explicit(&m->halt, halt, memory_order_release);
    if (!halt && multi_work_visible(s)) multi_wakep(s);
}

static bool multi_halted(const XrtSingleScheduler *s) {
    return atomic_load_explicit(&s->multi->halt, memory_order_acquire);
}

/* Wakes the root for its own wakeup or an unobserved panic. */
XR_FUNC void xrt_multi_wake_root(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    XR_DCHECK(xrt_multi_lock_held(m), "the root is woken under the scheduler lock");
    multi_halt_update(s);
    multi_wake_main(m);
}

XR_FUNC void xrt_multi_enqueue(XrtSingleScheduler *s, XrtSingleTask *t, bool next) {
    XrtMultiRuntime *m = s->multi;
    XR_DCHECK(xrt_multi_lock_held(m), "a ready task is published under the scheduler lock");
    t->state = TASK_QUEUED;
    if (t->affinity_main) {
        t->next = NULL;
        if (s->main_last) s->main_last->next = t;
        else s->main_first = t;
        s->main_last = t;
        multi_wake_main(m);
        return;
    }
    XrtMultiQueue *q = multi_own_queue(s);
    /* A task the root wakes also waits in its slot: the root does not run
     * it, but a thief takes it only after the grace period, so a root that
     * keeps a full channel moving wakes its peer once per batch rather than
     * once per element. The root hands its slot over when it waits. */
    if (q && !atomic_load_explicit(&m->closing, memory_order_relaxed))
        queue_put(s, q, t, next);
    else {
        multi_share(s, t);
        multi_wake_main(m);
    }
    multi_wakep(s);
    /* With every processor busy, a long foreign call may be what holds the
     * work up: let a deeply sleeping monitor look now. */
    if (!atomic_load_explicit(&m->idle, memory_order_relaxed) &&
        !atomic_load_explicit(&m->spinning, memory_order_relaxed) &&
        !atomic_load_explicit(&m->free_count, memory_order_relaxed) &&
        atomic_load_explicit(&m->monitor_deep, memory_order_relaxed) &&
        atomic_exchange_explicit(&m->monitor_deep, false, memory_order_relaxed))
        multi_signal(m, &m->monitor, false);
}

static XrtManagedStatus multi_prepare(XrtSingleScheduler *s) {
    if (s->multi) return XRT_MANAGED_OK;
    XR_CHECK(s->requested_workers >= 2 && xrt_execution_tasks() == s,
        "a MULTI runtime starts on a thread bound to its execution");
    if (!s->values || s->disposing) return XRT_MANAGED_ARGUMENT;
    if (s->fault != XRT_MANAGED_OK) return s->fault;
    /* The runtime is the execution's own machinery, like its thread stacks:
     * starting it charges nothing to the guest's managed budget. */
    XrtMultiRuntime *m = xr_calloc(1, sizeof(*m));
    if (!m) return XRT_MANAGED_OOM;
    XrtMultiProc *procs = xr_calloc(s->requested_workers, sizeof(*procs));
    if (!procs) {
        xr_free(m);
        return XRT_MANAGED_OOM;
    }
    XrtBlockingLimits limits = blocking_limits(s->blocking_limits);
    *m = (XrtMultiRuntime){.loan=xrt_execution_loan_capture(), .procs=procs, .proc_count=s->requested_workers,
        .thread_cap=s->requested_workers + limits.initial};
    XR_CHECK(m->loan.tasks == s, "the MULTI runtime captures its own execution");
    atomic_init(&m->owner, 0);
    atomic_init(&m->free_count, 0);
    atomic_init(&m->shared, 0);
    atomic_init(&m->idle, 0);
    atomic_init(&m->spinning, 0);
    atomic_init(&m->halt, false);
    atomic_init(&m->closing, false);
    atomic_init(&m->main_quiet, false);
    atomic_init(&m->main_signal, 0);
    atomic_init(&m->monitor_deep, false);
    for (unsigned i = 0; i < m->proc_count; ++i) procs[i].next_free = i + 1 < m->proc_count ? &procs[i + 1] : NULL;
    m->free_procs = procs;
    atomic_store_explicit(&m->free_count, m->proc_count, memory_order_relaxed);
    atomic_init(&m->lock, 0);
    xr_mutex_init(&m->park);
    xr_cond_init(&m->parked);
    xr_mutex_init(&m->events);
    xr_mutex_init(&m->serial);
    xr_mutex_init(&m->idle_lock);
    xr_cond_init(&m->spare);
    xr_cond_init(&m->main);
    xr_cond_init(&m->monitor);
    multi_root = m;
    s->multi = m;
    return XRT_MANAGED_OK;
}

static void multi_release_serial(XrtMultiRuntime *m) {
    if (!multi_serial_held) return;
    multi_serial_held = false;
    xr_mutex_unlock(&m->serial);
}

static void multi_acquire_serial(XrtMultiRuntime *m) {
    XR_CHECK(!multi_serial_held && !xrt_multi_lock_held(m), "the serial turn precedes the scheduler lock");
    xr_mutex_lock(&m->serial);
    multi_serial_held = true;
}

/* The root of a serialized execution runs guest code under the serial turn
 * and gives it up only while it waits. */
XR_FUNC void xrt_single_serialize_tasks(XrtSingleScheduler *s) {
    if (!s) return;
    s->serial_tasks = true;
    if (s->multi && !multi_serial_held) multi_acquire_serial(s->multi);
}

/* The execution's worker count is fixed here, before its root runs: every
 * later operation follows the MULTI path exactly when the runtime exists. */
XR_FUNC XrtManagedStatus xrt_single_start(XrtSingleScheduler *s) {
    return s && s->requested_workers >= 2 ? multi_prepare(s) : XRT_MANAGED_OK;
}

/* Settle a failed step. The failure left guest code, so neither lock is held
 * unless a runtime operation unwound through one, which is a defect. */
static bool multi_task_caught(XrtSingleScheduler *s, XrtExecutionFailure *failure) {
    XrtMultiRuntime *m = s->multi;
    XR_CHECK(!xrt_multi_lock_held(m), "a failure never unwinds through the scheduler lock");
    multi_release_serial(m);
    xrt_multi_lock(m);
    bool caught = task_caught(s, failure);
    xrt_multi_unlock(m);
    return caught;
}

static bool scheduler_task_caught(XrtSingleScheduler *s, XrtExecutionFailure *failure) {
    return s->multi ? multi_task_caught(s, failure) : task_caught(s, failure);
}

static bool multi_claimable(const XrtSingleScheduler *s) {
    return s->fault == XRT_MANAGED_OK && !atomic_load_explicit(&s->multi->halt, memory_order_acquire);
}

static void multi_run(XrtSingleScheduler *s, XrtSingleTask *t) {
    t->state = TASK_RUNNING;
    atomic_store_explicit(&t->started, true, memory_order_relaxed);
    run_one(s, t);
}

static uint32_t multi_random(XrtMultiWorker *self) {
    uint32_t x = self->seed;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    self->seed = x;
    return x;
}

/* Steals into the worker's empty ring from the other runners, the root
 * included, in random order. Slots are fair game only in the last round. */
static XrtSingleTask *multi_steal(XrtSingleScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiQueue *own = &self->proc->queue;
    unsigned count = m->proc_count + 1u;
    for (unsigned round = 0; round < MULTI_STEAL_ROUNDS; ++round) {
        bool slots = round == MULTI_STEAL_ROUNDS - 1;
        unsigned start = multi_random(self) % count;
        for (unsigned i = 0; i < count; ++i) {
            XrtMultiQueue *victim = multi_queue_at(m, (start + i) % count);
            if (victim == own) continue;
            XrtSingleTask *batch[MULTI_QUEUE_SLOTS / 2];
            uint32_t n = queue_grab(victim, batch, slots);
            if (!n) continue;
            for (uint32_t k = 1; k < n; ++k)
                XR_CHECK(queue_push(own, batch[k]), "a thief steals only into its empty ring");
            return batch[0];
        }
    }
    return NULL;
}

/* A spinner that finds work stops spinning; the last one hands the search
 * on, in case more work waits. */
static XrtSingleTask *multi_found(XrtSingleScheduler *s, XrtMultiWorker *self, XrtSingleTask *t) {
    if (self->spinning) {
        self->spinning = false;
        if (atomic_fetch_sub_explicit(&s->multi->spinning, 1u, memory_order_seq_cst) == 1u) multi_wakep(s);
    }
    return t;
}

/* Due timers, then shared work, under the lock. A timer that fires here
 * wakes its task into this runner's own queue, so look there too. */
static XrtSingleTask *multi_shared_turn(XrtSingleScheduler *s, XrtMultiQueue *own) {
    XrtMultiRuntime *m = s->multi;
    if (!atomic_load_explicit(&m->shared, memory_order_acquire) && !xrt_single_timer_armed(s)) return NULL;
    xrt_multi_lock(m);
    if (multi_claimable(s) && xrt_single_timer_due(s)) xrt_single_timer_step(s, false);
    XrtSingleTask *t = multi_claimable(s) ? multi_take_shared(s, own) : NULL;
    xrt_multi_unlock(m);
    return t ? t : queue_get(own);
}

static XrtSingleTask *multi_find(XrtSingleScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiQueue *own = &self->proc->queue;
    if (!(++self->turn % MULTI_SHARED_TURNS)) {
        XrtSingleTask *t = multi_shared_turn(s, own);
        if (t) return multi_found(s, self, t);
    }
    XrtSingleTask *t = queue_get(own);
    if (t) return multi_found(s, self, t);
    if ((t = multi_shared_turn(s, own))) return multi_found(s, self, t);
    /* At most half the busy workers look for work at once. */
    if (!self->spinning) {
        unsigned idle = atomic_load_explicit(&m->idle, memory_order_relaxed);
        unsigned busy = m->proc_count > idle ? m->proc_count - idle : 0;
        if (2u * atomic_load_explicit(&m->spinning, memory_order_relaxed) >= busy) return NULL;
        self->spinning = true;
        atomic_fetch_add_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    uint64_t start = 0, pause = 100;
    for (;;) {
        if ((t = multi_steal(s, self))) return multi_found(s, self, t);
        if (atomic_load_explicit(&m->shared, memory_order_acquire) && (t = multi_shared_turn(s, own)))
            return multi_found(s, self, t);
        if (atomic_load_explicit(&m->closing, memory_order_acquire) || !multi_claimable(s)) return NULL;
        uint64_t now = xr_time_monotonic_ns();
        if (!start) start = now;
        else if (now - start >= MULTI_SPIN_NS) return NULL;
        multi_pause_ns(pause);
        if (pause < MULTI_SPIN_BACKOFF_NS) pause *= 2;
    }
}

static bool multi_quiescent(XrtSingleScheduler *);

/* Sleeps holding the processor until a producer wakes this worker, a timer
 * falls due or the execution closes. */
static void multi_sleep(XrtSingleScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    uint64_t timeout = 0;
    if (xrt_single_timer_armed(s)) {
        xrt_multi_lock(m);
        if (multi_claimable(s) && xrt_single_timer_due(s)) {
            xrt_single_timer_step(s, false);
            xrt_multi_unlock(m);
            return;
        }
        timeout = multi_timer_wait_ns(s);
        xrt_multi_unlock(m);
    }
    xr_mutex_lock(&m->idle_lock);
    self->idle = true;
    self->woken = false;
    self->idle_next = m->idle_workers;
    m->idle_workers = self;
    atomic_fetch_add_explicit(&m->idle, 1u, memory_order_seq_cst);
    xr_mutex_unlock(&m->idle_lock);
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    atomic_thread_fence(memory_order_seq_cst);
    /* A producer that saw no idle worker left its task for a looking one:
     * look again, as a spinner. */
    bool recheck = multi_claimable(s) && (multi_work_visible(s) || !queue_empty(&self->proc->queue));
    if (atomic_load_explicit(&m->main_quiet, memory_order_seq_cst)) {
        xrt_multi_lock(m);
        multi_wake_main(m);
        xrt_multi_unlock(m);
    }
    xr_mutex_lock(&m->idle_lock);
    uint64_t start = timeout ? xr_time_monotonic_ns() : 0;
    while (self->idle && !recheck && !atomic_load_explicit(&m->closing, memory_order_acquire)) {
        if (!timeout) {
            xr_cond_wait(&self->wake, &m->idle_lock);
            continue;
        }
        uint64_t spent = xr_time_monotonic_ns() - start;
        if (spent >= timeout) break;
        (void)xr_cond_wait_for_ns(&self->wake, &m->idle_lock, timeout - spent);
    }
    if (self->idle) {
        XrtMultiWorker **link = &m->idle_workers;
        while (*link != self) link = &(*link)->idle_next;
        *link = self->idle_next;
        self->idle_next = NULL;
        self->idle = false;
        atomic_fetch_sub_explicit(&m->idle, 1u, memory_order_relaxed);
    }
    bool woken = self->woken;
    self->woken = false;
    xr_mutex_unlock(&m->idle_lock);
    /* The waker counted this worker as a spinner. */
    self->spinning = woken;
    if (!woken && recheck) {
        self->spinning = true;
        atomic_fetch_add_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
}

/* A worker without a processor parks as a spare until one is free. */
static bool multi_take_proc(XrtSingleScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    while (!m->free_procs && !atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        ++m->spares;
        if (atomic_load_explicit(&m->main_quiet, memory_order_relaxed)) multi_wake_main(m);
        multi_wait(m, &m->spare, 0);
        --m->spares;
        if (m->spare_wakes) --m->spare_wakes;
    }
    if (!atomic_load_explicit(&m->closing, memory_order_relaxed)) self->proc = multi_acquire_proc(m);
    xrt_multi_unlock(m);
    return self->proc != NULL;
}

static void multi_worker_steps(void *context) {
    XrtSingleScheduler *s = context;
    XrtMultiRuntime *m = s->multi;
    XrtMultiWorker *self = multi_self;
    while (!atomic_load_explicit(&m->closing, memory_order_acquire)) {
        if (!self->proc && !multi_take_proc(s, self)) continue;
        XrtSingleTask *t = multi_claimable(s) ? multi_find(s, self) : NULL;
        if (t) multi_run(s, t);
        else multi_sleep(s, self);
    }
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_relaxed);
    }
}

static bool multi_worker_caught(void *context, XrtExecutionFailure *failure) {
    return multi_task_caught(context, failure);
}

static void multi_worker_loop(void *context) {
    XrtExecutionFailure failure = {0};
    xrt_execution_loop(multi_worker_steps, multi_worker_caught, context, &failure);
}

static bool multi_worker_escaped(void *context, XrtExecutionFailure *failure) {
    (void)context;
    (void)failure;
    return false;
}

/* A failure that no task receives ends this worker and fails the execution
 * through its root, the only thread that may leave the execution. */
static void *multi_worker(void *context) {
    XrtMultiWorker *self = context;
    XrtSingleScheduler *s = self->scheduler;
    XrtMultiRuntime *m = s->multi;
    XrtTaskDispatch dispatch = {.scheduler=s,.driving=true,.worker=true};
    XR_CHECK(!xrt_task_dispatch, "a worker begins with no active dispatch");
    xrt_task_dispatch = &dispatch;
    multi_self = self;
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_loan_run(&m->loan, multi_worker_loop, multi_worker_escaped, s, &failure);
    xrt_task_dispatch = NULL;
    multi_self = NULL;
    if (!completed) {
        xrt_multi_lock(m);
        if (!m->failed) {
            m->failure = failure;
            m->failed = true;
        } else xrt_execution_failure_drop(&failure);
        multi_halt_update(s);
        atomic_fetch_add_explicit(&m->main_signal, 1u, memory_order_relaxed);
        multi_signal(m, &m->main, true);
        xrt_multi_unlock(m);
    }
    return NULL;
}

static XR_NORET void multi_rethrow(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    XrtExecutionFailure failure = m->failure;
    m->failure = (XrtExecutionFailure){0};
    xrt_multi_unlock(m);
    XR_CHECK(failure.kind, "a failed worker leaves its failure for the root");
    xrt_execution_rethrow_take(&failure);
}

static bool drive_done(const XrtSingleScheduler *s, const XrtSingleTask *until, bool root);
static bool bound_here(const XrtSingleScheduler *s);

/* Under the lock: every worker sleeps or waits for a processor, and no
 * task is queued or shared. A timer may still be armed. */
static bool multi_idle(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    return !atomic_load_explicit(&m->spinning, memory_order_seq_cst) &&
        atomic_load_explicit(&m->idle, memory_order_seq_cst) + m->spares == m->started &&
        !s->first && !s->main_first && multi_queues_empty(s);
}
/* Idle, and no task is timed either. */
static bool multi_quiescent(XrtSingleScheduler *s) {
    return multi_idle(s) && !xrt_single_timer_pending(s);
}

/* The root, or the attached main thread, drives until its wait completes.
 * It runs main-domain tasks and the task in its own slot, and leaves other
 * ordinary ones to the workers unless no thread holds a processor and none
 * can be started. Without a target it drains: it returns once nothing is
 * queued or running. A wait that nothing can complete any more
 * returns the same way, and the caller reports it as SINGLE does. */
static XrtManagedStatus multi_drive(XrtSingleScheduler *s, XrtSingleTask *until, bool root) {
    XrtMultiRuntime *m = s->multi;
    bool serial = multi_serial_held;
    multi_release_serial(m);
    xrt_multi_lock(m);
    XR_CHECK(m->depth == 1, "the root drives outside every scheduler operation");
    if (until) task_watch(until);
    /* A drain after the root finished ends once nothing is queued or
     * running, as SINGLE ends it once nothing is ready: a worker may still
     * be settling the step that put its task to sleep when the root asks. */
    bool drain = !until && !root;
    while (s->fault == XRT_MANAGED_OK && !m->failed && !drive_done(s, until, root)) {
        if (s->unobserved && bound_here(s)) break;
        XrtSingleTask *t = NULL;
        if (s->main_first) t = claim_ready(&s->main_first, &s->main_last);
        else if (!s->unobserved && multi_root == m && (t = queue_take_slot(&m->root_queue))) {
            /* Isolated compute gains nothing from sharing the root's cache
             * and would keep the root from resuming; a worker runs it. */
            if (t->isolated_scalar || t->parallel_atomic) {
                queue_put(s, &m->root_queue, t, false);
                multi_wakep(s);
                continue;
            }
            t->state = TASK_RUNNING;
            atomic_store_explicit(&t->started, true, memory_order_relaxed);
        } else if (!s->unobserved && (s->first || !queue_empty(&m->root_queue)) &&
            atomic_load_explicit(&m->free_count, memory_order_relaxed) == m->proc_count && !multi_start_proc(s)) {
            t = queue_get(&m->root_queue);
            if (!t) t = multi_unshare(s);
            t->state = TASK_RUNNING;
            atomic_store_explicit(&t->started, true, memory_order_relaxed);
        }
        if (t) {
            xrt_multi_unlock(m);
            run_one(s, t);
            xrt_multi_lock(m);
            continue;
        }
        if (xrt_single_timer_due(s)) {
            xrt_single_timer_step(s, false);
            continue;
        }
        m->main_until = until;
        atomic_store_explicit(&m->main_quiet, true, memory_order_seq_cst);
        if (drain ? multi_idle(s) : multi_quiescent(s)) {
            atomic_store_explicit(&m->main_quiet, false, memory_order_relaxed);
            m->main_until = NULL;
            break;
        }
        m->main_spinning = true;
        bool woken = multi_spin(m, &m->main_signal);
        m->main_spinning = false;
        if (!woken && !m->failed && !drive_done(s, until, root) && !(drain ? multi_idle(s) : multi_quiescent(s))) {
            m->main_waiting = true;
            multi_wait(m, &m->main, multi_timer_wait_ns(s));
            m->main_waiting = false;
        }
        m->main_until = NULL;
        atomic_store_explicit(&m->main_quiet, false, memory_order_relaxed);
    }
    XrtManagedStatus status = s->fault;
    bool failed = m->failed && m->failure.kind;
    xrt_multi_unlock(m);
    if (failed) multi_rethrow(s);
    if (serial) multi_acquire_serial(m);
    return status;
}

/* As under SINGLE, a task that only waits for its timer does not keep a
 * finished root's execution alive; it is reported at shutdown. */
static bool multi_has_runnable(XrtSingleScheduler *s) {
    return !multi_idle(s);
}

/* Retire every worker before the scheduler records they reference. A worker
 * finishes the step it is running; sleeping and spare workers wake to leave. */
static void multi_dispose(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (!m) return;
    multi_release_serial(m);
    xrt_multi_lock(m);
    atomic_store_explicit(&m->closing, true, memory_order_seq_cst);
    multi_signal(m, &m->spare, true);
    multi_signal(m, &m->monitor, false);
    xrt_multi_unlock(m);
    xr_mutex_lock(&m->idle_lock);
    for (XrtMultiWorker *w = m->idle_workers; w; w = w->idle_next) xr_cond_signal(&w->wake);
    xr_mutex_unlock(&m->idle_lock);
    if (m->monitor_started)
        XR_CHECK(xr_thread_join(m->monitor_thread, NULL) == 0, "retire the monitor before its execution");
    while (m->workers) {
        XrtMultiWorker *worker = m->workers;
        XR_CHECK(xr_thread_join(worker->thread, NULL) == 0, "retire every MULTI worker before its execution");
        m->workers = worker->next;
        xr_cond_destroy(&worker->wake);
        xrt_managed_metadata_free(s->billing, worker, sizeof(*worker));
    }
    xrt_execution_failure_drop(&m->failure);
    xr_cond_destroy(&m->monitor);
    xr_cond_destroy(&m->main);
    xr_cond_destroy(&m->spare);
    xr_mutex_destroy(&m->idle_lock);
    xr_mutex_destroy(&m->serial);
    xr_mutex_destroy(&m->events);
    xr_cond_destroy(&m->parked);
    xr_mutex_destroy(&m->park);
    if (multi_root == m) multi_root = NULL;
    s->multi = NULL;
    xr_free(m->procs);
    xr_free(m);
}

/* A foreign call keeps its thread and its task, and its serial turn, if
 * any, passes on. A call that may block costs its worker two stores of its
 * own counter; the monitor gives the worker's processor to another thread
 * only once the call has lasted. A call declared to block gives it up at
 * once. Either way the worker finishes its step without a processor. The
 * root holds none, so its calls are not compensated. */
static void multi_blocking_enter(XrtSingleScheduler *s, XrtBlockingCall *call) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiWorker *self = multi_self;
    call->multi = m;
    call->serial = multi_serial_held;
    multi_release_serial(m);
    if (!self || self->scheduler != s || !self->proc) return;
    call->worker = self;
    if (call->policy == XRT_BLOCKING_EXTERN_MAY) {
        uint32_t calls = atomic_load_explicit(&self->calls, memory_order_relaxed);
        XR_DCHECK(!(calls & 1u), "foreign calls on one worker do not nest");
        atomic_store_explicit(&self->calls, calls + 1u, memory_order_release);
        if (atomic_load_explicit(&m->monitor_deep, memory_order_relaxed) &&
            atomic_exchange_explicit(&m->monitor_deep, false, memory_order_relaxed))
            multi_signal(m, &m->monitor, false);
        return;
    }
    call->eager = true;
    xrt_multi_lock(m);
    multi_release_proc(m, self->proc);
    self->proc = NULL;
    if (multi_work_visible(s)) (void)multi_start_proc(s);
    xrt_multi_unlock(m);
}

static void multi_blocking_leave(XrtBlockingCall *call) {
    XrtMultiRuntime *m = call->multi;
    XrtMultiWorker *self = call->worker;
    bool eager = call->eager;
    call->multi = NULL;
    call->worker = NULL;
    call->eager = false;
    if (self && !eager) {
        uint32_t calls = atomic_load_explicit(&self->calls, memory_order_relaxed) & ~MULTI_CALL_RETAKEN;
        uint32_t next = (calls + 1u) & ~MULTI_CALL_RETAKEN;
        if (atomic_exchange_explicit(&self->calls, next, memory_order_acq_rel) & MULTI_CALL_RETAKEN)
            self->proc = NULL;
    }
    if (call->serial) {
        call->serial = false;
        multi_acquire_serial(m);
    }
}

/* Gives the processor of each worker stuck in one foreign call since the
 * last sample to another thread, while queued tasks find nobody idle. */
static bool multi_monitor_tick(XrtSingleScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    bool demand = !m->failed && !atomic_load_explicit(&m->idle, memory_order_relaxed) &&
        !atomic_load_explicit(&m->spinning, memory_order_relaxed) && multi_work_visible(s);
    bool calling = false;
    unsigned retaken = 0;
    for (XrtMultiWorker *w = m->workers; w; w = w->next) {
        uint32_t calls = atomic_load_explicit(&w->calls, memory_order_acquire);
        bool open = (calls & 1u) && !(calls & MULTI_CALL_RETAKEN);
        if (open && demand && calls == w->seen &&
            atomic_compare_exchange_strong_explicit(&w->calls, &calls, calls | MULTI_CALL_RETAKEN,
                memory_order_acq_rel, memory_order_relaxed)) {
            multi_release_proc(m, w->proc);
            ++retaken;
            calls |= MULTI_CALL_RETAKEN;
            open = false;
        }
        calling = calling || open;
        w->seen = calls;
    }
    while (retaken-- && multi_start_proc(s)) {}
    return demand && calling;
}

static void *multi_monitor(void *context) {
    XrtSingleScheduler *s = context;
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    while (!atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        bool hot = multi_monitor_tick(s);
        uint64_t sleep = m->monitor_sleep_ns;
        m->monitor_sleep_ns = hot ? MULTI_MONITOR_MIN_NS :
            sleep >= MULTI_MONITOR_MAX_NS / 2 ? MULTI_MONITOR_MAX_NS : sleep * 2;
        atomic_store_explicit(&m->monitor_deep, m->monitor_sleep_ns > 4 * MULTI_MONITOR_MIN_NS,
            memory_order_relaxed);
        multi_wait(m, &m->monitor, m->monitor_sleep_ns);
    }
    xrt_multi_unlock(m);
    return NULL;
}
