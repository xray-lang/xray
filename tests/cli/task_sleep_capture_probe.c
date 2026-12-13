/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xray_native_task.h"
#include "xray_native_values.h"
#include "xray_native_runtime.h"
#include "runtime/native/xnative_execution.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(2); } } while (0)
extern const XrtSourceMap xrt_standalone_source_map;
static bool injected, retired;

static XrtManagedStatus refuse_second_capture(XrtManagedRoot *root,
    XrtManagedFrame *active, XrtManagedFrame **parked, const XrtTaskFrameCaptures *all) {
    CHECK(all && !all->task_count);
    const XrtManagedFrameCapture *captures = all->managed;
    CHECK(active && parked && !*parked && !injected);
    CHECK(all->managed_count == 2);
    XrtManagedHeader *owner = captures[0].next;
    CHECK(owner && owner == captures[1].next);
    CHECK(!captures[0].previous && !captures[1].previous);
    /* Both borrowed parameters name the same Sender. Let one retain succeed,
     * then let the real RC limit refuse the second. */
    int32_t previous = atomic_exchange(&owner->references, INT32_MAX - 1);
    XrtManagedStatus status = xrt_native_task_park_captures(root, active, parked, all);
    int32_t after = atomic_exchange(&owner->references, previous);
    CHECK(status == XRT_MANAGED_REFCOUNT && after == INT32_MAX - 1);
    CHECK(!*parked);
    injected = true;
    return status;
}

/* The failed caller owns a suspended sleep child. Dropping that child
 * must unlink the timer before the caller reports the refused capture. */
static void observe_drop(XrtSleepWait *wait) {
    CHECK(injected && !retired && wait->ready && wait->operation);
    xrt_native_sleep_drop(wait);
    CHECK(!wait->ready && !wait->operation);
    retired = true;
}

static XR_NORET void observe_fail(XrtExec *exec, XrtManagedStatus status, uint32_t source) {
    CHECK(exec == xrt_exec_current() && injected && retired && status == XRT_MANAGED_REFCOUNT);
    CHECK(source && source <= xrt_standalone_source_map.count);
    CHECK(xrt_standalone_source_map.locations[source - 1].line == 4);
    fputs("failure observed\n", stdout);
    fflush(stdout);
    xrt_fatal_managed(exec, status, source);
}

#define xrt_native_task_park_captures refuse_second_capture
#define xrt_native_sleep_drop observe_drop
#define xrt_fatal_managed observe_fail
static void observe_print(const XrtPrintPiece *pieces, uint32_t count, uint32_t source) {
    (void)pieces;
    (void)count;
    (void)source;
    CHECK(!"physical failure cannot run guest cleanup or resume await");
}
#define xrt_print_line observe_print
#define main task_program_main
#include "task_program.inc"
#undef main

int main(int argc, char **argv) {
    (void)argc;
    (void)task_program_main(1, argv);
    CHECK(!"a refused capture must terminate the process");
    return 1;
}
