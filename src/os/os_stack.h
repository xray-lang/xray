/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_stack.h - Thread stack overflow detection
 *
 * A guarded thread that runs into the guard region below its stack reaches
 * the process overflow report instead of a bare crash. POSIX delivers the
 * fault as SIGSEGV or SIGBUS on a per-thread alternate stack; Windows raises
 * EXCEPTION_STACK_OVERFLOW to a vectored handler with stack space the thread
 * reserved for it. Any other fault keeps the handling it had before.
 */
#ifndef XR_OS_STACK_H
#define XR_OS_STACK_H

#include "../base/xdefs.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Runs on the overflowing thread with only the space reserved for the
 * report. It may call xr_os_stack_walk and xr_os_stack_write, and must end
 * the process; the OS layer ends it with status 1 if it returns. */
typedef void (*XrOsStackOverflow)(void);

/* Receives the start address of each function on the overflowing thread's
 * stack, innermost first; zero when the unwinder knows no function there.
 * Returning false stops the walk. */
typedef bool (*XrOsStackVisit)(void *context, uintptr_t function);

/* Installs the process report once; later calls keep the first. False when
 * the platform cannot install it, or under a sanitizer that owns faults. */
XR_FUNC bool xr_os_stack_install(XrOsStackOverflow report);

/* Gives the calling thread its fault stack and records its stack bounds.
 * Idempotent per thread; a thread that is never guarded crashes as before. */
XR_FUNC bool xr_os_stack_guard(void);

/* Releases what xr_os_stack_guard gave the calling thread. */
XR_FUNC void xr_os_stack_unguard(void);

/* Walks the overflowing thread's frames from inside the report. */
XR_FUNC void xr_os_stack_walk(XrOsStackVisit visit, void *context);

/* Writes to the process error stream from inside the report. */
XR_FUNC void xr_os_stack_write(const char *text, size_t length);

/* The soft limit of the main thread's stack in bytes, or SIZE_MAX when the
 * platform fixes it at link time or sets no limit. */
XR_FUNC size_t xr_os_stack_main_limit(void);

#endif // XR_OS_STACK_H
