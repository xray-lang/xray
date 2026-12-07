/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_stack.c - Stack sizes and the fatal stack overflow report
 *
 * A call that does not suspend runs on its thread's ordinary C stack. Every
 * thread that runs Xray code has at least 8 MiB of it. Running past the end
 * is fatal: the report names the frames it finds, folding recursion into
 * one line, and the process ends without unwinding.
 */
#include "xnative_stack.h"
#include "xnative_execution.h"
#include "base/xchecks.h"
#include "os/os_process_exit.h"
#include "os/os_stack.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/* Lines after this many fold into one count. */
#define STACK_REPORT_LINES 16u

/* The program whose functions the report names. */
static _Atomic(const XrtSourceMap *) stack_program;

static void stack_write(const char *text) {
    xr_os_stack_write(text, strlen(text));
}

static void stack_count(uint64_t value) {
    char digits[24];
    size_t at = sizeof(digits);
    do {
        digits[--at] = (char)('0' + value % 10);
        value /= 10;
    } while (value && at);
    xr_os_stack_write(digits + at, sizeof(digits) - at);
}

static void stack_line(const char *name, size_t length, uint64_t frames) {
    stack_write("    in ");
    if (name) xr_os_stack_write(name, length);
    else stack_write("native code");
    if (frames > 1) {
        stack_write(" (");
        stack_count(frames);
        stack_write(" frames)");
    }
    stack_write("\n");
}

/* Code the report cannot name is written only between named frames: what
 * follows the last of them is the runtime that started the thread. */
static void stack_flush(XrtStackReport *report, bool named_follows) {
    if (!report->frames) return;
    if (!report->name && !named_follows) return;
    if (report->lines == STACK_REPORT_LINES) report->folded += report->frames;
    else {
        ++report->lines;
        stack_line(report->name, report->length, report->frames);
    }
    report->frames = 0;
}

XR_FUNC void xrt_stack_report_begin(XrtStackReport *report) {
    XR_DCHECK(report, "a stack report has storage");
    *report = (XrtStackReport){0};
    stack_write("[Fatal] stack overflow\n");
}

XR_FUNC void xrt_stack_report_frame(XrtStackReport *report, const char *name, size_t length) {
    if (report->frames && report->name == name && report->length == length) {
        ++report->frames;
        return;
    }
    stack_flush(report, name != NULL);
    report->name = name;
    report->length = name ? length : 0;
    report->frames = 1;
}

XR_FUNC XR_NORET void xrt_stack_report_end(XrtStackReport *report) {
    stack_flush(report, false);
    if (report->folded) {
        stack_write("    ... ");
        stack_count(report->folded);
        stack_write(" more frames\n");
    }
    xr_proc_self_abort(1);
}

typedef struct StackNames {
    XrtStackReport report;
    const XrtSourceMap *map;
    size_t last;
} StackNames;

static const XrtFunctionName *stack_name(StackNames *walk, uintptr_t function) {
    const XrtSourceMap *map = walk->map;
    if (!function || !map || !map->functions) return NULL;
    if (walk->last < map->function_count && (uintptr_t)map->functions[walk->last].function == function)
        return &map->functions[walk->last];
    for (size_t i = 0; i < map->function_count; ++i)
        if ((uintptr_t)map->functions[i].function == function) {
            walk->last = i;
            return &map->functions[i];
        }
    return NULL;
}

static bool stack_visit(void *context, uintptr_t function) {
    StackNames *walk = context;
    const XrtFunctionName *name = stack_name(walk, function);
    xrt_stack_report_frame(&walk->report, name ? name->name : NULL, name ? name->name_length : 0);
    return true;
}

static void stack_overflow(void) {
    StackNames walk = {.map = atomic_load_explicit(&stack_program, memory_order_acquire)};
    xrt_stack_report_begin(&walk.report);
    xr_os_stack_walk(stack_visit, &walk);
    xrt_stack_report_end(&walk.report);
}

static void stack_main_warning(void) {
    size_t limit = xr_os_stack_main_limit();
    if (limit >= XRT_STACK_BYTES) return;
    stack_write("warning: the main thread stack is limited to ");
    stack_count(limit / 1024);
    stack_write(" KiB; Xray code expects ");
    stack_count(XRT_STACK_BYTES / 1024);
    stack_write(" KiB (ulimit -s)\n");
}

XR_FUNC void xrt_stack_execution(const XrtSourceMap *map, bool standalone) {
    atomic_store_explicit(&stack_program, map, memory_order_release);
    if (xr_os_stack_install(stack_overflow)) (void)xr_os_stack_guard();
    if (standalone) stack_main_warning();
}

XR_FUNC void xrt_stack_thread_begin(void) {
    (void)xr_os_stack_guard();
}

XR_FUNC void xrt_stack_thread_end(void) {
    xr_os_stack_unguard();
}

static size_t parse_stack_requested_mib(const char *digits) {
    if (!digits || !*digits) return 0;
    size_t value = 0;
    for (; *digits; ++digits) {
        if (*digits < '0' || *digits > '9') return 0;
        value = value * 10 + (size_t)(*digits - '0');
        if (value > 4096) return 0;
    }
    return value;
}

static size_t stack_requested_mib(void) {
    XrtEnvironmentSetting setting = {0};
    const size_t size = parse_stack_requested_mib(xrt_environment_setting_read(&setting, "XRAY_STACK_MB"));
    xrt_environment_setting_release(&setting);
    return size;
}

/* Read once: the register VM asks on every call. */
static _Atomic(size_t) stack_thread_size;

XR_FUNC size_t xrt_stack_thread_bytes(void) {
    size_t bytes = atomic_load_explicit(&stack_thread_size, memory_order_relaxed);
    if (bytes) return bytes;
    size_t requested = stack_requested_mib() * 1024 * 1024;
    bytes = requested > XRT_STACK_BYTES ? requested : XRT_STACK_BYTES;
    atomic_store_explicit(&stack_thread_size, bytes, memory_order_relaxed);
    return bytes;
}
