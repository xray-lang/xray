/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_multi.inc.c - Processors, run queues and the threads that run them
 *
 * KEY CONCEPT:
 *   An execution has N processors: the right to run guest code. A thread
 *   runs guest code only while it holds one. Each processor owns a run
 *   queue: a ring that only its holder pushes to and pops from, plus a slot
 *   for the task its holder woke last. Idle runners steal half of another
 *   ring at a time. The entry thread is runner 0 and starts holding
 *   processor 0; with one processor no other thread starts until a foreign
 *   call blocks. Ready tasks move through the queues without the scheduler
 *   lock, and a task that finishes with nobody watching completes with one
 *   compare-and-swap. Task records come a slab at a time, and a free one
 *   rests in the cache of the processor that retired it. The lock guards
 *   the shared queue and every cold path.
 *   A thread entering a foreign call gives its processor away, at once or
 *   once the call lasts, and takes one back before it runs guest code
 *   again; meanwhile another thread runs the queued tasks. A root that
 *   never needs the entry thread becomes an ordinary task, its root
 *   continuation, at its first wait; any other root stays on the entry
 *   thread. With one processor and no
 *   foreign loop the entry runs every task; otherwise it runs only the root
 *   and main-domain tasks and lends its processor out whenever it has none
 *   of those to run.
 */

enum { MULTI_TIMER_POLL_NS = 1000000 };
/* The monitor samples twice this far apart before it calls a foreign call
 * long, and backs off to the maximum while nothing can be retaken. A
 * foreign call does not wake it: like Go's sysmon, it finds a long call
 * within its own period, so a short call costs no signal. */
enum { MULTI_MONITOR_MIN_NS = 20000, MULTI_MONITOR_MAX_NS = 10000000 };
enum { MULTI_MONITOR_DEEP = 1u, MULTI_MONITOR_CALLS = 2u };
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
/* A thief whose last theft took fewer than the batch waits this long before
 * it looks again, so that a producer's queue fills between looks: each look
 * costs the producer the cache lines it reads, and a fuller queue gives the
 * next look more to take. */
enum { MULTI_STEAL_BATCH = 8, MULTI_STEAL_PACE_NS = 2000 };
/* A thief leaves another runner's slot alone this long, so that a runner
 * about to block can still run the task it just woke. Go waits 3 us; a
 * channel element costs about three times as much here, and a runner that
 * drains a 64-element buffer must finish before its peer is taken. */
enum { MULTI_SLOT_GRACE_NS = 10000 };
enum { MULTI_STEAL_ROUNDS = 4 };
/* Threads beyond the processors exist only for foreign calls that block.
 * Their number starts at the initial limit and grows by the increment up to
 * the maximum while queued work finds no thread for that long. */
enum { MULTI_THREAD_LIMIT = 2048, MULTI_THREAD_MAX_LIMIT = 8192 };
#define MULTI_STALL_NS UINT64_C(100000000)
#define MULTI_EXHAUSTED_NS UINT64_C(1000000000)
#define MULTI_REPORT_NS UINT64_C(250000000)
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
    XrtTask *_Atomic slot;
    uint8_t tail_line[108];
    XrtTask *_Atomic ring[MULTI_QUEUE_SLOTS];
} XrtMultiQueue;

typedef struct XrtMultiProc {
    XrtMultiQueue queue;
    /* Keeps the holder's fields below off the ring's last line, which
     * thieves read, and, at the end, off the next processor's head, which
     * thieves write. */
    uint8_t queue_end[XRT_LINE_BYTES];
    struct XrtMultiProc *next_free;
    /* Suspensions counted while a thread held this processor; only the
     * holder writes it. */
    _Atomic(uint64_t) suspensions;
    /* Free task records, linked through next: only the holder takes and
     * returns them, anyone may read the count. */
    XrtTask *records;
    _Atomic(uint32_t) record_count;
    uint8_t proc_end[XRT_LINE_BYTES];
} XrtMultiProc;

typedef struct XrtMultiWorker {
    xr_thread_t thread;
    struct XrtMultiWorker *next;
    XrtScheduler *scheduler;
    /* Changed only by this runner's thread, under the lock. The monitor
     * gives away the processor of a call it retakes; the runner drops its
     * stale pointer when the call returns. */
    XrtMultiProc *proc;
    _Atomic(uint32_t) calls;
    /* The foreign call in flight on this thread, for the exhaustion report. */
    const char *_Atomic call_operation;
    _Atomic(uint32_t) call_source;
    /* The monitor's previous sample, read and written under the lock. */
    uint32_t seen;
    /* Under the idle lock: listed while it sleeps holding a processor, and
     * woken by a producer that counts it as a spinner. */
    struct XrtMultiWorker *idle_next;
    xr_cond_t wake;
    bool idle, woken;
    /* Only this runner's thread uses these. stole counts the tasks its last
     * theft took, 0 once a search found nothing. */
    bool spinning, entry;
    uint32_t turn, seed, stole;
    /* A worker's own frame chain and host query slot; the entry thread
     * uses the root's. */
    XrtManagedRoot *frames;
    XrOsFileMetadataOwner metadata;
} XrtMultiWorker;

struct XrtMainHost;

struct XrtMultiRuntime {
    /* First, for the inline holds. */
    XrtSchedHold hold;
    /* The scheduler lock word: 0 free, 1 held, 2 held while a thread may
     * sleep for it. Contenders sleep on parked under park. */
    _Atomic(uint32_t) lock;
    _Atomic(uint64_t) owner;
    xr_mutex_t park;
    xr_cond_t parked;
    /* Parked spare threads wait on spare, threads that want a processor
     * back on returning, the monitor on monitor and the exhaustion report
     * on report, each under events, a leaf mutex its signallers also take. */
    xr_mutex_t events;
    xr_cond_t spare, returning, monitor, report;
    xr_thread_t monitor_thread;
    uint64_t monitor_sleep_ns;
    XrtMultiProc *procs;
    unsigned proc_count;
    /* Processors no thread holds, under the lock; the count is a hint. */
    XrtMultiProc *free_procs;
    _Atomic(unsigned) free_count;
    /* Threads waiting to take a processor back, under the lock. They come
     * before spares, and a runner hands its processor over at its next
     * scheduling point while they outnumber the free ones. */
    _Atomic(unsigned) wanted;
    /* Tasks in the shared queue: written under the lock, read anywhere. */
    _Atomic(unsigned) shared;
    /* Sleeping runners keep their processor. A producer wakes one only when
     * nobody spins; a spinner that finds work wakes the next. */
    xr_mutex_t idle_lock;
    XrtMultiWorker *idle_workers;
    _Atomic(unsigned) idle, spinning;
    /* Runners stop claiming while halt is set; it follows failed and an
     * unobserved panic. */
    _Atomic(bool) halt, closing, terminating;
    /* The entry thread's wait. A kick sets entry_kick and, while the entry
     * sleeps, signals it under the idle lock. While entry_quiet is set the
     * sleeping entry also wants to hear when a runner goes idle, to test
     * whether the execution is still. */
    _Atomic(bool) entry_kick, entry_sleeping, entry_quiet;
    /* MULTI_MONITOR_DEEP while the monitor sleeps long: a thread that
     * wants its processor back wakes it. MULTI_MONITOR_CALLS while its
     * latest sample saw a call in flight: only then may a long call hold
     * queued work up, and only then does a producer that finds every
     * processor busy wake it. */
    _Atomic(uint8_t) monitor_sleep;
    /* Serializes the ordinary steps of an execution whose tasks share one
     * interpreter owner, while more than one processor exists. Taken before
     * the scheduler lock, never under it. */
    xr_mutex_t serial;
    XrtExecutionLoan loan;
    /* Runner 0: the thread that started the execution, which runs its root. */
    XrtMultiWorker entry;
    uint64_t entry_thread;
    const XrtTask *entry_until;
    XrtMultiWorker *workers;
    struct XrtMainHost *host;
    XrtExecutionFailure failure;
    uint64_t saturated_since;
    /* Threads started, the entry included, and those in a foreign call
     * without a processor. The thread limit beyond the processors is 0
     * until the first start reads the execution's limits. */
    unsigned started, calls_out, spares, spare_wakes, limit;
    /* The root gave up its serial turn to drive; set and read only on the
     * entry thread, it survives a failure that lands inside the drive. */
    bool loaned, failed, monitor_started, entry_serial;
};
_Static_assert(offsetof(XrtMultiRuntime, hold) == 0, "the inline holds find the hold state at the runtime record");

static XR_THREAD_LOCAL bool multi_serial_held;
static XR_THREAD_LOCAL XrtMultiWorker *multi_self;
static void main_host_post(XrtMultiRuntime *);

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

XR_FUNC void xrt_multi_lock_slow(XrtMultiRuntime *m) {
    if (XR_LIKELY(m->hold.solo)) {
        XR_CHECK(m->hold.depth < UINT32_MAX, "scheduler lock nesting stays bounded");
        ++m->hold.depth;
        return;
    }
    uint64_t self = xr_thread_current_id();
    if (atomic_load_explicit(&m->owner, memory_order_relaxed) == self) {
        XR_CHECK(m->hold.depth < UINT32_MAX, "scheduler lock nesting stays bounded");
        ++m->hold.depth;
        return;
    }
    multi_lock_word(m);
    atomic_store_explicit(&m->owner, self, memory_order_relaxed);
    m->hold.depth = 1;
}

XR_FUNC void xrt_multi_unlock_slow(XrtMultiRuntime *m) {
    XR_DCHECK(xrt_multi_lock_held(m) && m->hold.depth, "only the holder releases the scheduler lock");
    if (--m->hold.depth) return;
    bool post = m->hold.post_owed;
    m->hold.post_owed = false;
    if (XR_UNLIKELY(!m->hold.solo)) {
        atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
        multi_unlock_word(m);
    }
    if (XR_UNLIKELY(post)) main_host_post(m);
}

XR_FUNC bool xrt_multi_lock_held(const XrtMultiRuntime *m) {
    if (!m) return false;
    return m->hold.solo ? m->hold.depth != 0 : atomic_load_explicit(&m->owner, memory_order_relaxed) == xr_thread_current_id();
}

/* Under the lock, before a thread of the runtime starts: the solo hold
 * takes the lock word, which nobody else can hold yet. */
static void multi_leave_solo(XrtMultiRuntime *m) {
    if (!m->hold.solo) return;
    XR_CHECK(m->hold.depth, "a thread starts under the scheduler lock");
    uint32_t free = 0;
    XR_CHECK(atomic_compare_exchange_strong_explicit(&m->lock, &free, 1u, memory_order_acquire,
        memory_order_relaxed), "nobody holds the lock of a solo runtime");
    atomic_store_explicit(&m->owner, xr_thread_current_id(), memory_order_relaxed);
    m->hold.solo = false;
}

/* Called only at a failure landing on the thread that unwound. */
XR_FUNC void xrt_sched_lock_unwind(XrtScheduler *s, uint32_t depth) {
    XrtMultiRuntime *m = s ? s->multi : NULL;
    if (!xrt_multi_lock_held(m)) {
        XR_CHECK(!depth, "a landing never loses the scheduler hold it entered with");
        return;
    }
    XR_CHECK(m->hold.depth >= depth, "a landing never regains a released scheduler hold");
    if (m->hold.depth == depth) return;
    m->hold.depth = depth ? depth : 1;
    if (!depth) xrt_multi_unlock(m);
}

/* The caller holds the lock exactly once; the wait releases it completely.
 * The waiter takes events before it lets the lock go, and a waker changes
 * the awaited state under the lock and signals under events, so no wakeup
 * falls between the waiter's check and its sleep. Callers wait in loops:
 * a post this thread owes the host loop goes out instead of the wait. */
static void multi_wait(XrtMultiRuntime *m, xr_cond_t *cond, uint64_t timeout_ns) {
    XR_CHECK(m->hold.depth == 1, "a runner waits only at its outermost scheduler hold");
    XR_CHECK(!m->hold.solo, "a solo runtime has no thread to wait for");
    if (XR_UNLIKELY(m->hold.post_owed)) {
        xrt_multi_unlock(m);
        xrt_multi_lock(m);
        return;
    }
    xr_mutex_lock(&m->events);
    atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
    m->hold.depth = 0;
    multi_unlock_word(m);
    if (timeout_ns) (void)xr_cond_wait_for_ns(cond, &m->events, timeout_ns);
    else xr_cond_wait(cond, &m->events);
    xr_mutex_unlock(&m->events);
    multi_lock_word(m);
    atomic_store_explicit(&m->owner, xr_thread_current_id(), memory_order_relaxed);
    m->hold.depth = 1;
}

static void multi_signal(XrtMultiRuntime *m, xr_cond_t *cond, bool all) {
    xr_mutex_lock(&m->events);
    if (all) xr_cond_broadcast(cond);
    else xr_cond_signal(cond);
    xr_mutex_unlock(&m->events);
}

/* Wakes a monitor whose sleep state holds every bit of want. Clearing DEEP
 * first lets one waker signal. */
static void multi_wake_monitor(XrtMultiRuntime *m, uint8_t want) {
    if ((atomic_load_explicit(&m->monitor_sleep, memory_order_relaxed) & want) != want) return;
    if (atomic_fetch_and_explicit(&m->monitor_sleep, (uint8_t)~MULTI_MONITOR_DEEP, memory_order_relaxed) &
            MULTI_MONITOR_DEEP)
        multi_signal(m, &m->monitor, false);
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
static bool queue_push(XrtMultiQueue *q, XrtTask *t) {
    uint32_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    if (tail - q->head_seen >= MULTI_QUEUE_SLOTS) {
        q->head_seen = atomic_load_explicit(&q->head, memory_order_acquire);
        if (tail - q->head_seen >= MULTI_QUEUE_SLOTS) return false;
    }
    atomic_store_explicit(&q->ring[tail % MULTI_QUEUE_SLOTS], t, memory_order_relaxed);
    atomic_store_explicit(&q->tail, tail + 1u, memory_order_release);
    return true;
}

static void multi_share(XrtScheduler *, XrtTask *);

/* Holder only: moves the older half of a full ring and t to the shared
 * queue. Fails when thieves made room meanwhile. */
static bool queue_overflow(XrtScheduler *s, XrtMultiQueue *q, XrtTask *t) {
    uint32_t head = atomic_load_explicit(&q->head, memory_order_acquire);
    uint32_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    uint32_t n = (tail - head) / 2u;
    if (n != MULTI_QUEUE_SLOTS / 2) return false;
    XrtTask *batch[MULTI_QUEUE_SLOTS / 2];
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
static XR_AINLINE void queue_put(XrtScheduler *s, XrtMultiQueue *q, XrtTask *t, bool slot) {
    if (slot) {
        if (s->multi->hold.solo) {
            /* No thief exists yet. */
            XrtTask *displaced = atomic_load_explicit(&q->slot, memory_order_relaxed);
            atomic_store_explicit(&q->slot, t, memory_order_relaxed);
            t = displaced;
        } else t = atomic_exchange_explicit(&q->slot, t, memory_order_acq_rel);
        if (!t) return;
    }
    while (!queue_push(q, t) && !queue_overflow(s, q, t)) {}
}

static XrtTask *queue_take_slot(XrtMultiQueue *q, bool solo) {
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
static XR_AINLINE XrtTask *queue_get(XrtMultiQueue *q, bool solo) {
    XrtTask *t = NULL;
    if (q->slot_runs < MULTI_SLOT_RUNS && (t = queue_take_slot(q, solo))) {
        ++q->slot_runs;
        return t;
    }
    for (;;) {
        uint32_t head = atomic_load_explicit(&q->head, memory_order_acquire);
        uint32_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
        if (head == tail) break;
        t = atomic_load_explicit(&q->ring[head % MULTI_QUEUE_SLOTS], memory_order_relaxed);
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
static uint32_t queue_grab(XrtMultiQueue *q, XrtTask **batch, bool slot) {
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
static uint64_t multi_timer_wait_ns(XrtScheduler *s) {
    if (!xrt_sched_timer_pending(s)) return 0;
    uint64_t now = xr_time_monotonic_ns();
    uint64_t wake = xrt_sched_timer_next_system_wake(s, now);
    if (!wake) return MULTI_TIMER_POLL_NS;
    return wake > now ? wake - now : 1;
}

/* Tells the entry thread to look at its wait again: its target finished,
 * the root was woken, main-domain work arrived, the execution failed or a
 * runner went idle while the entry tests for stillness. */
static void multi_kick_entry(XrtMultiRuntime *m) {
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

static void multi_finished(XrtScheduler *s, const XrtTask *t) {
    XrtMultiRuntime *m = s->multi;
    if (m->entry_until == t) multi_kick_entry(m);
}

/* The runner on this thread. Solo, only the entry thread reaches the
 * runtime, so the runner is the entry without a thread-local lookup. The
 * entry thread may have lost its record to a nested execution on the same
 * thread; it is found by thread then. */
static XrtMultiWorker *multi_runner(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (XR_LIKELY(m->hold.solo)) return &m->entry;
    XrtMultiWorker *self = multi_self;
    if (XR_LIKELY(self && self->scheduler == s)) return self;
    if (m->entry_thread != xr_thread_current_id()) return NULL;
    if (!self) multi_self = &m->entry;
    return &m->entry;
}

/* The queue of the processor this thread holds, if it holds one of s. */
static XrtMultiQueue *multi_own_queue(XrtScheduler *s) {
    XrtMultiWorker *self = multi_runner(s);
    return self && self->proc ? &self->proc->queue : NULL;
}

/* Work that another runner should come for: rings and the shared queue. A
 * slot belongs to its holder, who runs it next. */
static bool multi_work_visible(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (atomic_load_explicit(&m->shared, memory_order_acquire)) return true;
    for (unsigned at = 0; at < m->proc_count; ++at)
        if (!queue_ring_empty(&m->procs[at].queue)) return true;
    return false;
}

static bool multi_queues_empty(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (atomic_load_explicit(&m->shared, memory_order_acquire)) return false;
    for (unsigned at = 0; at < m->proc_count; ++at)
        if (!queue_empty(&m->procs[at].queue)) return false;
    return true;
}

static void multi_share(XrtScheduler *s, XrtTask *t) {
    XrtMultiRuntime *m = s->multi;
    XR_DCHECK(xrt_multi_lock_held(m), "the shared queue changes under the scheduler lock");
    t->next = NULL;
    if (s->last) s->last->next = t;
    else s->first = t;
    s->last = t;
    atomic_store_explicit(&m->shared, atomic_load_explicit(&m->shared, memory_order_relaxed) + 1u,
        memory_order_release);
}

static XrtTask *multi_unshare(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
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
static XrtTask *multi_take_shared(XrtScheduler *s, XrtMultiQueue *q) {
    XrtMultiRuntime *m = s->multi;
    unsigned n = atomic_load_explicit(&m->shared, memory_order_relaxed);
    if (!n) return NULL;
    /* A batch in the ring is there for thieves. With one processor there
     * are none, and taking one at a time spreads the walk of the cold
     * list over the runs instead of stalling on it all at once. */
    unsigned take = m->proc_count == 1 ? 1u : n / m->proc_count + 1u;
    if (take > n) take = n;
    if (take > MULTI_QUEUE_SLOTS / 2) take = MULTI_QUEUE_SLOTS / 2;
    /* Only the holder fills its ring, so the room seen now only grows. */
    uint32_t used = atomic_load_explicit(&q->tail, memory_order_relaxed) -
        atomic_load_explicit(&q->head, memory_order_acquire);
    if (take > MULTI_QUEUE_SLOTS - used + 1u) take = MULTI_QUEUE_SLOTS - used + 1u;
    XrtTask *t = multi_unshare(s);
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
    atomic_fetch_add_explicit(&m->free_count, 1u, memory_order_seq_cst);
    if (atomic_load_explicit(&m->wanted, memory_order_relaxed)) multi_signal(m, &m->returning, true);
}

static XrtMultiProc *multi_acquire_proc(XrtMultiRuntime *m) {
    XrtMultiProc *p = m->free_procs;
    if (!p) return NULL;
    m->free_procs = p->next_free;
    p->next_free = NULL;
    atomic_fetch_sub_explicit(&m->free_count, 1u, memory_order_seq_cst);
    return p;
}

/* Lock-free: threads waiting for a processor outnumber the free ones. */
static XR_AINLINE bool multi_proc_wanted(XrtMultiRuntime *m) {
    unsigned wanted = atomic_load_explicit(&m->wanted, memory_order_relaxed);
    return XR_UNLIKELY(wanted) && wanted > atomic_load_explicit(&m->free_count, memory_order_relaxed);
}

/* Under the lock. Only a bound execution lends its thread state to others;
 * without that loan every task runs on the entry thread. */
static void multi_ensure_monitor(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (m->monitor_started || !m->loaned || atomic_load_explicit(&m->closing, memory_order_relaxed)) return;
    m->monitor_sleep_ns = MULTI_MONITOR_MAX_NS;
    multi_leave_solo(m);
    m->monitor_started = xr_thread_create(&m->monitor_thread, multi_monitor, s);
}

static XrtBlockingLimits multi_limits(XrtBlockingLimits limits) {
    if (!limits.maximum || limits.maximum > MULTI_THREAD_MAX_LIMIT) limits.maximum = MULTI_THREAD_MAX_LIMIT;
    if (!limits.initial) limits.initial = MULTI_THREAD_LIMIT;
    if (limits.initial > limits.maximum) limits.initial = limits.maximum;
    if (!limits.increment) limits.increment = MULTI_THREAD_LIMIT;
    if (!limits.stalled_ns) limits.stalled_ns = MULTI_STALL_NS;
    if (!limits.exhausted_ns) limits.exhausted_ns = MULTI_EXHAUSTED_NS;
    return limits;
}

/* An embedder may set its limits after the runtime exists and before the
 * first thread start, which fixes the initial limit. */
static unsigned multi_limit(const XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (!m->limit) m->limit = multi_limits(s->blocking_limits).initial;
    return m->limit;
}

/* Under the lock: a thread for a free processor, a parked spare's or a new
 * one, unless returning threads claim every free processor. The new thread
 * cannot claim anything before the caller releases the lock. */
static bool multi_start_proc(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    XR_DCHECK(xrt_multi_lock_held(m), "threads start under the scheduler lock");
    if (!m->free_procs || !m->loaned || !s->billing || m->failed ||
        atomic_load_explicit(&m->free_count, memory_order_relaxed) <=
            atomic_load_explicit(&m->wanted, memory_order_relaxed) ||
        atomic_load_explicit(&m->closing, memory_order_relaxed)) return false;
    if (m->spares > m->spare_wakes) {
        ++m->spare_wakes;
        multi_signal(m, &m->spare, false);
        return true;
    }
    if (m->started >= m->proc_count + multi_limit(s)) return false;
    void *memory = NULL;
    if (xrt_managed_metadata_allocate(s->billing, sizeof(XrtMultiWorker), &memory) != XRT_MANAGED_OK) return false;
    XrtMultiWorker *worker = memory;
    *worker = (XrtMultiWorker){.scheduler=s, .proc=multi_acquire_proc(m),
        .seed=((m->started + 1u) * 2654435761u ^ s->scheduler_seed * 40503u) | 1u};
    atomic_init(&worker->calls, 0);
    atomic_init(&worker->call_operation, NULL);
    atomic_init(&worker->call_source, 0);
    xr_cond_init(&worker->wake);
    multi_leave_solo(m);
    if (!xr_thread_create(&worker->thread, multi_worker, worker)) {
        multi_release_proc(m, worker->proc);
        xr_cond_destroy(&worker->wake);
        xrt_managed_metadata_free(s->billing, worker, sizeof(*worker));
        return false;
    }
    worker->next = m->workers;
    m->workers = worker;
    ++m->started;
    multi_ensure_monitor(s);
    return true;
}

/* Pops a sleeping runner and wakes it as a spinner; the caller counted it. */
static bool multi_wake_idle(XrtMultiRuntime *m) {
    xr_mutex_lock(&m->idle_lock);
    XrtMultiWorker *w = m->idle_workers;
    if (w) {
        m->idle_workers = w->idle_next;
        w->idle_next = NULL;
        w->idle = false;
        w->woken = true;
        atomic_fetch_sub_explicit(&m->idle, 1u, memory_order_seq_cst);
        xr_cond_signal(&w->wake);
    }
    xr_mutex_unlock(&m->idle_lock);
    return w != NULL;
}

/* After new work becomes visible: wake one runner unless one is already
 * looking. A runner woken here comes up spinning. */
static void multi_wakep(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    /* With no other thread, only a free processor could take the work. */
    if (m->hold.solo && !atomic_load_explicit(&m->free_count, memory_order_relaxed)) return;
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

/* Under the lock: this runner's processor goes back to the pool with
 * whatever its queue holds. A thread waiting to return takes it first;
 * otherwise a thread starts for the work it carries. False when that work
 * found no thread. */
static bool multi_give_proc(XrtScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiProc *p = self->proc;
    self->proc = NULL;
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    multi_release_proc(m, p);
    if (atomic_load_explicit(&m->wanted, memory_order_relaxed)) return true;
    if (queue_empty(&p->queue) && !multi_work_visible(s) && !xrt_sched_timer_armed(s)) return true;
    return multi_start_proc(s);
}

/* Under the outermost hold: takes a processor for this thread, waiting for
 * one to come free. A running runner hands its processor over at its next
 * scheduling point and a sleeping one once woken. Fails only once the
 * execution closes. */
static bool multi_reclaim_proc(XrtScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    XR_CHECK(!self->proc, "a runner takes one processor at a time");
    if (!m->free_procs) {
        atomic_fetch_add_explicit(&m->wanted, 1u, memory_order_seq_cst);
        while (!m->free_procs && !atomic_load_explicit(&m->closing, memory_order_relaxed)) {
            atomic_fetch_add_explicit(&m->spinning, 1u, memory_order_seq_cst);
            if (!multi_wake_idle(m)) atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
            if (!m->monitor_started) multi_ensure_monitor(s);
            else multi_wake_monitor(m, MULTI_MONITOR_DEEP);
            multi_wait(m, &m->returning, 0);
        }
        atomic_fetch_sub_explicit(&m->wanted, 1u, memory_order_seq_cst);
    }
    self->proc = multi_acquire_proc(m);
    return self->proc != NULL;
}

static void multi_halt_update(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    bool halt = m->failed || s->unobserved;
    atomic_store_explicit(&m->halt, halt, memory_order_release);
    if (!halt && multi_work_visible(s)) multi_wakep(s);
}

static bool multi_halted(const XrtScheduler *s) {
    return atomic_load_explicit(&s->multi->halt, memory_order_acquire);
}

static void main_host_offer(XrtScheduler *);

/* Wakes the entry for its own wakeup or an unobserved panic. */
XR_FUNC void xrt_multi_wake_root(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    XR_DCHECK(xrt_multi_lock_held(m), "the root is woken under the scheduler lock");
    multi_kick_entry(m);
    main_host_offer(s);
}

/* After a task became visible in a queue: a runner to come for it. */
static void multi_published(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    multi_wakep(s);
    if (m->hold.solo) return;
    /* With every processor busy, a long foreign call may be what holds the
     * work up: let a deeply sleeping monitor that saw one look now. */
    if (!atomic_load_explicit(&m->idle, memory_order_relaxed) &&
        !atomic_load_explicit(&m->spinning, memory_order_relaxed) &&
        !atomic_load_explicit(&m->free_count, memory_order_relaxed))
        multi_wake_monitor(m, MULTI_MONITOR_DEEP | MULTI_MONITOR_CALLS);
}

XR_FUNC void xrt_multi_enqueue(XrtScheduler *s, XrtTask *t, bool next) {
    XrtMultiRuntime *m = s->multi;
    XR_DCHECK(xrt_multi_lock_held(m), "a ready task is published under the scheduler lock");
    t->state = TASK_QUEUED;
    /* Solo, the caller is the entry thread, the only runner. */
    if (XR_LIKELY(m->hold.solo) && !t->affinity_main && m->entry.proc &&
        !atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        queue_put(s, &m->entry.proc->queue, t, next);
        if (XR_UNLIKELY(atomic_load_explicit(&m->free_count, memory_order_relaxed))) multi_wakep(s);
        return;
    }
    if (t->affinity_main) {
        t->next = NULL;
        if (s->main_last) s->main_last->next = t;
        else s->main_first = t;
        s->main_last = t;
        multi_kick_entry(m);
        main_host_offer(s);
        return;
    }
    XrtMultiQueue *q = multi_own_queue(s);
    if (q && !atomic_load_explicit(&m->closing, memory_order_relaxed)) queue_put(s, q, t, next);
    else multi_share(s, t);
    multi_published(s);
}

/* A runner holding a processor puts an ordinary task in its own queue
 * without the scheduler lock, in the slot when it runs next; anything else
 * goes through the locked enqueue. */
static XR_AINLINE void multi_put(XrtScheduler *s, XrtTask *t, bool next) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiQueue *q = t->affinity_main ? NULL : multi_own_queue(s);
    if (XR_LIKELY(q != NULL) && !atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        atomic_store_explicit(&t->state, TASK_QUEUED, memory_order_relaxed);
        queue_put(s, q, t, next);
        if (XR_LIKELY(m->hold.solo)) {
            if (XR_UNLIKELY(atomic_load_explicit(&m->free_count, memory_order_relaxed))) multi_wakep(s);
            return;
        }
        multi_published(s);
        return;
    }
    xrt_multi_lock(m);
    xrt_multi_enqueue(s, t, next);
    xrt_multi_unlock(m);
}
/* A woken task runs next on the runner that woke it. */
static void multi_ready(XrtScheduler *s, XrtTask *t) {
    multi_put(s, t, true);
}
/* A new task waits its turn behind the runner's queue. */
static void multi_submit(XrtScheduler *s, XrtTask *t) {
    multi_put(s, t, false);
}

/* Counts on the processor this thread holds; elsewhere the caller holds
 * the scheduler lock. */
static void multi_count_suspension(XrtScheduler *s) {
    XrtMultiWorker *self = s->multi ? multi_runner(s) : NULL;
    XrtMultiProc *p = self ? self->proc : NULL;
    if (p) {
        atomic_store_explicit(&p->suspensions, atomic_load_explicit(&p->suspensions, memory_order_relaxed) + 1u,
            memory_order_relaxed);
        return;
    }
    ++s->suspensions;
}

XR_FUNC uint64_t xrt_sched_suspensions(const XrtScheduler *s) {
    uint64_t total = s->suspensions;
    XrtMultiRuntime *m = s->multi;
    for (unsigned at = 0; m && at < m->proc_count; ++at)
        total += atomic_load_explicit(&m->procs[at].suspensions, memory_order_relaxed);
    return total;
}

/* ---- task records ------------------------------------------------- */

/* Records move between a processor's cache and the shared free list in
 * batches, so the list's lock is rare; the cache never holds more than
 * RECORD_CACHE_LIMIT. */
#define RECORD_CACHE_LIMIT 64u
#define RECORD_BATCH 32u

/* The processor whose cache this thread may use: the one it holds, unless
 * it is inside a foreign call, during which the monitor may give that
 * processor away. */
static XrtMultiProc *record_proc(XrtScheduler *s) {
    if (!s->multi) return NULL;
    XrtMultiWorker *self = multi_runner(s);
    if (!self || !self->proc || (atomic_load_explicit(&self->calls, memory_order_relaxed) & 1u)) return NULL;
    return self->proc;
}
static void record_count_add(XrtMultiProc *p, int32_t delta) {
    atomic_store_explicit(&p->record_count,
        (uint32_t)((int32_t)atomic_load_explicit(&p->record_count, memory_order_relaxed) + delta),
        memory_order_relaxed);
}
/* Takes a free record off the shared list, refilling the caller's cache
 * with up to a batch more. */
static XrtTask *record_take_shared(XrtScheduler *s, XrtMultiProc *p) {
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
static XrtManagedStatus record_slab(XrtScheduler *s, XrtMultiProc *p, XrtTask **out) {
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
    XrtMultiProc *p = record_proc(s);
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
    XrtMultiProc *p = record_proc(s);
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
/* A disposed runtime's caches go back to the shared list. */
static void record_caches_drain(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    for (unsigned at = 0; at < m->proc_count; ++at) {
        XrtMultiProc *p = &m->procs[at];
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
    XrtMultiRuntime *m = s->multi;
    for (unsigned at = 0; m && at < m->proc_count; ++at)
        live -= atomic_load_explicit(&m->procs[at].record_count, memory_order_relaxed);
    return live;
}

/* The runtime is the execution's own machinery, like its thread stacks:
 * creating it charges nothing to the guest's managed budget. The thread
 * that creates it is runner 0 and holds processor 0. */
static XrtManagedStatus multi_prepare(XrtScheduler *s) {
    if (s->multi) return XRT_MANAGED_OK;
    if (!s->values || s->disposing) return XRT_MANAGED_ARGUMENT;
    if (s->fault != XRT_MANAGED_OK) return s->fault;
    unsigned count = s->requested_workers ? s->requested_workers : 1u;
    if (count >= 2) {
        XrtManagedStatus shared = xrt_native_values_share(s->values);
        if (shared != XRT_MANAGED_OK) return shared;
    }
    XrtMultiRuntime *m = xr_calloc(1, sizeof(*m));
    if (!m) return XRT_MANAGED_OOM;
    XrtMultiProc *procs = xr_calloc(count, sizeof(*procs));
    if (!procs) {
        xr_free(m);
        return XRT_MANAGED_OOM;
    }
    *m = (XrtMultiRuntime){.hold={.solo=true}, .procs=procs, .proc_count=count,
        .entry_thread=xr_thread_current_id(), .started=1};
    if (xrt_execution_tasks() == s) {
        m->loan = xrt_execution_loan_capture();
        m->loaned = true;
    }
    atomic_init(&m->lock, 0);
    atomic_init(&m->owner, 0);
    atomic_init(&m->free_count, 0);
    atomic_init(&m->wanted, 0);
    atomic_init(&m->shared, 0);
    atomic_init(&m->idle, 0);
    atomic_init(&m->spinning, 0);
    atomic_init(&m->halt, false);
    atomic_init(&m->closing, false);
    atomic_init(&m->terminating, false);
    atomic_init(&m->entry_kick, false);
    atomic_init(&m->entry_sleeping, false);
    atomic_init(&m->entry_quiet, false);
    atomic_init(&m->monitor_sleep, 0u);
    m->entry = (XrtMultiWorker){.scheduler=s, .proc=&procs[0], .entry=true,
        .seed=(2654435761u ^ s->scheduler_seed * 40503u) | 1u};
    atomic_init(&m->entry.calls, 0);
    atomic_init(&m->entry.call_operation, NULL);
    atomic_init(&m->entry.call_source, 0);
    xr_cond_init(&m->entry.wake);
    for (unsigned i = 1; i < count; ++i) procs[i].next_free = i + 1 < count ? &procs[i + 1] : NULL;
    m->free_procs = count > 1 ? &procs[1] : NULL;
    atomic_store_explicit(&m->free_count, count - 1u, memory_order_relaxed);
    xr_mutex_init(&m->park);
    xr_cond_init(&m->parked);
    xr_mutex_init(&m->events);
    xr_mutex_init(&m->serial);
    xr_mutex_init(&m->idle_lock);
    xr_cond_init(&m->spare);
    xr_cond_init(&m->returning);
    xr_cond_init(&m->monitor);
    xr_cond_init(&m->report);
    multi_self = &m->entry;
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

/* One processor is already a serial turn. */
static bool multi_serial(const XrtScheduler *s) {
    return s->serial_tasks && s->multi && s->multi->proc_count > 1;
}

/* The root of a serialized execution runs guest code under the serial turn
 * and gives it up only while it waits. */
XR_FUNC void xrt_sched_serialize_tasks(XrtScheduler *s) {
    if (!s) return;
    s->serial_tasks = true;
    if (multi_serial(s) && !multi_serial_held) multi_acquire_serial(s->multi);
}

static void multi_dispose(XrtScheduler *s);

/* Nothing has used the runtime beyond its creation. */
static bool multi_pristine(XrtScheduler *s) {
    const XrtMultiRuntime *m = s->multi;
    return m->started == 1 && !m->workers && !m->monitor_started && !m->host && m->entry.proc &&
        !xrt_sched_live(s) && !s->first && !s->main_first;
}

/* Fixes the execution's processor count before its root runs. A runtime
 * that only exists so far is made again for a different count. */
XR_FUNC XrtManagedStatus xrt_sched_start(XrtScheduler *s) {
    if (!s) return XRT_MANAGED_OK;
    XrtMultiRuntime *m = s->multi;
    unsigned count = s->requested_workers ? s->requested_workers : 1u;
    if (m && m->proc_count != count) {
        XR_CHECK(multi_pristine(s), "the processor count is fixed before the first task");
        bool serial = multi_serial_held;
        multi_dispose(s);
        XrtManagedStatus status = multi_prepare(s);
        if (status == XRT_MANAGED_OK && serial && multi_serial(s)) multi_acquire_serial(s->multi);
        return status;
    }
    if (!m) return multi_prepare(s);
    if (!m->loaned && xrt_execution_tasks() == s) {
        XR_CHECK(m->entry_thread == xr_thread_current_id(), "the entry thread binds its execution");
        m->loan = xrt_execution_loan_capture();
        m->loaned = true;
    }
    return XRT_MANAGED_OK;
}

/* Settle a failed step. The failure left guest code, so neither lock is held
 * unless a runtime operation unwound through one, which is a defect. */
static bool multi_task_caught(XrtScheduler *s, XrtExecutionFailure *failure) {
    XrtMultiRuntime *m = s->multi;
    XR_CHECK(!xrt_multi_lock_held(m), "a failure never unwinds through the scheduler lock");
    multi_release_serial(m);
    xrt_multi_lock(m);
    bool caught = task_caught(s, failure);
    xrt_multi_unlock(m);
    return caught;
}

static bool multi_claimable(const XrtScheduler *s) {
    return s->fault == XRT_MANAGED_OK && !atomic_load_explicit(&s->multi->halt, memory_order_acquire);
}

static void multi_run(XrtScheduler *s, XrtTask *t) {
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

/* Steals into the runner's empty ring from the other processors in random
 * order. Slots are fair game only in the last round. */
static XrtTask *multi_steal(XrtScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiQueue *own = &self->proc->queue;
    unsigned count = m->proc_count;
    for (unsigned round = 0; round < MULTI_STEAL_ROUNDS; ++round) {
        bool slots = round == MULTI_STEAL_ROUNDS - 1;
        unsigned start = multi_random(self) % count;
        for (unsigned i = 0; i < count; ++i) {
            XrtMultiQueue *victim = &m->procs[(start + i) % count].queue;
            if (victim == own) continue;
            XrtTask *batch[MULTI_QUEUE_SLOTS / 2];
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
static XrtTask *multi_found(XrtScheduler *s, XrtMultiWorker *self, XrtTask *t) {
    if (self->spinning) {
        self->spinning = false;
        if (atomic_fetch_sub_explicit(&s->multi->spinning, 1u, memory_order_seq_cst) == 1u) multi_wakep(s);
    }
    return t;
}

/* Due timers, then shared work, under the lock. A timer that fires here
 * wakes its task into this runner's own queue, so look there too. */
static XrtTask *multi_shared_turn(XrtScheduler *s, XrtMultiQueue *own) {
    XrtMultiRuntime *m = s->multi;
    if (!atomic_load_explicit(&m->shared, memory_order_acquire) && !xrt_sched_timer_armed(s)) return NULL;
    xrt_multi_lock(m);
    if (multi_claimable(s) && xrt_sched_timer_due(s)) xrt_sched_timer_step(s, false);
    XrtTask *t = multi_claimable(s) ? multi_take_shared(s, own) : NULL;
    xrt_multi_unlock(m);
    return t ? t : queue_get(own, m->hold.solo);
}

/* A runner stops looking when a thread wants its processor back, and the
 * entry also when it was kicked. */
static bool multi_stop_looking(XrtMultiRuntime *m, const XrtMultiWorker *self) {
    return multi_proc_wanted(m) || (self->entry && atomic_load_explicit(&m->entry_kick, memory_order_relaxed)) ||
        atomic_load_explicit(&m->closing, memory_order_acquire);
}

static XrtTask *multi_find(XrtScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiQueue *own = &self->proc->queue;
    if (!(++self->turn % MULTI_SHARED_TURNS)) {
        XrtTask *t = multi_shared_turn(s, own);
        if (t) return multi_found(s, self, t);
    }
    XrtTask *t = queue_get(own, m->hold.solo);
    if (t) return multi_found(s, self, t);
    if ((t = multi_shared_turn(s, own))) return multi_found(s, self, t);
    /* With one processor there is nobody to steal from. */
    if (m->proc_count == 1) return NULL;
    /* At most half the busy runners look for work at once. */
    if (!self->spinning) {
        unsigned idle = atomic_load_explicit(&m->idle, memory_order_relaxed);
        unsigned busy = m->proc_count > idle ? m->proc_count - idle : 0;
        if (2u * atomic_load_explicit(&m->spinning, memory_order_relaxed) >= busy) return NULL;
        self->spinning = true;
        atomic_fetch_add_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    if (self->stole && self->stole < MULTI_STEAL_BATCH) multi_pause_ns(MULTI_STEAL_PACE_NS);
    uint64_t start = 0, pause = 100;
    for (;;) {
        if ((t = multi_steal(s, self))) return multi_found(s, self, t);
        if (atomic_load_explicit(&m->shared, memory_order_acquire) && (t = multi_shared_turn(s, own)))
            return multi_found(s, self, t);
        self->stole = 0;
        if (multi_stop_looking(m, self) || !multi_claimable(s)) return NULL;
        uint64_t now = xr_time_monotonic_ns();
        if (!start) start = now;
        else if (now - start >= MULTI_SPIN_NS) return NULL;
        multi_pause_ns(pause);
        if (pause < MULTI_SPIN_BACKOFF_NS) pause *= 2;
    }
}

static void multi_list_idle(XrtMultiRuntime *m, XrtMultiWorker *self) {
    self->idle = true;
    self->woken = false;
    self->idle_next = m->idle_workers;
    m->idle_workers = self;
    atomic_fetch_add_explicit(&m->idle, 1u, memory_order_seq_cst);
}

/* Under the idle lock: a runner that was not popped takes itself off the
 * list. Returns whether a producer woke it as a spinner. */
static bool multi_unlist_idle(XrtMultiRuntime *m, XrtMultiWorker *self) {
    if (self->idle) {
        XrtMultiWorker **link = &m->idle_workers;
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
static void multi_sleep(XrtScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    uint64_t timeout = 0;
    if (xrt_sched_timer_armed(s)) {
        xrt_multi_lock(m);
        if (multi_claimable(s) && xrt_sched_timer_due(s)) {
            xrt_sched_timer_step(s, false);
            xrt_multi_unlock(m);
            return;
        }
        timeout = multi_timer_wait_ns(s);
        xrt_multi_unlock(m);
    }
    xr_mutex_lock(&m->idle_lock);
    multi_list_idle(m, self);
    xr_mutex_unlock(&m->idle_lock);
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    atomic_thread_fence(memory_order_seq_cst);
    /* A producer that saw no idle runner left its task for a looking one:
     * look again, as a spinner. */
    bool recheck = (multi_claimable(s) && (multi_work_visible(s) || !queue_empty(&self->proc->queue))) ||
        multi_proc_wanted(m);
    if (atomic_load_explicit(&m->entry_quiet, memory_order_seq_cst)) multi_kick_entry(m);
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
    bool woken = multi_unlist_idle(m, self);
    xr_mutex_unlock(&m->idle_lock);
    /* The waker counted this worker as a spinner. */
    self->spinning = woken;
    if (!woken && recheck) {
        self->spinning = true;
        atomic_fetch_add_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
}

/* A worker without a processor parks as a spare until one is free and no
 * returning thread claims it. */
static bool multi_take_proc(XrtScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    while ((!m->free_procs || atomic_load_explicit(&m->free_count, memory_order_relaxed) <=
            atomic_load_explicit(&m->wanted, memory_order_relaxed)) &&
        !atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        ++m->spares;
        if (atomic_load_explicit(&m->entry_quiet, memory_order_seq_cst)) multi_kick_entry(m);
        multi_wait(m, &m->spare, 0);
        --m->spares;
        if (m->spare_wakes) --m->spare_wakes;
    }
    if (!atomic_load_explicit(&m->closing, memory_order_relaxed)) self->proc = multi_acquire_proc(m);
    xrt_multi_unlock(m);
    return self->proc != NULL;
}

static void multi_worker_steps(void *context) {
    XrtScheduler *s = context;
    XrtMultiRuntime *m = s->multi;
    XrtMultiWorker *self = multi_self;
    while (!atomic_load_explicit(&m->closing, memory_order_acquire)) {
        if (!self->proc && !multi_take_proc(s, self)) continue;
        /* A processor runs at least one task for each thread it reaches,
         * then goes to a thread that wants it back. */
        XrtTask *t = multi_claimable(s) ? multi_find(s, self) : NULL;
        if (t) multi_run(s, t);
        if (multi_proc_wanted(m)) {
            xrt_multi_lock(m);
            if (multi_proc_wanted(m)) (void)multi_give_proc(s, self);
            xrt_multi_unlock(m);
            continue;
        }
        if (!t) multi_sleep(s, self);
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
 * through its entry thread, the only thread that may leave the execution. */
static void *multi_worker(void *context) {
    XrtMultiWorker *self = context;
    XrtScheduler *s = self->scheduler;
    XrtMultiRuntime *m = s->multi;
    XrtTaskDispatch dispatch = {.scheduler=s,.driving=true,.worker=true,.idle_frames=&self->frames};
    XR_CHECK(!xrt_task_dispatch, "a worker begins with no active dispatch");
    xrt_task_dispatch = &dispatch;
    multi_self = self;
    /* The thread that started this one holds the lock until its operation
     * is complete; nothing it queued meanwhile is claimed before that. */
    xrt_multi_lock(m);
    xrt_multi_unlock(m);
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_loan_run(&m->loan, &self->frames, &self->metadata, multi_worker_loop,
        multi_worker_escaped, s, &failure);
    xrt_task_dispatch = NULL;
    multi_self = NULL;
    if (self->frames) {
        XR_CHECK(xrt_managed_frame_unwind(self->frames, NULL) == XRT_MANAGED_OK &&
            xrt_managed_root_destroy(&self->frames) == XRT_MANAGED_OK, "a worker retires its own frame chain");
    }
    xrt_native_values_adopt_metadata(m->loan.values, &self->metadata);
    if (!completed) {
        xrt_multi_lock(m);
        if (!m->failed) {
            m->failure = failure;
            m->failed = true;
        } else xrt_execution_failure_drop(&failure);
        if (self->proc && !(atomic_load_explicit(&self->calls, memory_order_acquire) & MULTI_CALL_RETAKEN))
            multi_release_proc(m, self->proc);
        self->proc = NULL;
        if (self->spinning) {
            self->spinning = false;
            atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
        }
        multi_halt_update(s);
        multi_kick_entry(m);
        main_host_offer(s);
        xrt_multi_unlock(m);
    }
    return NULL;
}

static XR_NORET void multi_rethrow(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    XrtExecutionFailure failure = m->failure;
    m->failure = (XrtExecutionFailure){0};
    xrt_multi_unlock(m);
    XR_CHECK(failure.kind, "a failed worker leaves its failure for the entry thread");
    xrt_execution_rethrow_take(&failure);
}

static bool drive_done(const XrtScheduler *s, const XrtTask *until, bool root);
static bool bound_here(const XrtScheduler *s);

/* Under the lock: no processor is held by a running thread other than the
 * caller, no thread waits for one or sits in a foreign call without one, and
 * no task is queued. Timers aside, nothing can happen any more. */
static bool multi_quiet(XrtScheduler *s, const XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    xr_mutex_lock(&m->idle_lock);
    unsigned idle = atomic_load_explicit(&m->idle, memory_order_seq_cst);
    unsigned mine = self && self->proc && !self->idle ? 1u : 0u;
    xr_mutex_unlock(&m->idle_lock);
    unsigned held = m->proc_count - atomic_load_explicit(&m->free_count, memory_order_seq_cst) - idle;
    return held == mine && !atomic_load_explicit(&m->wanted, memory_order_seq_cst) && !m->calls_out &&
        !s->main_first && multi_queues_empty(s);
}

/* Under the lock, on the entry thread: sleeps until a kick, a wake as a
 * spinner, a timer or a change toward stillness. Returns true once the
 * execution is still: nothing runs, waits or is queued or timed, so no
 * wait can complete. A fake clock is advanced instead of slept on. */
static bool multi_entry_sleep(XrtScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    bool listed = self->proc != NULL;
    xr_mutex_lock(&m->idle_lock);
    if (listed) multi_list_idle(m, self);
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
    bool ready = listed && (multi_proc_wanted(m) || (multi_claimable(s) && !s->unobserved &&
        (multi_work_visible(s) || !queue_empty(&self->proc->queue))));
    bool still = false;
    uint64_t timeout = 0;
    if (!ready && multi_quiet(s, self)) {
        if (!xrt_sched_timer_pending(s)) still = true;
        else if (s->timer_clock.read_ns) {
            xrt_sched_timer_step(s, true);
            ready = true;
        }
    }
    if (!still && !ready) timeout = multi_timer_wait_ns(s);
    xrt_multi_unlock(m);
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
    bool woken = multi_unlist_idle(m, self);
    atomic_store_explicit(&m->entry_sleeping, false, memory_order_relaxed);
    xr_mutex_unlock(&m->idle_lock);
    atomic_store_explicit(&m->entry_quiet, false, memory_order_relaxed);
    self->spinning = woken;
    xrt_multi_lock(m);
    return still;
}

/* The root takes back the serial turn it gave up for the drive. */
static void multi_entry_serial(XrtMultiRuntime *m) {
    m->entry_serial = false;
    multi_release_serial(m);
    multi_acquire_serial(m);
}

/* Under the lock: the entry gives its processor to ordinary work. When no
 * thread can take that work it keeps the processor and returns false. */
static bool multi_lend_proc(XrtScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiProc *p = self->proc;
    if (multi_give_proc(s, self) || m->free_procs != p) return true;
    self->proc = multi_acquire_proc(m);
    return false;
}

/* Ordinary work waits while every processor is held by a runner that is
 * not looking for it. */
static bool multi_ordinary_waiting(XrtScheduler *s, const XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    return !atomic_load_explicit(&m->free_count, memory_order_relaxed) &&
        !atomic_load_explicit(&m->idle, memory_order_relaxed) &&
        !atomic_load_explicit(&m->spinning, memory_order_relaxed) &&
        (!queue_empty(&self->proc->queue) || multi_work_visible(s));
}

/* Runs one ordinary task on the entry's processor. Returns with the lock
 * held, as it was entered; false when nothing was found. */
static bool multi_entry_run(XrtScheduler *s, XrtMultiWorker *self) {
    XrtMultiRuntime *m = s->multi;
    xrt_multi_unlock(m);
    XrtTask *t = multi_claimable(s) ? multi_find(s, self) : NULL;
    if (t) multi_run(s, t);
    xrt_multi_lock(m);
    return t != NULL;
}

/* The entry thread drives until its wait completes. Main-domain tasks run
 * only here. The root's continuation lives on this thread's stack, so a
 * task run here holds the root back until it yields, and for good if it
 * blocks on the root. With one processor, while no foreign loop owns the
 * main domain, the entry is a runner like any other, which keeps a root and
 * its partners on one thread. Otherwise it runs ordinary tasks only when no
 * other thread can, and lends its processor while it has nothing of its own
 * to run. A thread returning from a foreign call takes the processor over
 * between steps.
 * Without a target it drains: it returns once nothing is queued, running or
 * timed. A wait that nothing can complete any more returns the same way, and
 * the caller reports it. */
static XrtManagedStatus multi_drive(XrtScheduler *s, XrtTask *until, bool root) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiWorker *self = &m->entry;
    /* Only the entry thread ever records the entry as its runner. */
    if (multi_self != self) {
        XR_CHECK(m->entry_thread == xr_thread_current_id(), "only the entry thread drives its execution");
        multi_self = self;
    }
    if (s->serial_tasks && multi_serial_held) {
        m->entry_serial = true;
        multi_release_serial(m);
    }
    xrt_multi_lock(m);
    XR_CHECK(m->hold.depth == 1, "the entry drives outside every scheduler operation");
    if (until) task_watch(until);
    m->entry_until = until;
    bool lend = false;
    for (;;) {
        atomic_store_explicit(&m->entry_kick, false, m->hold.solo ? memory_order_relaxed : memory_order_seq_cst);
        if (s->fault != XRT_MANAGED_OK || m->failed || drive_done(s, until, root)) break;
        if (s->unobserved && bound_here(s)) break;
        bool runner = m->proc_count == 1 && !s->main_thread;
        /* Solo with one processor, the entry runs its own queue directly
         * while no timer or shared work asks for the full search. */
        if (runner && m->hold.solo && self->proc && !s->main_first && !s->unobserved &&
            (!atomic_load_explicit(&s->timers, memory_order_relaxed) || !xrt_sched_timer_armed(s)) &&
            !atomic_load_explicit(&m->shared, memory_order_relaxed) &&
            multi_claimable(s)) {
            XrtTask *t = queue_get(&self->proc->queue, true);
            if (t) {
                xrt_multi_unlock(m);
                multi_run(s, t);
                xrt_multi_lock(m);
                continue;
            }
        }
        if (self->proc && multi_proc_wanted(m)) {
            (void)multi_give_proc(s, self);
            continue;
        }
        if (s->main_first && !s->unobserved) {
            /* After a main-domain task, ordinary work that no runner can
             * reach gets the processor once before the next one. */
            if (lend && self->proc && multi_ordinary_waiting(s, self) && multi_lend_proc(s, self)) {
                lend = false;
                continue;
            }
            lend = false;
            if (!self->proc && !multi_reclaim_proc(s, self)) break;
            XrtTask *t = claim_ready(&s->main_first, &s->main_last);
            xrt_multi_unlock(m);
            run_one(s, t);
            xrt_multi_lock(m);
            lend = true;
            continue;
        }
        lend = false;
        if (!runner) {
            if (self->proc && !multi_lend_proc(s, self) && !s->unobserved && multi_entry_run(s, self)) continue;
        } else if (!s->unobserved) {
            if (!self->proc && multi_claimable(s) && multi_work_visible(s) &&
                atomic_load_explicit(&m->free_count, memory_order_relaxed) >
                    atomic_load_explicit(&m->wanted, memory_order_relaxed))
                self->proc = multi_acquire_proc(m);
            if (self->proc && multi_entry_run(s, self)) continue;
        }
        if (multi_claimable(s) && xrt_sched_timer_due(s)) {
            xrt_sched_timer_step(s, false);
            continue;
        }
        if (multi_entry_sleep(s, self)) break;
    }
    m->entry_until = NULL;
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    /* Root code runs guest code, so it holds a processor. */
    if (!self->proc) (void)multi_reclaim_proc(s, self);
    XrtManagedStatus status = s->fault;
    bool failed = m->failed && m->failure.kind;
    xrt_multi_unlock(m);
    if (m->entry_serial) multi_entry_serial(m);
    if (failed) multi_rethrow(s);
    return status;
}

/* A failure leaves the drive for the root's landing: the root keeps its
 * processor and its serial turn, and stops watching. */
static void multi_entry_leave(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    XrtMultiWorker *self = &m->entry;
    xrt_multi_lock(m);
    m->entry_until = NULL;
    if (self->spinning) {
        self->spinning = false;
        atomic_fetch_sub_explicit(&m->spinning, 1u, memory_order_seq_cst);
    }
    if (!self->proc && m->hold.depth == 1) (void)multi_reclaim_proc(s, self);
    xrt_multi_unlock(m);
    if (m->entry_serial) multi_entry_serial(m);
}

XR_FUNC unsigned xrt_sched_threads(const XrtScheduler *s) {
    XrtMultiRuntime *m = s ? s->multi : NULL;
    if (!m) return 0;
    xrt_multi_lock(m);
    unsigned threads = m->started - 1u + (m->monitor_started ? 1u : 0u);
    xrt_multi_unlock(m);
    return threads;
}

/* A task that waits only for its timer keeps a finished root's execution
 * alive: every started task runs to its terminal state. */
static bool multi_has_runnable(XrtScheduler *s) {
    return !multi_quiet(s, multi_runner(s)) || xrt_sched_timer_pending(s);
}

/* Retire every worker before the scheduler records they reference. A worker
 * finishes the step it is running; sleeping and spare workers wake to leave. */
static void multi_dispose(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    if (!m) return;
    multi_release_serial(m);
    xrt_multi_lock(m);
    atomic_store_explicit(&m->closing, true, memory_order_seq_cst);
    multi_signal(m, &m->spare, true);
    multi_signal(m, &m->returning, true);
    multi_signal(m, &m->monitor, false);
    xrt_multi_unlock(m);
    xr_mutex_lock(&m->idle_lock);
    for (XrtMultiWorker *w = m->idle_workers; w; w = w->idle_next) xr_cond_signal(&w->wake);
    xr_mutex_unlock(&m->idle_lock);
    if (m->monitor_started)
        XR_CHECK(xr_thread_join(m->monitor_thread, NULL) == 0, "retire the monitor before its execution");
    while (m->workers) {
        XrtMultiWorker *worker = m->workers;
        XR_CHECK(xr_thread_join(worker->thread, NULL) == 0, "retire every worker before its execution");
        m->workers = worker->next;
        xr_cond_destroy(&worker->wake);
        xrt_managed_metadata_free(s->billing, worker, sizeof(*worker));
    }
    XR_CHECK(!m->host, "the foreign host loop uninstalls before execution retirement");
    xrt_execution_failure_drop(&m->failure);
    xr_cond_destroy(&m->entry.wake);
    xr_cond_destroy(&m->report);
    xr_cond_destroy(&m->monitor);
    xr_cond_destroy(&m->returning);
    xr_cond_destroy(&m->spare);
    xr_mutex_destroy(&m->idle_lock);
    xr_mutex_destroy(&m->serial);
    xr_mutex_destroy(&m->events);
    xr_cond_destroy(&m->parked);
    xr_mutex_destroy(&m->park);
    if (multi_self == &m->entry) multi_self = NULL;
    record_caches_drain(s);
    s->multi = NULL;
    xr_free(m->procs);
    xr_free(m);
}

/* ---- foreign calls ------------------------------------------------- */

/* A foreign call keeps its thread and its task, and its serial turn, if
 * any, passes on. A call that may block costs its runner two stores of its
 * own counter; the monitor gives the runner's processor to another thread
 * only once the call has lasted. A call declared to block gives it up at
 * once. Either way the runner takes a processor back before it returns to
 * guest code. A thread that holds no processor of this execution, inside
 * a call or not, runs no guest code of it meanwhile. */
XR_FUNC void xrt_blocking_enter(void *context) {
    XrtBlockingCall *call = context;
    XrtScheduler *s = xrt_execution_tasks();
    if (!s || s->disposing || !s->multi) return;
    XR_CHECK(call && !call->multi, "the host observer supplies a fresh call token");
    XrtMultiRuntime *m = s->multi;
    XrtMultiWorker *self = multi_runner(s);
    call->multi = m;
    call->serial = multi_serial_held;
    multi_release_serial(m);
    if (!self || !self->proc) return;
    call->worker = self;
    atomic_store_explicit(&self->call_source, call->source_id, memory_order_relaxed);
    atomic_store_explicit(&self->call_operation, call->operation ? call->operation : "host call",
        memory_order_release);
    /* A call with nothing else to run needs no monitor yet. */
    if (XR_UNLIKELY(!m->monitor_started) && m->loaned &&
        (!queue_empty(&self->proc->queue) || multi_work_visible(s) || xrt_sched_timer_armed(s))) {
        xrt_multi_lock(m);
        multi_ensure_monitor(s);
        xrt_multi_unlock(m);
    }
    if (call->policy != XRT_BLOCKING_EXTERN_EAGER) {
        uint32_t calls = atomic_load_explicit(&self->calls, memory_order_relaxed);
        XR_DCHECK(!(calls & 1u), "foreign calls on one runner do not nest");
        atomic_store_explicit(&self->calls, calls + 1u, memory_order_release);
        return;
    }
    call->eager = true;
    xrt_multi_lock(m);
    ++m->calls_out;
    (void)multi_give_proc(s, self);
    xrt_multi_unlock(m);
}

XR_FUNC void xrt_blocking_leave(void *context) {
    XrtBlockingCall *call = context;
    XrtMultiRuntime *m = call->multi;
    if (!m) return;
    XrtMultiWorker *self = call->worker;
    bool lost = call->eager;
    if (self) {
        if (!lost) {
            uint32_t calls = atomic_load_explicit(&self->calls, memory_order_relaxed) & ~MULTI_CALL_RETAKEN;
            uint32_t next = (calls + 1u) & ~MULTI_CALL_RETAKEN;
            lost = (atomic_exchange_explicit(&self->calls, next, memory_order_acq_rel) & MULTI_CALL_RETAKEN) != 0;
        }
        atomic_store_explicit(&self->call_operation, NULL, memory_order_release);
    }
    if (XR_UNLIKELY(lost || atomic_load_explicit(&m->terminating, memory_order_acquire))) {
        xrt_multi_lock(m);
        /* The exhaustion report reads the calls in flight; the process ends. */
        while (atomic_load_explicit(&m->terminating, memory_order_acquire)) multi_wait(m, &m->report, 0);
        if (lost) {
            --m->calls_out;
            self->proc = NULL;
            (void)multi_reclaim_proc(self->scheduler, self);
        }
        xrt_multi_unlock(m);
    }
    call->multi = NULL;
    call->worker = NULL;
    call->eager = false;
    if (call->serial) {
        call->serial = false;
        multi_acquire_serial(m);
    }
}

/* ---- the monitor --------------------------------------------------- */

typedef struct XrtBlockingReportRow {
    const char *operation;
    const XrtSourceLocation *location;
} XrtBlockingReportRow;

static int multi_report_order(const void *left, const void *right) {
    const XrtBlockingReportRow *a = left, *b = right;
    int name = strcmp(a->operation, b->operation);
    if (name) return name;
    const XrtSourceLocation *x = a->location, *y = b->location;
    if (!x || !y) return (x != NULL) - (y != NULL);
    size_t length = x->path_length < y->path_length ? x->path_length : y->path_length;
    int path = memcmp(x->path, y->path, length);
    if (path) return path;
    if (x->path_length != y->path_length) return x->path_length < y->path_length ? -1 : 1;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    return (x->column > y->column) - (x->column < y->column);
}

static void multi_report_group(const XrtBlockingReportRow *row, size_t count) {
    char number[64];
    int length = snprintf(number, sizeof(number), "  %zu stopped in ", count);
    if (length > 0 && (size_t)length < sizeof(number)) (void)xrt_io_write(2, number, (size_t)length);
    (void)xrt_io_write(2, row->operation, strlen(row->operation));
    const XrtSourceLocation *source = row->location;
    if (source) {
        (void)xrt_io_write(2, " at ", 4);
        xrt_diagnostic_write_escaped(source->path, source->path_length);
        length = snprintf(number, sizeof(number), ":%" PRIu32 ":%" PRIu32, source->line, source->column);
        if (length > 0 && (size_t)length < sizeof(number)) (void)xrt_io_write(2, number, (size_t)length);
    }
    (void)xrt_io_write(2, "\n", 1);
}
static void count_waiting(XrtScheduler *s, XrtTask *task, void *context) {
    TaskState state = atomic_load_explicit(&task->state, memory_order_relaxed);
    *(size_t *)context += (state == TASK_QUEUED || state == TASK_PARKED) &&
        task != atomic_load_explicit(&s->root_task, memory_order_relaxed);
}

/* Copies the calls in flight and the waiting tasks under the lock, then
 * writes without it: a full stderr pipe must not hold the monitor, which
 * keeps the exit deadline. */
static void *multi_reporter(void *context) {
    XrtScheduler *s = context;
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    size_t capacity = m->started;
    XrtBlockingReportRow *rows = xr_malloc(capacity * sizeof(*rows));
    if (!rows) xr_proc_self_abort(EXIT_FAILURE);
    const XrtSourceMap *map = m->loaned ? &m->loan.map : NULL;
    size_t used = 0;
    for (XrtMultiWorker *w = &m->entry; w; w = w == &m->entry ? m->workers : w->next) {
        const char *operation = atomic_load_explicit(&w->call_operation, memory_order_acquire);
        if (!operation || used == capacity) continue;
        uint32_t source = atomic_load_explicit(&w->call_source, memory_order_relaxed);
        rows[used++] = (XrtBlockingReportRow){.operation=operation,
            .location=map && source && source <= map->count ? &map->locations[source - 1] : NULL};
    }
    size_t waiting = 0;
    live_each(s, count_waiting, &waiting);
    unsigned limit = multi_limit(s);
    xrt_multi_unlock(m);
    char message[224];
    int length = snprintf(message, sizeof(message),
        "[Fatal] E%04d: blocking call thread limit exhausted (%zu blocked, %zu tasks waiting, limit %u)\n",
        XR_ERR_CORO_BLOCKING_EXHAUSTED, used, waiting, limit);
    if (length > 0 && (size_t)length < sizeof(message)) (void)xrt_io_write(2, message, (size_t)length);
    qsort(rows, used, sizeof(*rows), multi_report_order);
    for (size_t first = 0; first < used;) {
        size_t end = first + 1;
        while (end < used && multi_report_order(rows + first, rows + end) == 0) ++end;
        multi_report_group(rows + first, end - first);
        first = end;
    }
    xr_proc_self_abort(EXIT_FAILURE);
}

/* Under the lock: every returning call now stops, a reporter writes the
 * calls in flight, and the process ends by the deadline whatever happens to
 * the report. No embedding entry point selects this policy. */
static XR_NORET void multi_exhausted(XrtScheduler *s) {
    XrtMultiRuntime *m = s->multi;
    atomic_store_explicit(&m->terminating, true, memory_order_seq_cst);
    uint64_t started = xr_time_monotonic_ns();
    xr_thread_t reporter;
    if (xr_thread_create(&reporter, multi_reporter, s)) {
        for (;;) {
            uint64_t now = xr_time_monotonic_ns();
            if (now < started || now - started >= MULTI_REPORT_NS) break;
            multi_wait(m, &m->monitor, MULTI_REPORT_NS - (now - started));
        }
    }
    xr_proc_self_abort(EXIT_FAILURE);
}

/* Under the lock. Queued work that finds no thread for a free processor
 * raises the thread limit once it has stalled long enough; at the maximum
 * it ends the process after the exhaustion delay when the execution asks
 * for that. Returns how soon the monitor must look again, or 0. */
static uint64_t multi_capacity(XrtScheduler *s, bool demand) {
    XrtMultiRuntime *m = s->multi;
    bool starved = demand && m->free_procs && m->spares <= m->spare_wakes &&
        atomic_load_explicit(&m->free_count, memory_order_relaxed) >
            atomic_load_explicit(&m->wanted, memory_order_relaxed) &&
        m->started >= m->proc_count + multi_limit(s);
    if (!starved) {
        m->saturated_since = 0;
        return 0;
    }
    uint64_t now = xr_time_monotonic_ns();
    if (!now) return MULTI_MONITOR_MAX_NS;
    if (!m->saturated_since || now < m->saturated_since) m->saturated_since = now;
    uint64_t elapsed = now - m->saturated_since;
    XrtBlockingLimits limits = multi_limits(s->blocking_limits);
    if (m->limit < limits.maximum) {
        if (elapsed < limits.stalled_ns) return limits.stalled_ns - elapsed;
        unsigned room = limits.maximum - m->limit;
        m->limit += limits.increment < room ? limits.increment : room;
        m->saturated_since = 0;
        while (multi_work_visible(s) && multi_start_proc(s)) {}
        return MULTI_MONITOR_MIN_NS;
    }
    if (!s->exit_on_blocking_exhaustion) return 0;
    if (elapsed >= limits.exhausted_ns) multi_exhausted(s);
    return limits.exhausted_ns - elapsed;
}

/* Gives the processor of each runner stuck in one foreign call since the
 * last sample to another thread, while work or a returning thread waits
 * for it. Returns true while such calls are open and wanted. */
static bool multi_monitor_tick(XrtScheduler *s, uint64_t *hint, bool *any_open) {
    XrtMultiRuntime *m = s->multi;
    bool halted = m->failed || multi_halted(s);
    bool busy = !atomic_load_explicit(&m->idle, memory_order_relaxed) &&
        !atomic_load_explicit(&m->spinning, memory_order_relaxed);
    bool wanted = multi_proc_wanted(m);
    bool visible = !halted && (multi_work_visible(s) || xrt_sched_timer_armed(s));
    bool calling = false;
    *any_open = false;
    unsigned retaken = 0;
    for (XrtMultiWorker *w = &m->entry; w; w = w == &m->entry ? m->workers : w->next) {
        uint32_t calls = atomic_load_explicit(&w->calls, memory_order_acquire);
        bool open = (calls & 1u) && !(calls & MULTI_CALL_RETAKEN);
        bool demand = open && (wanted || (busy && (visible || (!halted && !queue_empty(&w->proc->queue)))));
        if (demand && calls == w->seen &&
            atomic_compare_exchange_strong_explicit(&w->calls, &calls, calls | MULTI_CALL_RETAKEN,
                memory_order_acq_rel, memory_order_relaxed)) {
            multi_release_proc(m, w->proc);
            ++m->calls_out;
            ++retaken;
            calls |= MULTI_CALL_RETAKEN;
            demand = false;
        }
        calling = calling || demand;
        *any_open = *any_open || (open && !(calls & MULTI_CALL_RETAKEN));
        w->seen = calls;
    }
    while (retaken-- && multi_start_proc(s)) {}
    *hint = multi_capacity(s, busy && visible);
    return calling;
}

static void *multi_monitor(void *context) {
    XrtScheduler *s = context;
    XrtMultiRuntime *m = s->multi;
    xrt_multi_lock(m);
    while (!atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        uint64_t hint = 0;
        bool open = false;
        bool hot = multi_monitor_tick(s, &hint, &open);
        uint64_t sleep = m->monitor_sleep_ns;
        m->monitor_sleep_ns = hot ? MULTI_MONITOR_MIN_NS :
            sleep >= MULTI_MONITOR_MAX_NS / 2 ? MULTI_MONITOR_MAX_NS : sleep * 2;
        uint64_t wait = hint && hint < m->monitor_sleep_ns ? hint : m->monitor_sleep_ns;
        atomic_store_explicit(&m->monitor_sleep, (wait > 4 * MULTI_MONITOR_MIN_NS ? MULTI_MONITOR_DEEP : 0u) |
            (open ? MULTI_MONITOR_CALLS : 0u), memory_order_relaxed);
        multi_wait(m, &m->monitor, wait);
    }
    xrt_multi_unlock(m);
    return NULL;
}
