#ifndef XR_OS_PROC_GROUP_UNIX_H
#define XR_OS_PROC_GROUP_UNIX_H

#include "../os_proc.h"

/* Exact argv/envp and redirection descriptors are frozen by the owner, which
 * asks for either an owned group or a detached child. Spawn reports exec
 * errors before publishing an id. A detached id is only informational. */
XR_FUNC XrOsProcStatus xr_proc_spawn_exact(const char *program, char *const argv[],
    char *const environment[], const XrProcSpawnOptions *options, XrProcId *output);

/* The leader's end, read without reaping it. A nonzero signal ended it. */
typedef struct XrProcGroupExit { int code, signal; } XrProcGroupExit;
XR_FUNC XrProcWaitResult xr_proc_group_poll(XrProcId owner, bool block, XrProcGroupExit *output);

/* Serialized against operations on the same group. Returns -1 on error,
 * 0 while retirement is pending and 1 after reaping the leader. Close first
 * kills the whole group; release leaves every descendant running. An owner
 * that lost wait authority is invalidated without signaling a reused PID. */
XR_FUNC int xr_proc_group_close_poll(XrProcId *owner);
XR_FUNC int xr_proc_group_release_poll(XrProcId *owner);
/* The leader's host PID, or -1 for an invalid owner. */
XR_FUNC int64_t xr_proc_group_pid(XrProcId owner);

#endif
