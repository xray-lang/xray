/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_PIPE_H
#define XRAY_NATIVE_PIPE_H

#include "xray_native_task.h"
#include "xray_native_values.h"

struct XrtHostPipeRead;
typedef struct XrtPipeReadWait {
    struct XrtHostPipeRead *request;
    XrtTaskHandle ready;
    bool host_cancelled;
} XrtPipeReadWait;

/* The pending wait owns one authenticated read. Its resume may yield while
 * cancellation is still reaching the worker. Finish publishes the owned
 * nullable result after retiring the operation. */
XRAY_API XrtManagedStatus xrt_native_pipe_read_begin(XrtPipeReadWait *,
    int64_t token, int64_t length, uint32_t source);
XRAY_API void xrt_native_pipe_read_resume(XrtPipeReadWait *, XrtTaskResult wake);
XRAY_API void xrt_native_pipe_read_finish(XrtPipeReadWait *, const XrtNativeFileResult *,
    size_t temporary_owner_offset, uint32_t source);
XRAY_API void xrt_native_pipe_read_drop(XrtPipeReadWait *);
#endif
