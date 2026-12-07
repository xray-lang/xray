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
#include "xray_native_managed.h"

typedef struct XrtHostPipe XrtHostPipe;
struct XrtHostPipeTransfer;
typedef struct XrtHostPipes {
    xr_lock_t lock;
    XrtHostPipe *first;
    struct XrtHostPipeTransfer *retained_transfers;
} XrtHostPipes;

struct XrtValueRoot;
XR_FUNC XrtHostPipes *xrt_native_values_pipes(struct XrtValueRoot *, XrtBillingOwner **);
XR_FUNC XrOsIoStatus xrt_host_pipes_drain(XrtHostPipes *, XrtBillingOwner *);

#endif // XNATIVE_HOST_PIPE_H
