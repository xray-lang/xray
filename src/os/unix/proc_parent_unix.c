/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * proc_parent_unix.c - End a POSIX child with the process that spawned it
 */

#include "../os_proc.h"
#include "../os_thread.h"
#include "../os_time.h"
#include <sys/types.h>
#include <unistd.h>

/* An orphan is adopted at once, so a changed parent is the end of the old one. */
#define PROC_PARENT_POLL_MS 100
static pid_t followed_parent;
static int followed_exit;

static void *proc_parent_watch(void *unused) {
    (void)unused;
    while (getppid() == followed_parent) xr_time_sleep_ms(PROC_PARENT_POLL_MS);
    _exit(followed_exit);
    return NULL;
}

XR_FUNC bool xr_proc_follow_parent(XrProcId parent, int code) {
    followed_parent = (pid_t)parent;
    followed_exit = code;
    xr_thread_t watch;
    if ((XrProcId)followed_parent != parent || getppid() != followed_parent ||
        !xr_thread_create(&watch, proc_parent_watch, NULL)) return false;
    xr_thread_detach(watch);
    return true;
}
