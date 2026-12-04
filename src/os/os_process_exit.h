/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_process_exit.h - Fatal termination of the current process
 */
#ifndef XR_OS_PROCESS_EXIT_H
#define XR_OS_PROCESS_EXIT_H

#include "../base/xdefs.h"
#include "../base/xplatform.h"
#include <stdlib.h>
#ifdef XR_OS_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

/* Fatal process boundary for code that cannot wait for other threads or C cleanup. */
static XR_NORET inline void xr_proc_self_abort(int code) {
#ifdef XR_OS_WINDOWS
    /* DLL detach can wait for locks held by a stopped host thread. */
    (void)TerminateProcess(GetCurrentProcess(),(UINT)code);
#endif
    _Exit(code);
}

#endif // XR_OS_PROCESS_EXIT_H
