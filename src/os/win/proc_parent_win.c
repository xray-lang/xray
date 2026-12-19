/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * proc_parent_win.c - End a Windows child with the process that spawned it
 */

#include "../os_proc.h"
#include "../os_thread.h"
#include <windows.h>

/* The handle names the parent itself, so a later process that reuses its PID
 * cannot keep this one alive. */
static int followed_exit;

static void *proc_parent_watch(void *parent) {
    (void)WaitForSingleObject((HANDLE)parent, INFINITE);
    (void)TerminateProcess(GetCurrentProcess(), (UINT)followed_exit);
    return NULL;
}

XR_FUNC bool xr_proc_follow_parent(XrProcId parent, int code) {
    if (parent <= 0 || (uint64_t)parent > UINT32_MAX) return false;
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)parent);
    if (!process) return false;
    followed_exit = code;
    xr_thread_t watch;
    if (!xr_thread_create(&watch, proc_parent_watch, process)) {
        (void)CloseHandle(process);
        return false;
    }
    xr_thread_detach(watch);
    return true;
}
