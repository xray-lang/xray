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
static unsigned allocations, frees, takes, adopts, drops;
static bool wrong_owner;

static void *probe_allocate(size_t size, uint32_t source) {
    void *frame = xrt_native_task_frame_allocate(size, source);
    ++allocations;
    frame_base = (uintptr_t)frame;
    frame_size = size;
    return frame;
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
static XrtManagedStatus probe_take(XrtManagedFrame *frame, size_t slot, XrtManagedHeader **output) {
    XrtManagedStatus status = xrt_managed_slot_take(frame, slot, output);
    if (status == XRT_MANAGED_OK && in_frame(output)) {
        wrong_owner |= !*output || (spilled && spilled != *output);
        spilled = *output;
        ++takes;
    }
    return status;
}
static XrtManagedStatus probe_adopt(XrtManagedFrame *frame, size_t slot, XrtManagedHeader **owner) {
    bool restoring = in_frame(owner);
    if (restoring) wrong_owner |= !spilled || *owner != spilled;
    XrtManagedStatus status = xrt_managed_slot_adopt(frame, slot, owner);
    if (status == XRT_MANAGED_OK && restoring) ++adopts;
    return status;
}
static void probe_drop(XrtManagedHeader *owner) {
    wrong_owner |= !spilled || owner != spilled;
    ++drops;
    xrt_managed_drop(owner);
}

#define xrt_native_task_frame_allocate probe_allocate
#define xrt_native_task_frame_free probe_free
#define xrt_managed_slot_take probe_take
#define xrt_managed_slot_adopt probe_adopt
#define xrt_managed_drop probe_drop
#define main task_program_main
#include "task_program.inc"
#undef main

static void check_counters(void) {
#ifdef XR_TASK_EXPECT_UNWIND
    bool good = takes == 1 && adopts == 0 && drops == 1;
#else
    bool good = takes == 2 && adopts == 2 && drops == 0;
#endif
    if (good && allocations == 1 && frees == 1 && !wrong_owner) return;
    fprintf(stderr, "frames=%u frees=%u takes=%u adopts=%u drops=%u wrong_owner=%d\n",
        allocations, frees, takes, adopts, drops, wrong_owner);
    _Exit(93);
}

int main(int argc, char **argv) {
    if (atexit(check_counters)) return 92;
    return task_program_main(argc, argv);
}
