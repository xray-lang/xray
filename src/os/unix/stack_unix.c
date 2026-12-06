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
#include <unwind.h>
#if defined(XR_OS_MACOS)
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#endif

#ifndef __has_feature
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || __has_feature(address_sanitizer) || \
    __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define STACK_SANITIZED 1
#else
#define STACK_SANITIZED 0
#endif

/* Room for the report: the unwinder's contexts and the report's buffers. */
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
        report();
        _exit(1);
    }
    stack_chain(signal, info, context);
}

typedef struct StackWalk {
    XrOsStackVisit visit;
    void *context;
    /* The function the last frame was found in. */
    uintptr_t low, high;
} StackWalk;

#if defined(XR_OS_MACOS)
/* Compact unwind information merges neighbouring functions whose unwinding
 * is alike, so the unwinder's region can start at an earlier function. The
 * main image's list of function starts names a frame's function exactly. */
static const uint8_t *stack_starts, *stack_starts_end;
static uintptr_t stack_text, stack_text_end;

static void stack_find_starts(void) {
    const struct mach_header *image = _dyld_get_image_header(0);
    if (!image || image->magic != MH_MAGIC_64) return;
    uintptr_t slide = (uintptr_t)_dyld_get_image_vmaddr_slide(0);
    const uint8_t *at = (const uint8_t *)((const struct mach_header_64 *)(const void *)image + 1);
    uintptr_t text = 0, text_size = 0, linkedit = 0;
    uint64_t linkedit_offset = 0;
    uint32_t offset = 0, size = 0;
    for (uint32_t i = 0; i < image->ncmds; ++i) {
        const struct load_command *command = (const struct load_command *)(const void *)at;
        if (command->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *segment = (const struct segment_command_64 *)(const void *)at;
            if (strncmp(segment->segname, SEG_TEXT, sizeof(segment->segname)) == 0) {
                text = (uintptr_t)segment->vmaddr + slide;
                text_size = (uintptr_t)segment->vmsize;
            } else if (strncmp(segment->segname, SEG_LINKEDIT, sizeof(segment->segname)) == 0) {
                linkedit = (uintptr_t)segment->vmaddr + slide;
                linkedit_offset = segment->fileoff;
            }
        } else if (command->cmd == LC_FUNCTION_STARTS) {
            const struct linkedit_data_command *data = (const struct linkedit_data_command *)(const void *)at;
            offset = data->dataoff;
            size = data->datasize;
        }
        at += command->cmdsize;
    }
    if (!text || !linkedit || !size || offset < linkedit_offset) return;
    stack_starts = (const uint8_t *)(linkedit + (uintptr_t)(offset - linkedit_offset));
    stack_starts_end = stack_starts + size;
    stack_text = text;
    stack_text_end = text + text_size;
}

static uintptr_t stack_delta(const uint8_t **at) {
    uintptr_t value = 0;
    for (unsigned shift = 0; *at < stack_starts_end; shift += 7) {
        uint8_t byte = *(*at)++;
        if (shift < sizeof(value) * 8) value |= (uintptr_t)(byte & 0x7f) << shift;
        if (!(byte & 0x80)) break;
    }
    return value;
}

/* The start of the main image function that holds address, or zero. */
static uintptr_t stack_function(StackWalk *walk, uintptr_t address) {
    if (address >= walk->low && address < walk->high) return walk->low;
    if (!stack_starts || address < stack_text || address >= stack_text_end) return 0;
    const uint8_t *at = stack_starts;
    uintptr_t start = stack_text, found = 0;
    while (at < stack_starts_end) {
        uintptr_t delta = stack_delta(&at);
        if (!delta) break;
        start += delta;
        if (start > address) break;
        found = start;
    }
    if (!found) return 0;
    walk->low = found;
    walk->high = start > address ? start : stack_text_end;
    return found;
}
#else
static void stack_find_starts(void) {
}

static uintptr_t stack_function(StackWalk *walk, uintptr_t address) {
    (void)walk;
    (void)address;
    return 0;
}
#endif

/* Frames whose canonical frame address lies on the fault stack belong to
 * the report itself and the signal delivery, not to the overflow. */
static _Unwind_Reason_Code stack_step(struct _Unwind_Context *unwind, void *pointer) {
    StackWalk *walk = pointer;
    uintptr_t fault = (uintptr_t)stack_fault;
    uintptr_t frame = (uintptr_t)_Unwind_GetCFA(unwind);
    if (fault && frame >= fault && frame - fault <= STACK_FAULT_BYTES) return _URC_NO_REASON;
    int faulted = 0;
    uintptr_t address = (uintptr_t)_Unwind_GetIPInfo(unwind, &faulted);
    if (!address) return _URC_END_OF_STACK;
    /* A return address can be the first byte after a call that ends its
     * function; the call itself is in the function. */
    uintptr_t start = stack_function(walk, faulted ? address : address - 1);
    if (!start) start = (uintptr_t)_Unwind_GetRegionStart(unwind);
    return walk->visit(walk->context, start) ? _URC_NO_REASON : _URC_END_OF_STACK;
}

XR_FUNC void xr_os_stack_walk(XrOsStackVisit visit, void *context) {
    XR_DCHECK(visit, "a stack walk visits frames");
    StackWalk walk = {visit, context, 0, 0};
    (void)_Unwind_Backtrace(stack_step, &walk);
}

static bool stack_first_frame(void *context, uintptr_t function) {
    (void)context;
    (void)function;
    return false;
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
    stack_find_starts();
    /* The first walk loads what the unwinder needs while that is still safe. */
    xr_os_stack_walk(stack_first_frame, NULL);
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
