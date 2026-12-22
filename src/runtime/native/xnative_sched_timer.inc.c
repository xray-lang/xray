/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_sched_timer.inc.c - Each processor's timer wheel
 *
 * KEY CONCEPT:
 *   A processor owns a hierarchical wheel of three 1024-slot levels with a
 *   1 ms tick, made when its first timer is armed. A timer joins the wheel
 *   of the processor its arming thread holds, so arming and cancelling take
 *   only that wheel's spin lock. Any runner may run a wheel that has fallen
 *   due: its holder at its scheduling points, an idle runner for every
 *   processor, and a pinned thread, while its task waits, for its own. A run unlinks due entries under the wheel lock and notifies
 *   them once it has let the lock go. An entry armed under the scheduler
 *   lock is notified under it, so its owner, which frees it under that
 *   lock, never frees it between the unlink and the notification. An entry
 *   armed without it only wakes its waiter, as its last touch.
 */

#include <limits.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif

enum { TIMER_LEVELS = 3, TIMER_WIDTH = 1024, TIMER_WORDS = TIMER_WIDTH / 64, TIMER_BUDGET = 128 };
#define TIMER_TICK_NS UINT64_C(1000000)

struct XrtTimerWheel {
    xr_lock_t guard;
    /* Written under the lock, read anywhere: the entries linked, the
     * earliest tick at which the wheel needs a run, which may come early
     * but never late, and the latest clock reading it accepted. */
    _Atomic(unsigned) count;
    _Atomic(uint64_t) due, last_ns;
    uint64_t cursor;
    int draining;
    uint64_t occupied[TIMER_LEVELS][TIMER_WORDS], groups[TIMER_LEVELS];
    XrtTimerEntry *slots[TIMER_LEVELS * TIMER_WIDTH];
};

static unsigned timer_first_bit(uint64_t bits) {
#ifdef _MSC_VER
    unsigned long bit;
    if (_BitScanForward(&bit, (unsigned long)(uint32_t)bits)) return (unsigned)bit;
    (void)_BitScanForward(&bit, (unsigned long)(uint32_t)(bits >> 32));
    return 32u + (unsigned)bit;
#else
    return (unsigned)__builtin_ctzll(bits);
#endif
}

static unsigned wheel_first_slot(const XrtTimerWheel *w, unsigned level, unsigned start) {
    unsigned word = start / 64;
    uint64_t here = w->occupied[level][word] & (UINT64_MAX << (start % 64));
    if (here) return word * 64 + timer_first_bit(here);
    uint64_t groups = w->groups[level];
    if (!groups) return TIMER_WIDTH;
    uint64_t after = groups & (UINT64_MAX << (word + 1));
    word = timer_first_bit(after ? after : groups);
    return word * 64 + timer_first_bit(w->occupied[level][word]);
}

/* The next tick at which a slot of some level is reached, or the cursor
 * while a transition is half drained. */
static uint64_t wheel_next_tick(const XrtTimerWheel *w) {
    if (w->draining >= 0) return w->cursor;
    uint64_t best = UINT64_MAX;
    for (unsigned level = 0; level < TIMER_LEVELS; ++level) {
        unsigned shift = 10 * level;
        uint64_t start = (w->cursor >> shift) + 1;
        unsigned first = (unsigned)(start % TIMER_WIDTH);
        unsigned slot = wheel_first_slot(w, level, first);
        if (slot != TIMER_WIDTH) {
            uint64_t tick = (start + (slot + TIMER_WIDTH - first) % TIMER_WIDTH) << shift;
            if (tick < best) best = tick;
        }
    }
    return best;
}

static void wheel_publish(XrtTimerWheel *w) {
    unsigned count = atomic_load_explicit(&w->count, memory_order_relaxed);
    atomic_store_explicit(&w->due, count ? wheel_next_tick(w) : UINT64_MAX, memory_order_release);
}

static void wheel_insert(XrtTimerWheel *w, XrtTimerEntry *entry) {
    uint64_t tick = entry->deadline_ms, delta = tick - w->cursor;
    unsigned level = delta < TIMER_WIDTH ? 0 : delta < TIMER_WIDTH * TIMER_WIDTH ? 1 : 2;
    /* An owner may have been away longer than an entire wheel revolution.
     * Revisit far-future records before wrap; never reinsert into a bucket
     * currently being drained at the same tick. */
    if (delta >= UINT64_C(1) << 30) tick = w->cursor + (UINT64_C(1) << 30) - TIMER_WIDTH * TIMER_WIDTH;
    unsigned slot = (unsigned)((tick >> (level * 10)) % TIMER_WIDTH);
    unsigned bucket = level * TIMER_WIDTH + slot;
    XrtTimerEntry *head = w->slots[bucket];
    if (!head) {
        w->occupied[level][slot / 64] |= UINT64_C(1) << (slot % 64);
        w->groups[level] |= UINT64_C(1) << (slot / 64);
    } else head->previous = entry;
    entry->previous = NULL;
    entry->next = head;
    entry->bucket = bucket;
    w->slots[bucket] = entry;
}

static void wheel_unlink(XrtTimerWheel *w, XrtTimerEntry *entry) {
    unsigned bucket = entry->bucket;
    if (entry->previous) entry->previous->next = entry->next;
    else w->slots[bucket] = entry->next;
    if (entry->next) entry->next->previous = entry->previous;
    entry->previous = entry->next = NULL;
    if (!w->slots[bucket]) {
        unsigned level = bucket / TIMER_WIDTH, slot = bucket % TIMER_WIDTH;
        uint64_t *word = &w->occupied[level][slot / 64];
        *word &= ~(UINT64_C(1) << (slot % 64));
        if (!*word) w->groups[level] &= ~(UINT64_C(1) << (slot / 64));
    }
}

/* Under the wheel lock: unlinks the entry for delivery and chains it. */
static void wheel_take(XrtTimerWheel *w, XrtTimerEntry *entry, XrtTimerEntry ***tail) {
    wheel_unlink(w, entry);
    atomic_store_explicit(&w->count, atomic_load_explicit(&w->count, memory_order_relaxed) - 1u, memory_order_relaxed);
    atomic_store_explicit(&entry->wheel, NULL, memory_order_relaxed);
    **tail = entry;
    *tail = &entry->next;
}

/* Notifies a chain taken from a wheel whose lock is no longer held. A
 * notification may free its entry or arm it again, so the chain moves on
 * before it runs. */
static void timer_deliver(XrtTimerEntry *chain, XrtTimerEvent event) {
    while (chain) {
        XrtTimerEntry *entry = chain;
        chain = entry->next;
        XrtTimerNotify notify = entry->notify;
        void *context = entry->context;
        entry->next = NULL;
        entry->notify = NULL;
        entry->context = NULL;
        notify(context, event);
    }
}

static uint64_t timer_clock_read(const XrtScheduler *s) {
    return s->timer_clock.read_ns ? s->timer_clock.read_ns(s->timer_clock.context) : xr_time_monotonic_ns();
}
static bool timer_good_time(uint64_t now, uint64_t previous) {
    return now && now <= INT64_MAX && now >= previous;
}

/* Walks the wheels that exist, from a zeroed walk: those of the base and
 * overflow processors, then those of the dedicated ones. */
typedef struct TimerWalk {
    unsigned at;
    bool listed;
    XrtProc *dedicated;
} TimerWalk;
static XR_AINLINE XrtTimerWheel *timer_wheel_next(const XrtScheduler *s, TimerWalk *walk) {
    const XrtSchedCore *m = s->core;
    while (walk->at < m->proc_total) {
        XrtTimerWheel *w = atomic_load_explicit(&m->wheels[walk->at++], memory_order_acquire);
        if (w) return w;
    }
    if (!walk->listed) {
        walk->listed = true;
        walk->dedicated = atomic_load_explicit(&m->dedicated, memory_order_acquire);
    }
    while (walk->dedicated) {
        XrtTimerWheel *w = atomic_load_explicit(&walk->dedicated->wheel, memory_order_acquire);
        walk->dedicated = walk->dedicated->next_dedicated;
        if (w) return w;
    }
    return NULL;
}

/* The wheel of the processor this thread holds, or of processor 0 for a
 * thread that holds none or is inside a foreign call. Made on first use;
 * two threads that make it at once keep the first. */
static XrtManagedStatus timer_wheel(XrtScheduler *s, XrtTimerWheel **out) {
    XrtSchedCore *m = s->core;
    XrtRunner *self = sched_runner(s);
    XrtProc *p = self ? self->proc : NULL;
    if (!p || (atomic_load_explicit(&self->calls, memory_order_relaxed) & 1u)) p = &m->procs[0];
    XrtTimerWheel *_Atomic *slot = p->dedicated ? &p->wheel : &m->wheels[p - m->procs];
    XrtTimerWheel *w = atomic_load_explicit(slot, memory_order_acquire);
    if (XR_LIKELY(w)) {
        *out = w;
        return XRT_MANAGED_OK;
    }
    XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
    void *block = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(s->billing, sizeof(XrtTimerWheel), &block);
    if (status != XRT_MANAGED_OK) return status;
    w = block;
    memset(w, 0, sizeof(*w));
    xr_lock_init(&w->guard);
    atomic_init(&w->count, 0u);
    atomic_init(&w->due, UINT64_MAX);
    atomic_init(&w->last_ns, 0);
    w->draining = -1;
    XrtTimerWheel *expected = NULL;
    if (!atomic_compare_exchange_strong_explicit(slot, &expected, w, memory_order_acq_rel,
            memory_order_acquire)) {
        xrt_managed_metadata_free(s->billing, w, sizeof(*w));
        w = expected;
    }
    *out = w;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_sched_timer_clock(XrtScheduler *s, XrtTimerClock clock) {
    XRT_PROVEN(s && s->core && !s->disposing && clock.read_ns && clock.sleep_ns,
        "a timer clock is installed on a live scheduler");
    TimerWalk walk = {0};
    XRT_PROVEN(!timer_wheel_next(s, &walk), "a timer clock is installed before any timer is armed");
    s->timer_clock = clock;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus timer_arm(XrtScheduler *s, XrtTimerEntry *entry, int64_t ms, XrtTimerNotify notify,
    void *context, uint64_t *generation, bool locked) {
    XRT_PROVEN(s && !s->disposing && s->values && entry && !atomic_load_explicit(&entry->wheel, memory_order_relaxed) &&
        notify && generation, "a timer arms an idle entry on a live scheduler");
    ms = xrt_timer_delay(ms);
    if (entry->generation == UINT64_MAX) return XRT_MANAGED_LIMIT;
    if (!ms) {
        *generation = ++entry->generation;
        notify(context, XRT_TIMER_DUE);
        return XRT_MANAGED_OK;
    }
    XrtTimerWheel *w = NULL;
    XrtManagedStatus status = timer_wheel(s, &w);
    if (status != XRT_MANAGED_OK) return status;
    /* Read under the lock, after every reading the wheel accepted, so two
     * threads that arm at once never see the clock step back. */
    xr_lock_acquire(&w->guard);
    uint64_t now = timer_clock_read(s);
    unsigned count = atomic_load_explicit(&w->count, memory_order_relaxed);
    if (!timer_good_time(now, atomic_load_explicit(&w->last_ns, memory_order_relaxed))) {
        xr_lock_release(&w->guard);
        *generation = ++entry->generation;
        notify(context, XRT_TIMER_CLOCK_FAILED);
        return XRT_MANAGED_OK;
    }
    if (count == UINT_MAX) {
        xr_lock_release(&w->guard);
        return XRT_MANAGED_LIMIT;
    }
    if (!count) {
        w->draining = -1;
        w->cursor = now / TIMER_TICK_NS;
    }
    atomic_store_explicit(&w->last_ns, now, memory_order_relaxed);
    uint64_t deadline = now + (uint64_t)ms * TIMER_TICK_NS;
    entry->deadline_ms = deadline / TIMER_TICK_NS + (deadline % TIMER_TICK_NS != 0);
    entry->notify = notify;
    entry->context = context;
    entry->locked = locked;
    *generation = ++entry->generation;
    wheel_insert(w, entry);
    atomic_store_explicit(&w->count, count + 1u, memory_order_relaxed);
    atomic_store_explicit(&entry->wheel, w, memory_order_release);
    wheel_publish(w);
    xr_lock_release(&w->guard);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_sched_timer_arm(XrtScheduler *s, XrtTimerEntry *entry, int64_t ms,
    XrtTimerNotify notify, void *context, uint64_t *generation) {
    XR_DCHECK(!s || xrt_sched_lock_depth(s), "a locked timer is armed under the scheduler lock");
    return timer_arm(s, entry, ms, notify, context, generation, true);
}

XR_FUNC XrtManagedStatus xrt_sched_timer_arm_wake(XrtScheduler *s, XrtTimerEntry *entry, int64_t ms,
    XrtTimerNotify notify, void *context, uint64_t *generation) {
    return timer_arm(s, entry, ms, notify, context, generation, false);
}

XR_FUNC bool xrt_sched_timer_cancel(XrtTimerEntry *entry, uint64_t generation) {
    XrtTimerWheel *w = entry ? atomic_load_explicit(&entry->wheel, memory_order_acquire) : NULL;
    if (!w) return false;
    xr_lock_acquire(&w->guard);
    bool linked = atomic_load_explicit(&entry->wheel, memory_order_relaxed) == w && entry->generation == generation;
    if (linked) {
        wheel_unlink(w, entry);
        unsigned count = atomic_load_explicit(&w->count, memory_order_relaxed) - 1u;
        atomic_store_explicit(&w->count, count, memory_order_relaxed);
        atomic_store_explicit(&entry->wheel, NULL, memory_order_relaxed);
        entry->notify = NULL;
        entry->context = NULL;
        /* A cancelled entry leaves the published due tick early at worst. */
        if (!count) atomic_store_explicit(&w->due, UINT64_MAX, memory_order_relaxed);
    }
    xr_lock_release(&w->guard);
    return linked;
}

XR_FUNC void xrt_sched_timer_refresh(XrtScheduler *s, XrtTimerEntry *entry) {
    if (!s || !entry) return;
    XrtTimerWheel *w = atomic_load_explicit(&entry->wheel, memory_order_acquire);
    if (!w) return;
    XrtTimerEntry *chain = NULL, **tail = &chain;
    XrtTimerEvent event = XRT_TIMER_DUE;
    xr_lock_acquire(&w->guard);
    if (atomic_load_explicit(&entry->wheel, memory_order_relaxed) == w) {
        uint64_t now = timer_clock_read(s);
        if (!timer_good_time(now, atomic_load_explicit(&w->last_ns, memory_order_relaxed))) {
            event = XRT_TIMER_CLOCK_FAILED;
            wheel_take(w, entry, &tail);
        } else {
            atomic_store_explicit(&w->last_ns, now, memory_order_relaxed);
            if (entry->deadline_ms <= now / TIMER_TICK_NS) wheel_take(w, entry, &tail);
        }
        wheel_publish(w);
    }
    xr_lock_release(&w->guard);
    timer_deliver(chain, event);
}

/* Under the wheel lock: moves the cursor up to tick, cascading entries
 * down the levels and taking the due ones, at most TIMER_BUDGET of them.
 * Without the scheduler lock a run stops in front of an entry that needs
 * it. */
static void wheel_advance(XrtTimerWheel *w, uint64_t tick, XrtTimerEntry ***tail, bool scheduler_held,
    bool *needs_lock) {
    unsigned budget = TIMER_BUDGET;
    while (atomic_load_explicit(&w->count, memory_order_relaxed) && budget) {
        if (w->draining < 0) {
            uint64_t next = wheel_next_tick(w);
            if (next > tick) {
                w->cursor = tick;
                return;
            }
            w->cursor = next;
            w->draining = TIMER_LEVELS - 1;
        }
        unsigned level = (unsigned)w->draining, shift = 10 * level;
        if (w->cursor % (UINT64_C(1) << shift) == 0) {
            unsigned bucket = level * TIMER_WIDTH + (unsigned)((w->cursor >> shift) % TIMER_WIDTH);
            while (w->slots[bucket] && budget) {
                --budget;
                XrtTimerEntry *entry = w->slots[bucket];
                if (entry->deadline_ms > w->cursor) {
                    wheel_unlink(w, entry);
                    wheel_insert(w, entry);
                } else if (entry->locked && !scheduler_held) {
                    *needs_lock = true;
                    return;
                } else wheel_take(w, entry, tail);
            }
            if (!budget) return;
        }
        --w->draining;
    }
}

/* Under the wheel lock: every entry goes, for a clock that failed or a
 * scheduler that shuts down. */
static void wheel_take_all(XrtTimerWheel *w, XrtTimerEntry ***tail) {
    for (unsigned bucket = 0; bucket < TIMER_WIDTH * TIMER_LEVELS; ++bucket)
        while (w->slots[bucket]) wheel_take(w, w->slots[bucket], tail);
    w->draining = -1;
}

/* Runs one wheel at the clock read under its lock, for one budget; a wheel
 * left behind stays due for the next run. A failed clock, or one the caller
 * saw stand still across an idle sleep, fails every entry. The scheduler
 * lock is taken only when an entry that needs it falls due. Tells whether
 * it notified any entry. */
static bool wheel_run(XrtScheduler *s, XrtTimerWheel *w, bool clock_failed) {
    bool held = xrt_sched_lock_depth(s) != 0, taken = false, notified = false;
    for (;;) {
        XrtTimerEntry *chain = NULL, **tail = &chain;
        XrtTimerEvent event = XRT_TIMER_DUE;
        bool needs_lock = false;
        xr_lock_acquire(&w->guard);
        uint64_t now = timer_clock_read(s);
        if (clock_failed || !timer_good_time(now, atomic_load_explicit(&w->last_ns, memory_order_relaxed))) {
            if (held || taken) {
                event = XRT_TIMER_CLOCK_FAILED;
                wheel_take_all(w, &tail);
            } else needs_lock = atomic_load_explicit(&w->count, memory_order_relaxed) != 0;
        } else {
            atomic_store_explicit(&w->last_ns, now, memory_order_relaxed);
            wheel_advance(w, now / TIMER_TICK_NS, &tail, held || taken, &needs_lock);
        }
        wheel_publish(w);
        xr_lock_release(&w->guard);
        notified |= chain != NULL;
        timer_deliver(chain, event);
        if (!needs_lock || held || taken) break;
        xrt_sched_lock(s);
        taken = true;
    }
    if (taken) xrt_sched_unlock(s);
    return notified;
}

XR_FUNC bool xrt_sched_timer_pending(const XrtScheduler *s) {
    if (!s || !s->core) return false;
    TimerWalk walk = {0};
    for (const XrtTimerWheel *w; (w = timer_wheel_next(s, &walk));)
        if (atomic_load_explicit(&w->count, memory_order_relaxed)) return true;
    return false;
}

static bool wheel_due(const XrtTimerWheel *w, uint64_t now) {
    return atomic_load_explicit(&w->count, memory_order_relaxed) &&
        (!timer_good_time(now, atomic_load_explicit(&w->last_ns, memory_order_relaxed)) ||
         atomic_load_explicit(&w->due, memory_order_acquire) <= now / TIMER_TICK_NS);
}

XR_FUNC bool xrt_sched_timer_run(XrtScheduler *s) {
    if (!xrt_sched_timer_pending(s)) return false;
    uint64_t now = timer_clock_read(s);
    bool notified = false;
    TimerWalk walk = {0};
    for (XrtTimerWheel *w; (w = timer_wheel_next(s, &walk));)
        if (wheel_due(w, now)) notified |= wheel_run(s, w, false);
    return notified;
}

XR_FUNC uint64_t xrt_sched_timer_next_system_wake(const XrtScheduler *s, uint64_t now) {
    if (!xrt_sched_timer_pending(s) || s->timer_clock.read_ns) return 0;
    uint64_t best = UINT64_MAX;
    TimerWalk walk = {0};
    for (const XrtTimerWheel *w; (w = timer_wheel_next(s, &walk));) {
        if (!atomic_load_explicit(&w->count, memory_order_relaxed)) continue;
        if (!timer_good_time(now, atomic_load_explicit(&w->last_ns, memory_order_relaxed))) return 0;
        uint64_t due = atomic_load_explicit(&w->due, memory_order_acquire);
        if (due < best) best = due;
    }
    return best <= UINT64_MAX / TIMER_TICK_NS ? best * TIMER_TICK_NS : 0;
}

XR_FUNC void xrt_sched_timer_step(XrtScheduler *s, bool idle) {
    if (!xrt_sched_timer_pending(s)) return;
    uint64_t now = timer_clock_read(s);
    bool failed = false;
    if (idle) {
        uint64_t next = UINT64_MAX;
        TimerWalk walk = {0};
        for (const XrtTimerWheel *w; (w = timer_wheel_next(s, &walk));) {
            if (!atomic_load_explicit(&w->count, memory_order_relaxed)) continue;
            uint64_t due = atomic_load_explicit(&w->due, memory_order_acquire);
            if (due < next) next = due;
        }
        if (next != UINT64_MAX && next > now / TIMER_TICK_NS && next <= UINT64_MAX / TIMER_TICK_NS) {
            uint64_t delay = next * TIMER_TICK_NS - now;
            if (s->timer_clock.sleep_ns) s->timer_clock.sleep_ns(s->timer_clock.context, delay);
            else xr_time_sleep_ns(delay);
            uint64_t later = timer_clock_read(s);
            failed = !timer_good_time(later, now) || later == now;
        }
    }
    TimerWalk walk = {0};
    for (XrtTimerWheel *w; (w = timer_wheel_next(s, &walk));)
        if (atomic_load_explicit(&w->count, memory_order_relaxed)) (void)wheel_run(s, w, failed);
}

/* On a pinned runner's thread between its steps: runs the wheel of its
 * dedicated processor if it is due, and tells how long the thread may sleep
 * before the wheel needs it again, 0 for as long as nothing wakes it. The
 * timers of the other processors are not its concern. A fake clock has no
 * system wake; the entry advances it. */
static uint64_t sched_dedicated_wait_ns(XrtScheduler *s, const XrtProc *p) {
    XrtTimerWheel *w = atomic_load_explicit(&p->wheel, memory_order_acquire);
    if (!w || !atomic_load_explicit(&w->count, memory_order_relaxed) || s->timer_clock.read_ns ||
        !sched_claimable(s)) return 0;
    uint64_t now = xr_time_monotonic_ns();
    if (wheel_due(w, now)) (void)wheel_run(s, w, false);
    if (!atomic_load_explicit(&w->count, memory_order_relaxed)) return 0;
    uint64_t due = atomic_load_explicit(&w->due, memory_order_acquire);
    if (due > UINT64_MAX / TIMER_TICK_NS || !now) return SCHED_TIMER_POLL_NS;
    return due * TIMER_TICK_NS > now ? due * TIMER_TICK_NS - now : 1;
}

/* Every runner has left: each entry hears of the shutdown and each wheel
 * goes back to the budget. */
static void timer_wheel_dispose(XrtScheduler *s, XrtTimerWheel *_Atomic *slot) {
    XrtTimerWheel *w = atomic_load_explicit(slot, memory_order_acquire);
    if (!w) return;
    XrtTimerEntry *chain = NULL, **tail = &chain;
    xr_lock_acquire(&w->guard);
    wheel_take_all(w, &tail);
    wheel_publish(w);
    xr_lock_release(&w->guard);
    timer_deliver(chain, XRT_TIMER_SHUTDOWN);
    atomic_store_explicit(slot, NULL, memory_order_relaxed);
    xrt_managed_metadata_free(s->billing, w, sizeof(*w));
}

XR_FUNC void xrt_sched_timer_dispose(XrtScheduler *s) {
    if (!s || !s->core) return;
    XrtSchedCore *m = s->core;
    for (unsigned at = 0; at < m->proc_total; ++at) timer_wheel_dispose(s, &m->wheels[at]);
    for (XrtProc *p = atomic_load_explicit(&m->dedicated, memory_order_acquire); p; p = p->next_dedicated)
        timer_wheel_dispose(s, &p->wheel);
}
