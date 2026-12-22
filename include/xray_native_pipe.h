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
#ifdef __cplusplus
extern "C" {
#endif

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
/* The read byte Array, or NULL for None at end of input. */
XRAY_API XrtManagedHeader *xrt_native_pipe_read_finish(XrtPipeWait *, uint32_t source);
XRAY_API int64_t xrt_native_pipe_write_finish(XrtPipeWait *, uint32_t source);
XRAY_API void xrt_native_pipe_drop(XrtPipeWait *);
#ifdef __cplusplus
}
#endif
#endif
