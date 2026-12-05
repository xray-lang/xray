/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_lock.h - The lock for short runtime sections
 *
 * KEY CONCEPT:
 *   One lock for every short critical section that never blocks inside.
 *   All-zero bytes are an unlocked lock. An uncontended acquire and release
 *   are one atomic each. A waiter watches the lock briefly with plain loads,
 *   then sleeps in the kernel, so a holder that was preempted gets the core
 *   back instead of competing with spinners.
 *
 *     Linux:         a three-state word on futex
 *     macOS:         the same word on __ulock_wait / __ulock_wake
 *     other POSIX:   the same word; sleeping yields the processor
 *     Windows:       SRWLOCK in exclusive mode
 *
 *   Not recursive; the thread that acquired it releases it.
 */
#ifndef OS_LOCK_H
#define OS_LOCK_H

#include "../base/xdefs.h"
#include "../base/xplatform.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#if defined(XR_OS_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

typedef struct xr_lock_t {
    SRWLOCK srw;
} xr_lock_t;

static inline void xr_lock_init(xr_lock_t *lock) {
    InitializeSRWLock(&lock->srw);
}
static inline bool xr_lock_try_acquire(xr_lock_t *lock) {
    return TryAcquireSRWLockExclusive(&lock->srw) != 0;
}
static inline void xr_lock_acquire(xr_lock_t *lock) {
    AcquireSRWLockExclusive(&lock->srw);
}
static inline void xr_lock_release(xr_lock_t *lock) {
    ReleaseSRWLockExclusive(&lock->srw);
}

#else

typedef struct xr_lock_t {
    /* 0 unlocked, 1 locked, 2 locked while a waiter may sleep. */
    _Atomic(uint32_t) word;
} xr_lock_t;

/* The waiting side once the brief watch is over, and the wakeup of one
 * sleeper by a release that found the word contended. */
XR_FUNC void xr_lock_acquire_contended(xr_lock_t *);
XR_FUNC void xr_lock_wake(xr_lock_t *);

static inline void xr_lock_init(xr_lock_t *lock) {
    atomic_init(&lock->word, 0u);
}
static inline bool xr_lock_try_acquire(xr_lock_t *lock) {
    uint32_t free = 0;
    return atomic_compare_exchange_strong_explicit(&lock->word, &free, 1u, memory_order_acquire,
        memory_order_relaxed);
}
static inline void xr_lock_acquire(xr_lock_t *lock) {
    if (XR_UNLIKELY(!xr_lock_try_acquire(lock))) xr_lock_acquire_contended(lock);
}
static inline void xr_lock_release(xr_lock_t *lock) {
    if (XR_UNLIKELY(atomic_exchange_explicit(&lock->word, 0u, memory_order_release) == 2u)) xr_lock_wake(lock);
}

#endif

#endif  // OS_LOCK_H
