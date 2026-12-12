/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Count ownership transfers into and out of the actual generated continuation.
 * Moves between ordinary locals do not enter these counters.
 */
#include "xray_native_task.h"
#include "xray_native_values.h"
#include <stdio.h>
#include <stdlib.h>

static uintptr_t frame_base;
static size_t frame_size;
static XrtManagedHeader *spilled;
static unsigned allocations, frees, spills, restores, drops;
static bool wrong_owner;

static XrtManagedStatus probe_allocate(size_t size, void **empty) {
    XrtManagedStatus status = xrt_native_task_frame_allocate_checked(size, empty);
    if (status != XRT_MANAGED_OK) return status;
    ++allocations;
    frame_base = (uintptr_t)*empty;
    frame_size = size;
    return status;
}
static void probe_free(void *frame) {
    wrong_owner |= (uintptr_t)frame != frame_base;
    ++frees;
    frame_size = 0;
    xrt_native_task_frame_free(frame);
}
static bool in_frame(XrtManagedHeader **owner) {
    uintptr_t address = (uintptr_t)owner;
    return address >= frame_base && address - frame_base < frame_size;
}
/* Generated code spills a live owner from its Frame into the continuation and
 * restores it with a home take: a take from the continuation is a restore,
 * any other take in this program is a spill. */
static XrtManagedHeader *probe_home_take(XrtManagedHeader **home) {
    XrtManagedHeader *owned = xrt_managed_home_take(home);
    if (in_frame(home)) {
        wrong_owner |= !spilled || owned != spilled;
        ++restores;
    } else {
        wrong_owner |= !owned || (spilled && spilled != owned);
        spilled = owned;
        ++spills;
    }
    return owned;
}
static void probe_drop(XrtManagedHeader *owner) {
    wrong_owner |= !spilled || owner != spilled;
    ++drops;
    xrt_managed_drop(owner);
}

#define xrt_native_task_frame_allocate_checked probe_allocate
#define xrt_native_task_frame_free probe_free
#define xrt_managed_home_take probe_home_take
#define xrt_managed_drop probe_drop
#define main task_program_main
#include "task_program.inc"
#undef main

static void check_counters(void) {
#ifdef XR_TASK_EXPECT_UNWIND
    bool good = spills == 1 && restores == 0 && drops == 1;
#else
    bool good = spills == 2 && restores == 2 && drops == 0;
#endif
    if (good && allocations == 1 && frees == 1 && !wrong_owner) return;
    fprintf(stderr, "frames=%u frees=%u spills=%u restores=%u drops=%u wrong_owner=%d\n",
        allocations, frees, spills, restores, drops, wrong_owner);
    _Exit(93);
}

int main(int argc, char **argv) {
    if (atexit(check_counters)) return 92;
    return task_program_main(argc, argv);
}
