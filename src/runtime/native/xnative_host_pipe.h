/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_pipe.h - Pipe endpoint ownership of an execution root
 */
#ifndef XNATIVE_HOST_PIPE_H
#define XNATIVE_HOST_PIPE_H

#include "os/os_lock.h"
#include "base/xio_policy.h"
#include "os/os_pipe_owned.h"
#include "xray_native_managed.h"
#include "xray_native_task.h"

typedef struct XrtHostPipe XrtHostPipe;
struct XrtHostPipeTransfer;
typedef struct XrtHostPipes {
    xr_lock_t lock;
    XrtHostPipe *first;
    struct XrtHostPipeTransfer *retained_transfers;
} XrtHostPipes;

typedef struct XrtHostPipeStdioRequest {
    int64_t tokens[3];
    bool redirected[3];
} XrtHostPipeStdioRequest;

typedef struct XrtHostPipeStdio {
    XrOsPipeEndCopy streams[3];
} XrtHostPipeStdio;

typedef struct XrtHostPipeOpenResult {
    XrtManagedStatus managed;
    XrOsIoStatus host;
    XrtTaskResult cancelled;
    uint32_t source;
    int64_t read_token, write_token;
} XrtHostPipeOpenResult;

/* Zero tokens with successful statuses are an ordinary refusal. A failed
 * rollback remains owned by the resource Root. The caller may retire its
 * own resources before reporting the saved failure at its original source. */
XR_FUNC XrtHostPipeOpenResult xrt_host_pipe_open(uint32_t source_id);
XR_FUNC bool xrt_host_pipe_open_failed(const XrtHostPipeOpenResult *);

struct XrtValueRoot;
/* Stage stable C-only aliases in stdin, stdout, stderr order. Authenticate
 * every requested token against its Root and role before copying handles.
 * Ordinary refusal sets attached false. A failed OS operation may leave a
 * close-only alias at its original address. Always close the staged owner. */
XR_FUNC XrOsIoStatus xrt_host_pipe_stdio_copy(const XrtHostPipeStdioRequest *, XrtHostPipeStdio *,
    bool *attached, uint32_t source_id);
XR_FUNC XrOsIoStatus xrt_host_pipe_stdio_close(XrtHostPipeStdio *);
XR_FUNC XrtHostPipes *xrt_native_values_pipes(struct XrtValueRoot *, XrtBillingOwner **);
XR_FUNC XrOsIoStatus xrt_host_pipes_drain(XrtHostPipes *, XrtBillingOwner *);

#endif // XNATIVE_HOST_PIPE_H
