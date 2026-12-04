/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Observe the public ABI calls of one unmodified generated translation unit.
 * The production scheduler still queues, suspends, resumes, and releases it.
 */
#include "xray_native_task.h"
#include <stdio.h>

static unsigned probes, allocations, frees, caller_spills, allocations_at_ready;
static bool first_pending, second_ready;

static bool probe_ready(XrtTaskHandle id, XrtTaskResult *out, uint32_t source) {
    bool ready = xrt_native_task_try_ready(id, out, source);
    if (probes == 0) first_pending = !ready;
    if (probes == 1) { second_ready = ready; allocations_at_ready = allocations; }
    ++probes;
    return ready;
}
static void *probe_allocate(size_t size, uint32_t source) {
    ++allocations;
    return xrt_native_task_frame_allocate(size, source);
}
static XrtTaskStep probe_caller(XrtTaskStep step, size_t bytes, XrtTaskResume resume, XrtTaskFrameDrop drop,
    void **saved, uint32_t source) {
    ++caller_spills;
    return xrt_native_task_spill_caller(step, bytes, resume, drop, saved, source);
}
static void probe_free(void *frame) {
    ++frees;
    xrt_native_task_frame_free(frame);
}

#define xrt_native_task_try_ready probe_ready
#define xrt_native_task_frame_allocate probe_allocate
#define xrt_native_task_frame_free probe_free
#define xrt_native_task_spill_caller probe_caller
#define main task_program_main
#include "task_program.inc"
#undef main

int main(int argc, char **argv) {
    (void)probe_caller;
    int status = task_program_main(argc, argv);
    if (!status && probes == 2 && first_pending && second_ready && allocations == 1 &&
        allocations_at_ready == 1 && frees == 1 && !caller_spills) return 0;
    fprintf(stderr, "status=%d probes=%u first_pending=%d second_ready=%d frames=%u at_ready=%u freed=%u caller_spills=%u\n",
        status, probes, first_pending, second_ready, allocations, allocations_at_ready, frees, caller_spills);
    return 1;
}
