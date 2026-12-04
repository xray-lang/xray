/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_timer.h"
#include "xnative_task.h"
#include "os/os_time.h"
#include <limits.h>
#include <string.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif

enum { LEVELS = 3, WIDTH = 1024, WORDS = WIDTH / 64, ADVANCE_BUDGET = 128 };
#define TICK_NS UINT64_C(1000000)

struct XrtTimerWheel {
    XrtTimerEntry *slots[LEVELS * WIDTH];
    uint64_t occupied[LEVELS][WORDS], groups[LEVELS];
    uint64_t cursor, last_ns;
    /* Changed under the scheduler lock; xrt_single_timer_armed reads it
     * without. */
    _Atomic(unsigned) count;
    int draining;
};

static unsigned first_bit(uint64_t bits) {
#ifdef _MSC_VER
    unsigned long bit;
    if (_BitScanForward(&bit, (unsigned long)(uint32_t)bits)) return (unsigned)bit;
    (void)_BitScanForward(&bit, (unsigned long)(uint32_t)(bits >> 32));
    return 32u + (unsigned)bit;
#else
    return (unsigned)__builtin_ctzll(bits);
#endif
}

static unsigned first_slot(const XrtTimerWheel *wheel, unsigned level, unsigned start) {
    unsigned word = start / 64;
    uint64_t here = wheel->occupied[level][word] & (UINT64_MAX << (start % 64));
    if (here) return word * 64 + first_bit(here);
    uint64_t groups = wheel->groups[level];
    if (!groups) return WIDTH;
    uint64_t after = groups & (UINT64_MAX << (word + 1));
    word = first_bit(after ? after : groups);
    return word * 64 + first_bit(wheel->occupied[level][word]);
}
static uint64_t next_tick(const XrtTimerWheel *wheel) {
    if (wheel->draining >= 0) return wheel->cursor;
    uint64_t best = UINT64_MAX;
    for (unsigned level = 0; level < LEVELS; ++level) {
        unsigned shift = 10 * level;
        uint64_t start = (wheel->cursor >> shift) + 1;
        unsigned first = (unsigned)(start % WIDTH);
        unsigned slot = first_slot(wheel, level, first);
        if (slot != WIDTH) {
            uint64_t tick = (start + (slot + WIDTH - first) % WIDTH) << shift;
            if (tick < best) best = tick;
        }
    }
    return best;
}
static void insert(XrtTimerWheel *wheel, XrtTimerEntry *entry) {
    uint64_t tick = entry->deadline_ms, delta = tick - wheel->cursor;
    unsigned level = delta < WIDTH ? 0 : delta < WIDTH * WIDTH ? 1 : 2;
    /* An owner may have been away longer than an entire wheel revolution.
     * Revisit far-future records before wrap; never reinsert into a bucket
     * currently being drained at the same tick. */
    if (delta >= UINT64_C(1) << 30) tick = wheel->cursor + (UINT64_C(1) << 30) - WIDTH * WIDTH;
    unsigned slot = (unsigned)((tick >> (level * 10)) % WIDTH);
    unsigned bucket = level * WIDTH + slot;
    XrtTimerEntry *head = wheel->slots[bucket];
    if (!head) {
        wheel->occupied[level][slot / 64] |= UINT64_C(1) << (slot % 64);
        wheel->groups[level] |= UINT64_C(1) << (slot / 64);
    } else head->previous = entry;
    entry->previous = NULL; entry->next = head; entry->bucket = bucket;
    wheel->slots[bucket] = entry;
}

static void unlink_entry(XrtTimerWheel *wheel, XrtTimerEntry *entry) {
    unsigned bucket = entry->bucket;
    if (entry->previous) entry->previous->next = entry->next; else wheel->slots[bucket] = entry->next;
    if (entry->next) entry->next->previous = entry->previous;
    entry->previous = entry->next = NULL;
    if (!wheel->slots[bucket]) {
        unsigned level = bucket / WIDTH, slot = bucket % WIDTH;
        uint64_t *word = &wheel->occupied[level][slot / 64];
        *word &= ~(UINT64_C(1) << (slot % 64));
        if (!*word) wheel->groups[level] &= ~(UINT64_C(1) << (slot / 64));
    }
}

static void deliver(XrtTimerWheel *wheel, XrtTimerEntry *entry, XrtTimerEvent event) {
    unlink_entry(wheel, entry); --wheel->count;
    XrtTimerNotify notify = entry->notify;
    void *context = entry->context;
    entry->wheel = NULL; entry->notify = NULL; entry->context = NULL;
    notify(context, event);
}

static uint64_t clock_read(XrtSingleScheduler *s) {
    return s->timer_clock.read_ns ? s->timer_clock.read_ns(s->timer_clock.context) : xr_time_monotonic_ns();
}
static bool good_time(uint64_t now, uint64_t previous) {
    return now && now <= INT64_MAX && now >= previous;
}

XR_FUNC XrtManagedStatus xrt_single_timer_clock(XrtSingleScheduler *s, XrtTimerClock clock) {
    if (!s || s->timers || s->disposing || !clock.read_ns || !clock.sleep_ns) return XRT_MANAGED_ARGUMENT;
    s->timer_clock = clock;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_single_timer_arm(XrtSingleScheduler *s, XrtTimerEntry *entry,
    int64_t ms, XrtTimerNotify notify, void *context, uint64_t *generation) {
    if (!s || s->disposing || !s->values || !entry || entry->wheel || !notify || !generation)
        return XRT_MANAGED_ARGUMENT;
    if (ms < 0 || ms > XRT_TIMER_MAX_DELAY_MS) return XRT_MANAGED_BOUNDS;
    if (entry->generation == UINT64_MAX) return XRT_MANAGED_LIMIT;
    XrtTimerWheel *wheel = s->timers;
    uint64_t now = ms ? clock_read(s) : 0;
    if (!ms || !good_time(now, wheel ? wheel->last_ns : 0)) {
        *generation = ++entry->generation;
        notify(context, ms ? XRT_TIMER_CLOCK_FAILED : XRT_TIMER_DUE);
        return XRT_MANAGED_OK;
    }
    if (!wheel) {
        XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
        void *block = NULL;
        if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(s->billing, sizeof(*wheel), &block);
        if (status != XRT_MANAGED_OK) return status;
        wheel = block;
        memset(wheel, 0, sizeof(*wheel));
        s->timers = wheel;
    }
    if (wheel->count == UINT_MAX) return XRT_MANAGED_LIMIT;
    if (!wheel->count) { wheel->draining = -1; wheel->cursor = now / TICK_NS; }
    wheel->last_ns = now;
    uint64_t deadline = now + (uint64_t)ms * TICK_NS;
    entry->deadline_ms = deadline / TICK_NS + (deadline % TICK_NS != 0);
    entry->wheel = wheel; entry->notify = notify; entry->context = context;
    *generation = ++entry->generation;
    insert(wheel, entry); ++wheel->count;
    return XRT_MANAGED_OK;
}
XR_FUNC void xrt_single_timer_refresh(XrtSingleScheduler *s, XrtTimerEntry *entry) {
    if (!s || !entry || !entry->wheel || entry->wheel != s->timers) return;
    XrtTimerWheel *wheel = entry->wheel;
    uint64_t now = clock_read(s);
    if (!good_time(now, wheel->last_ns)) {
        deliver(wheel, entry, XRT_TIMER_CLOCK_FAILED);
    } else {
        wheel->last_ns = now;
        if (entry->deadline_ms <= now / TICK_NS) deliver(wheel, entry, XRT_TIMER_DUE);
    }
}

XR_FUNC bool xrt_single_timer_cancel(XrtTimerEntry *entry, uint64_t generation) {
    if (!entry || !entry->wheel || entry->generation != generation) return false;
    XrtTimerWheel *wheel = entry->wheel;
    unlink_entry(wheel, entry); --wheel->count;
    entry->wheel = NULL; entry->notify = NULL; entry->context = NULL;
    return true;
}
XR_FUNC bool xrt_single_timer_pending(const XrtSingleScheduler *s) {
    return s && s->timers && s->timers->count;
}

XR_FUNC bool xrt_single_timer_armed(const XrtSingleScheduler *s) {
    const XrtTimerWheel *wheel = atomic_load_explicit(&s->timers, memory_order_acquire);
    return wheel && atomic_load_explicit(&wheel->count, memory_order_relaxed);
}

XR_FUNC uint64_t xrt_single_timer_next_system_wake(const XrtSingleScheduler *s, uint64_t now) {
    if (!xrt_single_timer_pending(s) || s->timer_clock.read_ns || !good_time(now,s->timers->last_ns))
        return 0;
    uint64_t tick = next_tick(s->timers);
    return tick <= UINT64_MAX / TICK_NS ? tick * TICK_NS : 0;
}

XR_FUNC bool xrt_single_timer_due(XrtSingleScheduler *s) {
    if (!xrt_single_timer_pending(s)) return false;
    const XrtTimerWheel *wheel = s->timers;
    uint64_t now = clock_read(s);
    if (!good_time(now,wheel->last_ns)) return true;
    uint64_t tick = now/TICK_NS;
    if (wheel->draining < 0 && next_tick(wheel) > tick) return false;
    /* A coarse wheel transition can precede every deadline in its bucket. */
    for (unsigned bucket = 0; bucket < WIDTH * LEVELS; ++bucket)
        for (const XrtTimerEntry *entry = wheel->slots[bucket]; entry; entry = entry->next)
            if (entry->deadline_ms <= tick) return true;
    return false;
}
static void finish_all(XrtTimerWheel *wheel, XrtTimerEvent event) {
    for (unsigned bucket = 0; bucket < WIDTH * LEVELS; ++bucket)
        while (wheel->slots[bucket]) deliver(wheel, wheel->slots[bucket], event);
    wheel->draining = -1;
}

XR_FUNC void xrt_single_timer_step(XrtSingleScheduler *s, bool idle) {
    if (!xrt_single_timer_pending(s)) return;
    XrtTimerWheel *wheel = s->timers;
    uint64_t now = clock_read(s);
    if (!good_time(now, wheel->last_ns)) { finish_all(wheel, XRT_TIMER_CLOCK_FAILED); return; }
    uint64_t next = next_tick(wheel);
    if (idle && next > now / TICK_NS) {
        uint64_t delay = next * TICK_NS - now;
        if (s->timer_clock.sleep_ns) s->timer_clock.sleep_ns(s->timer_clock.context, delay);
        else xr_time_sleep_ns(delay);
        uint64_t later = clock_read(s);
        if (!good_time(later, now) || later == now) { finish_all(wheel, XRT_TIMER_CLOCK_FAILED); return; }
        now = later;
    }
    wheel->last_ns = now;
    unsigned budget = ADVANCE_BUDGET;
    while (wheel->count && budget) {
        if (wheel->draining < 0) {
            next = next_tick(wheel);
            if (next > now / TICK_NS) { wheel->cursor = now / TICK_NS; return; }
            wheel->cursor = next; wheel->draining = LEVELS - 1;
        }
        unsigned level = (unsigned)wheel->draining, shift = 10 * level;
        if (wheel->cursor % (UINT64_C(1) << shift) == 0) {
            unsigned bucket = level * WIDTH + (unsigned)((wheel->cursor >> shift) % WIDTH);
            while (wheel->slots[bucket] && budget) {
                --budget;
                XrtTimerEntry *entry = wheel->slots[bucket];
                if (entry->deadline_ms <= wheel->cursor) deliver(wheel, entry, XRT_TIMER_DUE);
                else { unlink_entry(wheel, entry); insert(wheel, entry); }
            }
            if (!budget) return;
        }
        --wheel->draining;
    }
}
XR_FUNC void xrt_single_timer_dispose(XrtSingleScheduler *s) {
    if (!s || !s->timers) return;
    finish_all(s->timers, XRT_TIMER_SHUTDOWN);
    xrt_managed_metadata_free(s->billing, s->timers, sizeof(*s->timers));
    s->timers = NULL;
}
