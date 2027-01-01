/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * stack_unix.c - POSIX thread stack overflow detection
 *
 * The overflow faults on the guard below the thread's stack. The handler
 * runs on the thread's alternate stack, compares the fault address with the
 * bounds the thread recorded when it was guarded, and hands an overflow to
 * the process report. Every other fault goes to the handler installed
 * before, or to the default action.
 */
/* pthread_getattr_np on Linux; strict POSIX hides it otherwise. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "../os_stack.h"
#include "../../base/xchecks.h"
#include "../../base/xmalloc.h"
#include "../../base/xplatform.h"

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#ifndef __has_feature
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || __has_feature(address_sanitizer) || \
    __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define STACK_SANITIZED 1
#else
#define STACK_SANITIZED 0
#endif

/* Room for the report: the walk's state and the report's buffers. */
#define STACK_FAULT_BYTES ((size_t)128 * 1024)
/* A frame larger than the guard can fault past it; faults this far below
 * the stack still count as its overflow. */
#define STACK_GUARD_WINDOW ((uintptr_t)256 * 1024)

static _Atomic(XrOsStackOverflow) stack_report;
static struct sigaction stack_previous_segv, stack_previous_bus;
static uintptr_t stack_page = 4096;
/* The lowest address of this thread's stack, zero while it is unguarded. */
static XR_THREAD_LOCAL uintptr_t stack_low;
static XR_THREAD_LOCAL void *stack_fault;
static XR_THREAD_LOCAL stack_t stack_replaced;

/* xr_os_stack_walk, and around it stack_walk_prepare, which runs once before
 * any overflow, and stack_walk_stopped, which the signal handler runs before
 * the report. */
#if defined(XR_OS_MACOS)
#include "stack_walk_macos.inc.c"
#else
#include "stack_walk_unwind.inc.c"
#endif

static bool stack_bounds(uintptr_t *low) {
#if defined(XR_OS_MACOS)
    pthread_t self = pthread_self();
    uintptr_t top = (uintptr_t)pthread_get_stackaddr_np(self);
    size_t size = pthread_get_stacksize_np(self);
    if (!top || !size || size > top) return false;
    *low = top - size;
    return true;
#elif defined(XR_OS_LINUX)
    pthread_attr_t attributes;
    if (pthread_getattr_np(pthread_self(), &attributes) != 0) return false;
    void *address = NULL;
    size_t size = 0;
    int status = pthread_attr_getstack(&attributes, &address, &size);
    (void)pthread_attr_destroy(&attributes);
    if (status != 0 || !address || !size) return false;
    *low = (uintptr_t)address;
    return true;
#else
    (void)low;
    return false;
#endif
}

static bool stack_overflowed(uintptr_t address) {
    uintptr_t low = stack_low;
    if (!low) return false;
    if (address >= low) return address - low < stack_page;
    return low - address <= STACK_GUARD_WINDOW;
}

/* A fault that is not an overflow keeps the handling it had before this
 * handler. Restoring the default and returning runs the faulting
 * instruction again under it. */
static void stack_chain(int signal, siginfo_t *info, void *context) {
    const struct sigaction *previous = signal == SIGSEGV ? &stack_previous_segv : &stack_previous_bus;
    if ((previous->sa_flags & SA_SIGINFO) && previous->sa_sigaction) {
        previous->sa_sigaction(signal, info, context);
        return;
    }
    if (!(previous->sa_flags & SA_SIGINFO) && previous->sa_handler != SIG_DFL &&
        previous->sa_handler != SIG_IGN) {
        previous->sa_handler(signal);
        return;
    }
    struct sigaction fallback;
    memset(&fallback, 0, sizeof(fallback));
    fallback.sa_handler = SIG_DFL;
    sigemptyset(&fallback.sa_mask);
    (void)sigaction(signal, &fallback, NULL);
}

static void stack_signal(int signal, siginfo_t *info, void *context) {
    XrOsStackOverflow report = atomic_load_explicit(&stack_report, memory_order_acquire);
    if (report && info && stack_overflowed((uintptr_t)info->si_addr)) {
        stack_walk_stopped((uintptr_t)info->si_addr, context);
        report();
        _exit(1);
    }
    stack_chain(signal, info, context);
}

/* Sanitizers own the fault signals and the stacks they run on. Asked through
 * a function, not a constant condition, so every build compiles the same
 * code. */
static bool stack_sanitized(void) {
    return STACK_SANITIZED != 0;
}

XR_FUNC bool xr_os_stack_install(XrOsStackOverflow report) {
    XR_CHECK(report, "a stack report is required");
    if (stack_sanitized()) return false;
    XrOsStackOverflow expected = NULL;
    if (!atomic_compare_exchange_strong_explicit(&stack_report, &expected, report, memory_order_acq_rel,
            memory_order_acquire))
        return true;
    long page = sysconf(_SC_PAGESIZE);
    if (page > 0) stack_page = (uintptr_t)page;
    stack_walk_prepare();
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = stack_signal;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGSEGV, &action, &stack_previous_segv) != 0) return false;
    return sigaction(SIGBUS, &action, &stack_previous_bus) == 0;
}

XR_FUNC bool xr_os_stack_guard(void) {
    if (stack_sanitized()) return false;
    if (stack_fault) return true;
    uintptr_t low = 0;
    if (!stack_bounds(&low)) return false;
    void *memory = xr_malloc(STACK_FAULT_BYTES);
    if (!memory) return false;
    stack_t alternate;
    memset(&alternate, 0, sizeof(alternate));
    alternate.ss_sp = memory;
    alternate.ss_size = STACK_FAULT_BYTES;
    if (sigaltstack(&alternate, &stack_replaced) != 0) {
        xr_free(memory);
        return false;
    }
    stack_fault = memory;
    stack_low = low;
    return true;
}

XR_FUNC void xr_os_stack_unguard(void) {
    if (!stack_fault) return;
    stack_low = 0;
    stack_t restore = stack_replaced;
    if (!(restore.ss_flags & SS_DISABLE) && restore.ss_sp) (void)sigaltstack(&restore, NULL);
    else {
        stack_t disable;
        memset(&disable, 0, sizeof(disable));
        disable.ss_flags = SS_DISABLE;
        (void)sigaltstack(&disable, NULL);
    }
    xr_free(stack_fault);
    stack_fault = NULL;
}

XR_FUNC void xr_os_stack_write(const char *text, size_t length) {
    while (length) {
        ssize_t written = write(STDERR_FILENO, text, length);
        if (written <= 0) return;
        text += written;
        length -= (size_t)written;
    }
}

XR_FUNC size_t xr_os_stack_main_limit(void) {
#if defined(XR_OS_LINUX)
    struct rlimit limit;
    if (getrlimit(RLIMIT_STACK, &limit) != 0 || limit.rlim_cur == RLIM_INFINITY) return SIZE_MAX;
    return limit.rlim_cur > SIZE_MAX ? SIZE_MAX : (size_t)limit.rlim_cur;
#else
    return SIZE_MAX;
#endif
}
