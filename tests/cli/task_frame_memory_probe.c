/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_task.h"
#include <stdio.h>

static XrtNativeTaskStart original_start;
static void *worker_frame;
static size_t task_bytes, frame_bytes, payload_bytes;
static unsigned spawns, spills, releases;
static bool inside_worker, isolated = true;

static size_t allocated_bytes(XrtBillingStats before, XrtBillingStats after) {
    if (after.blocks != before.blocks + 1 || after.allocations != before.allocations + 1 ||
        after.bytes <= before.bytes) {
        isolated = false;
        return 0;
    }
    return after.bytes - before.bytes;
}

static XrtTaskStep measured_start(const int64_t *args, uint32_t count) {
    inside_worker = true;
    XrtTaskStep step = original_start(args, count);
    inside_worker = false;
    if (!step.wait_for || step.frame != worker_frame) isolated = false;
    return step;
}

static XrtTaskHandle measured_spawn(XrtNativeTaskStart worker, const int64_t *args, uint32_t count, uint32_t source,
    const char *name, uint32_t name_length) {
    /* The prior leaf warmed up the scheduler's shared table. Only the task
     * record and its copied argument should be billed during this call. */
    XrtBillingOwner *owner = xrt_execution_tasks()->billing;
    if (!owner) { isolated = false; return xrt_native_task_spawn_step(worker, args, count, source, name, name_length); }
    XrtBillingStats before = xrt_billing_owner_stats(owner);
    original_start = worker;
    ++spawns;
    XrtTaskHandle id = xrt_native_task_spawn_step(measured_start, args, count, source, name, name_length);
    task_bytes = allocated_bytes(before, xrt_billing_owner_stats(owner));
    return id;
}

static void *measured_allocate(size_t size, uint32_t source) {
    if (!inside_worker) return xrt_native_task_frame_allocate(size, source);
    XrtBillingOwner *owner = xrt_execution_tasks()->billing;
    XrtBillingStats before = xrt_billing_owner_stats(owner);
    worker_frame = xrt_native_task_frame_allocate(size, source);
    ++spills;
    payload_bytes = size;
    frame_bytes = allocated_bytes(before, xrt_billing_owner_stats(owner));
    return worker_frame;
}

static void measured_free(void *frame) {
    if (worker_frame && frame == worker_frame) { ++releases; worker_frame = NULL; }
    xrt_native_task_frame_free(frame);
}

#define xrt_native_task_spawn_step measured_spawn
#define xrt_native_task_frame_allocate measured_allocate
#define xrt_native_task_frame_free measured_free
#define main task_program_main
#include "task_program.inc"
#undef main

int main(int argc, char **argv) {
    int status = task_program_main(argc, argv);
    size_t total = task_bytes + frame_bytes;
    printf("task=%zu frame=%zu payload=%zu total=%zu bytes\n", task_bytes, frame_bytes, payload_bytes, total);
    if (!status && isolated && spawns == 1 && spills == 1 && releases == 1 && frame_bytes >= payload_bytes &&
        total <= 512) return 0;
    fprintf(stderr, "status=%d isolated=%d spawns=%u spills=%u releases=%u\n",
        status, (int)isolated, spawns, spills, releases);
    return 1;
}
