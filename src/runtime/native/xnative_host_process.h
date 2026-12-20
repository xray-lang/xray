/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_process.h - Private Root-owned process capability
 */
#ifndef XNATIVE_HOST_PROCESS_H
#define XNATIVE_HOST_PROCESS_H

#include "xnative_host_pipe.h"
#include "os/os_process_owned.h"

typedef struct XrtHostProcess XrtHostProcess;
typedef struct XrtHostProcesses {
    xr_lock_t lock;
    XrtHostProcess *first;
} XrtHostProcesses;

typedef struct XrtHostProcessRequest {
    XrOsProcessRequest launch;
    const XrOsProcessText *shell;
    XrtHostPipeStdioRequest stdio;
} XrtHostProcessRequest;

/* The token is the child's host PID. An unreaped child keeps its PID, and the
 * token dies with the observed exit, so no later child can answer to it. */
typedef struct XrtHostProcessStart {
    XrOsIoStatus status;
    int64_t token;
} XrtHostProcessStart;

/* Input spans are borrowed through this call. Only stdio tokens can supply
 * streams; raw launch handles must be zero. A shell request uses the exact
 * system shell transport. Ordinary refusal returns OK with a zero token. */
XR_FUNC XrtHostProcessStart xrt_host_process_spawn(const XrtHostProcessRequest *, uint32_t source);
XR_FUNC XrOsIoStatus xrt_host_process_poll(int64_t token, XrOsProcessProgress *, uint32_t source);
struct XrtClassFieldAccess;
XR_FUNC bool xrt_host_process_wait_bound_checked(const struct XrtClassFieldAccess *, XrtSleepWait *,
    XrtTaskResult, int64_t *result, uint32_t source);
XR_FUNC XrOsIoStatus xrt_host_process_kill(int64_t token, int64_t signal, bool *sent, uint32_t source);
/* Close is nonblocking and may be retried with the same token. Shutdown
 * also retires unpublished owners, without guest allocations or callbacks. */
XR_FUNC XrOsIoStatus xrt_host_process_close(int64_t token, bool *closed, uint32_t source);
XR_FUNC XrtHostProcesses *xrt_native_values_processes(struct XrtValueRoot *, XrtBillingOwner **);
XR_FUNC XrOsIoStatus xrt_host_processes_drain(XrtHostProcesses *, XrtBillingOwner *);

#endif // XNATIVE_HOST_PROCESS_H
