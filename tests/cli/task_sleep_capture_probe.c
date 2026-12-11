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
static unsigned cleanups, outcomes, raises;
static bool reuse;

static bool refuse_second_capture(XrtSleepWait *wait, XrtSleepFailure *failure, XrtManagedRoot *root,
    XrtManagedFrame *active, XrtManagedFrame **parked, const XrtManagedFrameCapture *captures, size_t count, uint32_t source) {
    CHECK(wait->ready && active && parked && !*parked && !sleep_source && source);
    CHECK(count == 2);
    XrtManagedHeader *owner = captures[0].next;
    CHECK(owner && owner == captures[1].next);
    if (reuse && !captures[0].previous) {
        CHECK(!captures[1].previous);
        return xrt_native_sleep_guard_park(wait, failure, root, active, parked, captures, count, source);
    }
    if (reuse) {
        /* A rejected detach must leave the previously published frame alone.
         * The kernel refuses a nonempty destination before unlinking active. */
        CHECK(captures[0].previous == owner && captures[1].previous == owner);
        XrtManagedFrame *occupied = active;
        int32_t before = atomic_load(&owner->references);
        CHECK(xrt_native_sleep_guard_park(wait, failure, root, active, &occupied, captures, count, source));
        CHECK(occupied == active && !*parked && !wait->operation && !wait->ready);
        CHECK(atomic_load(&owner->references) == before && failure->kind == XRT_FAILURE_VALUE &&
            failure->code == XR_XIR_VALUE_BAD_ARGUMENT && failure->source == source);
        sleep_source = source;
        return true;
    }
    CHECK(!captures[0].previous && !captures[1].previous);
    /* Both borrowed parameters name the same Sender. Let one retain succeed,
     * then let the real RC limit refuse the second. Restore the test limit
     * before lexical cleanup or scheduler destruction can release the Sender. */
    int32_t previous = atomic_exchange(&owner->references, INT32_MAX - 1);
    bool failed = xrt_native_sleep_guard_park(wait, failure, root, active, parked, captures, count, source);
    int32_t after = atomic_exchange(&owner->references, previous);
    CHECK(failed && after == INT32_MAX - 1 && !wait->ready && !wait->operation && !*parked);
    CHECK(failure->kind == XRT_FAILURE_VALUE && failure->code == XR_XIR_VALUE_REFCOUNT_LIMIT &&
        failure->source == source);
    sleep_source = source;
    return failed;
}

/* The program prints the cleanup text, the panicked task's ordinal and
 * whether the channel closed. */
static void observe_print(const XrtPrintPiece *pieces, uint32_t count, uint32_t source) {
    char panic[XRT_PRINT_TEXT_MAX];
    size_t length = xrt_print_text_i64(panic, XRT_TASK_PANIC);
    CHECK(count == 1);
    if (pieces[0].length == 7 && !memcmp(pieces[0].bytes, "cleanup", 7)) {
        CHECK(sleep_source && !raises);
        ++cleanups;
    } else if (pieces[0].length == length && !memcmp(pieces[0].bytes, panic, length)) {
        CHECK(raises == 1);
        ++outcomes;
    }
    xrt_print_line(pieces, count, source);
}
static _Noreturn void observe_raise(XrtSleepFailure failure) {
    CHECK(cleanups == 1 && failure.kind == XRT_FAILURE_VALUE && failure.code == (reuse ? XR_XIR_VALUE_BAD_ARGUMENT : XR_XIR_VALUE_REFCOUNT_LIMIT) &&
        failure.source == sleep_source);
    ++raises;
    xrt_native_sleep_raise(failure);
}

#define xrt_native_sleep_guard_park refuse_second_capture
#define xrt_native_sleep_raise observe_raise
#define xrt_print_line observe_print
#define main task_program_main
#include "task_program.inc"
#undef main

int main(int argc, char **argv) {
    reuse = argc == 2 && !strcmp(argv[1], "reuse");
    int status = task_program_main(1, argv);
    CHECK(!status && cleanups == 1 && raises == 1 && outcomes == 1);
    return status;
}
