/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Count String transfers into and out of the actual generated continuation.
 * Moves between ordinary locals do not enter these counters, and neither do
 * the handles of the tasks that the continuation waits for.
 */
#include "xray_native_task.h"
#include "xray_native_string_value.h"
#include <string.h>
#include "xray_native_values.h"
#include <stdio.h>
#include <stdlib.h>

static uintptr_t frame_base;
static size_t frame_size;
static XrtManagedHeader *spilled;
static unsigned allocations, frees, spills, restores, drops;
static bool wrong_owner;
/* The type of the String that the program keeps across its waits. Its only
 * other owners there are task handles. */
static const XrtManagedOps *string_type;
#ifdef XR_TASK_EXPECT_UNWIND
static bool cancel_pending;
static XrtTaskHandle pending_task;
static unsigned unwinds;
#endif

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
#ifdef XR_TASK_EXPECT_UNWIND
    if (!cancel_pending || wrong_owner || allocations != 1 || frees != 1 ||
        spills != 1 || restores != 1 || drops != 1 || unwinds != 1) _Exit(93);
    fputs("cancelled owner released\n", stderr);
    fflush(stderr);
#endif
}
static bool in_frame(XrtManagedHeader **owner) {
    uintptr_t address = (uintptr_t)owner;
    return address >= frame_base && address - frame_base < frame_size;
}
static bool is_task(const XrtManagedHeader *owner) {
    return owner->ops != string_type;
}
static XrtManagedHeader *probe_slice(XrtExec *exec, const void *text, int64_t first, int64_t last, uint32_t source) {
    XrtManagedHeader *kept = xrt_native_string_slice_create(exec, text, first, last, source);
    if (kept) string_type = kept->ops;
    return kept;
}
/* Generated code spills a live owner from its Frame into the continuation and
 * restores it with a home take: a take from the continuation is a restore,
 * any other take in this program is a spill. */
static XrtManagedHeader *probe_home_take(XrtManagedHeader **home) {
    XrtManagedHeader *owned = xrt_managed_home_take(home);
    /* A handle that has already gone leaves its home empty. */
    if (!owned || is_task(owned)) return owned;
    if (in_frame(home)) {
        wrong_owner |= !spilled || owned != spilled;
        ++restores;
    } else {
        wrong_owner |= spilled && spilled != owned;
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

#ifdef XR_TASK_EXPECT_UNWIND
/* The suspended continuation must contain exactly the String transferred
 * out of the ordinary Frame. Do not assume a generated field name. */
static void check_parked(void) {
    if (wrong_owner || allocations != 1 || frees || spills != 1 || restores || drops ||
        !spilled || !pending_task || !frame_base) _Exit(93);
    const XrtStringBacking *text = (const XrtStringBacking *)spilled;
    static const char expected[] = "must release";
    if (text->length != sizeof(expected) - 1 || memcmp(text->bytes, expected, sizeof(expected) - 1)) _Exit(93);
    unsigned found = 0;
    for (size_t offset = 0; offset + sizeof(spilled) <= frame_size; offset += _Alignof(XrtManagedHeader *))
        if (!memcmp((const unsigned char *)frame_base + offset, &spilled, sizeof(spilled))) ++found;
    if (found != 1) _Exit(93);
}

static XrtTaskResult probe_drive(XrtTaskStep step, uint32_t source) {
    if (pending_task || (uintptr_t)step.frame != frame_base) _Exit(93);
    pending_task = step.wait_for;
    check_parked();
    if (cancel_pending) xrt_native_task_cancel(pending_task, source);
    return xrt_native_task_drive_step(step, source);
}

static void probe_arithmetic(XrtExec *exec, uint32_t code, uint32_t source) {
    if (cancel_pending || code != 420 || !source) _Exit(93);
    check_parked();
    fputs("fatal owner parked\n", stderr);
    fflush(stderr);
    xrt_fatal_arithmetic(exec, code, source);
}

static void probe_clear(XrtManagedHeader **home) {
    if (spilled && *home == spilled) ++drops;
    xrt_managed_home_clear(home);
}
static void probe_release(XrtTaskHandle task, uint32_t source) {
    if (!cancel_pending || task != pending_task) _Exit(93);
    ++unwinds;
    xrt_native_task_release(task, source);
}
#define xrt_native_task_drive_step probe_drive
#define xrt_fatal_arithmetic probe_arithmetic
#define xrt_managed_home_clear probe_clear
#define xrt_native_task_release probe_release
#endif
#define xrt_native_string_slice_create probe_slice
#define xrt_native_task_frame_allocate_checked probe_allocate
#define xrt_native_task_frame_free probe_free
#define xrt_managed_home_take probe_home_take
#define xrt_managed_drop probe_drop
#define main task_program_main
#include "task_program.inc"
#undef main

#ifndef XR_TASK_EXPECT_UNWIND
static void check_counters(void) {
    bool good = spills == 2 && restores == 2 && drops == 0;
    if (good && allocations == 1 && frees == 1 && !wrong_owner) return;
    fprintf(stderr, "frames=%u frees=%u spills=%u restores=%u drops=%u wrong_owner=%d\n",
        allocations, frees, spills, restores, drops, wrong_owner);
    _Exit(93);
}
#endif

int main(int argc, char **argv) {
#ifdef XR_TASK_EXPECT_UNWIND
    cancel_pending = argc == 2 && !strcmp(argv[1], "--cancel");
    return task_program_main();
#else
    (void)argc;
    (void)argv;
    int result = task_program_main();
    check_counters();
    return result;
#endif
}
