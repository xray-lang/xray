/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xthread.h - Cross-platform threads, TLS keys, mutexes, condvars,
 * rwlocks, once.
 *
 * KEY CONCEPT:
 *   Single threading API for the runtime. Implementations are split:
 *
 *     POSIX:   pthread_*  (pthread.h must be installed for the
 *              build host; macOS / Linux ship it natively)
 *     Windows: Win32 SRWLOCK / CONDITION_VARIABLE / INIT_ONCE,
 *              CreateThread for thread spawning
 *
 *   Type aliases below are macro-typedef'd to the platform-native
 *   handle so static initializers (XR_MUTEX_INITIALIZER etc.)
 *   compile to the underlying constant. There is no extra wrapper
 *   struct: zero-overhead vs raw pthread/Win32, identical layout.
 *
 *   Mutex semantics: non-recursive. Same as PTHREAD_MUTEX_DEFAULT
 *   and the SRWLOCK exclusive mode. Code that needs recursion
 *   should not be using xr_mutex; recursion is almost always a
 *   sign of a layering bug.
 *
 *   RWLock unlock: Win32 SRWLOCK has separate Release{Shared,
 *   Exclusive} calls and you cannot ask "is this held shared or
 *   exclusive". The pthread API hides that detail behind a single
 *   pthread_rwlock_unlock. To keep semantics portable without
 *   tracking state, this header exposes BOTH options:
 *     - xr_rwlock_rdunlock  : symmetric to xr_rwlock_rdlock
 *     - xr_rwlock_wrunlock  : symmetric to xr_rwlock_wrlock
 *   Callers must call the matching unlock; this is enforceable in
 *   review and matches Win32 semantics natively.
 *
 *   xr_thread_t is a struct on Windows (HANDLE + ctx pointer for
 *   join-time return-value retrieval) and a bare pthread_t on
 *   POSIX. Thread function signature is unified to
 *   `void *(*)(void *)` matching pthread; the Windows impl wraps
 *   the user fn in a CreateThread-compatible trampoline.
 *
 * RELATED MODULES:
 *   - base/xdefs.h   for visibility macros
 *   - base/xtime.h   for the cond-wait timeout helpers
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

// CRITICAL_SECTION-vs-SRWLOCK choice: SRWLOCK is the modern
// (Vista+) primitive that's strictly cheaper for the
// non-recursive case and natively supports a reader/writer mode.
// Same primitive backs both xr_mutex_t (used as exclusive) and
// xr_rwlock_t (used in shared+exclusive mode).
typedef SRWLOCK xr_mutex_t;
typedef SRWLOCK xr_rwlock_t;
typedef CONDITION_VARIABLE xr_cond_t;
typedef INIT_ONCE xr_once_t;

#define XR_MUTEX_INITIALIZER SRWLOCK_INIT
#define XR_RWLOCK_INITIALIZER SRWLOCK_INIT
#define XR_COND_INITIALIZER CONDITION_VARIABLE_INIT
#define XR_ONCE_INITIALIZER INIT_ONCE_STATIC_INIT

// xr_thread_t holds the OS handle plus a heap-allocated ctx for
// the user fn / arg / retval triple. xr_thread_join pulls the
// retval back out of ctx.
typedef struct xr_thread_ctx xr_thread_ctx;
typedef struct {
    HANDLE handle;
    xr_thread_ctx *ctx;
} xr_thread_t;
typedef DWORD xr_thread_local_key_t;

#else  // POSIX

#include <pthread.h>
#include <string.h>

typedef pthread_t xr_thread_t;
typedef pthread_mutex_t xr_mutex_t;
typedef pthread_cond_t xr_cond_t;
typedef pthread_rwlock_t xr_rwlock_t;
typedef pthread_once_t xr_once_t;
typedef pthread_key_t xr_thread_local_key_t;

#define XR_MUTEX_INITIALIZER PTHREAD_MUTEX_INITIALIZER
#define XR_RWLOCK_INITIALIZER PTHREAD_RWLOCK_INITIALIZER
#define XR_COND_INITIALIZER PTHREAD_COND_INITIALIZER
#define XR_ONCE_INITIALIZER PTHREAD_ONCE_INIT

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

// Same as xr_thread_create with an explicit stack size in bytes.
// Pass 0 to use the platform default. Implementations round up to
// the platform-specific minimum.
XR_FUNC bool xr_thread_create_ex(xr_thread_t *t, xr_thread_fn fn, void *arg, size_t stack_size);

// Block until `t` exits and reap its resources. If `retval` is
// non-NULL, the thread's return pointer is written there on success.
// Returns zero on success. On Windows, a failed wait or close leaves
// retval unchanged and preserves the thread handle/context for retry.
// The caller must retain that owner after failure, never detach it as cleanup.
XR_FUNC int xr_thread_join(xr_thread_t t, void **retval);

// Mark `t` so its resources are released automatically when it
// exits. After this call the handle must not be joined.
XR_FUNC void xr_thread_detach(xr_thread_t t);

// Return the calling thread's handle.
XR_FUNC xr_thread_t xr_thread_self(void);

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

// Test whether a thread handle is non-zero, i.e. has been
// populated by a successful xr_thread_create*. Lets callers
// keep arrays of thread handles in heap-allocated zero-init
// memory and detect "this slot was never used" without
// platform-specific struct accesses.
static inline bool xr_thread_is_valid(xr_thread_t t) {
#ifdef XR_OS_WINDOWS
    return t.handle != NULL;
#else
    // pthread_t is a scalar on every supported POSIX platform;
    // a zero-initialised slot compares equal to (pthread_t)0
    // and never matches a real, joinable thread.
    return t != (xr_thread_t) 0;
#endif
}

// Best-effort thread name for debuggers / profilers. Silent
// failure on platforms that do not support naming the calling
// thread out-of-band.
XR_FUNC void xr_thread_set_name(xr_thread_t t, const char *name);

// Hint the scheduler to run another runnable thread of equal
// priority. Wraps POSIX sched_yield / Win32 SwitchToThread so
// callers don't have to pull in <sched.h> directly (which is
// not present on MSVC).
XR_FUNC void xr_thread_yield(void);

// Sleep the calling thread for at least `ms` milliseconds.
// Wraps POSIX nanosleep / Win32 Sleep. Coarse: callers that
// need sub-ms precision should use the runtime's timer wheel.
XR_FUNC void xr_thread_sleep_ms(unsigned int ms);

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

// Best-effort: pin the calling thread to a single CPU index.
// `cpu_index` is taken modulo the result of xr_os_cpu_count().
// Returns 0 on success, -1 if affinity APIs are unavailable on
// the current platform (macOS in particular has no portable
// equivalent). Callers must treat affinity as a hint, never a
// correctness primitive.
XR_FUNC int xr_thread_pin_to_cpu(unsigned int cpu_index);

// === Thread-local key/value storage ===
//
// Dynamic per-OS-thread storage used as the substrate for sys.ThreadLocal.
// Values are raw pointers; higher layers own allocation and destruction.

XR_FUNC bool xr_thread_local_key_create(xr_thread_local_key_t *key);
XR_FUNC void xr_thread_local_key_delete(xr_thread_local_key_t key);
XR_FUNC void *xr_thread_local_get(xr_thread_local_key_t key);
XR_FUNC bool xr_thread_local_set(xr_thread_local_key_t key, void *value);

// === Mutex ===

XR_FUNC void xr_mutex_init(xr_mutex_t *m);
XR_FUNC void xr_mutex_destroy(xr_mutex_t *m);
XR_FUNC void xr_mutex_lock(xr_mutex_t *m);
XR_FUNC void xr_mutex_unlock(xr_mutex_t *m);

// Non-blocking acquire. Returns true if the lock was taken, false if it is
// already held (by this or another thread). Used for "single owner at a time"
// fast paths where a contending caller should skip rather than wait.
XR_FUNC bool xr_mutex_trylock(xr_mutex_t *m);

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

// === Read-write lock ===

XR_FUNC void xr_rwlock_init(xr_rwlock_t *l);
XR_FUNC void xr_rwlock_destroy(xr_rwlock_t *l);
XR_FUNC void xr_rwlock_rdlock(xr_rwlock_t *l);
XR_FUNC void xr_rwlock_wrlock(xr_rwlock_t *l);

// Symmetric unlock pair. Call rdunlock after rdlock, wrunlock
// after wrlock. Win32 SRWLOCK requires the distinction natively;
// the POSIX impl maps both to pthread_rwlock_unlock.
XR_FUNC void xr_rwlock_rdunlock(xr_rwlock_t *l);
XR_FUNC void xr_rwlock_wrunlock(xr_rwlock_t *l);

// === Once ===

XR_FUNC void xr_once_call(xr_once_t *o, void (*init_fn)(void));

#ifdef __cplusplus
}
#endif

#endif  // XTHREAD_H
