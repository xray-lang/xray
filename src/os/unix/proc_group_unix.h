#ifndef XR_OS_PROC_GROUP_UNIX_H
#define XR_OS_PROC_GROUP_UNIX_H

#include "../os_proc.h"

/* Exact argv/envp and redirection descriptors are frozen by the owner.
 * Spawn reports exec errors before publishing an owned group. */
XR_FUNC XrOsProcStatus xr_proc_group_spawn_exact(const char *program, char *const argv[],
    char *const environment[], const XrProcSpawnOptions *options, XrProcId *output);

/* Serialized against operations on the same group. Returns -1 on error,
 * 0 while retirement is pending and 1 after releasing the leader. An owner
 * that lost wait authority is invalidated without signaling a reused PID. */
XR_FUNC int xr_proc_group_close_poll(XrProcId *owner);

#endif
