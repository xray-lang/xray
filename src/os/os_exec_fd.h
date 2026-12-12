/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_exec_fd.h - POSIX descriptor creation coordinated with process launch
 */
#ifndef XRAY_OS_EXEC_FD_H
#define XRAY_OS_EXEC_FD_H

#include "base/xdefs.h"
#include <stdbool.h>

#ifdef XR_OS_POSIX
#include <sys/types.h>

/* The stream and accept results are nonblocking and close on exec. */
XR_FUNC int xr_os_exec_stream_socket(int family);
XR_FUNC int xr_os_exec_datagram_socket(int family);
XR_FUNC int xr_os_exec_accept(int listener);
XR_FUNC bool xr_os_exec_pipe(int ends[2], bool nonblocking);
/* The fork child must exec or exit without reentering descriptor creation. */
XR_FUNC pid_t xr_os_exec_fork(void);
#endif

#endif // XRAY_OS_EXEC_FD_H
