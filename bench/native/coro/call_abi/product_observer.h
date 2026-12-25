/* Untimed frame witness for a separate build of the generated Xray call kernel. */
#include "xray_native_task.h"
#include "xray_native_runtime.h"
#include <stdio.h>

static size_t sleep_frames, callers, frames, cold_sleeps, cold_callers, cold_frames;
static unsigned outputs;

/* A sleep parks through the wait that every native library entry shares. */
static void *observed_wait_spill(size_t bytes, XrtNativeWait *wait, uint32_t source) {
    ++sleep_frames;
    return xrt_native_wait_spill(bytes, wait, source);
}
static XrtTaskStep observed_caller(XrtTaskStep step, size_t bytes, XrtTaskResume resume,
    XrtTaskFrameDrop drop, void **saved, uint32_t source) {
    ++callers;
    return xrt_native_task_spill_caller(step, bytes, resume, drop, saved, source);
}
/* The kernels use none of these. Generated code that started to would
 * allocate a frame the two counts above do not see. */
static void *observed_yield_spill(size_t bytes, XrtSleepWait *wait, uint32_t source) {
    ++frames;
    return xrt_native_sleep_spill(bytes, wait, source);
}
static XrtTaskStep observed_start_caller(XrtTaskStep (*start)(void *), void *context, size_t bytes,
    XrtTaskResume resume, XrtTaskFrameDrop drop, void **empty, uint32_t source) {
    ++frames;
    return xrt_native_task_start_caller(start, context, bytes, resume, drop, empty, source);
}
static XrtManagedStatus observed_frame(size_t bytes, void **empty) {
    ++frames;
    return xrt_native_task_frame_allocate_checked(bytes, empty);
}
/* The first line printed ends the cold run. */
static void observed_print_line(const XrtPrintPiece *pieces, uint32_t count, uint32_t source) {
    if (!outputs++) {
        cold_sleeps = sleep_frames;
        cold_callers = callers;
        cold_frames = frames;
    }
    xrt_print_line(pieces, count, source);
}

#define xrt_native_wait_spill observed_wait_spill
#define xrt_native_task_spill_caller observed_caller
#define xrt_native_sleep_spill observed_yield_spill
#define xrt_native_task_start_caller observed_start_caller
#define xrt_native_task_frame_allocate_checked observed_frame
#define xrt_print_line observed_print_line
