/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_TIMER_H
#define XNATIVE_TIMER_H
#include "xnative_managed.h"

#define XRT_TIMER_MAX_DELAY_MS INT64_C(86400000)

struct XrtSingleScheduler;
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

/* Embed in the scheduler-owned wait record. Its address is stable while
 * armed. Cancellation checks the registration generation. A notification
 * may resolve a promise, cancel a sibling or drop its record. */
typedef struct XrtTimerEntry {
    XrtTimerWheel *wheel;
    struct XrtTimerEntry *previous, *next;
    uint64_t generation, deadline_ms;
    uint32_t bucket;
    XrtTimerNotify notify;
    void *context;
} XrtTimerEntry;

/* A positive timeout snapshots the monotonic clock once and rounds expiry
 * up to the next millisecond tick. Zero expires without reading the clock.
 * A bad host reading is reported as CLOCK_FAILED, never as DUE. */
XR_FUNC XrtManagedStatus xrt_single_timer_arm(struct XrtSingleScheduler *, XrtTimerEntry *,
    int64_t milliseconds, XrtTimerNotify, void *context, uint64_t *generation);
/* Refresh one deadline before a selection takes its readiness snapshot. */
XR_FUNC void xrt_single_timer_refresh(struct XrtSingleScheduler *, XrtTimerEntry *);
XR_FUNC bool xrt_single_timer_cancel(XrtTimerEntry *, uint64_t generation);
/* A clock provider is borrowed for this execution. Install before first use. */
XR_FUNC XrtManagedStatus xrt_single_timer_clock(struct XrtSingleScheduler *, XrtTimerClock);
XR_FUNC bool xrt_single_timer_pending(const struct XrtSingleScheduler *);
/* A hint any thread may read without the scheduler lock: a timer is armed.
 * A runner that misses a timer armed meanwhile finds it at its next turn. */
XR_FUNC bool xrt_single_timer_armed(const struct XrtSingleScheduler *);
XR_FUNC bool xrt_single_timer_due(struct XrtSingleScheduler *);
/* A host can park until the next wheel transition in its monotonic clock.
 * Zero keeps the caller on its ordinary dispatch path, including injected clocks. */
XR_FUNC uint64_t xrt_single_timer_next_system_wake(const struct XrtSingleScheduler *, uint64_t now);
XR_FUNC void xrt_single_timer_step(struct XrtSingleScheduler *, bool idle);
XR_FUNC void xrt_single_timer_dispose(struct XrtSingleScheduler *);
#endif
