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

struct XrtHostPipeTransfer;
typedef struct XrtPipeWait {
    struct XrtHostPipeTransfer *request;
    XrtTaskHandle ready;
    bool host_cancelled;
} XrtPipeWait;

/* The wait owns one authenticated transfer. The write provider copies its
 * byte span during begin, before the caller may release the Array.
 * Resume may yield while cancellation is still reaching the worker. */
XRAY_API XrtManagedStatus xrt_native_pipe_read_begin(XrtPipeWait *,
    int64_t token, int64_t length, uint32_t source);
XRAY_API XrtManagedStatus xrt_native_pipe_write_begin(XrtPipeWait *,
    int64_t token, const XrtManagedHeader *bytes, uint32_t source);
XRAY_API void xrt_native_pipe_resume(XrtPipeWait *, XrtTaskResult wake);
XRAY_API void xrt_native_pipe_read_finish(XrtPipeWait *, const XrtNativeFileResult *,
    size_t temporary_owner_offset, uint32_t source);
/* Each checked turn leaves no failure pending when it parks. A false result
 * leaves a synchronous failure for the caller's verified Pipe cleanup edge. */
XRAY_API bool xrt_native_pipe_read_begin_checked(XrtPipeWait *, int64_t token, int64_t length,
    XrtTaskResult dependency, uint32_t source);
XRAY_API bool xrt_native_pipe_read_finish_checked(XrtPipeWait *, const XrtNativeFileResult *,
    size_t temporary_owner_offset, uint32_t source);
XRAY_API void xrt_native_pipe_read_capture_status(XrtManagedStatus, uint32_t source);
XRAY_API int64_t xrt_native_pipe_write_finish(XrtPipeWait *, uint32_t source);
XRAY_API void xrt_native_pipe_drop(XrtPipeWait *);
#endif
