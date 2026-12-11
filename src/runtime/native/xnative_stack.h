/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_stack.h - Stack sizes and the fatal stack overflow report
 */
#ifndef XNATIVE_STACK_H
#define XNATIVE_STACK_H

#include "base/xdefs.h"
#include "xray_native_runtime.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The ordinary call stack of every thread that runs Xray code. */
#define XRT_STACK_BYTES ((size_t)8 * 1024 * 1024)

/* Installs the overflow report, guards the calling thread and names the
 * functions of the program that runs on it. A standalone program also warns
 * when its main thread may not have the stack every thread is promised. */
XR_FUNC void xrt_stack_execution(const XrtSourceMap *map, bool standalone);

/* Guards a thread the runtime created, before it runs Xray code, and
 * releases that when the thread is done. */
XR_FUNC void xrt_stack_thread_begin(void);
XR_FUNC void xrt_stack_thread_end(void);

/* The stack size of the threads the runtime creates: XRT_STACK_BYTES, or a
 * larger whole number of MiB that XRAY_STACK_MB names when first asked. */
XR_FUNC size_t xrt_stack_thread_bytes(void);

/* A report folds runs of frames in the same function into one line. Names
 * compare by address and length; a NULL name is code the report cannot name.
 * The report is written as it goes, without allocating, so a thread whose
 * stack is exhausted can write it. */
typedef struct XrtStackReport {
    const char *name;
    size_t length;
    uint64_t frames, folded;
    uint32_t lines;
} XrtStackReport;
XR_FUNC void xrt_stack_report_begin(XrtStackReport *report);
XR_FUNC void xrt_stack_report_frame(XrtStackReport *report, const char *name, size_t length);
/* Writes what is still pending and ends the process with status 1. */
XR_FUNC XR_NORET void xrt_stack_report_end(XrtStackReport *report);

#endif // XNATIVE_STACK_H
