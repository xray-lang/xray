/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_TIMER_H
#define XNATIVE_TIMER_H
#include "xnative_managed.h"

/* The longest delay a nanosecond clock can express, about 292 years. */
#define XRT_TIMER_MAX_DELAY_MS (INT64_MAX / INT64_C(1000000))

/* One rule for every wait: a delay already in the past is due now, and one
 * beyond the clock's range waits for the longest delay it can express. */
static inline int64_t xrt_timer_delay(int64_t ms) {
    return ms < 0 ? 0 : ms > XRT_TIMER_MAX_DELAY_MS ? XRT_TIMER_MAX_DELAY_MS : ms;
}

struct XrtScheduler;
typedef struct XrtTimerWheel XrtTimerWheel;
typedef enum XrtTimerEvent {
    XRT_TIMER_DUE, XRT_TIMER_CLOCK_FAILED, XRT_TIMER_SHUTDOWN
} XrtTimerEvent;
typedef void (*XrtTimerNotify)(void *, XrtTimerEvent);
typedef struct XrtTimerClock {
    uint64_t (*read_ns)(void *context);
    void (*sleep_ns)(void *context, uint64_t duration);
    void *context;
} XrtTimerClock;

/* Embed in the wait record the timer belongs to. Its address is stable
 * while armed. Each processor has a wheel with its own lock; an entry joins
 * the wheel of the processor its arming thread holds and never moves to
 * another. Cancellation checks the registration generation. A notification
 * may resolve a promise, cancel a sibling or drop its record. */
typedef struct XrtTimerEntry {
    /* Set under the wheel's lock; a cancel from any thread reads it first. */
    XrtTimerWheel *_Atomic wheel;
    struct XrtTimerEntry *previous, *next;
    uint64_t generation, deadline_ms;
    uint32_t bucket;
    /* Armed by xrt_sched_timer_arm: notified under the scheduler lock. */
    bool locked;
    XrtTimerNotify notify;
    void *context;
} XrtTimerEntry;

/* A positive timeout snapshots the monotonic clock once and rounds expiry
 * up to the next millisecond tick. Zero expires without reading the clock.
 * A bad host reading is reported as CLOCK_FAILED, never as DUE. Either
 * notifies at once, on the arming thread.
 *
 * The caller holds the scheduler lock, and the notification runs under it:
 * a record whose owner frees it under the lock outlives every notification
 * a cancel there could not stop. */
XR_FUNC XrtManagedStatus xrt_sched_timer_arm(struct XrtScheduler *, XrtTimerEntry *,
    int64_t milliseconds, XrtTimerNotify, void *context, uint64_t *generation);
/* No lock is needed, and the notification runs under none: it wakes its
 * waiter, and that wakeup is its last touch of the record. An owner whose
 * cancel finds the timer already taken waits for the notification to say
 * so before it frees the record. */
XR_FUNC XrtManagedStatus xrt_sched_timer_arm_wake(struct XrtScheduler *, XrtTimerEntry *,
    int64_t milliseconds, XrtTimerNotify, void *context, uint64_t *generation);
/* Refresh one deadline before a selection takes its readiness snapshot,
 * under the scheduler lock. */
XR_FUNC void xrt_sched_timer_refresh(struct XrtScheduler *, XrtTimerEntry *);
/* True when it unlinked the entry, which then never notifies. */
XR_FUNC bool xrt_sched_timer_cancel(XrtTimerEntry *, uint64_t generation);
/* A clock provider is borrowed for this execution. Install before first use. */
XR_FUNC XrtManagedStatus xrt_sched_timer_clock(struct XrtScheduler *, XrtTimerClock);
/* A timer is armed on some processor. Any thread may ask without a lock; a
 * runner that misses a timer armed meanwhile finds it at its next turn. */
XR_FUNC bool xrt_sched_timer_pending(const struct XrtScheduler *);
/* Runs every wheel that has fallen due and tells whether one had. */
XR_FUNC bool xrt_sched_timer_run(struct XrtScheduler *);
/* A host can park until the next wheel transition in its monotonic clock.
 * Zero keeps the caller on its ordinary dispatch path, including injected clocks. */
XR_FUNC uint64_t xrt_sched_timer_next_system_wake(const struct XrtScheduler *, uint64_t now);
/* As xrt_sched_timer_run; idle first sleeps on the clock until the next
 * transition. */
XR_FUNC void xrt_sched_timer_step(struct XrtScheduler *, bool idle);
XR_FUNC void xrt_sched_timer_dispose(struct XrtScheduler *);
#endif
