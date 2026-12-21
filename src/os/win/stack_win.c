/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * stack_win.c - Windows thread stack overflow detection
 *
 * A guarded thread reserves stack for the report with
 * SetThreadStackGuarantee. EXCEPTION_STACK_OVERFLOW on such a thread
 * reaches the process report through a vectored handler, which walks the
 * faulting context with the image unwind tables. Every other exception
 * continues its search.
 */
#include "../os_stack.h"
#include "../../base/xchecks.h"
#include "../../base/xplatform.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* Some clang-cl versions expose ASan only through the feature test.
 * An instrumented vectored handler can fault on a new thread before
 * the sanitizer has initialized that thread. */
#ifndef __has_feature
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || __has_feature(address_sanitizer)
#define STACK_SANITIZED 1
#else
#define STACK_SANITIZED 0
#endif

/* Room the report keeps once the guard page is gone. */
#define STACK_GUARANTEE_BYTES ((ULONG)64 * 1024)
/* Bounds a walk over a corrupt chain of frames. */
#define STACK_WALK_FRAMES ((unsigned)1 << 24)

/* Set once, before the handler that reads it is added. */
static volatile LONG stack_installed;
static XrOsStackOverflow stack_report;
static XR_THREAD_LOCAL bool stack_guarded;
static XR_THREAD_LOCAL const CONTEXT *stack_context;

static LONG CALLBACK stack_exception(EXCEPTION_POINTERS *info) {
    if (!info || !info->ExceptionRecord || info->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW ||
        !stack_guarded)
        return EXCEPTION_CONTINUE_SEARCH;
    XrOsStackOverflow report = stack_report;
    if (!report) return EXCEPTION_CONTINUE_SEARCH;
    stack_context = info->ContextRecord;
    report();
    (void)TerminateProcess(GetCurrentProcess(), 1);
    return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD64 stack_pc(const CONTEXT *frame) {
#if defined(XR_ARCH_X86_64)
    return frame->Rip;
#elif defined(XR_ARCH_ARM64)
    return frame->Pc;
#else
    (void)frame;
    return 0;
#endif
}

/* A function without unwind data is a leaf that keeps its return address
 * where the call left it. */
static bool stack_leaf_return(CONTEXT *frame) {
#if defined(XR_ARCH_X86_64)
    if (!frame->Rsp) return false;
    frame->Rip = *(const DWORD64 *)(uintptr_t)frame->Rsp;
    frame->Rsp += 8;
    return true;
#elif defined(XR_ARCH_ARM64)
    if (!frame->Lr || frame->Lr == frame->Pc) return false;
    frame->Pc = frame->Lr;
    frame->Lr = 0;
    return true;
#else
    (void)frame;
    return false;
#endif
}

XR_FUNC void xr_os_stack_walk(XrOsStackVisit visit, void *context) {
    XR_DCHECK(visit, "a stack walk visits frames");
    if (!stack_context) return;
    CONTEXT frame = *stack_context;
    for (unsigned step = 0; step < STACK_WALK_FRAMES; ++step) {
        DWORD64 pc = stack_pc(&frame);
        if (!pc) return;
        DWORD64 image = 0;
        PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(pc, &image, NULL);
        uintptr_t start = entry ? (uintptr_t)(image + entry->BeginAddress) : 0;
        if (!visit(context, start)) return;
        if (!entry) {
            if (!stack_leaf_return(&frame)) return;
            continue;
        }
        PVOID data = NULL;
        DWORD64 establisher = 0;
        (void)RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, pc, entry, &frame, &data, &establisher, NULL);
    }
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
    if (InterlockedCompareExchange(&stack_installed, 1, 0) != 0) return true;
    stack_report = report;
    return AddVectoredExceptionHandler(1, stack_exception) != NULL;
}

XR_FUNC bool xr_os_stack_guard(void) {
    if (stack_sanitized()) return false;
    if (stack_guarded) return true;
    ULONG size = STACK_GUARANTEE_BYTES;
    if (!SetThreadStackGuarantee(&size)) return false;
    stack_guarded = true;
    return true;
}

XR_FUNC void xr_os_stack_unguard(void) {
    stack_guarded = false;
}

XR_FUNC void xr_os_stack_write(const char *text, size_t length) {
    HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
    if (!error || error == INVALID_HANDLE_VALUE) return;
    while (length) {
        DWORD chunk = length > 0x40000000u ? 0x40000000u : (DWORD)length, written = 0;
        if (!WriteFile(error, text, chunk, &written, NULL) || !written) return;
        text += written;
        length -= written;
    }
}

XR_FUNC size_t xr_os_stack_main_limit(void) {
    return SIZE_MAX;
}
