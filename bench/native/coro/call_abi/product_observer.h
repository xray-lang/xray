/* Untimed frame witness for a separate build of the generated Xray call kernel. */
#include "xray_native_task.h"
#include "xray_native_runtime.h"
#include <stdio.h>

static size_t sleep_frames, callers, frames, cold_sleeps, cold_callers, cold_frames;
static unsigned outputs;

static void *observed_sleep_spill(size_t bytes, XrtSleepWait *wait, uint32_t source) {
    ++sleep_frames;
    return xrt_native_sleep_spill(bytes, wait, source);
}
static XrtTaskStep observed_caller(XrtTaskStep step, size_t bytes, XrtTaskResume resume,
    XrtTaskFrameDrop drop, void **saved, uint32_t source) {
    ++callers;
    return xrt_native_task_spill_caller(step, bytes, resume, drop, saved, source);
}
static void *observed_frame(size_t bytes, uint32_t source) {
    ++frames;
    return xrt_native_task_frame_allocate(bytes, source);
}
static void observed_print(int64_t value, uint32_t source) {
    if (!outputs++) {
        cold_sleeps = sleep_frames;
        cold_callers = callers;
        cold_frames = frames;
    }
    xrt_print_i64(value, source);
}

#define xrt_native_sleep_spill observed_sleep_spill
#define xrt_native_task_spill_caller observed_caller
#define xrt_native_task_frame_allocate observed_frame
#define xrt_print_i64 observed_print
