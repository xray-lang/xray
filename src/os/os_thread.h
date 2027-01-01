/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_thread.h - Cross-platform threads, mutexes and condition variables
 *
 * KEY CONCEPT:
 *   Single threading API for the runtime. Implementations are split:
 *
 *     POSIX:   pthread_*  (pthread.h must be installed for the
 *              build host; macOS / Linux ship it natively)
 *     Windows: Win32 SRWLOCK / CONDITION_VARIABLE,
 *              CreateThread for thread spawning
 *
 *   The type aliases below name the platform's own handles, so a static
 *   initializer is the underlying constant and there is no wrapper struct.
 *
 *   Mutex semantics: non-recursive. Same as PTHREAD_MUTEX_DEFAULT
 *   and the SRWLOCK exclusive mode. Code that needs recursion
 *   should not be using xr_mutex; recursion is almost always a
 *   sign of a layering bug.
 *
 *   xr_thread_t is a struct on Windows (HANDLE + ctx pointer for
 *   join-time return-value retrieval) and a bare pthread_t on
 *   POSIX. Thread function signature is unified to
 *   `void *(*)(void *)` matching pthread; the Windows impl wraps
 *   the user fn in a CreateThread-compatible trampoline.
 */

#ifndef XTHREAD_H
#define XTHREAD_H

#include "../base/xdefs.h"
#include "../base/xplatform.h"
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef XR_OS_WINDOWS

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// SRWLOCK is strictly cheaper than CRITICAL_SECTION for the non-recursive case.
typedef SRWLOCK xr_mutex_t;
typedef CONDITION_VARIABLE xr_cond_t;

#define XR_MUTEX_INITIALIZER SRWLOCK_INIT

// xr_thread_t holds the OS handle plus a heap-allocated ctx for
// the user fn / arg / retval triple. xr_thread_join pulls the
// retval back out of ctx.
typedef struct xr_thread_ctx xr_thread_ctx;
typedef struct {
    HANDLE handle;
    xr_thread_ctx *ctx;
} xr_thread_t;

#else  // POSIX

#include <pthread.h>
#include <string.h>

typedef pthread_t xr_thread_t;
typedef pthread_mutex_t xr_mutex_t;
typedef pthread_cond_t xr_cond_t;

#define XR_MUTEX_INITIALIZER PTHREAD_MUTEX_INITIALIZER

#endif  // XR_OS_WINDOWS

#ifdef __cplusplus
extern "C" {
#endif

// User thread entry point. Mirrors pthread; the void* return is
// retrievable via xr_thread_join's retval out-parameter on every
// platform.
typedef void *(*xr_thread_fn)(void *arg);

// === Thread lifecycle ===

// Create and start a thread. Returns true on success.
XR_FUNC bool xr_thread_create(xr_thread_t *t, xr_thread_fn fn, void *arg);

// Same as xr_thread_create with an explicit stack size in bytes, where 0
// is the size that xr_thread_create gives. Implementations round up to
// the platform-specific minimum. Returns zero on success, otherwise the
// error number of the system.
XR_FUNC int xr_thread_start(xr_thread_t *t, xr_thread_fn fn, void *arg, size_t stack_size);

// Block until `t` exits and reap its resources. If `retval` is
// non-NULL, the thread's return pointer is written there on success.
// Returns zero on success. On Windows, a failed wait or close leaves
// retval unchanged and preserves the thread handle/context for retry.
// The caller must retain that owner after failure, never detach it as cleanup.
XR_FUNC int xr_thread_join(xr_thread_t t, void **retval);

// Mark `t` so its resources are released automatically when it
// exits. After this call the handle must not be joined.
XR_FUNC void xr_thread_detach(xr_thread_t t);

static inline uint64_t xr_thread_current_id(void) {
#ifdef XR_OS_WINDOWS
    return (uint64_t) GetCurrentThreadId();
#else
    pthread_t self = pthread_self();
    uint64_t id = 0;
    size_t n = sizeof(self) < sizeof(id) ? sizeof(self) : sizeof(id);
    memcpy(&id, &self, n);
    return id;
#endif
}

// Hint the scheduler to run another runnable thread of equal
// priority. Wraps POSIX sched_yield / Win32 SwitchToThread so
// callers don't have to pull in <sched.h> directly (which is
// not present on MSVC).
XR_FUNC void xr_thread_yield(void);

// Number of CPUs available to the process for scheduling work.
// Returns at least 1 even on platforms where the query fails.
// The value is cached after the first successful query.
XR_FUNC unsigned int xr_os_cpu_count(void);

// How many CPUs this process may keep busy at once. `available` is the
// online CPUs narrowed by the affinity mask. `limit` is `available` further
// capped by a bandwidth limit: a Linux cgroup CPU quota rounded up, or a
// Windows job object hard cap. Shares and weights do not count. Both are at
// least 1 and are read again on every call, since limits change at run time.
typedef struct XrOsCpuLimit {
    unsigned int available;
    unsigned int limit;
} XrOsCpuLimit;
XR_FUNC XrOsCpuLimit xr_os_cpu_limit(void);

// === Mutex ===

XR_FUNC void xr_mutex_init(xr_mutex_t *m);
XR_FUNC void xr_mutex_destroy(xr_mutex_t *m);
XR_FUNC void xr_mutex_lock(xr_mutex_t *m);
XR_FUNC void xr_mutex_unlock(xr_mutex_t *m);

// === Condition variable ===

XR_FUNC void xr_cond_init(xr_cond_t *c);
XR_FUNC void xr_cond_destroy(xr_cond_t *c);
XR_FUNC void xr_cond_wait(xr_cond_t *c, xr_mutex_t *m);

// Bounded wait. Returns true if the condvar was signalled before
// `timeout_ns` elapsed, false on timeout. The mutex `m` is
// re-acquired before returning either way (matches pthread).
XR_FUNC bool xr_cond_wait_for_ns(xr_cond_t *c, xr_mutex_t *m, uint64_t timeout_ns);

XR_FUNC void xr_cond_signal(xr_cond_t *c);
XR_FUNC void xr_cond_broadcast(xr_cond_t *c);

#ifdef __cplusplus
}
#endif

#endif  // XTHREAD_H
