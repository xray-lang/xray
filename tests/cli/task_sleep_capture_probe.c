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

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)
static uint32_t sleep_source;
static unsigned cleanups, raises;

static bool refuse_second_capture(XrtSleepWait *wait, XrtSleepFailure *failure, XrtManagedRoot *root,
    XrtManagedFrame *active, XrtManagedFrame **parked, const XrtTaskFrameCaptures *all, uint32_t source) {
    CHECK(all && !all->task_count);
    const XrtManagedFrameCapture *captures = all->managed;
    CHECK(wait->ready && active && parked && !*parked && !sleep_source && source);
    CHECK(all->managed_count == 2);
    XrtManagedHeader *owner = captures[0].next;
    CHECK(owner && owner == captures[1].next);
    CHECK(!captures[0].previous && !captures[1].previous);
    /* Both borrowed parameters name the same Sender. Let one retain succeed,
     * then let the real RC limit refuse the second. Restore the test limit
     * before lexical cleanup or scheduler destruction can release the Sender. */
    int32_t previous = atomic_exchange(&owner->references, INT32_MAX - 1);
    bool failed = xrt_native_sleep_guard_park(wait, failure, root, active, parked, all, source);
    int32_t after = atomic_exchange(&owner->references, previous);
    CHECK(failed && after == INT32_MAX - 1 && !wait->ready && !wait->operation && !*parked);
    CHECK(failure->kind == XRT_FAILURE_VALUE && failure->code == XR_XIR_VALUE_REFCOUNT_LIMIT &&
        failure->source == source);
    sleep_source = source;
    return failed;
}

/* The program prints the cleanup text. The refused retain is a physical
 * failure outside every recovery boundary, which ends the program where it
 * is reported, before the panicked task's ordinal is printed. */
static bool observe_print(const XrtPrintPiece *pieces, uint32_t count, uint32_t source) {
    CHECK(count == 1 && pieces[0].length == 7 && !memcmp(pieces[0].bytes, "cleanup", 7));
    CHECK(sleep_source && !raises);
    ++cleanups;
    return xrt_print_line(pieces, count, source);
}
static void observe_fail(XrtSleepFailure failure) {
    CHECK(cleanups == 1 && failure.kind == XRT_FAILURE_VALUE && failure.code == XR_XIR_VALUE_REFCOUNT_LIMIT &&
        failure.source == sleep_source);
    ++raises;
    fputs("failure observed\n", stdout);
    fflush(stdout);
    xrt_native_sleep_fail(failure);
}

#define xrt_native_sleep_guard_park refuse_second_capture
#define xrt_native_sleep_fail observe_fail
#define xrt_print_line observe_print
#define main task_program_main
#include "task_program.inc"
#undef main

int main(int argc, char **argv) {
    (void)argc;
    (void)task_program_main(1, argv);
    CHECK(!"a physical failure outside every recovery boundary ends the program");
    return 1;
}
