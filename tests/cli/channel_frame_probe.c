/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xray_native_channel.h"
#include "xray_native_task.h"
#include <stdio.h>

static unsigned sends, receives, pending, spills, finishes, ordinary_frames;

static XrtChannelI64Result observed_send(XrtScheduler *tasks, XrtManagedHeader *endpoint, int64_t value,
    XrtChannelI64Wait *wait, uint32_t source) {
    XrtChannelI64Result result = xrt_native_channel_i64_send_begin_status(tasks, endpoint, value, wait, source);
    ++sends;
    if (wait->ready) ++pending;
    return result;
}
static XrtChannelI64Result observed_recv(XrtScheduler *tasks, XrtManagedHeader *endpoint,
    XrtChannelI64Wait *wait, uint32_t source) {
    XrtChannelI64Result result = xrt_native_channel_i64_recv_begin_status(tasks, endpoint, wait, source);
    ++receives;
    if (wait->ready) ++pending;
    return result;
}
static void *observed_spill(size_t size, XrtChannelI64Wait *wait, uint32_t source) {
    ++spills;
    return xrt_native_channel_i64_spill(size, wait, source);
}
static XrtChannelI64Result observed_finish(XrtChannelI64Wait *wait, uint32_t source) {
    ++finishes;
    return xrt_native_channel_i64_finish_status(wait, source);
}
static XrtChannelI64Result observed_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtManagedRoot *root, XrtManagedFrame **parked, XrtManagedFrameLocations *homes, uint32_t source) {
    ++finishes;
    return xrt_native_channel_i64_resume_status(wait, dependency, root, parked, homes, source);
}
static XrtManagedStatus observed_frame(size_t size, void **empty) {
    ++ordinary_frames;
    return xrt_native_task_frame_allocate_checked(size, empty);
}

#define xrt_native_channel_i64_send_begin_status observed_send
#define xrt_native_channel_i64_recv_begin_status observed_recv
#define xrt_native_channel_i64_spill observed_spill
#define xrt_native_channel_i64_finish_status observed_finish
#define xrt_native_channel_i64_resume_status observed_resume
#define xrt_native_task_frame_allocate_checked observed_frame
#define main channel_program_main
#include "task_program.inc"
#undef main

int main(int argc, char **argv) {
    int status = channel_program_main(argc, argv);
#if defined(XR_CHANNEL_EXPECT_PENDING)
    /* The root parks on its first receive. The producer parks on its second
     * send. Each has a distinct activation and resumes its own operation. */
    bool matched = sends == 2 && receives == 2 && pending == 2 && spills == 2 && finishes == 2;
#else
    bool matched = sends == 2 && receives == 3 && !pending && !spills && !finishes && !ordinary_frames;
#endif
    /* A frame allocator can be absent entirely from the ready program, and a
     * pending take goes through either finish or resume, not both. */
    (void)observed_frame;
    (void)observed_finish;
    (void)observed_resume;
    if (status == 0 && matched) return 0;
    fprintf(stderr, "status=%d sends=%u receives=%u pending=%u spills=%u finishes=%u ordinary_frames=%u\n",
        status, sends, receives, pending, spills, finishes, ordinary_frames);
    return 1;
}
